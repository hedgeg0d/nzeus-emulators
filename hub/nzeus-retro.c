/* nzeus-retro.c - the libretro player: runs one core full screen.
 *
 *   nzeus-emulators --play [-s] [-m fit|int|full] CORE.so ROM [SAVE_DIR]
 *
 * Built into the nzeus-emulators program (the App Store makes only that one
 * file runnable); the games list (games.c) starts it in a new process of its
 * own. The player owns the screen and the buttons until it ends. Exit code
 * 0 = the player quit normally (SELECT + START), 3 = the core or the ROM
 * could not be loaded.
 *
 *   screen   /dev/fb0, 16-bit RGB565 (the same checks as nzeus-modern), the
 *            picture scaled by a whole number and centred
 *   buttons  /dev/input/event* "r36s-keys" and "serializer-keys"
 *   sound    the ALSA card through hw_sound.c (44100 Hz, resampled)
 *   saves    the core's battery RAM is kept in SAVE_DIR/<rom>.srm
 *   BIOS     the core's system folder is NZ_GAMES_BIOS (the Deck's BIOS folder)
 *
 * -m   how the picture fills the screen: fit (default: proportions kept, as
 *      big as it goes), int (whole-number sizes only, wide borders), full
 *      (stretched over the whole screen)
 * -s   standalone: also hand the screen back to the firmware when it ends
 *      (the Deck does that itself, so it does not pass -s).
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <ucontext.h>
#include <time.h>
#include <unistd.h>
#include "hw.h"
#include "libretro.h"
#include "select_hold.h"
#include "state_paths.h"
#include "gameui.h"
#include "hw_ge.h"

#define SCR_W 640
#define SCR_H 480
#define SRAM_SAVE_MS 10000

/* ---------- the core ---------- */
static void (*core_init)(void), (*core_deinit)(void), (*core_run)(void);
static void (*set_environment)(retro_environment_t), (*set_video)(retro_video_refresh_t);
static void (*set_audio)(retro_audio_sample_t), (*set_audio_batch)(retro_audio_sample_batch_t);
static void (*set_poll)(retro_input_poll_t), (*set_state)(retro_input_state_t);
static void (*get_av_info)(struct retro_system_av_info *);
static bool (*load_game)(const struct retro_game_info *);
static void (*unload_game)(void);
static void *(*get_memory_data)(unsigned);
static size_t (*get_memory_size)(unsigned);
/* save states: optional, a core without them just has no state slots */
static size_t (*core_ser_size)(void);
static bool (*core_ser)(void *, size_t);
static bool (*core_unser)(const void *, size_t);

static volatile sig_atomic_t quit;
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static const char *save_dir = ".";

/* ---------- screen ---------- */
static int fb_fd = -1;
static uint16_t *fb;
static size_t fb_size;
static int standalone;

static int set_depth(int fd, unsigned bpp)
{
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;

	if (ioctl(fd, FBIOGET_VSCREENINFO, &var)) return -1;
	var.bits_per_pixel = bpp;
	if (ioctl(fd, FBIOPUT_VSCREENINFO, &var)) return -1;
	if (ioctl(fd, FBIOGET_VSCREENINFO, &var) || ioctl(fd, FBIOGET_FSCREENINFO, &fix)) return -1;
	if (var.bits_per_pixel != bpp || fix.line_length != SCR_W * (bpp / 8)) return -1;
	if (bpp == 16 && (var.red.offset != 11 || var.green.offset != 5 || var.blue.offset != 0)) return -1;
	return 0;
}

static int open_screen(void)
{
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;
	void *p;
	int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);

	if (fd < 0) { perror("nzeus-retro: /dev/fb0"); return -1; }
	if (ioctl(fd, FBIOGET_FSCREENINFO, &fix) || ioctl(fd, FBIOGET_VSCREENINFO, &var) ||
	    strncmp(fix.id, "hc16xx-gma-argb", sizeof fix.id) || var.xres != SCR_W || var.yres != SCR_H) {
		fputs("nzeus-retro: refusing unexpected framebuffer\n", stderr);
		close(fd);
		return -1;
	}
	if (set_depth(fd, 16)) {
		set_depth(fd, 32);
		fputs("nzeus-retro: the 16-bit screen was refused\n", stderr);
		close(fd);
		return -1;
	}
	ioctl(fd, FBIOGET_FSCREENINFO, &fix);
	p = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) { perror("nzeus-retro: mmap"); set_depth(fd, 32); close(fd); return -1; }
	fb = p;
	fb_size = fix.smem_len;
	fb_fd = fd;
	memset(fb, 0, (size_t)SCR_W * SCR_H * 2);
	if (ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK)) perror("nzeus-retro: unblank");
	return 0;
}

static void close_screen(void)
{
	if (fb_fd < 0) return;
	hw_ge_close();
	memset(fb, 0, (size_t)SCR_W * SCR_H * 2);
	set_depth(fb_fd, 32);
	if (standalone) ioctl(fb_fd, FBIOBLANK, FB_BLANK_POWERDOWN);
	munmap(fb, fb_size);
	close(fb_fd);
	fb_fd = -1;
}

static inline uint16_t to565(const void *src, size_t x)
{
	if (pixfmt == RETRO_PIXEL_FORMAT_RGB565) return ((const uint16_t *)src)[x];
	if (pixfmt == RETRO_PIXEL_FORMAT_XRGB8888) {
		uint32_t v = ((const uint32_t *)src)[x];
		return (uint16_t)(((v >> 8) & 0xf800) | ((v >> 5) & 0x07e0) | ((v >> 3) & 0x1f));
	}
	{
		uint16_t v = ((const uint16_t *)src)[x];		/* 0RGB1555 */
		return (uint16_t)(((v & 0x7fe0) << 1) | (v & 0x1f) | ((v >> 4) & 0x20));
	}
}

/* ---------- timing (flag file /tmp/nzeus-retro-stats): where the frame time goes ---------- */
static int stats_on;
static int behind;					/* the player is behind the clock: skip writing the picture */
static unsigned skipped_in_row;				/* pictures skipped one after another (at most 2) */
static unsigned long skipped_total;
static long long ns_video, ns_audio;			/* time spent in video() and in writing sound, this period */

