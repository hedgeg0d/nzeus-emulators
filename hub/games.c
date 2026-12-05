/* games.c - nzeus-emulators, the Games app for NZEUS Deck (type=hub in
 * NZEUS Deck's docs/GAMES-APPS.md): the list of the user's games, its
 * settings screen, and starting a game with the right emulator.
 *
 *   nzeus-emulators              the games list (the Retro Games tile)
 *   nzeus-emulators --settings   the settings (Settings > Games > Games app settings)
 *   nzeus-emulators --play ...   the libretro player (nzeus-retro.c)
 *
 * The Deck hands over the whole screen and waits until this ends. The folders
 * come from the Deck: NZ_GAMES_ROMS (the user's games, ROMS/SYSTEM),
 * NZ_GAMES_SAVES (SAVES/SYSTEM), NZ_GAMES_CORES and NZ_GAMES_BIOS; HOME is
 * SAVES, where this app keeps its settings (nzeus-emulators.cfg).
 *
 * The emulators are App Store packages of their own, found by their
 * nzeus-app.txt: players (programs, e.g. nzeus-ps1) next to this app's folder,
 * cores (libretro, played by the built-in player) in NZ_GAMES_CORES/NAME/.
 * A game is a file in ROMS/SYSTEM (or one folder below) that an installed
 * emulator for SYSTEM opens (its files= endings). */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "gameui.h"
#include "hw.h"

int retro_main(int argc, char **argv);		/* nzeus-retro.c */

#define W GAMEUI_W
#define H GAMEUI_H
#define MAX_EMUS 32
#define BAR_H 44
#define HINT_H 34
#define ROW_H 40
#define ROWS ((H - BAR_H - HINT_H - 8) / ROW_H)

/* ---------------------------------------------------------------- folders, settings */
static char self[512];				/* this program */
static char games_home[512];			/* the Deck's games folder: this app's and the players' folders */
static const char *roms, *saves, *cores;

static const char *env_or(const char *name, const char *dflt)
{
	const char *v = getenv(name);
	return v && *v ? v : dflt;
}

/* the settings: "ge 1", "show_fps 0", "fps_emu 0", "emu.SYSTEM NAME" lines in HOME/nzeus-emulators.cfg */
static int cfg_ge = 1, cfg_show_fps, cfg_fps_emu;
static char cfg_emu[16][2][48];			/* SYSTEM, NAME */
static int cfg_nemu;

static void cfg_path(char *out, size_t n) { snprintf(out, n, "%s/nzeus-emulators.cfg", env_or("HOME", ".")); }

static void cfg_load(void)
{
	char path[600], key[64], val[64], line[160];
	FILE *f;

	cfg_path(path, sizeof path);
	if (!(f = fopen(path, "r"))) return;
	while (fgets(line, sizeof line, f))
		if (sscanf(line, "%63s %63s", key, val) == 2) {
			if (!strcmp(key, "ge")) cfg_ge = atoi(val) != 0;
			else if (!strcmp(key, "show_fps")) cfg_show_fps = atoi(val) != 0;
			else if (!strcmp(key, "fps_emu")) cfg_fps_emu = atoi(val) != 0;
			else if (!strncmp(key, "emu.", 4) && cfg_nemu < 16) {
				snprintf(cfg_emu[cfg_nemu][0], 48, "%.47s", key + 4);
				snprintf(cfg_emu[cfg_nemu++][1], 48, "%.47s", val);
			}
		}
	fclose(f);
}

static void cfg_save(void)
{
	char path[600], tmp[610];
	FILE *f;
	int i, ok;

	cfg_path(path, sizeof path);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	if (!(f = fopen(tmp, "w"))) return;
	fprintf(f, "ge %d\nshow_fps %d\nfps_emu %d\n", cfg_ge, cfg_show_fps, cfg_fps_emu);
	for (i = 0; i < cfg_nemu; i++) fprintf(f, "emu.%s %s\n", cfg_emu[i][0], cfg_emu[i][1]);
	ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
	if (fclose(f) != 0) ok = 0;
	if (!ok || rename(tmp, path) != 0) unlink(tmp);
}

static const char *cfg_emu_for(const char *system)
{
	int i;
	for (i = 0; i < cfg_nemu; i++) if (!strcmp(cfg_emu[i][0], system)) return cfg_emu[i][1];
	return "";
}

static void cfg_set_emu(const char *system, const char *name)
{
	int i;
	for (i = 0; i < cfg_nemu && strcmp(cfg_emu[i][0], system); i++) {}
	if (i == cfg_nemu) { if (cfg_nemu == 16) return; cfg_nemu++; }
	snprintf(cfg_emu[i][0], 48, "%s", system);
	snprintf(cfg_emu[i][1], 48, "%s", name);
}

/* The buttons: A (KEY_LEFTCTRL) accepts and B (KEY_LEFTALT) goes back, or the
 * other way round when the Deck's Settings > Controls > Confirm button says B. */
static int key_accept = KEY_LEFTCTRL, key_back = KEY_LEFTALT;
static char name_accept = 'A', name_back = 'B';

/* The Deck's settings (its settings.ini, next to the games folder): the theme
 * for the menus here and in the players (the colours of NZEUS Deck's
 * theme.c), and the confirm button. */
