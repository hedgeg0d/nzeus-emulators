/* test_ui.c - PC UI tests for Retro Games (hub/games.c):
 * drives run_list / run_help / run_settings with scripted key presses,
 * checks the rendered 640x480 RGB565 framebuffer, and optionally writes
 * .ppm screenshots (--screenshots OUTDIR).
 *
 * Built and run by tests/test_emulators.py (or standalone with cc). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define NZ_UI_TEST 1
#include "../hub/games.c"

int retro_main(int argc, char **argv) { (void)argc; (void)argv; return 0; }

/* ---------------------------------------------------------------- fake screen & input */
#define MAX_FRAMES 16
#define MAX_KEYS 32

static uint16_t frames[MAX_FRAMES][W * H];
static int nframes;
static int key_queue[MAX_KEYS];
static int nkeys, key_pos;
static int failures;
static const char *shot_dir;

static int open_screen(void) { return 0; }
static void close_screen(void) {}
static void open_buttons(void) {}
static void swallow_held(void) {}

static void show(void)
{
	if (nframes < MAX_FRAMES)
		memcpy(frames[nframes++], buf, (size_t)W * H * 2);
}

static int next_key(int timeout_ms)
{
	(void)timeout_ms;
	if (key_pos < nkeys) return key_queue[key_pos++];
	return key_back;
}

static void set_keys(const int *keys, int count)
{
	nframes = 0;
	nkeys = count < MAX_KEYS ? count : MAX_KEYS;
	key_pos = 0;
	if (nkeys > 0) memcpy(key_queue, keys, (size_t)nkeys * sizeof *keys);
}

/* ---------------------------------------------------------------- pixel helpers */
static void check(int ok, const char *what)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok) failures++;
}

static int region_has_non_color(const uint16_t *fb, int x0, int y0, int x1, int y1, uint16_t bg)
{
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++)
			if (fb[y * W + x] != bg) return 1;
	return 0;
}

static int region_has_color(const uint16_t *fb, int x0, int y0, int x1, int y1, uint16_t c)
{
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++)
			if (fb[y * W + x] == c) return 1;
	return 0;
}

static void save_ppm(const char *name, const uint16_t *fb)
{
	char path[512];
	FILE *f;
	if (!shot_dir) return;
	snprintf(path, sizeof path, "%s/%s.ppm", shot_dir, name);
	if (!(f = fopen(path, "wb"))) return;
	fprintf(f, "P6\n%d %d\n255\n", W, H);
	for (int i = 0; i < W * H; i++) {
		uint16_t p = fb[i];
		uint8_t rgb[3] = {
			(uint8_t)(((p >> 11) & 0x1f) * 255 / 31),
			(uint8_t)(((p >> 5) & 0x3f) * 255 / 63),
			(uint8_t)((p & 0x1f) * 255 / 31),
		};
		fwrite(rgb, 1, 3, f);
	}
	fclose(f);
}

static void add_test_emu(const char *name, const char *title, const char *sys, const char *files)
{
	Emu *m = &emus[nemus++];
	memset(m, 0, sizeof *m);
	snprintf(m->name, sizeof m->name, "%s", name);
	snprintf(m->title, sizeof m->title, "%s", title);
	snprintf(m->system, sizeof m->system, "%s", sys);
	snprintf(m->folder, sizeof m->folder, "%s", sys);
	snprintf(m->files, sizeof m->files, "%s", files);
}