static long long mono_ns(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* ---------- volume pop-up (gameui.c draws it, over each new picture) ---------- */
#define OSD_MS 1500
static int osd_value = -1;				/* percent shown, -1 = not shown */
static long osd_until_ms;

static long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void osd_show(int v)
{
	osd_until_ms = now_ms() + OSD_MS;
	osd_value = v;
}

/* How the picture fills the screen (-m): "fit" (default) = as big as it goes
 * with its proportions kept, "int" = whole-number sizes only (even pixels,
 * wide black borders), "full" = stretched over the whole screen. */
enum { SCALE_FIT, SCALE_INT, SCALE_FULL };
static int scale_mode = SCALE_FIT;
static unsigned gw, gh, gdw, gdh;			/* the geometry the last picture used */
/* the shape the core wants the picture shown at, width / height * 1024; 0 =
 * square pixels (w:h). A PlayStation picture is 4:3 at any width (256, 320,
 * 512, 640), so its pixels are not square. */
static unsigned aspect_k;

static void set_aspect(float a)
{
	aspect_k = a > 0.1f && a < 10.0f ? (unsigned)(a * 1024.0f + 0.5f) : 0;
}

/* The pop-up (or the counter) is gone: the next picture redraws the whole
 * screen, so what lay outside the game picture is cleared too. */
static void osd_expire(void)
{
	osd_value = -1;
	gw = 0;
}

/* ---------- this game's settings ----------
 * SAVE_DIR/<rom file name>.nzeus, written by the menu (hold SELECT): only what
 * was changed for this game; the rest follows the Deck's settings (NZ_GE) and -m. */
static char cfg_path[540];
static int cfg_ge = -1, cfg_fps = -1, cfg_pic = -1;	/* -1 = not set for this game */
static int ge_default = 1, fps_default = 0;
static int use_ge(void) { return hw_ge_ready() && (cfg_ge >= 0 ? cfg_ge : ge_default); }
static int show_fps(void) { return cfg_fps >= 0 ? cfg_fps : fps_default; }

static void cfg_load(void)
{
	char key[32];
	int v;
	FILE *f = fopen(cfg_path, "r");

	if (!f) return;
	while (fscanf(f, "%31s %d", key, &v) == 2) {
		if (!strcmp(key, "ScaleWithGE")) cfg_ge = v != 0;
		else if (!strcmp(key, "ShowFps")) cfg_fps = v != 0;
		else if (!strcmp(key, "Picture") && v >= 0 && v <= 2) cfg_pic = v;
	}
	fclose(f);
}

static void cfg_save(void)
{
	FILE *f;

	if (cfg_ge < 0 && cfg_fps < 0 && cfg_pic < 0) return;
	if (!(f = fopen(cfg_path, "w"))) { perror(cfg_path); return; }
	if (cfg_ge >= 0) fprintf(f, "ScaleWithGE %d\n", cfg_ge);
	if (cfg_fps >= 0) fprintf(f, "ShowFps %d\n", cfg_fps);
	if (cfg_pic >= 0) fprintf(f, "Picture %d\n", cfg_pic);
	fclose(f);
}

/* for the counter (Show FPS): pictures shown per second (NZ_FPS=nzeus, the
 * default), or the emulator's numbers (NZ_FPS=emu): frames run per second
 * against the system's rate, and the share of the time spent running them */
static unsigned fps_shown, fps_count, emu_frames, emu_fps, emu_load;
static long long emu_busy_ns;
static long fps_since;
static double target_fps = 60;

/* the counter's text for this picture, or NULL when it is off */
static const char *fps_text(void)
{
	static char t[48];
	long now = now_ms();
	const char *src = getenv("NZ_FPS");

	if (!show_fps()) return NULL;
	if (!fps_since) fps_since = now;
	if (now - fps_since >= 1000) {
		fps_shown = fps_count * 1000 / (now - fps_since);
		emu_fps = emu_frames * 1000 / (now - fps_since);
		emu_load = (unsigned)(emu_busy_ns / 1e4 / (now - fps_since));	/* percent (in double: a 64-bit division needs libgcc, which does not link here) */
		fps_count = emu_frames = 0; emu_busy_ns = 0; fps_since = now;
	}
	if (src && !strcmp(src, "emu"))
		snprintf(t, sizeof t, "FPS=%u/%u CPU=%u%%", emu_fps, (unsigned)(target_fps + 0.5), emu_load);
	else
		snprintf(t, sizeof t, "FPS %u", fps_shown);
	return t;
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
	static uint16_t srcline[1024];			/* one source row as RGB565 */
	static uint16_t cleanrow[SCR_W];		/* the finished screen row, built in ordinary memory */
	static unsigned short xmap[SCR_W];		/* destination column -> source column */
	unsigned dw, dh, ox, oy, dx, dy, prev_sy = ~0u, k;

	long long t_start = stats_on ? mono_ns() : 0;

	if (!data || !fb || !w || !h || w > sizeof srcline / 2) return;	/* NULL = repeat the last picture */
	if (behind && skipped_in_row < 2) {		/* late: the emulation matters more than this picture */
		skipped_in_row++;
		skipped_total++;
		return;
	}
	skipped_in_row = 0;
	switch (cfg_pic >= 0 ? cfg_pic : scale_mode) {
	case SCALE_FULL:
		dw = SCR_W; dh = SCR_H;
		break;
	case SCALE_INT:
		k = SCR_W / w < SCR_H / h ? SCR_W / w : SCR_H / h;
		if (!k) k = 1;
		dw = w * k > SCR_W ? SCR_W : w * k;
		dh = h * k > SCR_H ? SCR_H : h * k;
		break;
	default:
		if (aspect_k) {
			if ((unsigned long)aspect_k * SCR_H >= (unsigned long)SCR_W * 1024) { dw = SCR_W; dh = SCR_W * 1024 / aspect_k; }
			else { dh = SCR_H; dw = SCR_H * aspect_k / 1024; }
		} else if ((unsigned long)w * SCR_H >= (unsigned long)h * SCR_W) { dw = SCR_W; dh = h * SCR_W / w; }
		else { dh = SCR_H; dw = w * SCR_H / h; }
		if (!dh) dh = 1;
		if (!dw) dw = 1;
	}
	ox = (SCR_W - dw) / 2;
	oy = (SCR_H - dh) / 2;
	if (w != gw || h != gh || dw != gdw || dh != gdh) {	/* a new size: clear the borders, redo the column map */
		hw_ge_wait();
		memset(fb, 0, (size_t)SCR_W * SCR_H * 2);
		for (dx = 0; dx < dw; dx++) xmap[dx] = (unsigned short)((unsigned long)dx * w / dw);
		gw = w; gh = h; gdw = dw; gdh = dh;
	}
	fps_count++;
	{
		size_t room = 0;
		uint16_t *src = use_ge() ? hw_ge_src(&room) : NULL;

		if (src && (size_t)w * h * 2 <= room) {	/* the GE stretches: write the picture once, at its own size */
			unsigned y;

			hw_ge_wait();				/* (it may still read the last one) */
			for (y = 0; y < h; y++) {
				const uint8_t *row = (const uint8_t *)data + (size_t)y * pitch;

				if (pixfmt == RETRO_PIXEL_FORMAT_RGB565) memcpy(src + (size_t)y * w, row, (size_t)w * 2);
				else {
					unsigned x;

					for (x = 0; x < w; x++) srcline[x] = to565(row, x);
					memcpy(src + (size_t)y * w, srcline, (size_t)w * 2);
				}
			}
			{					/* the counter and the pop-up go with the picture (no flicker) */
				HwGeOverlay ov[HW_GE_OVL_SLOTS];
				unsigned n = gameui_overlays_ge(fps_text(), osd_value, ov);

				hw_ge_stretch_with(w, h, w, ox, oy, dw, dh, ov, n);
			}
			if (stats_on) ns_video += mono_ns() - t_start;
			return;
		}
	}
	{						/* the counter / pop-up: their rows go to the screen finished */
		static uint16_t black[SCR_W];
		unsigned y;

		gameui_rows_begin(fps_text(), osd_value);
		for (y = 0; y < oy; y++)
			if (gameui_row_wanted((int)y)) gameui_row(fb, black, (int)y);
	}
	for (dy = 0; dy < dh; dy++) {
		unsigned sy = (unsigned long)dy * h / dh, y = oy + dy;

		if (sy != prev_sy) {				/* a new source row: build the screen row in cleanrow */
			const uint8_t *src = (const uint8_t *)data + (size_t)sy * pitch;
			const uint16_t *line = (const uint16_t *)src;

			if (pixfmt != RETRO_PIXEL_FORMAT_RGB565) {
				unsigned x;

				for (x = 0; x < w; x++) srcline[x] = to565(src, x);
				line = srcline;
			}
			if (dw == w) memcpy(cleanrow, line, (size_t)w * 2);
			else for (dx = 0; dx < dw; dx++) cleanrow[dx] = line[xmap[dx]];
			prev_sy = sy;
		}
		if (gameui_row_wanted((int)y)) {		/* a whole row, borders black */
			static uint16_t full[SCR_W];

			memset(full, 0, sizeof full);
			memcpy(full + ox, cleanrow, (size_t)dw * 2);
			gameui_row(fb, full, (int)y);
		} else
			memcpy(fb + (size_t)y * SCR_W + ox, cleanrow, (size_t)dw * 2);	/* one pass over the slow screen memory */
	}
	{
		static uint16_t black[SCR_W];
		unsigned y;

		for (y = oy + dh; y < SCR_H; y++)
			if (gameui_row_wanted((int)y)) gameui_row(fb, black, (int)y);
	}
	if (stats_on) ns_video += mono_ns() - t_start;
}

/* ---------- buttons ---------- */
struct dev { int fd; };
static struct dev devs[4];
static int ndev;
static uint32_t pad;					/* bit n = libretro joypad button n is down */

static const struct { int key; int button; } keymap[] = {
	{ KEY_UP, RETRO_DEVICE_ID_JOYPAD_UP },        { KEY_DOWN, RETRO_DEVICE_ID_JOYPAD_DOWN },
	{ KEY_LEFT, RETRO_DEVICE_ID_JOYPAD_LEFT },    { KEY_RIGHT, RETRO_DEVICE_ID_JOYPAD_RIGHT },
	{ KEY_LEFTCTRL, RETRO_DEVICE_ID_JOYPAD_A },   { KEY_LEFTALT, RETRO_DEVICE_ID_JOYPAD_B },
	{ KEY_SPACE, RETRO_DEVICE_ID_JOYPAD_X },      { KEY_LEFTSHIFT, RETRO_DEVICE_ID_JOYPAD_Y },
	{ KEY_TAB, RETRO_DEVICE_ID_JOYPAD_L },        { KEY_BACKSPACE, RETRO_DEVICE_ID_JOYPAD_R },
	{ KEY_ESC, RETRO_DEVICE_ID_JOYPAD_SELECT },   { KEY_ENTER, RETRO_DEVICE_ID_JOYPAD_START },
	{ KEY_PAGEUP, RETRO_DEVICE_ID_JOYPAD_L2 },    { KEY_PAGEDOWN, RETRO_DEVICE_ID_JOYPAD_R2 },
};

static void open_buttons(void)
{
	static const char *const names[] = { "r36s-keys", "serializer-keys", "r36s-power-button" };
	/* (Vol+ is on r36s-keys, Vol- on r36s-power-button; its Power key is not used here) */
	char path[64], name[64];
	unsigned n, i;

	for (n = 0; n < 32 && ndev < 4; n++) {
		int fd;

		snprintf(path, sizeof path, "/dev/input/event%u", n);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) continue;
		memset(name, 0, sizeof name);
		ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
		for (i = 0; i < sizeof names / sizeof *names; i++)
			if (!strcmp(name, names[i])) { devs[ndev++].fd = fd; fd = -1; break; }
		if (fd >= 0) close(fd);
	}
}