static void use_deck_settings(void)
{
	static const struct { const char *id, *ui; } themes[] = {
		{ "original",   "0e1016 1e222a 283040 2c3442 3cc878 0e1016 ebf0f5 969fa8 12" },
		{ "green_crt",  "010a03 041b0c 0b3a1a 0f6a2c 41ff6e 011a08 41ff6e 1ea845 0" },
		{ "amber_crt",  "0c0700 211300 452900 6e4300 ffb52e 1c1000 ffb52e b07818 0" },
		{ "daylight",   "eef1f5 ffffff ddf3e6 cdd3db 168f4e ffffff 1b1f24 5c6673 12" },
		{ "midnight",   "0a1024 142040 1f3263 2a3e75 6cb6ff 0a1024 e6edff 8c9bc4 12" },
		{ "retro_blue", "ece9d8 ffffff c4d6f6 7f9db9 1f5bcb ffffff 101010 5a6272 8" },
	};
	char path[600], line[160];
	FILE *f;
	unsigned i;

	snprintf(path, sizeof path, "%s/../settings.ini", games_home);
	if (!(f = fopen(path, "r"))) return;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!strcmp(line, "accept_button=b")) {
			key_accept = KEY_LEFTALT; key_back = KEY_LEFTCTRL;
			name_accept = 'B'; name_back = 'A';
		}
		if (!strncmp(line, "battery_display=", 16)) setenv("NZ_BATT", line + 16, 1);	/* auto / percent / bars: for the players too */
		if (strncmp(line, "theme=", 6) || getenv("NZ_UI")) continue;
		for (i = 0; i < sizeof themes / sizeof *themes; i++)
			if (!strcmp(line + 6, themes[i].id)) setenv("NZ_UI", themes[i].ui, 1);
	}
	fclose(f);
}

/* ---------------------------------------------------------------- the emulators */
typedef struct {
	char name[48], title[48], system[16], folder[16], files[128];
	char dir[600];				/* its folder */
	char run[256];				/* a player: its run= (program and options); a core: "" */
	char core[700];				/* a core: its NAME_libretro.so */
} Emu;
static Emu emus[MAX_EMUS];
static int nemus;

static void manifest_value(const char *path, const char *key, char *out, size_t n)
{
	char line[400];
	size_t kl = strlen(key);
	FILE *f = fopen(path, "r");

	out[0] = 0;
	if (!f) return;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!strncmp(line, key, kl) && line[kl] == '=') { snprintf(out, n, "%s", line + kl + 1); break; }
	}
	fclose(f);
}

/* Published 1.0 packages predate platform metadata. */
static const char *legacy_platforms(const char *name, const char *key)
{
	static const struct { const char *name, *key, *value; } entries[] = {
		{ "retro-gambatte", "platforms", "gb gbc" },
		{ "retro-gambatte", "files.gb", ".gb" }, { "retro-gambatte", "files.gbc", ".gbc" },
		{ "retro-genesis-plus-gx", "platforms", "megadrive mastersystem gamegear sg1000" },
		{ "retro-genesis-plus-gx", "files.megadrive", ".md .gen .smd" },
		{ "retro-genesis-plus-gx", "files.mastersystem", ".sms" },
		{ "retro-genesis-plus-gx", "files.gamegear", ".gg" },
		{ "retro-genesis-plus-gx", "files.sg1000", ".sg" },
	};
	for (unsigned i = 0; i < sizeof entries / sizeof *entries; i++)
		if (!strcmp(name, entries[i].name) && !strcmp(key, entries[i].key)) return entries[i].value;
	return "";
}

/* the emulators of TYPE (player or core) in the folders of DIR */
static void find_emus(const char *dir, const char *type)
{
	DIR *d = opendir(dir);
	struct dirent *e;

	if (!d) return;
	while ((e = readdir(d)) && nemus < MAX_EMUS) {
		Emu *m = &emus[nemus];
		char path[700], t[16];

		if (e->d_name[0] == '.') continue;
		snprintf(m->dir, sizeof m->dir, "%s/%s", dir, e->d_name);
		snprintf(path, sizeof path, "%s/nzeus-app.txt", m->dir);
		manifest_value(path, "type", t, sizeof t);
		manifest_value(path, "name", m->name, sizeof m->name);
		manifest_value(path, "system", m->system, sizeof m->system);
		manifest_value(path, "files", m->files, sizeof m->files);
		manifest_value(path, "title", m->title, sizeof m->title);
		if (strcmp(t, type) || strcmp(m->name, e->d_name) || !m->system[0] || !m->files[0]) continue;
		if (!m->title[0]) memcpy(m->title, m->name, sizeof m->title);
		m->core[0] = m->run[0] = 0;
		if (!strcmp(type, "player")) {
			manifest_value(path, "run", m->run, sizeof m->run);
			if (!m->run[0] || m->run[0] == '/' || strstr(m->run, "..")) continue;
		} else {				/* a core: the one NAME_libretro.so in its folder */
			DIR *cd = opendir(m->dir);
			struct dirent *f;
			size_t l;

			while (cd && (f = readdir(cd)))
				if ((l = strlen(f->d_name)) > 12 && !strcmp(f->d_name + l - 12, "_libretro.so"))
					snprintf(m->core, sizeof m->core, "%s/%s", m->dir, f->d_name);
			if (cd) closedir(cd);
			if (!m->core[0]) continue;
		}
		/* One record per supported platform; system= remains the legacy ROM folder. */
		memcpy(m->folder, m->system, sizeof m->folder);
		char platforms[128], *save = NULL, *platform;
		manifest_value(path, "platforms", platforms, sizeof platforms);
		int legacy = !platforms[0];
		if (legacy) snprintf(platforms, sizeof platforms, "%s", legacy_platforms(m->name, "platforms"));
		if (!platforms[0]) { nemus++; continue; }
		Emu base_emu = *m;
		for (platform = strtok_r(platforms, " ", &save); platform && nemus < MAX_EMUS;
		     platform = strtok_r(NULL, " ", &save)) {
			char key[48], endings[128];
			if (strlen(platform) >= sizeof m->system || strspn(platform, "abcdefghijklmnopqrstuvwxyz0123456789") != strlen(platform)) continue;
			snprintf(key, sizeof key, "files.%s", platform);
			manifest_value(path, key, endings, sizeof endings);
			if (!endings[0] && legacy) snprintf(endings, sizeof endings, "%s", legacy_platforms(base_emu.name, key));
			if (!endings[0]) continue;
			m = &emus[nemus++];
			*m = base_emu;
			snprintf(m->system, sizeof m->system, "%s", platform);
			snprintf(m->files, sizeof m->files, "%s", endings);
		}
	}
	closedir(d);
}