static void reset_state(void)
{
	nemus = 0;
	ngames = 0;
	nview = 0;
	ntabs = 1;
	cur_tab = 0;
	missing[0] = 0;
	cfg_nemu = 0;
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "--screenshots")) {
		shot_dir = argv[2];
		mkdir(shot_dir, 0755);
	}
	gameui_batt_capacity = "/nonexistent/capacity"; gameui_batt_charger = "/nonexistent/online";
	gameui_batt_levels = "/nonexistent/levels"; gameui_batt_conf = "/nonexistent/console.conf";
	setenv("NZ_BATT", "percent", 1);
	roms = "/nonexistent-roms";
	saves = "/tmp";
	cores = "/nonexistent-cores";
	setenv("HOME", "/tmp", 1);
	gameui_init();
	buf = malloc((size_t)W * H * 2);
	if (!buf) return 1;

	const GameTheme *t = gameui_theme();
	uint16_t bg = rgb565(t->bg), surface = rgb565(t->surface), accent = rgb565(t->accent);

	/* 1. Text widths fit cleanly inside the 640x480 layout */
	check(gameui_text_width("Add emulators in the App Store (Retro Games page, Install all)", &gamefont_16) <= W - 48,
	      "no-emulators line fits within W - 48");
	check(gameui_text_width("nzeus/games/roms/SYSTEM (the Files app, or a USB stick)", &gamefont_16) <= W - 48,
	      "no-games copy hint fits within W - 48");
	check(gameui_text_width("psx, megadrive, nes, snes, gb, gbc, gba,", &gamefont_16) <= W - 92,
	      "help folder list line 1 fits inside card");
	check(gameui_text_width("mastersystem, gamegear, sg1000", &gamefont_16) <= W - 92,
	      "help folder list line 2 fits inside card");
	check(gameui_text_width("A Play   X Fav   L1/R1 Tab   SELECT Help   START Settings   B Back", &gamefont_16) <= W - 32,
	      "games list hint bar fits within W - 32");

	/* 2. Empty state: no emulators installed (nemus == 0) */
	reset_state();
	{
		int keys[] = { KEY_LEFTALT };
		set_keys(keys, 1);
		run_list("Retro Games");
		save_ppm("01_no_emulators", frames[0]);
		check(nframes == 1, "no-emulators screen renders once before B");
		check(region_has_non_color(frames[0], 24, 84, 400, 114, bg),
		      "no-emulators heading drawn");
		check(region_has_non_color(frames[0], 24, 124, 560, 146, bg),
		      "no-emulators single instruction line drawn");
		check(!region_has_non_color(frames[0], 24, 150, W - 24, H - HINT_H, bg),
		      "no-emulators screen leaves lower area blank (no system list)");
	}

	/* 2b. Battery in the top bar: drawn from the capacity file, left of the counter; none without a reading */
	reset_state();
	add_test_emu("nzeus-pcsx", "PlayStation", "psx", ".cue .iso .pbp");
	{
		FILE *cf = fopen("/tmp/nz-test-capacity", "w");
		int keys[] = { KEY_LEFTALT };
		if (cf) { fputs("73\n", cf); fclose(cf); }
		gameui_batt_capacity = "/tmp/nz-test-capacity";
		gameui_battery_refresh();
		set_keys(keys, 1);
		run_list("Retro Games");
		save_ppm("02b_battery", frames[0]);
		check(region_has_non_color(frames[0], W - 100, 6, W - 16, BAR_H - 6, surface),
		      "battery picture and percent drawn in the top bar");
		save_ppm("02b_battery_percent", frames[0]);
		setenv("NZ_BATT", "bars", 1);
		gameui_battery_refresh();
		reset_state();
		add_test_emu("nzeus-pcsx", "PlayStation", "psx", ".cue .iso .pbp");
		set_keys(keys, 1);
		run_list("Retro Games");
		save_ppm("02b_battery_bars", frames[0]);
		check(region_has_non_color(frames[0], W - 40, 6, W - 16, BAR_H - 6, surface),
		      "bars mode draws the sign");
		check(!region_has_non_color(frames[0], W - 100, 6, W - 50, BAR_H - 6, surface),
		      "bars mode draws no percent text");
		setenv("NZ_BATT", "auto", 1);
		gameui_batt_capacity = "/nonexistent/capacity";
		gameui_battery_refresh();
		gameui_battery_refresh();
		reset_state();
		add_test_emu("nzeus-pcsx", "PlayStation", "psx", ".cue .iso .pbp");
		set_keys(keys, 1);
		run_list("Retro Games");
		check(!region_has_non_color(frames[0], W - 100, 6, W - 16, BAR_H - 6, surface),
		      "no battery drawn without a reading");
		/* the in-game menu (hold SELECT) shows it too, in the title row */
		{
			static uint16_t shot[W * H];
			GameMenuItem it[2] = { { "Volume", "50%" }, { "Back", NULL } };
			int mx, my, mw, mh;
			FILE *cf2 = fopen("/tmp/nz-test-capacity", "w");
			if (cf2) { fputs("40\n", cf2); fclose(cf2); }
			gameui_batt_capacity = "/tmp/nz-test-capacity";
			setenv("NZ_BATT", "percent", 1);
			gameui_battery_refresh();
			for (int i = 0; i < W * H; i++) shot[i] = bg;
			gameui_menu(shot, "Menu", it, 2, 0, "hint");
			gameui_menu_box(2, &mx, &my, &mw, &mh);
			save_ppm("02c_game_menu_battery", shot);
			check(region_has_non_color(shot, mx + mw - 110, my + 10, mx + mw - 14, my + 40, surface),
			      "in-game menu draws the battery in its title row");
		}
		unlink("/tmp/nz-test-capacity");
	}

	/* 3. Empty state: some emulators installed, no games + SELECT Help + START Settings */
	reset_state();
	add_test_emu("nzeus-pcsx", "PlayStation", "psx", ".cue .iso .pbp");
	add_test_emu("retro-fceumm", "FCEUmm", "nes", ".nes .fds");
	{
		int keys[] = { KEY_ESC, KEY_LEFTALT, KEY_ENTER, KEY_LEFTALT, KEY_LEFTALT };
		set_keys(keys, 5);
		run_list("Retro Games");
		check(nframes == 5, "list -> help -> list -> settings -> list renders 5 frames");
		save_ppm("02_no_games_two_emus", frames[0]);
		save_ppm("03_help", frames[1]);
		save_ppm("04_settings", frames[3]);

		/* Frame 0: only 2 installed emulator rows at y=176..220, rest blank */
		check(region_has_non_color(frames[0], 40, 176, 400, 196, bg),
		      "no-games screen draws 1st installed emulator");
		check(region_has_non_color(frames[0], 40, 198, 400, 218, bg),
		      "no-games screen draws 2nd installed emulator");
		check(!region_has_non_color(frames[0], 40, 224, W - 24, H - HINT_H, bg),
		      "no-games screen does not list uninstalled systems");

		/* Frame 1: SELECT Help card with full folder list */
		check(region_has_color(frames[1], 18, 58, W - 18, H - 50, surface),
		      "help screen draws card surface");
		check(region_has_non_color(frames[1], 54, 298, 450, 318, surface),
		      "help screen draws folder list line 1");
		check(region_has_non_color(frames[1], 54, 320, 400, 340, surface),
		      "help screen draws folder list line 2");
		check(region_has_non_color(frames[1], 38, 374, 400, 394, surface),
		      "help screen draws saves line inside card");
		check(!region_has_non_color(frames[1], 18, 430, W - 18, H - HINT_H, bg),
		      "help screen does not overflow below card");

		/* Frame 3: START Settings menu */
		check(region_has_color(frames[3], 100, 100, W - 100, H - 100, surface),
		      "settings menu draws surface");

		/* Frame 4: returned to list identically */
		check(memcmp(frames[0], frames[4], (size_t)W * H * 2) == 0,
		      "closing settings returns to identical list screen");
	}

	/* 4. All emulators installed (10 entries) + missing banner */
	reset_state();
	add_test_emu("nzeus-pcsx", "PlayStation", "psx", ".cue .iso .pbp");
	add_test_emu("retro-fceumm", "FCEUmm", "nes", ".nes");
	add_test_emu("retro-gambatte", "Gambatte", "gb", ".gb");
	add_test_emu("retro-gambatte", "Gambatte", "gbc", ".gbc");
	add_test_emu("retro-genesis-plus-gx", "Genesis Plus GX", "megadrive", ".md .gen");
	add_test_emu("retro-genesis-plus-gx", "Genesis Plus GX", "mastersystem", ".sms");
	add_test_emu("retro-genesis-plus-gx", "Genesis Plus GX", "gamegear", ".gg");
	add_test_emu("retro-genesis-plus-gx", "Genesis Plus GX", "sg1000", ".sg");
	add_test_emu("retro-gwenesis", "Gwenesis", "megadrive", ".md .gen");
	add_test_emu("retro-snes9x2005", "Snes9x 2005", "snes", ".sfc .smc");
	snprintf(missing, sizeof missing, "GBA");
	{
		int keys[] = { KEY_LEFTALT };
		set_keys(keys, 1);
		run_list("Retro Games");
		save_ppm("05_all_emus_missing", frames[0]);
		check(region_has_non_color(frames[0], 40, 374, 400, 394, bg),
		      "10th emulator row fits above missing banner");
		check(region_has_non_color(frames[0], 16, H - HINT_H - 22, 400, H - HINT_H - 2, bg),
		      "missing emulator banner drawn above hint bar");
	}

	/* 5. Games list: selection highlight moves on KEY_DOWN */
	reset_state();
	unlink("/tmp/nzeus-favorites.txt");
	add_test_emu("nzeus-pcsx", "PlayStation", "psx", ".cue");
	add_test_emu("retro-fceumm", "FCEUmm", "nes", ".nes");
	add_game("/nonexistent-roms/psx/Crash Bandicoot.cue", "psx", "psx");
	add_game("/nonexistent-roms/psx/Tekken 3.cue", "psx", "psx");
	add_game("/nonexistent-roms/nes/Super Mario Bros.nes", "nes", "nes");
	rebuild_tabs();
	{
		int keys[] = { KEY_DOWN, KEY_LEFTALT };
		set_keys(keys, 2);
		run_list("Retro Games");
		save_ppm("06_games_sel0", frames[0]);
		save_ppm("07_games_sel1", frames[1]);
		check(nframes == 2, "games list renders initial and after KEY_DOWN");
		check(region_has_color(frames[0], 8, BAR_H + 6, 40, BAR_H + ROW_H - 4, accent),
		      "selection 0 has accent highlight on row 0");
		check(!region_has_color(frames[0], 8, BAR_H + 6 + ROW_H, 40, BAR_H + 2 * ROW_H - 4, accent),
		      "selection 0 does not highlight row 1");
		check(region_has_color(frames[1], 8, BAR_H + 6 + ROW_H, 40, BAR_H + 2 * ROW_H - 4, accent),
		      "KEY_DOWN moves accent highlight to row 1");
		check(region_has_color(frames[0], 0, H - HINT_H, W, H, rgb565(t->surface_hi)),
		      "hint bar draws keycap badges");
		check(!region_has_non_color(frames[0], 0, H - HINT_H, 12, H, surface) &&
		      !region_has_non_color(frames[0], W - 12, H - HINT_H, W, H, surface),
		      "hint bar with 'Favorites' keeps >=12px side margins");
	}

	/* 6. Favorites (X) sort to top across all tabs, and platform tabs (L1 / R1) */
	{
		/* All -> DOWN (Tekken 3) -> X (fav Tekken 3 -> moves to row 0)
		 * -> R1 (PlayStation, 2 games, Tekken 3 still row 0) -> R1 (NES, 1 game)
		 * -> L1 (PlayStation) -> B */
		int keys[] = {
			KEY_DOWN, KEY_SPACE, KEY_BACKSPACE, KEY_BACKSPACE, KEY_TAB, KEY_LEFTALT
		};
		set_keys(keys, 6);
		run_list("Retro Games");
		check(ntabs == 3, "3 tabs built: All, PlayStation, NES");
		check(nframes == 6, "tab and favorite actions render 6 frames");
		check(games[0].fav == 1 && strstr(games[0].path, "Tekken 3") != NULL,
		      "favorited game moves to top of games[]");
		check(region_has_color(frames[2], 8, BAR_H + 6, 40, BAR_H + ROW_H - 4, accent),
		      "selection follows favorited game to row 0");
		check(cur_tab == 1 && nview == 2 && strstr(games[view[0]].path, "Tekken 3") != NULL,
		      "PlayStation tab also shows favorited game first");
		check(!region_has_non_color(frames[4], 8, BAR_H + 4 + ROW_H, W - 8, H - HINT_H, bg),
		      "NES tab shows only 1 row");
		check(region_has_non_color(frames[3], 8, BAR_H + 4 + ROW_H, 40, BAR_H + 2 * ROW_H, bg),
		      "PlayStation tab shows 2 rows");

		/* Verify favorites persistence across reload */
		games[0].fav = 0;
		fav_load();
		qsort(games, ngames, sizeof *games, by_game_name);
		check(games[0].fav == 1 && strstr(games[0].path, "Tekken 3") != NULL,
		      "fav_load restores favorite from nzeus-favorites.txt");
		unlink("/tmp/nzeus-favorites.txt");
	}

	/* 7. Settings: global Show FPS (all games) toggle persists */
	reset_state();
	unlink("/tmp/nzeus-emulators.cfg");
	cfg_show_fps = 0;
	{
		int keys[] = { KEY_DOWN, KEY_RIGHT, KEY_LEFTALT };
		set_keys(keys, 3);
		run_settings();
		check(cfg_show_fps == 1, "Show FPS (all games) toggled on in settings");
		cfg_show_fps = 0;
		cfg_load();
		check(cfg_show_fps == 1, "cfg_load restores show_fps 1 from nzeus-emulators.cfg");
		unlink("/tmp/nzeus-emulators.cfg");
	}

	free(buf);
	printf("test_ui: %d failure(s)\n", failures);
	return failures;
}