static void volume_step(int d)
{
	int v = hw_get_volume();

	if (v < 0) return;					/* (no sound card) */
	v += d;
	v = v < 0 ? 0 : v > 100 ? 100 : v;
	hw_set_volume(v);
	osd_show(v);
}

/* SELECT is held back: kept 2 s alone it opens the menu; a short press reaches
 * the game when it is let go; pressed together with another button it goes
 * to the game at once (SELECT + START still leaves). */
#define MENU_HOLD_MS 2000
#define SELECT_BIT (1u << RETRO_DEVICE_ID_JOYPAD_SELECT)
static SelectHold sel_hold;
static long sel_tap_until;
static int sel_swallow, menu_wanted;

/* ---------- benchmark (environment variables, for testing a core or the player) ----------
 *   NZ_BENCH_RECORD=FILE   play yourself; the buttons are saved per frame (a line "FRAME HEXPAD" for
 *                          every change, and "end FRAMES" when the player ends)
 *   NZ_BENCH_REPLAY=FILE   plays that input back, ignoring the buttons; ends with the trace
 *   NZ_BENCH_FRAMES=N      ends after N frames (record: a cap on the length)
 *   NZ_BENCH_NOLIMIT=1     no pacing (neither the clock nor the sound card): the speed the console has
 * Prints "BENCH frames= wall= fps= core= cpu=" at the end. Start from a fresh save folder so every run
 * begins at the same place. */
static FILE *bench_rec;
static long long bench_start_ns, bench_core_ns;
static int bench_replay, bench_nolimit;
static unsigned long bench_limit;
static struct { unsigned long frame; uint32_t pad; } *bench_tr;
static size_t bench_n, bench_i;
static uint32_t bench_pad, bench_last = ~0u;