static int by_emu_name(const void *a, const void *b) { return strcmp(((const Emu *)a)->name, ((const Emu *)b)->name); }

/* does the emulator open this file (one of its files= endings, any case)? */
static int opens(const Emu *m, const char *file)
{
	char list[sizeof m->files], *save = NULL, *w;
	size_t fl = strlen(file);

	snprintf(list, sizeof list, "%s", m->files);
	for (w = strtok_r(list, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
		size_t wl = strlen(w);
		if (wl && fl > wl && !strcasecmp(file + fl - wl, w)) return 1;
	}
	return 0;
}

/* the emulator for this game: the one chosen in the settings for its system,
 * else the first that opens it (Gwenesis first for the Mega Drive: the fast one); -1 = none */
static int emu_for(const char *system, const char *file)
{
	const char *chosen = cfg_emu_for(system);
	int i, first = -1;

	for (i = 0; i < nemus; i++) {
		if (strcmp(emus[i].system, system) || !opens(&emus[i], file)) continue;
		if (!strcmp(emus[i].name, chosen)) return i;
		if (first < 0 || (!chosen[0] && !strcmp(emus[i].name, "retro-gwenesis"))) first = i;
	}
	return first;
}

static const char *system_name(const char *id)
{
	static const char *const t[][2] = {
		{ "psx", "PlayStation" }, { "megadrive", "Mega Drive" }, { "nes", "NES" }, { "snes", "SNES" },
		{ "gb", "Game Boy" }, { "gbc", "Game Boy Color" }, { "gba", "Game Boy Advance" },
		{ "mastersystem", "Master System" }, { "gamegear", "Game Gear" }, { "sg1000", "SG-1000" },
	};
	unsigned i;
	for (i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i][0], id)) return t[i][1];
	return id;
}

/* ---------------------------------------------------------------- the games */
typedef struct { char *path; char system[16], folder[16]; int fav; } Game;	/* path: ROMS/SYSTEM/... */
static Game *games;
static int ngames, cap;
static char missing[200];			/* systems with files but no emulator */

enum { TAB_ALL = 0, MAX_TABS = 16 };
static char tab_sys[MAX_TABS][16];		/* "" or system id */
static int ntabs = 1, cur_tab;
static int *view, nview, view_cap;

static const char *base(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }

static void add_game(const char *path, const char *system, const char *folder)
{
	if (ngames == cap) {
		Game *g = realloc(games, (size_t)(cap ? cap * 2 : 64) * sizeof *g);
		if (!g) return;
		games = g;
		cap = cap ? cap * 2 : 64;
	}
	if ((games[ngames].path = strdup(path))) {
		snprintf(games[ngames].system, sizeof games[ngames].system, "%s", system);
		snprintf(games[ngames].folder, sizeof games[ngames].folder, "%s", folder);
		games[ngames].fav = 0;
		ngames++;
	}
}

/* ROMS/SYSTEM and one folder level below it (discs made of several files) */
static int scan(const char *dir, const char *system, int depth)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	int files = 0;

	if (!d) return 0;
	while ((e = readdir(d))) {
		char path[1024];
		struct stat st;

		if (e->d_name[0] == '.') continue;
		if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path || stat(path, &st)) continue;
		if (S_ISDIR(st.st_mode)) { if (depth) files += scan(path, system, 0); continue; }
		if (!S_ISREG(st.st_mode) || !strcasecmp(e->d_name, "PUT-YOUR-GAMES-HERE.txt")) continue;
		files++;
		/* Prefer the named platform folder, then its historical shared folder. */
		int match = -1;
		for (int j = 0; j < nemus; j++)
			if ((!strcmp(emus[j].system, system) || !strcmp(emus[j].folder, system)) && opens(&emus[j], e->d_name)) {
				match = j;
				if (!strcmp(emus[j].system, system)) break;
			}
		if (match >= 0) add_game(path, emus[match].system, system);
	}
	closedir(d);
	return files;
}

static int by_game_name(const void *a, const void *b)
{
	const Game *ga = a, *gb = b;
	if (ga->fav != gb->fav) return gb->fav - ga->fav;
	return strcasecmp(base(ga->path), base(gb->path));
}

static const char *fav_key(const char *path)
{
	size_t rl = roms ? strlen(roms) : 0;
	if (rl && !strncmp(path, roms, rl) && path[rl] == '/') return path + rl + 1;
	return path;
}

static void fav_path(char *out, size_t n) { snprintf(out, n, "%s/nzeus-favorites.txt", env_or("HOME", ".")); }

static void fav_load(void)
{
	char path[600], line[1024];
	FILE *f;
	int i;

	for (i = 0; i < ngames; i++) games[i].fav = 0;
	fav_path(path, sizeof path);
	if (!(f = fopen(path, "r"))) return;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!line[0]) continue;
		for (i = 0; i < ngames; i++)
			if (!strcmp(fav_key(games[i].path), line) || !strcmp(games[i].path, line))
				games[i].fav = 1;
	}
	fclose(f);
}

static void fav_save(void)
{
	char path[600], tmp[610];
	FILE *f;
	int i, ok;

	fav_path(path, sizeof path);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	if (!(f = fopen(tmp, "w"))) return;
	for (i = 0; i < ngames; i++)
		if (games[i].fav) fprintf(f, "%s\n", fav_key(games[i].path));
	ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
	if (fclose(f) != 0) ok = 0;
	if (!ok || rename(tmp, path) != 0) unlink(tmp);
}

static void rebuild_view(void)
{
	int i;

	if (ngames > view_cap) {
		int *v = realloc(view, (size_t)ngames * sizeof *v);
		if (!v) return;
		view = v;
		view_cap = ngames;
	}
	nview = 0;
	for (i = 0; i < ngames; i++) {
		if (cur_tab == TAB_ALL || !strcmp(games[i].system, tab_sys[cur_tab]))
			view[nview++] = i;
	}
}