/* NZ_BENCH_PROF=FILE: where the time goes. A timer (1 ms) records the program counter and the frame
 * number; every frame's time in the core is recorded too. At the end FILE gets "F frame us" lines,
 * "S frame pc" lines and the executable mappings ("M ..."), to turn the counters into function
 * names on the PC with nm of the unstripped core (tools/prof-report.py). */
#define PROF_MAX 400000
static struct { uint32_t pc, frame; } prof_s[PROF_MAX];
static unsigned prof_n;
static uint32_t prof_us[200000];
static uint32_t prof_flt[200000], prof_csw[200000], prof_ics[200000];	/* page faults, blocked waits, preemptions in the frame */
static volatile unsigned long prof_frame;
static const char *prof_path;

static void prof_tick(int sig, siginfo_t *si, void *uc)
{
	(void)sig; (void)si;
	if (prof_n < PROF_MAX) {
		prof_s[prof_n].pc = (uint32_t)((ucontext_t *)uc)->uc_mcontext.pc;
		prof_s[prof_n].frame = (uint32_t)prof_frame;
		prof_n++;
	}
}

static void prof_start(void)
{
	struct sigaction sa = { 0 };
	struct itimerval it = { { 0, 1000 }, { 0, 1000 } };

	sa.sa_sigaction = prof_tick;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigaction(SIGALRM, &sa, NULL);
	setitimer(ITIMER_REAL, &it, NULL);
}

static void prof_dump(unsigned long frames)
{
	struct itimerval off = { { 0, 0 }, { 0, 0 } };
	FILE *f = fopen(prof_path, "w");
	char line[512];
	unsigned long i;
	FILE *m;

	setitimer(ITIMER_REAL, &off, NULL);
	if (!f) return;
	for (i = 0; i < frames && i < 200000; i++) fprintf(f, "F %lu %u %u %u %u\n", i, prof_us[i], prof_flt[i], prof_csw[i], prof_ics[i]);
	for (i = 0; i < prof_n; i++) fprintf(f, "S %u %x\n", prof_s[i].frame, prof_s[i].pc);
	if ((m = fopen("/proc/self/maps", "r"))) {
		while (fgets(line, sizeof line, m)) if (strstr(line, " r-xp ") && strchr(line, '/')) fprintf(f, "M %s", line);
		fclose(m);
	}
	fclose(f);
}

static void bench_load(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[64];
	unsigned long fr;
	unsigned v;

	if (!f) { perror(path); exit(3); }
	bench_tr = malloc(sizeof *bench_tr * 200000);
	while (bench_tr && fgets(line, sizeof line, f)) {
		if (sscanf(line, "end %lu", &fr) == 1) { if (!bench_limit || fr < bench_limit) bench_limit = fr; }
		else if (sscanf(line, "%lu %x", &fr, &v) == 2 && bench_n < 200000) { bench_tr[bench_n].frame = fr; bench_tr[bench_n].pad = v; bench_n++; }
	}
	fclose(f);
	if (!bench_tr || !bench_n) { fprintf(stderr, "nzeus-retro: %s: no input in the trace\n", path); exit(3); }
	bench_replay = 1;
}

static void poll_buttons(void)
{
	struct input_event ev;
	int i;
	unsigned k;
	long t = now_ms();

	if (bench_replay) return;			/* the trace is the player */
	if (sel_tap_until && t >= sel_tap_until) { pad &= ~SELECT_BIT; sel_tap_until = 0; }
	for (i = 0; i < ndev; i++)
		while (read(devs[i].fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
			if (ev.type != EV_KEY || ev.value == 2) continue;
			if (ev.code == KEY_ESC) {
				if (ev.value == 1) { select_hold_start(&sel_hold, (uint32_t)now_ms()); sel_swallow = 0; continue; }
				if (sel_swallow) { sel_swallow = 0; continue; }
				if (sel_hold.active) {			/* a short press: down now, up a moment later */
					select_hold_cancel(&sel_hold);
					pad |= SELECT_BIT;
					sel_tap_until = now_ms() + 100;
					continue;
				}
			} else if (ev.value == 1 && sel_hold.active) {
				select_hold_cancel(&sel_hold);
				pad |= SELECT_BIT;
			}
			for (k = 0; k < sizeof keymap / sizeof *keymap; k++)
				if (keymap[k].key == ev.code) {
					if (ev.value) pad |= 1u << keymap[k].button;
					else pad &= ~(1u << keymap[k].button);
				}
			if (ev.value == 1 && ev.code == KEY_VOLUMEUP) volume_step(10);
			if (ev.value == 1 && ev.code == KEY_VOLUMEDOWN) volume_step(-10);
		}
	if (select_hold_due(&sel_hold, (uint32_t)now_ms(), MENU_HOLD_MS)) {
		select_hold_cancel(&sel_hold); sel_swallow = 1; menu_wanted = 1;
	}
	if ((pad & (1u << RETRO_DEVICE_ID_JOYPAD_SELECT)) && (pad & (1u << RETRO_DEVICE_ID_JOYPAD_START)))
		quit = 1;					/* SELECT + START */
}

/* ---------- the menu (hold SELECT 2 s) ----------
 * The game stands still while it is open (the core is not run). It is drawn
 * over the darkened picture, straight into the screen. */
enum { M_FPS, M_GE, M_PIC, M_VOL, M_SLOT, M_SAVE, M_LOAD, M_BACK, M_QUIT, M_COUNT };

/* ---------- save states ----------
 * SAVE_DIR/.states/EMULATOR/<rom file name>.st1 .. .st4: the core's whole state,
 * written from the menu. A state is only good for the same game and the same
 * core build, so a file of another size is refused rather than fed to the core. */
#define STATE_SLOTS 4
static char state_dir[2048], state_prefix[4096];
static char state_msg[48];			/* shown in the menu's bottom line until a key is pressed */
static int state_slot = 1;

static int state_supported(void) { return core_ser_size && core_ser && core_unser && core_ser_size() > 0; }

static void state_path(int slot, char *out, size_t n) { snprintf(out, n, "%s%d", state_prefix, slot); }

static int state_exists(int slot)
{
	char path[4112];
	struct stat st;

	state_path(slot, path, sizeof path);
	return state_prefix[0] && stat(path, &st) == 0 && st.st_size > 0;
}

static void state_save(void)
{
	char path[4112], tmp[4120];
	size_t n;
	void *buf;
	FILE *f;
	int ok;

	if (!state_supported()) { snprintf(state_msg, sizeof state_msg, "This core has no save states"); return; }
	if (!state_prefix[0] || state_make_dirs(save_dir, state_dir)) { snprintf(state_msg, sizeof state_msg, "Could not create state folder"); return; }
	n = core_ser_size();
	buf = malloc(n);
	if (!buf) { snprintf(state_msg, sizeof state_msg, "Not enough memory"); return; }
	if (!core_ser(buf, n)) { free(buf); snprintf(state_msg, sizeof state_msg, "The core could not save"); return; }
	state_path(state_slot, path, sizeof path);
	snprintf(tmp, sizeof tmp, "%s.tmp", path);
	f = fopen(tmp, "wb");
	ok = f && fwrite(buf, 1, n, f) == n;
	if (f) {
		fflush(f);
		fsync(fileno(f));
		ok = fclose(f) == 0 && ok;
	}
	if (ok) ok = rename(tmp, path) == 0;
	else unlink(tmp);
	free(buf);
	fprintf(stderr, "STATE save slot %d: %s (%lu bytes)\n", state_slot, ok ? "ok" : "failed", (unsigned long)n);
	if (ok) snprintf(state_msg, sizeof state_msg, "Saved to slot %d", state_slot);
	else snprintf(state_msg, sizeof state_msg, "Could not write the state");
}

/* 1 when the game now is the saved one */
static int state_load(void)
{
	char path[4112];
	size_t n;
	void *buf;
	long sz;
	FILE *f;
	int ok;

	if (!state_supported()) { snprintf(state_msg, sizeof state_msg, "This core has no save states"); return 0; }
	if (!state_prefix[0]) { snprintf(state_msg, sizeof state_msg, "State path is too long"); return 0; }
	state_path(state_slot, path, sizeof path);
	f = fopen(path, "rb");
	if (!f) { snprintf(state_msg, sizeof state_msg, "Slot %d is empty", state_slot); return 0; }
	fseek(f, 0, SEEK_END);
	sz = ftell(f);
	rewind(f);
	n = core_ser_size();
	if (sz != (long)n) { fclose(f); snprintf(state_msg, sizeof state_msg, "Slot %d does not fit this game", state_slot); return 0; }
	buf = malloc(n);
	ok = buf && fread(buf, 1, n, f) == n;
	fclose(f);
	if (ok) ok = core_unser(buf, n);
	free(buf);
	fprintf(stderr, "STATE load slot %d: %s\n", state_slot, ok ? "ok" : "refused");
	if (!ok) { snprintf(state_msg, sizeof state_msg, "The core refused the state"); return 0; }
	return 1;
}

static uint16_t *menu_back, *menu_buf;		/* the darkened picture behind the menu; the menu drawn over it */

static void menu_draw(int sel)
{
	static const char *const pics[] = { "fit", "whole", "full" };
	char vals[M_COUNT][16];
	GameMenuItem it[M_COUNT];
	int v = hw_get_volume(), pic = cfg_pic >= 0 ? cfg_pic : scale_mode, bx, by, bw, bh;

	snprintf(vals[M_FPS], 16, "%s", show_fps() ? "on" : "off");
	snprintf(vals[M_GE], 16, "%s", !hw_ge_ready() ? "n/a" : use_ge() ? "on" : "off");
	snprintf(vals[M_PIC], 16, "%s", pics[pic]);
	snprintf(vals[M_VOL], 16, "%d%%", v < 0 ? 0 : v);
	it[M_FPS] = (GameMenuItem){ "Show FPS", vals[M_FPS] };
	it[M_GE] = (GameMenuItem){ "GE scaling", vals[M_GE] };
	it[M_PIC] = (GameMenuItem){ "Picture", vals[M_PIC] };
	it[M_VOL] = (GameMenuItem){ "Volume", vals[M_VOL] };
	snprintf(vals[M_SLOT], 16, "%d: %s", state_slot, state_exists(state_slot) ? "used" : "empty");
	it[M_SLOT] = (GameMenuItem){ "State slot", vals[M_SLOT] };
	it[M_SAVE] = (GameMenuItem){ "Save state", NULL };
	it[M_LOAD] = (GameMenuItem){ "Load state", NULL };
	it[M_BACK] = (GameMenuItem){ "Back to game", NULL };
	it[M_QUIT] = (GameMenuItem){ "Save and quit", NULL };
	gameui_menu_box(M_COUNT, &bx, &by, &bw, &bh);
	gameui_copy_rect(menu_buf, menu_back, bx, by, bw, bh);	/* (in ordinary memory) */
	gameui_menu(menu_buf, "Game settings", it, M_COUNT, sel, state_msg[0] ? state_msg : "LEFT / RIGHT change     SELECT back");
	gameui_copy_rect(fb, menu_buf, bx, by, bw, bh);		/* only the menu's rectangle goes to the screen */
}

static void run_menu(void)
{
	int sel = M_BACK, open = 1, i;
	struct input_event ev;
	size_t bytes = (size_t)SCR_W * SCR_H * 2;

	if (!fb) return;
	hw_ge_wait();
	menu_back = malloc(bytes);
	menu_buf = malloc(bytes);
	if (!menu_back || !menu_buf) { free(menu_back); free(menu_buf); menu_back = menu_buf = NULL; return; }
	memcpy(menu_back, fb, bytes);			/* the picture, darkened in ordinary memory */
	gameui_dim(menu_back);
	memcpy(menu_buf, menu_back, bytes);
	memcpy(fb, menu_back, bytes);			/* (one pass over the screen) */
	menu_draw(sel);
	while (open && !quit) {
		int redraw = 0;

		for (i = 0; i < ndev; i++)
			while (read(devs[i].fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
				int step = 0;

				if (ev.type != EV_KEY || ev.value == 0) continue;
				if (ev.value == 2 && ev.code != KEY_UP && ev.code != KEY_DOWN &&
				    ev.code != KEY_LEFT && ev.code != KEY_RIGHT) continue;	/* (a held key repeats: only the arrows) */
				redraw = 1;
				state_msg[0] = 0;
				switch (ev.code) {
				case KEY_UP: sel = (sel + M_COUNT - 1) % M_COUNT; break;
				case KEY_DOWN: sel = (sel + 1) % M_COUNT; break;
				case KEY_LEFT: step = -1; break;
				case KEY_RIGHT: step = 1; break;
				case KEY_LEFTALT: case KEY_LEFTCTRL: case KEY_ENTER:
					if (ev.value != 1) break;
					if (sel == M_BACK) open = 0;
					else if (sel == M_QUIT) { open = 0; quit = 1; }
					else if (sel == M_SAVE) state_save();
					else if (sel == M_LOAD) { if (state_load()) open = 0; }
					else step = 1;
					break;
				case KEY_ESC: if (ev.value == 1) open = 0; break;
				case KEY_VOLUMEUP: if (ev.value == 1) volume_step(10); break;
				case KEY_VOLUMEDOWN: if (ev.value == 1) volume_step(-10); break;
				}
				if (!step) continue;
				switch (sel) {
				case M_FPS: cfg_fps = !show_fps(); break;
				case M_GE: if (hw_ge_ready()) cfg_ge = !use_ge(); break;
				case M_PIC: cfg_pic = ((cfg_pic >= 0 ? cfg_pic : scale_mode) + 3 + step) % 3; break;
				case M_VOL: volume_step(10 * step); break;
				case M_SLOT: state_slot = (state_slot - 1 + STATE_SLOTS + step) % STATE_SLOTS + 1; break;
				}
			}
		if (redraw) menu_draw(sel);
		usleep(16000);
	}
	osd_value = -1;					/* (the menu shows the volume itself) */
	free(menu_back);
	free(menu_buf);
	menu_back = menu_buf = NULL;
	cfg_save();
	pad = 0;
	select_hold_cancel(&sel_hold);
	sel_tap_until = 0;
	sel_swallow = 0;
	gw = 0;						/* the next picture redraws the whole screen, borders too */
}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	(void)index;
	if (port || device != RETRO_DEVICE_JOYPAD || id > 15) return 0;
	return ((bench_replay ? bench_pad : pad) >> id) & 1;
}

/* ---------- sound ---------- */
#define OUT_RATE 44100
static double in_rate = OUT_RATE;
/* The resampler runs in integers (8.24 fixed point): in Turbo mode the console has no FPU and
 * every float instruction traps into the kernel, which cost more than the whole PSG and FM sound. */
static unsigned rs_step = 1u << 24;	/* source frames per output frame; set from in_rate at start */
static int rs_same = 1;			/* the core already plays at OUT_RATE */
static unsigned rs_frac;
static int16_t last_l, last_r;

/* Write all of it to the card. The card's buffer being full is what paces the
 * player; give up after 60 ms (no card, or it stalled) so the picture goes on. */
static void pcm_flush(const int16_t *buf, size_t n)
{
	size_t done = 0;
	struct timespec t0, t1;

	if (bench_nolimit) return;			/* (the sound card's room is what paces the player) */
	clock_gettime(CLOCK_MONOTONIC, &t0);
	while (done < n) {
		size_t t = hw_pcm_write(buf + done * 2, n - done);

		done += t;
		if (done >= n) break;
		if (!t) usleep(1000);
		clock_gettime(CLOCK_MONOTONIC, &t1);
		if ((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000 > 60) break;
	}
}

/* linear resampler: the core's rate -> 44100 */
static size_t audio_batch_inner(const int16_t *in, size_t frames);

static size_t audio_batch(const int16_t *in, size_t frames)
{
	long long t0 = stats_on ? mono_ns() : 0;
	size_t r = audio_batch_inner(in, frames);

	if (stats_on) ns_audio += mono_ns() - t0;
	return r;
}

static size_t audio_batch_inner(const int16_t *in, size_t frames)
{
	static int16_t out[2048 * 2];
	size_t i, n = 0;

	if (rs_same) {
		pcm_flush(in, frames);
		return frames;
	}
	for (i = 0; i < frames; i++) {
		int16_t l = in[i * 2], r = in[i * 2 + 1];

		while (rs_frac < (1u << 24)) {		/* output points between the previous source frame and this one */
			int w = (int)(rs_frac >> 12);	/* 12 bits of weight: 16-bit sample * 4096 stays in an int */

			out[n * 2] = (int16_t)(last_l + (((l - last_l) * w) >> 12));
			out[n * 2 + 1] = (int16_t)(last_r + (((r - last_r) * w) >> 12));
			rs_frac += rs_step;
			if (++n == 2048) { pcm_flush(out, n); n = 0; }
		}
		rs_frac -= 1u << 24;
		last_l = l;
		last_r = r;
	}
	if (n) pcm_flush(out, n);
	return frames;
}

static void audio_sample(int16_t l, int16_t r)
{
	int16_t f[2] = { l, r };

	audio_batch(f, 1);
}

/* ---------- environment ---------- */
static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
	va_list ap;

	if (level < RETRO_LOG_WARN) return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

/* Core options we answer ourselves (everything else: "not set", so the core uses its own default).
 * Frameskip: the core skips drawing a frame when the sound buffer is about to run dry. */
static const struct { const char *key, *value; } options[] = {
	{ "genesis_plus_gx_frameskip", "auto" },
	{ "snes9x_2005_frameskip", "auto" },
};

static retro_audio_buffer_status_callback_t buffer_status_cb;

static bool environment(unsigned cmd, void *data)
{
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *var = data;
		unsigned i;
		const char *over = getenv("NZ_RETRO_OPTS");	/* "key=value;key=value": tests and settings */

		if (over && var && var->key) {
			static char found[128];
			size_t kl = strlen(var->key);
			const char *p = over;

			while (*p) {
				const char *end = strchr(p, ';');
				size_t n = end ? (size_t)(end - p) : strlen(p);

				if (n > kl + 1 && !strncmp(p, var->key, kl) && p[kl] == '=' && n - kl - 1 < sizeof found) {
					memcpy(found, p + kl + 1, n - kl - 1);
					found[n - kl - 1] = 0;
					var->value = found;
					return true;
				}
				p += n + (end != NULL);
			}
		}
		for (i = 0; i < sizeof options / sizeof *options; i++)
			if (var && var->key && !strcmp(var->key, options[i].key)) {
				var->value = options[i].value;
				return true;
			}
		return false;
	}
	case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
		buffer_status_cb = data ? ((struct retro_audio_buffer_status_callback *)data)->callback : NULL;
		return true;
	case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
		return true;			/* (the card's buffer is 93 ms already) */
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		pixfmt = *(enum retro_pixel_format *)data;
		return pixfmt == RETRO_PIXEL_FORMAT_RGB565 || pixfmt == RETRO_PIXEL_FORMAT_XRGB8888 ||
		       pixfmt == RETRO_PIXEL_FORMAT_0RGB1555;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool *)data = true;
		return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY: {		/* BIOS files: the Deck's BIOS folder */
		const char *bios = getenv("NZ_GAMES_BIOS");

		*(const char **)data = bios && *bios ? bios : save_dir;
		return true;
	}
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = save_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = log_cb;
		return true;
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
		*(unsigned *)data = 0;
		return true;
	case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
		return true;
	case RETRO_ENVIRONMENT_SET_GEOMETRY:
		set_aspect(((const struct retro_game_geometry *)data)->aspect_ratio);
		return true;
	default:
		return false;
	}
}