static void rebuild_tabs(void)
{
	static const char *const order[] = { "psx", "megadrive", "nes", "snes", "gb", "gbc", "gba", "mastersystem", "gamegear", "sg1000" };
	int i, j;

	ntabs = 1;
	tab_sys[TAB_ALL][0] = 0;
	for (unsigned k = 0; k < sizeof order / sizeof *order && ntabs < MAX_TABS; k++) {
		for (i = 0; i < ngames; i++)
			if (!strcmp(games[i].system, order[k])) {
				snprintf(tab_sys[ntabs++], sizeof tab_sys[0], "%s", order[k]);
				break;
			}
	}
	for (i = 0; i < ngames && ntabs < MAX_TABS; i++) {
		int seen = 0;
		for (j = 1; j < ntabs; j++) seen |= !strcmp(tab_sys[j], games[i].system);
		if (!seen) snprintf(tab_sys[ntabs++], sizeof tab_sys[0], "%s", games[i].system);
	}
	if (cur_tab >= ntabs) cur_tab = 0;
	rebuild_view();
}

static void find_games(void)
{
	static char systems[32][16];
	DIR *d = opendir(roms);
	struct dirent *e;
	int n = 0, i;

	for (i = 0; i < ngames; i++) free(games[i].path);
	ngames = 0;
	missing[0] = 0;
	while (d && (e = readdir(d)) && n < 32) {
		char path[700];
		int before = ngames, files, j, has = 0;

		if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof systems[0]) continue;
		snprintf(systems[n], sizeof systems[0], "%.15s", e->d_name);
		snprintf(path, sizeof path, "%s/%s", roms, e->d_name);
		files = scan(path, systems[n], 1);
		for (j = 0; j < nemus; j++) has |= !strcmp(emus[j].system, systems[n]) || !strcmp(emus[j].folder, systems[n]);
		if (files && ngames == before && !has) {
			size_t l = strlen(missing);
			snprintf(missing + l, sizeof missing - l, "%s%s", l ? ", " : "", system_name(systems[n]));
		}
		n++;
	}
	if (d) closedir(d);
	fav_load();
	qsort(games, ngames, sizeof *games, by_game_name);
	rebuild_tabs();
}

/* ---------------------------------------------------------------- screen and buttons */
#ifndef NZ_UI_TEST
static int fb_fd = -1;
static uint16_t *fb, *buf;			/* the screen; the picture is drawn in buf first */
static size_t fb_size;
static int in_fd[4], nin;

static int set_depth(unsigned bpp)
{
	struct fb_var_screeninfo v;
	if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &v)) return -1;
	v.bits_per_pixel = bpp;
	if (ioctl(fb_fd, FBIOPUT_VSCREENINFO, &v) || ioctl(fb_fd, FBIOGET_VSCREENINFO, &v)) return -1;
	return v.bits_per_pixel == bpp && (bpp != 16 || (v.red.offset == 11 && v.green.offset == 5)) ? 0 : -1;
}

/* the screen in 16-bit RGB565 (the Deck's own 32-bit mode comes back at close_screen) */
static int open_screen(void)
{
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;
	void *p;

	if ((fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC)) < 0) return -1;
	if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) || var.xres != W || var.yres != H || set_depth(16) ||
	    ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) || fix.line_length != W * 2 ||
	    (p = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0)) == MAP_FAILED) {
		set_depth(32);
		close(fb_fd);
		fb_fd = -1;
		return -1;
	}
	fb = p;
	fb_size = fix.smem_len;
	return 0;
}

static void close_screen(void)
{
	if (fb_fd < 0) return;
	memset(fb, 0, (size_t)W * H * 2);
	set_depth(32);
	munmap(fb, fb_size);
	close(fb_fd);
	fb_fd = -1;
}

static void on_signal(int sig)
{
	if (fb_fd >= 0) set_depth(32);		/* (the Deck can't start in the 16-bit mode) */
	signal(sig, SIG_DFL);
	raise(sig);
}

static void open_buttons(void)
{
	static const char *const names[] = { "r36s-keys", "serializer-keys", "r36s-power-button" };
	char path[32], name[64];
	unsigned n, i;

	for (n = 0; n < 32 && nin < 4; n++) {
		int fd;
		snprintf(path, sizeof path, "/dev/input/event%u", n);
		if ((fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0) continue;
		memset(name, 0, sizeof name);
		ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
		for (i = 0; i < sizeof names / sizeof *names && fd >= 0; i++)
			if (!strcmp(name, names[i])) { in_fd[nin++] = fd; fd = -1; }
		if (fd >= 0) close(fd);
	}
}

/* Buttons still down when a game ended (SELECT + START that left it) belong
 * to the game: they are ignored until they are let go. */
static unsigned char held[KEY_CNT / 8];

static void swallow_held(void)
{
	struct input_event ev;
	unsigned char now[KEY_CNT / 8];
	int i;
	unsigned k;

	memset(held, 0, sizeof held);
	for (i = 0; i < nin; i++) {
		while (read(in_fd[i], &ev, sizeof ev) == (ssize_t)sizeof ev) {}	/* (presses made in the game) */
		memset(now, 0, sizeof now);
		if (ioctl(in_fd[i], EVIOCGKEY(sizeof now), now) >= 0)
			for (k = 0; k < sizeof now; k++) held[k] |= now[k];
	}
}

/* the next button press (a key code; arrows also repeat), waiting for it */
static int next_key(int timeout_ms)
{
	struct pollfd p[4];
	struct input_event ev;
	int i;

	for (;;) {
		for (i = 0; i < nin; i++) {
			while (read(in_fd[i], &ev, sizeof ev) == (ssize_t)sizeof ev) {
				int c = ev.code;
				if (ev.type != EV_KEY || c >= KEY_CNT) continue;
				if (held[c / 8] & (1 << (c % 8))) { if (!ev.value) held[c / 8] &= ~(1 << (c % 8)); continue; }
				if (ev.value == 1 || (ev.value == 2 && (c == KEY_UP || c == KEY_DOWN || c == KEY_LEFT || c == KEY_RIGHT)))
					return c;
			}
			p[i].fd = in_fd[i];
			p[i].events = POLLIN;
		}
		if (!nin) return KEY_ESC;		/* (no buttons: nothing can be done here) */
		if (poll(p, (nfds_t)nin, timeout_ms) == 0) return -1;
	}
}
#else
static uint16_t *buf;
static int open_screen(void);
static void close_screen(void);
static void open_buttons(void);
static void swallow_held(void);
static int next_key(int timeout_ms);
#endif


static void volume_key(int c, char *msg, size_t n)
{
	int v = hw_get_volume();
	if (v < 0) return;
	v += c == KEY_VOLUMEUP ? 10 : -10;
	v = v < 0 ? 0 : v > 100 ? 100 : v;
	hw_set_volume(v);
	snprintf(msg, n, "Volume %d%%", v);
}

/* ---------------------------------------------------------------- starting a game */
static char save_dir[700], prog[900], words[256];

/* the command for game G (argv, NULL-ended) and its saves folder (save_dir) */
static const Emu *game_argv(int g, char **argv)
{
	const Game *gm = &games[g];
	const Emu *m = &emus[emu_for(gm->system, base(gm->path))];
	char *save = NULL, *w;
	int a = 0;

	snprintf(save_dir, sizeof save_dir, "%s/%s", saves, gm->folder);
	if (m->core[0]) {			/* a core: the built-in player, in a process of its own */
		argv[a++] = self; argv[a++] = "--play"; argv[a++] = (char *)m->core;
		argv[a++] = gm->path; argv[a++] = save_dir;
	} else {				/* a player: its run= words, {file} = the game */
		snprintf(words, sizeof words, "%s", m->run);
		for (w = strtok_r(words, " ", &save); w && a < 22; w = strtok_r(NULL, " ", &save)) {
			if (!a) { snprintf(prog, sizeof prog, "%s/%s", m->dir, w); argv[a++] = prog; }
			else argv[a++] = !strcmp(w, "{file}") ? gm->path : w;
		}
	}
	argv[a] = NULL;
	return m;
}

static int run_game(int g, char *msg, size_t n)
{
	char *argv[24];
	const Emu *m = game_argv(g, argv);
	int status = -1, rc;
	pid_t pid;

	mkdir(saves, 0755);
	mkdir(save_dir, 0755);
	setenv("NZ_GE", cfg_ge ? "1" : "0", 1);
	setenv("NZ_SHOW_FPS", cfg_show_fps ? "1" : "0", 1);
	setenv("NZ_FPS", cfg_fps_emu ? "emu" : "nzeus", 1);
	close_screen();
	pid = fork();
	if (pid == 0) {
		setenv("HOME", save_dir, 1);	/* (as the Deck starts a player: HOME = SAVES/SYSTEM) */
		setenv("NZ_EMULATOR_ID", m->name, 1);
		execv(argv[0], argv);
		_exit(127);
	}
	if (pid > 0) while (waitpid(pid, &status, 0) < 0) {}
	if (open_screen()) return -1;
	swallow_held();
	rc = pid > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	if (rc == 3) snprintf(msg, n, "%s could not load this game", m->title);
	else if (rc == 127) snprintf(msg, n, "%s could not start", m->title);
	else if (rc) snprintf(msg, n, "The game ended with an error (%d)", rc);
	return 0;
}

/* ---------------------------------------------------------------- drawing */
static uint16_t rgb565(uint32_t c) { return (uint16_t)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x1f)); }

static void fill(uint32_t rgb)
{
	uint16_t c = rgb565(rgb);
	int i;
	for (i = 0; i < W * H; i++) buf[i] = c;
}

#ifndef NZ_UI_TEST
static void show(void) { memcpy(fb, buf, (size_t)W * H * 2); }
#else
static void show(void);
#endif

/* the text cut to fit WIDTH pixels ("..." at the end) */
static void fit(char *s, const GameFont *f, int width)
{
	size_t l = strlen(s);
	while (l > 3 && gameui_text_width(s, f) > width) { s[--l] = 0; memcpy(s + l - 3, "...", 3); }
}

static void draw_hints(const char *const pairs[], int count)
{
	const GameTheme *t = gameui_theme();
	int i, total = 0, x;
	int pad_x = 6, label_gap = 6, item_gap = 12;
	int cap_h = gamefont_16.line_height + 4;
	int cap_y = H - HINT_H + (HINT_H - cap_h) / 2;
	int text_y = H - HINT_H + (HINT_H - gamefont_16.line_height) / 2;

	for (i = 0; i < count; i++) {
		total += gameui_text_width(pairs[2 * i], &gamefont_16) + pad_x * 2 + label_gap +
		         gameui_text_width(pairs[2 * i + 1], &gamefont_16);
		if (i + 1 < count) total += item_gap;
	}
	if (total > W - 24) {
		pad_x = 5; label_gap = 4; item_gap = 8;
		total = 0;
		for (i = 0; i < count; i++) {
			total += gameui_text_width(pairs[2 * i], &gamefont_16) + pad_x * 2 + label_gap +
			         gameui_text_width(pairs[2 * i + 1], &gamefont_16);
			if (i + 1 < count) total += item_gap;
		}
	}
	x = (W - total) / 2;
	if (x < 8) x = 8;
	for (i = 0; i < count; i++) {
		int kw = gameui_text_width(pairs[2 * i], &gamefont_16) + pad_x * 2;
		int lw = gameui_text_width(pairs[2 * i + 1], &gamefont_16);
		gameui_round_rect(buf, x, cap_y, kw, cap_h, t->radius ? 4 : 0, t->surface_hi, 255);
		gameui_text(buf, x + pad_x, text_y, pairs[2 * i], &gamefont_16, t->text);
		gameui_text(buf, x + kw + label_gap, text_y, pairs[2 * i + 1], &gamefont_16, t->muted);
		x += kw + label_gap + lw + item_gap;
	}
}