/* ---------- battery RAM ---------- */
static char srm_path[512];
static uint8_t *srm_shadow;			/* what is on disk now */

static void srm_load(void)
{
	size_t n = get_memory_size ? get_memory_size(RETRO_MEMORY_SAVE_RAM) : 0;
	void *mem = n ? get_memory_data(RETRO_MEMORY_SAVE_RAM) : NULL;
	FILE *f;

	if (!mem) return;
	srm_shadow = malloc(n);
	if (!srm_shadow) return;
	memcpy(srm_shadow, mem, n);
	f = fopen(srm_path, "rb");
	if (f) {
		size_t got = fread(mem, 1, n, f);

		fclose(f);
		memcpy(srm_shadow, mem, n);
		printf("save RAM loaded: %zu of %zu bytes from %s\n", got, n, srm_path);
	}
}

static void srm_save(int force)
{
	size_t n = get_memory_size ? get_memory_size(RETRO_MEMORY_SAVE_RAM) : 0;
	void *mem = n ? get_memory_data(RETRO_MEMORY_SAVE_RAM) : NULL;
	char tmp[540];
	FILE *f;

	if (!mem || !srm_shadow || (!force && !memcmp(mem, srm_shadow, n))) return;
	snprintf(tmp, sizeof tmp, "%s.tmp", srm_path);
	f = fopen(tmp, "wb");
	if (!f) { perror(tmp); return; }
	if (fwrite(mem, 1, n, f) != n || fflush(f) || fsync(fileno(f))) {
		perror(tmp);
		fclose(f);
		unlink(tmp);
		return;
	}
	fclose(f);
	if (rename(tmp, srm_path)) { perror(srm_path); return; }
	memcpy(srm_shadow, mem, n);
}