static void bars(const char *title, const char *right, const char *hint)
{
	const GameTheme *t = gameui_theme();
	char h[160];
	int right_edge;

	gameui_round_rect(buf, 0, 0, W, BAR_H, 0, t->surface, 255);
	gameui_text(buf, 16, (BAR_H - gamefont_22.line_height) / 2, title, &gamefont_22, t->accent);
	right_edge = W - 16;
	if (right && right[0]) {
		gameui_text(buf, W - 16 - gameui_text_width(right, &gamefont_16),
			    (BAR_H - gamefont_16.line_height) / 2, right, &gamefont_16, t->muted);
		right_edge -= gameui_text_width(right, &gamefont_16) + 18;
	}
	gameui_battery(buf, right_edge, 0, BAR_H);
	gameui_round_rect(buf, 0, H - HINT_H, W, HINT_H, 0, t->surface, 255);
	if (hint && hint[0]) {
		snprintf(h, sizeof h, "%s", hint);
		fit(h, &gamefont_16, W - 32);
		gameui_text(buf, (W - gameui_text_width(h, &gamefont_16)) / 2,
		            H - HINT_H + (HINT_H - gamefont_16.line_height) / 2,
		            h, &gamefont_16, t->muted);
	}
}

static const char *tab_label(void)
{
	if (cur_tab == TAB_ALL) return "All";
	return system_name(tab_sys[cur_tab]);
}

static void draw_list(int sel, int top, const char *title, const char *msg, unsigned long elapsed)
{
	const GameTheme *t = gameui_theme();
	char count[32], name[256], bar_title[96], tag[48];
	char accept_s[2] = { name_accept, 0 }, back_s[2] = { name_back, 0 };
	int i, y = BAR_H + 4;

	fill(t->bg);
	if (ngames) snprintf(bar_title, sizeof bar_title, "%s | %s", title, tab_label());
	else snprintf(bar_title, sizeof bar_title, "%s", title);
	snprintf(count, sizeof count, nview ? "%d / %d" : "", sel + 1, nview);
	bars(bar_title, count, msg);
	if (!msg[0]) {
		if (ngames) {
			const char *pairs[] = {
				accept_s, "Play", back_s, "Back", "X", "Favorites",
				"L1/R1", "Tab", "START", "Settings", "SELECT", "Help"
			};
			draw_hints(pairs, 6);
		} else {
			const char *pairs[] = {
				accept_s, "Play", back_s, "Back", "START", "Settings", "SELECT", "Help"
			};
			draw_hints(pairs, 4);
		}
	}
	for (i = top; i < nview && i < top + ROWS; i++, y += ROW_H) {
		const Game *gm = &games[view[i]];
		snprintf(tag, sizeof tag, gm->fav ? "* %s" : "%s", system_name(gm->system));
		int sw = gameui_text_width(tag, &gamefont_16);
		uint32_t fg = t->text, dim = t->muted;

		if (i == sel) {
			gameui_round_rect(buf, 8, y + 2, W - 16, ROW_H - 4, t->radius > 2 ? t->radius - 2 : t->radius, t->accent, 255);
			fg = dim = t->on_accent;
		}
		snprintf(name, sizeof name, "%s", base(gm->path));
		int width = W - 64 - sw, overflow = gameui_text_width(name, &gamefont_22) - width;
		if (i == sel && overflow > 0) {
			/* Pause at each end, then move in both directions at 35 px/s. */
			unsigned long travel = (unsigned long)overflow * 1000 / 35;
			unsigned long phase = elapsed % (2 * travel + 2400);
			int offset = phase < 1200 ? 0 : phase < 1200 + travel ? (int)((phase - 1200) * 35 / 1000) :
			             phase < 2400 + travel ? overflow : overflow - (int)((phase - 2400 - travel) * 35 / 1000);
			gameui_text_clip(buf, 20 - offset, y + (ROW_H - gamefont_22.line_height) / 2,
			                 name, &gamefont_22, fg, 20, 20 + width);
		} else {
			fit(name, &gamefont_22, width);
			gameui_text(buf, 20, y + (ROW_H - gamefont_22.line_height) / 2, name, &gamefont_22, fg);
		}
		gameui_text(buf, W - 20 - sw, y + (ROW_H - gamefont_16.line_height) / 2, tag, &gamefont_16, dim);
	}
	if (!ngames) {				/* where the games go, and what is missing */
		char line[300];
		int ly = BAR_H + 40;

		gameui_text(buf, 24, ly, nemus ? "No games yet" : "No emulators installed yet", &gamefont_22, t->text);
		ly += 40;
		if (!nemus) {
			snprintf(line, sizeof line, "Add emulators in the App Store (Retro Games page, Install all)");
			fit(line, &gamefont_16, W - 48);
			gameui_text(buf, 24, ly, line, &gamefont_16, t->muted);
		} else {
			gameui_text(buf, 24, ly, "Copy your own games to the SD card:", &gamefont_16, t->muted);
			ly += 26;
			gameui_text(buf, 24, ly, "nzeus/games/roms/SYSTEM (the Files app, or a USB stick)", &gamefont_16, t->muted);
			ly += 26;
			for (i = 0; i < nemus && ly + 22 <= H - HINT_H - (missing[0] ? 24 : 4); i++, ly += 22) {
				snprintf(line, sizeof line, "%s:  roms/%s  (%s)", emus[i].title, emus[i].system, emus[i].files);
				fit(line, &gamefont_16, W - 48);
				gameui_text(buf, 40, ly, line, &gamefont_16, t->muted);
			}
		}
	}
	if (missing[0]) {			/* games there, no emulator for them */
		char line[260];
		snprintf(line, sizeof line, "No emulator for %s: get one in the App Store", missing);
		fit(line, &gamefont_16, W - 32);
		gameui_text(buf, 16, H - HINT_H - gamefont_16.line_height - 4, line, &gamefont_16, t->muted);
	}
	show();
}

/* ---------------------------------------------------------------- the settings */
static void run_settings(void)
{
	enum { MAX_ROWS = 3 + 8 + 1 };
	char sys[8][16], vals[MAX_ROWS][48], labels[MAX_ROWS][64], hint[64];
	GameMenuItem it[MAX_ROWS];
	int nsys = 0, sel = 0, i, j, open = 1;

	for (i = 0; i < nemus; i++) {		/* systems with more than one emulator: choose one */
		int count = 0, seen = 0;
		for (j = 0; j < nemus; j++) count += !strcmp(emus[j].system, emus[i].system);
		for (j = 0; j < nsys; j++) seen |= !strcmp(sys[j], emus[i].system);
		if (count > 1 && !seen && nsys < 8) snprintf(sys[nsys++], 16, "%s", emus[i].system);
	}
	while (open) {
		int n = 0, c, step = 0;

		snprintf(vals[0], 48, "%s", cfg_ge ? "on" : "off");
		it[n++] = (GameMenuItem){ "GE scaling (all games)", vals[0] };
		snprintf(vals[1], 48, "%s", cfg_show_fps ? "on" : "off");
		it[n++] = (GameMenuItem){ "Show FPS (all games)", vals[1] };
		snprintf(vals[2], 48, "%s", cfg_fps_emu ? "emulator" : "NZEUS");
		it[n++] = (GameMenuItem){ "FPS counter", vals[2] };
		for (i = 0; i < nsys; i++) {
			const char *chosen = cfg_emu_for(sys[i]);
			int k = -1;
			for (j = 0; j < nemus; j++)
				if (!strcmp(emus[j].system, sys[i]) && (k < 0 || !strcmp(emus[j].name, chosen) ||
				    (!chosen[0] && !strcmp(emus[j].name, "retro-gwenesis")))) k = j;
			snprintf(labels[n], 64, "%s", system_name(sys[i]));
			snprintf(vals[n], 48, "%s", emus[k].title);
			it[n] = (GameMenuItem){ labels[n], vals[n] };
			n++;
		}
		it[n++] = (GameMenuItem){ "Back", NULL };
		fill(gameui_theme()->bg);
		snprintf(hint, sizeof hint, "LEFT / RIGHT change      %c back", name_back);
		gameui_menu(buf, "Emulators", it, n, sel, hint);
		show();
		c = next_key(-1);
		if (c == KEY_UP) sel = (sel + n - 1) % n;
		else if (c == KEY_DOWN) sel = (sel + 1) % n;
		else if (c == KEY_LEFT) step = -1;
		else if (c == KEY_RIGHT) step = 1;
		else if (c == key_accept || c == KEY_ENTER) { if (sel == n - 1) open = 0; else step = 1; }
		else if (c == key_back || c == KEY_ESC) open = 0;
		if (!step) continue;
		if (sel == 0) cfg_ge = !cfg_ge;
		else if (sel == 1) cfg_show_fps = !cfg_show_fps;
		else if (sel == 2) cfg_fps_emu = !cfg_fps_emu;
		else if (sel - 3 < nsys) {		/* the next emulator of that system */
			const char *s = sys[sel - 3], *chosen = cfg_emu_for(s);
			int list[MAX_EMUS], m = 0, cur = 0;
			for (j = 0; j < nemus; j++)
				if (!strcmp(emus[j].system, s)) { if (!strcmp(emus[j].name, chosen) || (!chosen[0] && !strcmp(emus[j].name, "retro-gwenesis"))) cur = m; list[m++] = j; }
			cfg_set_emu(s, emus[list[(cur + m + step) % m]].name);
		}
	}
	cfg_save();
}

/* A compact guide, using the same theme as the games list. */
static void run_help(void)
{
	const GameTheme *t = gameui_theme();
	char controls[100], back_s[2] = { name_back, 0 };
	const char *pairs[] = { "SELECT", "or", back_s, "Back" };
	fill(t->bg);
	bars("Retro Games help", NULL, "");
	draw_hints(pairs, 2);
	gameui_round_rect(buf, 18, 58, W - 36, H - 108, t->radius, t->surface, 255);
	gameui_text(buf, 38, 76, "CONTROLS", &gamefont_16, t->accent);
	snprintf(controls, sizeof controls, "%c Play    X Favorite    L1 / R1 Tab    %c Back", name_accept, name_back);
	gameui_text(buf, 38, 102, controls, &gamefont_16, t->text);
	gameui_text(buf, 38, 128, "UP / DOWN Choose    LEFT / RIGHT Page    START Settings", &gamefont_16, t->text);
	gameui_text(buf, 38, 162, "IN A GAME", &gamefont_16, t->accent);
	gameui_text(buf, 38, 188, "Hold SELECT 2 seconds: game menu", &gamefont_16, t->text);
	gameui_text(buf, 38, 214, "SELECT + START: return to the list", &gamefont_16, t->text);
	gameui_text(buf, 38, 248, "YOUR FILES", &gamefont_16, t->accent);
	gameui_text(buf, 38, 274, "SD: nzeus/games/roms/SYSTEM", &gamefont_16, t->text);
	gameui_text(buf, 54, 298, "psx, megadrive, nes, snes, gb, gbc, gba,", &gamefont_16, t->muted);
	gameui_text(buf, 54, 320, "mastersystem, gamegear, sg1000", &gamefont_16, t->muted);
	gameui_text(buf, 38, 348, "SD: nzeus/games/bios  (optional)", &gamefont_16, t->text);
	gameui_text(buf, 38, 374, "Console: nzeus/games/saves/SYSTEM", &gamefont_16, t->text);
	show();
	for (;;) {
		int c = next_key(-1);
		if (c == KEY_ESC || c == key_back || c == key_accept || c == KEY_ENTER) return;
	}
}