static void on_signal(int sig) { (void)sig; quit = 1; }

static void crashed(int sig)
{
	if (fb_fd >= 0) {
		set_depth(fb_fd, 32);
		if (standalone) ioctl(fb_fd, FBIOBLANK, FB_BLANK_POWERDOWN);
	}
	signal(sig, SIG_DFL);
	raise(sig);
}

#define SYM(var, name) do { *(void **)&(var) = dlsym(h, name); if (!(var)) { fprintf(stderr, "nzeus-retro: core has no %s\n", name); return 3; } } while (0)

int retro_main(int argc, char **argv)
{
	struct retro_game_info gi = { 0 };
	struct retro_system_av_info av;
	struct timespec next, now;
	const char *core, *rom, *base;
	long sz, period_ns;
	unsigned long last_save = 0, frame = 0;
	void *h, *data;
	FILE *f;
	int a = 1;

	while (a < argc && argv[a][0] == '-') {
		if (!strcmp(argv[a], "-s")) { standalone = 1; a++; }
		else if (!strcmp(argv[a], "-m") && a + 1 < argc) {
			scale_mode = !strcmp(argv[a + 1], "int") ? SCALE_INT : !strcmp(argv[a + 1], "full") ? SCALE_FULL : SCALE_FIT;
			a += 2;
		} else break;
	}
	if (argc - a < 2) { fputs("usage: nzeus-emulators --play [-s] [-m fit|int|full] CORE.so ROM [SAVE_DIR]\n", stderr); return 2; }
	core = argv[a];
	rom = argv[a + 1];
	if (argc - a > 2) save_dir = argv[a + 2];

	h = dlopen(core, RTLD_NOW | RTLD_LOCAL);
	if (!h) { fprintf(stderr, "nzeus-retro: %s\n", dlerror()); return 3; }
	SYM(core_init, "retro_init"); SYM(core_deinit, "retro_deinit"); SYM(core_run, "retro_run");
	SYM(set_environment, "retro_set_environment"); SYM(set_video, "retro_set_video_refresh");
	SYM(set_audio, "retro_set_audio_sample"); SYM(set_audio_batch, "retro_set_audio_sample_batch");
	SYM(set_poll, "retro_set_input_poll"); SYM(set_state, "retro_set_input_state");
	SYM(get_av_info, "retro_get_system_av_info"); SYM(load_game, "retro_load_game");
	SYM(unload_game, "retro_unload_game"); SYM(get_memory_data, "retro_get_memory_data");
	SYM(get_memory_size, "retro_get_memory_size");
	*(void **)&core_ser_size = dlsym(h, "retro_serialize_size");
	*(void **)&core_ser = dlsym(h, "retro_serialize");
	*(void **)&core_unser = dlsym(h, "retro_unserialize");

	f = fopen(rom, "rb");
	if (!f) { perror(rom); return 3; }
	fseek(f, 0, SEEK_END);
	sz = ftell(f);
	rewind(f);
	data = sz > 0 ? malloc(sz) : NULL;
	if (!data || fread(data, 1, sz, f) != (size_t)sz) { fprintf(stderr, "nzeus-retro: cannot read %s\n", rom); return 3; }
	fclose(f);

	base = strrchr(rom, '/');
	base = base ? base + 1 : rom;
	snprintf(srm_path, sizeof srm_path, "%s/%s.srm", save_dir, base);
	snprintf(cfg_path, sizeof cfg_path, "%s/%s.nzeus", save_dir, base);
	const char *state_id = getenv("NZ_EMULATOR_ID");
	if (!state_id || !*state_id || strspn(state_id, "abcdefghijklmnopqrstuvwxyz0123456789+.-") != strlen(state_id) ||
	    !strcmp(state_id, ".") || !strcmp(state_id, "..")) state_id = core;
	if (state_core_dir(state_dir, sizeof state_dir, save_dir, state_id) ||
	    snprintf(state_prefix, sizeof state_prefix, "%s/%s.st", state_dir, base) >= (int)sizeof state_prefix)
		state_prefix[0] = 0;
	{
		const char *env = getenv("NZ_GE");			/* the Deck's setting for all games */
		const char *fps_env = getenv("NZ_SHOW_FPS");
		ge_default = !env || atoi(env) != 0;
		fps_default = fps_env && atoi(fps_env) != 0;
	}
	cfg_load();

	set_environment(environment);
	core_init();
	set_video(video);
	set_audio(audio_sample);
	set_audio_batch(audio_batch);
	set_poll(poll_buttons);
	set_state(input_state);
	gi.path = rom;
	gi.data = data;
	gi.size = sz;
	if (!load_game(&gi)) { fputs("nzeus-retro: the core did not accept the game\n", stderr); return 3; }
	get_av_info(&av);
	set_aspect(av.geometry.aspect_ratio);
	in_rate = av.timing.sample_rate > 0 ? av.timing.sample_rate : OUT_RATE;
	rs_same = in_rate == OUT_RATE;
	rs_step = (unsigned)(in_rate / OUT_RATE * 16777216.0 + 0.5);
	period_ns = (long)(1e9 / (av.timing.fps > 1 ? av.timing.fps : 60.0));
	target_fps = av.timing.fps > 1 ? av.timing.fps : 60.0;
	srm_load();

	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGSEGV, crashed);
	signal(SIGBUS, crashed);
	signal(SIGABRT, crashed);
	if (open_screen()) { unload_game(); core_deinit(); return 3; }
	if (hw_ge_open(fb_fd, fb, fb_size)) fputs("nzeus-retro: no GE, the processor stretches\n", stderr);
	gameui_init();
	open_buttons();
	printf("RETRO %s %ux%u %.2f fps, %.0f Hz, buttons on %d device(s)\n", base, av.geometry.base_width,
	       av.geometry.base_height, av.timing.fps, in_rate, ndev);

	clock_gettime(CLOCK_MONOTONIC, &next);
	stats_on = access("/tmp/nzeus-retro-stats", F_OK) == 0;
	{
		const char *e;

		if ((e = getenv("NZ_BENCH_FRAMES")) && atol(e) > 0) bench_limit = (unsigned long)atol(e);
		bench_nolimit = (e = getenv("NZ_BENCH_NOLIMIT")) && atoi(e) != 0;
		if ((e = getenv("NZ_BENCH_REPLAY")) && *e) bench_load(e);
		else if ((e = getenv("NZ_BENCH_RECORD")) && *e) bench_rec = fopen(e, "w");
		bench_start_ns = mono_ns();
		if ((e = getenv("NZ_BENCH_PROF")) && *e) { prof_path = e; prof_start(); }
	}
	while (!quit) {
		long long t_core = stats_on ? mono_ns() : 0;

		if (buffer_status_cb) {			/* the core's frameskip wants to know how full the sound buffer is */
			int fill = hw_pcm_fill();

			buffer_status_cb(fill >= 0, fill >= 0 ? (unsigned)fill : 0, fill >= 0 && fill < 20);
		}
		if (menu_wanted) {
			menu_wanted = 0;
			run_menu();
			clock_gettime(CLOCK_MONOTONIC, &next);	/* (no catching up for the time in the menu) */
			if (quit) break;
		}
		{
			long long t_run = mono_ns();

			while (bench_replay && bench_i < bench_n && bench_tr[bench_i].frame <= frame) bench_pad = bench_tr[bench_i++].pad;
			struct rusage ru0, ru1;

			prof_frame = frame;
			if (prof_path) getrusage(RUSAGE_SELF, &ru0);
			core_run();
			if (prof_path && frame < 200000) {
				getrusage(RUSAGE_SELF, &ru1);
				prof_us[frame] = (uint32_t)((double)(mono_ns() - t_run) * 0.001);	/* (double: a 64-bit division does not link here) */
				prof_flt[frame] = (uint32_t)(ru1.ru_minflt - ru0.ru_minflt);
				prof_csw[frame] = (uint32_t)(ru1.ru_nvcsw - ru0.ru_nvcsw);
				prof_ics[frame] = (uint32_t)(ru1.ru_nivcsw - ru0.ru_nivcsw);
			}
			emu_busy_ns += mono_ns() - t_run;
			emu_frames++;
			bench_core_ns += mono_ns() - t_run;
			if (bench_rec && pad != bench_last) { fprintf(bench_rec, "%lu %x\n", frame, pad); bench_last = pad; }
		}
		if (stats_on) {
			static long long ns_core, ns_over, period_start;
			static unsigned long n, late;
			long long dur = mono_ns() - t_core;

			if (!period_start) period_start = t_core;
			ns_core += dur;
			n++;
			if (dur > period_ns) { late++; ns_over += dur - period_ns; }
			if (n == 300) {
				long long wall = mono_ns() - period_start;

				fprintf(stderr, "STATS %lu frames in %.2f s (%.1f fps): per frame run_total %.2f ms = video %.2f + sound %.2f + rest %.2f; "
					"frames over %.1f ms: %lu of %lu; pictures skipped: %lu\n", n, wall / 1e9, n * 1e9 / wall, ns_core / 1e6 / n,
					ns_video / 1e6 / n, ns_audio / 1e6 / n, (ns_core - ns_video - ns_audio) / 1e6 / n,
					period_ns / 1e6, late, n, skipped_total);
				skipped_total = 0;
				ns_core = ns_over = ns_video = ns_audio = 0;
				n = late = 0;
				period_start = mono_ns();
			}
		}
		frame++;
		if (bench_limit && frame >= bench_limit) quit = 1;
		if (osd_value >= 0 && now_ms() >= osd_until_ms) osd_expire();
		if (frame - last_save >= (unsigned long)(SRAM_SAVE_MS * av.timing.fps / 1000)) {
			srm_save(0);
			last_save = frame;
		}
		next.tv_nsec += period_ns;
		while (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
		clock_gettime(CLOCK_MONOTONIC, &now);
		{
			long long late_ns = (now.tv_sec - next.tv_sec) * 1000000000LL + (now.tv_nsec - next.tv_nsec);

			/* The sound card paces the loop (writing sound waits for room in its buffer), so being a few
			 * microseconds past the schedule is normal. Only a real slip, more than 3 ms, means "behind". */
			if (bench_nolimit) {
				behind = 0;
			} else if (late_ns > 3000000LL) {
				behind = 1;			/* late: next pictures are not written to the screen until we catch up */
				if (late_ns > 100000000LL) next = now;	/* more than 100 ms behind: give up catching up */
			} else {
				behind = 0;
				if (late_ns < 0) clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
			}
		}
	}
	srm_save(1);
	unload_game();
	core_deinit();
	close_screen();
	if (prof_path) prof_dump(frame);
	if (bench_rec) { fprintf(bench_rec, "end %lu\n", frame); fclose(bench_rec); }
	if (bench_rec || bench_replay || bench_nolimit || bench_limit) {
		struct timespec cpu;
		double wall = (mono_ns() - bench_start_ns) / 1e9;

		struct rusage ru;

		getrusage(RUSAGE_SELF, &ru);
		printf("RUSAGE user=%ld.%03ld sys=%ld.%03ld minflt=%ld majflt=%ld vcsw=%ld ivcsw=%ld\n", (long)ru.ru_utime.tv_sec, (long)ru.ru_utime.tv_usec / 1000,
		       (long)ru.ru_stime.tv_sec, (long)ru.ru_stime.tv_usec / 1000, ru.ru_minflt, ru.ru_majflt, ru.ru_nvcsw, ru.ru_nivcsw);
		clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu);
		printf("BENCH frames=%lu wall=%.2f fps=%.1f core=%.2fms/frame cpu=%.2f\n", frame, wall, frame / wall,
		       bench_core_ns / 1e6 / (frame ? frame : 1), cpu.tv_sec + cpu.tv_nsec / 1e9);
	}
	printf("RETRO_END frames=%lu\n", frame);
	return 0;
}