static unsigned long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (unsigned long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---------------------------------------------------------------- the list */
static void run_list(const char *title)
{
	char msg[160] = "";
	int sel = 0, top = 0;
	unsigned long selected_at = now_ms();

	for (;;) {
		int c, tag_w = 0;

		if (sel >= nview) sel = nview ? nview - 1 : 0;
		if (sel < top) top = sel;
		if (sel >= top + ROWS) top = sel - ROWS + 1;
		draw_list(sel, top, title, msg, now_ms() - selected_at);
		if (nview) {
			const Game *gm = &games[view[sel]];
			char tag[48];
			snprintf(tag, sizeof tag, gm->fav ? "* %s" : "%s", system_name(gm->system));
			tag_w = gameui_text_width(tag, &gamefont_16);
		}
		c = next_key(nview && gameui_text_width(base(games[view[sel]].path), &gamefont_22) > W - 64 - tag_w ? 80 : -1);
		if (c == -1) continue;
		msg[0] = 0;
		int old_sel = sel;
		switch (c) {
		case KEY_UP: if (nview) sel = (sel + nview - 1) % nview; break;
		case KEY_DOWN: if (nview) sel = (sel + 1) % nview; break;
		case KEY_LEFT: sel = sel > ROWS ? sel - ROWS : 0; break;
		case KEY_RIGHT: sel = sel + ROWS < nview ? sel + ROWS : (nview ? nview - 1 : 0); break;
		case KEY_TAB:
			if (ngames && ntabs > 1) { cur_tab = (cur_tab + ntabs - 1) % ntabs; rebuild_view(); sel = 0; top = 0; }
			break;
		case KEY_BACKSPACE:
			if (ngames && ntabs > 1) { cur_tab = (cur_tab + 1) % ntabs; rebuild_view(); sel = 0; top = 0; }
			break;
		case KEY_SPACE:
			if (nview) {
				int gi = view[sel];
				const char *p = games[gi].path;
				games[gi].fav = !games[gi].fav;
				fav_save();
				qsort(games, ngames, sizeof *games, by_game_name);
				rebuild_view();
				for (int i = 0; i < nview; i++)
					if (games[view[i]].path == p) { sel = i; break; }
			}
			break;
		case KEY_ENTER:
			run_settings();
			find_games();		/* (another emulator may now play them) */
			break;
		case KEY_VOLUMEUP: case KEY_VOLUMEDOWN: volume_key(c, msg, sizeof msg); break;
		case KEY_ESC: run_help(); break;
		default:
			if (c == key_back) return;
			if (c == key_accept && nview && run_game(view[sel], msg, sizeof msg)) return;	/* (the screen was lost) */
		}
		if (sel != old_sel || c == KEY_ESC || c == KEY_TAB || c == KEY_BACKSPACE) selected_at = now_ms();
	}
}

#ifndef NZ_UI_TEST
int main(int argc, char **argv)
{
	char title[48], manifest[600], *slash;
	ssize_t n;

	if (argc > 1 && !strcmp(argv[1], "--play")) return retro_main(argc - 1, argv + 1);
	n = readlink("/proc/self/exe", self, sizeof self - 1);
	self[n > 0 ? n : 0] = 0;
	snprintf(games_home, sizeof games_home, "%s", self);	/* GAMES/nzeus-emulators/nzeus-emulators -> GAMES */
	for (int up = 0; up < 2 && (slash = strrchr(games_home, '/')); up++) *slash = 0;
	roms = env_or("NZ_GAMES_ROMS", "/sdcard/nzeus/games/roms");
	saves = env_or("NZ_GAMES_SAVES", "/tmp/nzeus-data/nzeus/games/saves");
	cores = env_or("NZ_GAMES_CORES", "/tmp/nzeus-data/nzeus/games/cores");
	snprintf(manifest, sizeof manifest, "%s", self);		/* its own nzeus-app.txt: the title */
	if ((slash = strrchr(manifest, '/'))) snprintf(slash, sizeof manifest - (size_t)(slash - manifest), "/nzeus-app.txt");
	manifest_value(manifest, "title", title, sizeof title);
	if (!title[0]) snprintf(title, sizeof title, "Retro Games");

	use_deck_settings();
	gameui_init();
	cfg_load();
	find_emus(games_home, "player");
	find_emus(cores, "core");
	qsort(emus, nemus, sizeof *emus, by_emu_name);
	find_games();
	if (argc > 1 && !strcmp(argv[1], "--list")) {	/* what it found, and how each game would start (no screen) */
		char *cmd[24];
		int i, j;

		for (i = 0; i < nemus; i++)
			printf("EMU %s %s %s %s\n", emus[i].name, emus[i].core[0] ? "core" : "player", emus[i].system, emus[i].files);
		for (i = 0; i < ngames; i++) {
			const Emu *m = game_argv(i, cmd);
			printf("GAME %s | %s | HOME=%s |", m->name, games[i].path, save_dir);
			for (j = 0; cmd[j]; j++) printf(" [%s]", cmd[j]);
			printf("\n");
		}
		if (missing[0]) printf("MISSING %s\n", missing);
		return 0;
	}

	signal(SIGTERM, on_signal);
	signal(SIGSEGV, on_signal);
	buf = malloc((size_t)W * H * 2);
	if (!buf || open_screen()) { fputs("nzeus-emulators: no screen\n", stderr); return 1; }
	open_buttons();
	swallow_held();				/* (A or the tile's button may still be down) */
	if (argc > 1 && !strcmp(argv[1], "--settings")) run_settings();
	else run_list(title);
	close_screen();
	return 0;
}
#endif
