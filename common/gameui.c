/* gameui.c - what the game players draw over a game (see gameui.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "font8.h"
#include "gameui.h"

static GameTheme th = {			/* the Original theme (theme.c) */
	0x0E1016, 0x1E222A, 0x283040, 0x2C3442, 0x3CC878, 0x0E1016, 0xEBF0F5, 0x969FA8, 12,
};

void gameui_init(void)
{
	const char *s = getenv("NZ_UI");
	GameTheme t;

	if (s && sscanf(s, "%x %x %x %x %x %x %x %x %d", &t.bg, &t.surface, &t.surface_hi, &t.border,
			&t.accent, &t.on_accent, &t.text, &t.muted, &t.radius) == 9)
		th = t;
	if (th.radius < 0) th.radius = 0;
	if (th.radius > 16) th.radius = 16;
}

const GameTheme *gameui_theme(void) { return &th; }

void gameui_theme_string(const GameTheme *t, char *out, unsigned n)
{
	snprintf(out, n, "%06x %06x %06x %06x %06x %06x %06x %06x %d", t->bg & 0xffffff, t->surface & 0xffffff,
		 t->surface_hi & 0xffffff, t->border & 0xffffff, t->accent & 0xffffff, t->on_accent & 0xffffff,
		 t->text & 0xffffff, t->muted & 0xffffff, t->radius);
}

/* ---------- pixels ---------- */
static inline uint16_t to565(uint32_t c)
{
	return (uint16_t)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x1f));
}

/* mix rgb over the pixel, a = 0..255 */
static inline void blend(uint16_t *p, uint32_t rgb, int a)
{
	uint16_t d;
	int r, g, b;

	if (a <= 0) return;
	if (a >= 255) { *p = to565(rgb); return; }
	d = *p;
	r = ((d >> 11) & 31) << 3; g = ((d >> 5) & 63) << 2; b = (d & 31) << 3;
	r += (((int)(rgb >> 16 & 255) - r) * a) >> 8;
	g += (((int)(rgb >> 8 & 255) - g) * a) >> 8;
	b += (((int)(rgb & 255) - b) * a) >> 8;
	*p = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

/* ---------- text ---------- */
static const GameGlyph *glyph(const GameFont *f, char c)
{
	unsigned char u = (unsigned char)c;
	return &f->glyphs[(u < 32 || u > 126) ? 0 : u - 32];
}

int gameui_text_width(const char *s, const GameFont *f)
{
	int w = 0;
	for (; *s; s++) w += glyph(f, *s)->advance;
	return w;
}

void gameui_text_clip(uint16_t *fb, int x, int y, const char *s, const GameFont *f, uint32_t rgb, int left, int right)
{
	int baseline = y + f->line_height - f->base_line;

	for (; *s; s++) {
		const GameGlyph *g = glyph(f, *s);
		int top = baseline - g->h - g->y, i;

		for (i = 0; i < g->w * g->h; i++) {
			int a = (f->bitmap[g->offset + i / 2] >> ((i & 1) ? 0 : 4)) & 15;
			int px = x + g->x + i % g->w, py = top + i / g->w;

			if (a && px >= 0 && px < GAMEUI_W && px >= left && px < right && py >= 0 && py < GAMEUI_H)
				blend(fb + py * GAMEUI_W + px, rgb, a * 17);
		}
		x += g->advance;
	}
}

void gameui_text(uint16_t *fb, int x, int y, const char *s, const GameFont *f, uint32_t rgb)
{
	gameui_text_clip(fb, x, y, s, f, rgb, 0, GAMEUI_W);
}

/* ---------- shapes ---------- */
void gameui_round_rect(uint16_t *fb, int x, int y, int w, int h, int r, uint32_t rgb, int alpha)
{
	int yy, xx;

	if (r * 2 > h) r = h / 2;
	if (r * 2 > w) r = w / 2;
	for (yy = 0; yy < h; yy++) {
		int py = y + yy;
		/* the centre of the corner's circle, in quarter pixels (only near a corner) */
		int cy = yy < r ? r * 4 : yy >= h - r ? (h - r) * 4 : -1;

		if (py < 0 || py >= GAMEUI_H) continue;
		for (xx = 0; xx < w; xx++) {
			int px = x + xx, a = alpha;
			int cx = xx < r ? r * 4 : xx >= w - r ? (w - r) * 4 : -1;

			if (px < 0 || px >= GAMEUI_W) continue;
			if (cx >= 0 && cy >= 0) {		/* a corner: count the inside quarter-pixel samples */
				int in = 0, sx, sy;

				for (sy = 0; sy < 4; sy++)
					for (sx = 0; sx < 4; sx++) {
						int fx = xx * 4 + sx * 1 + 0 - cx, fy = yy * 4 + sy - cy;

						fx = fx * 2 + 1; fy = fy * 2 + 1;	/* (sample centres, in eighths) */
						if (fx * fx + fy * fy <= r * r * 64) in++;
					}
				a = alpha * in / 16;
			}
			blend(fb + py * GAMEUI_W + px, rgb, a);
		}
	}
}

void gameui_dim(uint16_t *fb)
{
	int i;
	for (i = 0; i < GAMEUI_W * GAMEUI_H; i++) fb[i] = (uint16_t)((fb[i] >> 2) & 0x39e7);	/* a quarter as bright */
}

/* ---------- the counter and the volume pop-up ---------- */
/* The counter: plain text in the terminal's pixel font (unscii 8 x 8, each
 * pixel 1 x 2), in the theme's accent colour with a dark outline so that it
 * reads over any picture. No box. */
#define HUD_X 6
#define HUD_Y 6
#define HUD_CW 8			/* a character: 8 x 16 */
#define HUD_CH 16
#define HUD_MAX 48			/* characters */
#define HUD_OUTLINE 0xC0000000u		/* black, 75 % */

void gameui_fps_box(const char *text, int *x, int *y, int *w, int *h)
{
	size_t n = strlen(text);

	if (n > HUD_MAX) n = HUD_MAX;
	*x = HUD_X; *y = HUD_Y; *w = (int)n * HUD_CW + 2; *h = HUD_CH + 2;
}

/* the counter as ARGB8888 (0 = nothing there), w x h from gameui_fps_box */
static void hud_argb(uint32_t *px, int w, int h, const char *text)
{
	uint32_t ink = 0xFF000000u | (th.accent & 0xffffff);
	int i, r, c, pass;

	memset(px, 0, (size_t)w * h * 4);
	for (pass = 0; pass < 2; pass++)		/* the outline first, the text over it */
		for (i = 0; text[i] && i < HUD_MAX; i++) {
			unsigned char ch = (unsigned char)text[i];
			const unsigned char *g = font8[(ch < 32 || ch > 127) ? 0 : ch - 32];

			for (r = 0; r < HUD_CH; r++)
				for (c = 0; c < HUD_CW; c++) {
					int x = 1 + i * HUD_CW + c, y = 1 + r, dx, dy;

					if (!(g[r / 2] & (0x80 >> c))) continue;
					if (pass) { px[y * w + x] = ink; continue; }
					for (dy = -1; dy <= 1; dy++)
						for (dx = -1; dx <= 1; dx++)
							if (px[(y + dy) * w + x + dx] == 0) px[(y + dy) * w + x + dx] = HUD_OUTLINE;
				}
		}
}

void gameui_fps(uint16_t *fb, const char *text)
{
	static uint32_t px[(HUD_MAX * HUD_CW + 2) * (HUD_CH + 2)];
	int x, y, w, h, r, c;

	gameui_fps_box(text, &x, &y, &w, &h);
	hud_argb(px, w, h, text);
	for (r = 0; r < h; r++)
		for (c = 0; c < w; c++) {
			uint32_t p = px[r * w + c];
			if (p >> 24) blend(&fb[(y + r) * GAMEUI_W + x + c], p & 0xffffff, (int)(p >> 24));
		}
}

#define VOL_W 280
#define VOL_H 44
#define VOL_X ((GAMEUI_W - VOL_W) / 2)
#define VOL_Y (GAMEUI_H - VOL_H - 24)

void gameui_volume_box(int *x, int *y, int *w, int *h) { *x = VOL_X; *y = VOL_Y; *w = VOL_W; *h = VOL_H; }

void gameui_volume(uint16_t *fb, int v)
{
	char num[8];
	int bar_x = VOL_X + 52, bar_w = 150, bar_y = VOL_Y + VOL_H / 2 - 3, sx = VOL_X + 18, cy = VOL_Y + VOL_H / 2;

	if (v < 0) v = 0;
	if (v > 100) v = 100;
	gameui_round_rect(fb, VOL_X, VOL_Y, VOL_W, VOL_H, VOL_H / 2, th.surface, 225);
	gameui_round_rect(fb, sx, cy - 5, 6, 10, 1, th.text, 255);			/* speaker */
	gameui_round_rect(fb, sx + 6, cy - 9, 5, 18, 1, th.text, 255);
	if (v > 0) gameui_round_rect(fb, sx + 15, cy - 5, 3, 10, 1, th.text, 255);
	if (v > 50) gameui_round_rect(fb, sx + 21, cy - 9, 3, 18, 1, th.text, 255);
	if (!v) gameui_round_rect(fb, sx + 14, cy - 1, 12, 3, 1, th.muted, 255);
	gameui_round_rect(fb, bar_x, bar_y, bar_w, 6, 3, th.surface_hi, 255);
	if (v) gameui_round_rect(fb, bar_x, bar_y, bar_w * v / 100 < 6 ? 6 : bar_w * v / 100, 6, 3, th.accent, 255);
	snprintf(num, sizeof num, "%d%%", v);
	gameui_text(fb, VOL_X + VOL_W - 18 - gameui_text_width(num, &gamefont_16),
		    VOL_Y + (VOL_H - gamefont_16.line_height) / 2, num, &gamefont_16, th.text);
}

/* ---------- the menu ---------- */
/* a small solid triangle pointing left (dir < 0) or right, centred on (cx, cy) */
static void arrow(uint16_t *fb, int cx, int cy, int dir, uint32_t rgb)
{
	int row, col, half = 8, len = 9;

	for (row = -half; row <= half; row++) {
		int n = len - (row < 0 ? -row : row) * len / half;

		for (col = 0; col < n; col++) {
			int px = dir < 0 ? cx - len / 2 + (len - n) + col : cx + len / 2 - (len - n) - col;
			int py = cy + row, edge = col == 0 || col == n - 1;

			if (px >= 0 && px < GAMEUI_W && py >= 0 && py < GAMEUI_H)
				blend(fb + py * GAMEUI_W + px, rgb, edge ? 150 : 255);
		}
	}
}

#define MENU_ROW_H 38
#define MENU_PAD 18
#define MENU_W 440
#define MENU_ROWS 7			/* rows on the screen at once: a longer menu scrolls */

static int menu_rows(int n) { return n < MENU_ROWS ? n : MENU_ROWS; }

/* a small up (dir < 0) or down (dir > 0) triangle, to show there is more above or below */
static void arrow_v(uint16_t *fb, int cx, int cy, int dir, uint32_t rgb)
{
	int row, col;

	for (row = 0; row < 7; row++) {
		int half = dir < 0 ? row : 6 - row;

		for (col = -half; col <= half; col++) {
			int px = cx + col, py = cy - 3 + row;

			if (px >= 0 && px < GAMEUI_W && py >= 0 && py < GAMEUI_H) blend(fb + py * GAMEUI_W + px, rgb, 255);
		}
	}
}

void gameui_menu_box(int n, int *x, int *y, int *w, int *h)
{
	*w = MENU_W;
	*h = MENU_PAD + gamefont_22.line_height + 14 + menu_rows(n) * MENU_ROW_H + 10 + gamefont_16.line_height + MENU_PAD;
	*x = (GAMEUI_W - *w) / 2 - 1;		/* (with the border) */
	*y = (GAMEUI_H - *h) / 2 - 1;
	*w += 2;
	*h += 2;
}

void gameui_copy_rect(uint16_t *dst, const uint16_t *src, int x, int y, int w, int h)
{
	int r;

	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > GAMEUI_W) w = GAMEUI_W - x;
	if (y + h > GAMEUI_H) h = GAMEUI_H - y;
	for (r = 0; r < h && w > 0; r++)
		memcpy(dst + (y + r) * GAMEUI_W + x, src + (y + r) * GAMEUI_W + x, (size_t)w * 2);
}

/* ---------------------------------------------------------------- battery */
/* The charge, for the top bar of the Games list and the in-game menu: Linux's capacity file
 * if the kernel has one, else the power driver's raw level on the stock scale (128 empty ..
 * 175 full), the same line as NZEUS Deck's hw_modern.c. Shown as the Deck shows it
 * (Settings > Appearance > Battery, NZ_BATT = auto / percent / bars from the Games app;
 * auto follows console.conf battery_display). Nothing when the level is unknown. */
const char *gameui_batt_capacity = "/sys/class/power_supply/battery/capacity";
const char *gameui_batt_charger = "/sys/class/power_supply/charger/online";
const char *gameui_batt_levels = "/sys/bus/platform/devices/188184d0.power/stock_levels";
const char *gameui_batt_conf = "/etc/nzeus/console.conf";

static int read_int(const char *path)
{
	FILE *f = fopen(path, "r");
	int v = -1;
	if (!f) return -1;
	if (fscanf(f, "%d", &v) != 1) v = -1;
	fclose(f);
	return v;
}

static int stock_level(const char *name)
{
	char text[128], key[32];
	const char *p;
	size_t k;
	FILE *f = fopen(gameui_batt_levels, "r");
	if (!f) return -1;
	if (!fgets(text, sizeof text, f)) text[0] = 0;
	fclose(f);
	snprintf(key, sizeof key, "%s=", name);
	k = strlen(key);
	for (p = text; *p; p++)
		if ((p == text || p[-1] == ' ') && !strncmp(p, key, k)) {
			int v;
			return sscanf(p + k, "%d", &v) == 1 ? v : -1;
		}
	return -1;
}

static int battery_read(int *charging)
{
	int pct = read_int(gameui_batt_capacity), raw, online = read_int(gameui_batt_charger);

	*charging = online >= 0 ? online == 1 : stock_level("charger") >= 64;
	if (pct >= 0 && pct <= 100) return pct;
	raw = stock_level("battery");
	if (raw < 100 || raw > 255) return -1;		/* never seen below ~128: a bad reading */
	return raw <= 128 ? 0 : raw >= 175 ? 100 : (raw - 128) * 100 / (175 - 128);
}

static int batt_pct = -1, batt_chg;
static time_t batt_at;
void gameui_battery_refresh(void) { batt_at = 0; }	/* read again at the next draw */

/* re-read at most every 10 s (the menus redraw on every key press) */
static int battery(int *charging)
{
	time_t now = time(NULL);

	if (!batt_at || now - batt_at >= 10 || now < batt_at) {
		batt_pct = battery_read(&batt_chg);
		batt_at = now;
	}
	*charging = batt_chg;
	return batt_pct;
}

static int battery_bars(void)
{
	const char *s = getenv("NZ_BATT");
	char line[160];
	FILE *f;
	int bars = 0;

	if (s && !strcmp(s, "percent")) return 0;
	if (s && !strcmp(s, "bars")) return 1;
	if (!(f = fopen(gameui_batt_conf, "r"))) return 0;
	while (fgets(line, sizeof line, f)) {
		char key[32] = "", val[32] = "";
		if (line[0] != '#' && sscanf(line, " %31[^ =] = %31s", key, val) == 2 && !strcmp(key, "battery_display"))
			bars = !strcmp(val, "bars");
	}
	fclose(f);
	return bars;
}

int gameui_battery(uint16_t *fb, int right, int top, int h)
{
	int chg, pct = battery(&chg), bw = 26, bh = 14, y, x, bars = battery_bars();
	uint32_t col;
	char txt[16];

	if (pct < 0) return right;
	if (bars) {
		x = right;
	} else {
		snprintf(txt, sizeof txt, "%d%%", pct);
		x = right - gameui_text_width(txt, &gamefont_16);
		gameui_text(fb, x, top + (h - gamefont_16.line_height) / 2, txt, &gamefont_16, th.muted);
		x -= 8;
	}
	x -= bw + 3;					/* the picture, then its nub */
	y = top + (h - bh) / 2;
	col = chg ? th.accent : pct <= 15 ? 0xe0463c : th.muted;
	gameui_round_rect(fb, x, y, bw, bh, th.radius ? 3 : 0, col, 255);
	gameui_round_rect(fb, x + bw, y + 4, 3, bh - 8, 0, col, 255);
	gameui_round_rect(fb, x + 2, y + 2, bw - 4, bh - 4, th.radius ? 2 : 0, th.surface, 255);
	if (bars) {					/* 4 bars, the Deck's levels (80 / 55 / 30 / 10 %) */
		int n = pct > 80 ? 4 : pct > 55 ? 3 : pct > 30 ? 2 : pct > 10 ? 1 : 0, i;
		for (i = 0; i < n; i++)
			gameui_round_rect(fb, x + 4 + i * 5, y + 4, 4, bh - 8, 0, col, 255);
	} else {
		int fillw = (bw - 8) * pct / 100;
		if (pct > 0 && fillw < 1) fillw = 1;
		gameui_round_rect(fb, x + 4, y + 4, fillw, bh - 8, 0, col, 255);
	}
	return x;
}

void gameui_menu(uint16_t *fb, const char *title, const GameMenuItem *items, int n, int sel, const char *hint)
{
	const GameFont *big = &gamefont_22, *small = &gamefont_16;
	int vis = menu_rows(n);
	int row_h = MENU_ROW_H, pad = MENU_PAD, w = MENU_W, h = pad + big->line_height + 14 + vis * row_h + 10 + small->line_height + pad;
	int x = (GAMEUI_W - w) / 2, y = (GAMEUI_H - h) / 2, i, ry, colw = 0;
	static int top;				/* the first row shown: follows the selection, stays put otherwise */

	if (sel < top) top = sel;
	if (sel >= top + vis) top = sel - vis + 1;
	if (top > n - vis) top = n - vis;
	if (top < 0) top = 0;

	for (i = 0; i < n; i++)				/* the value column: as wide as the widest value */
		if (items[i].value && gameui_text_width(items[i].value, big) > colw) colw = gameui_text_width(items[i].value, big);
	colw += 48;
	gameui_round_rect(fb, x - 1, y - 1, w + 2, h + 2, th.radius + 1, th.border, 255);
	gameui_round_rect(fb, x, y, w, h, th.radius, th.surface, 255);
	gameui_text(fb, x + pad, y + pad, title, big, th.accent);
	gameui_battery(fb, x + w - pad - 22, y + pad, big->line_height);	/* left of the "more above" arrow */
	ry = y + pad + big->line_height + 10;
	gameui_round_rect(fb, x + pad, ry, w - 2 * pad, 1, 0, th.border, 255);	/* a line under the title */
	ry += 4;
	for (i = top; i < top + vis; i++, ry += row_h) {
		int ty = ry + (row_h - big->line_height) / 2, cy = ry + row_h / 2;
		uint32_t fg = th.text, dim = th.muted;

		if (i == sel) {
			gameui_round_rect(fb, x + 8, ry + 2, w - 16, row_h - 4, th.radius > 2 ? th.radius - 2 : th.radius, th.accent, 255);
			fg = dim = th.on_accent;
		}
		gameui_text(fb, x + pad, ty, items[i].label, big, fg);
		if (items[i].value) {
			int right = x + w - pad, left = right - colw, vw = gameui_text_width(items[i].value, big);

			arrow(fb, left + 6, cy, -1, dim);
			arrow(fb, right - 6, cy, 1, dim);
			gameui_text(fb, left + (colw - vw) / 2, ty, items[i].value, big, fg);
		}
	}
	if (hint) gameui_text(fb, x + (w - gameui_text_width(hint, small)) / 2, ry + 8, hint, small, th.muted);
	if (top > 0) arrow_v(fb, x + w - pad - 4, y + pad + big->line_height / 2, -1, th.muted);		/* more above */
	if (top + vis < n) arrow_v(fb, x + w - pad - 4, ry + 8 + small->line_height / 2, 1, th.muted);	/* more below */
}

/* ---------- the counter and the pop-up as GE overlays ---------- */
static uint16_t *canvas;			/* ordinary memory, screen-sized: they are drawn here first */

static int to_slot(unsigned slot, int x, int y, int w, int h, HwGeOverlay *o)
{
	uint16_t *dst = hw_ge_overlay(slot);
	int r;

	if (!dst || w <= 0 || h <= 0 || w * h * 2 > HW_GE_OVL_BYTES) return 0;
	for (r = 0; r < h; r++) memcpy(dst + r * w, canvas + (y + r) * GAMEUI_W + x, (size_t)w * 2);
	o->slot = slot; o->x = (unsigned)x; o->y = (unsigned)y; o->w = (unsigned)w; o->h = (unsigned)h; o->alpha = 0;
	return 1;
}

static void canvas_clear(int x, int y, int w, int h)
{
	int r, c;
	uint16_t bg = to565(th.bg);

	for (r = 0; r < h; r++)
		for (c = 0; c < w; c++) canvas[(y + r) * GAMEUI_W + x + c] = bg;
}

unsigned gameui_overlays_ge(const char *fps_text, int volume, HwGeOverlay *ov)
{
	unsigned n = 0;
	int x, y, w, h;

	if (!hw_ge_ready()) return 0;
	if (fps_text && *fps_text) {			/* the counter: mixed over the picture by its alpha */
		static uint32_t px[(HUD_MAX * HUD_CW + 2) * (HUD_CH + 2)];
		uint32_t *dst = hw_ge_overlay(0);

		gameui_fps_box(fps_text, &x, &y, &w, &h);
		if (dst && w * h * 4 <= HW_GE_OVL_BYTES) {
			hud_argb(px, w, h, fps_text);	/* ordinary memory first: the slot is slow to read */
			memcpy(dst, px, (size_t)w * h * 4);
			ov[n++] = (HwGeOverlay){ 0, (unsigned)w, (unsigned)h, (unsigned)x, (unsigned)y, 1 };
		}
	}
	if (volume >= 0) {
		if (!canvas && !(canvas = malloc((size_t)GAMEUI_W * GAMEUI_H * 2))) return n;
		gameui_volume_box(&x, &y, &w, &h);
		canvas_clear(x, y, w, h);
		gameui_volume(canvas, volume);
		n += to_slot(1, x, y, w, h, &ov[n]);
	}
	return n;
}

/* ---------- the counter and the pop-up without the GE ---------- */
static struct { int y0, y1; } rows_box[2];
static int rows_n;
static const char *rows_fps;
static int rows_vol;

void gameui_rows_begin(const char *fps_text, int volume)
{
	int x, y, w, h;

	rows_n = 0;
	rows_fps = fps_text && *fps_text ? fps_text : NULL;
	rows_vol = volume;
	if (!canvas && !(canvas = malloc((size_t)GAMEUI_W * GAMEUI_H * 2))) { rows_fps = NULL; rows_vol = -1; return; }
	if (rows_fps) {
		gameui_fps_box(rows_fps, &x, &y, &w, &h);
		rows_box[rows_n].y0 = y; rows_box[rows_n++].y1 = y + h;
	}
	if (rows_vol >= 0) {
		gameui_volume_box(&x, &y, &w, &h);
		if (rows_n && y < rows_box[0].y1) { if (y + h > rows_box[0].y1) rows_box[0].y1 = y + h; }	/* they meet: one */
		else { rows_box[rows_n].y0 = y; rows_box[rows_n++].y1 = y + h; }
	}
}

int gameui_row_wanted(int y)
{
	int i;

	for (i = 0; i < rows_n; i++)
		if (y >= rows_box[i].y0 && y < rows_box[i].y1) return 1;
	return 0;
}

void gameui_row(uint16_t *fb, const uint16_t *row, int y)
{
	int i, r;

	for (i = 0; i < rows_n; i++) {
		if (y < rows_box[i].y0 || y >= rows_box[i].y1) continue;
		memcpy(canvas + y * GAMEUI_W, row, GAMEUI_W * 2);
		if (y == rows_box[i].y1 - 1) {		/* the last row: the overlays over them, then all onto the screen */
			int x0, y0, w0, h0;

			if (rows_fps) { gameui_fps_box(rows_fps, &x0, &y0, &w0, &h0); if (y0 >= rows_box[i].y0 && y0 < rows_box[i].y1) gameui_fps(canvas, rows_fps); }
			if (rows_vol >= 0) { gameui_volume_box(&x0, &y0, &w0, &h0); if (y0 >= rows_box[i].y0 && y0 < rows_box[i].y1) gameui_volume(canvas, rows_vol); }
			for (r = rows_box[i].y0; r < rows_box[i].y1; r++)
				memcpy(fb + r * GAMEUI_W, canvas + r * GAMEUI_W, GAMEUI_W * 2);
		}
		return;
	}
	memcpy(fb + y * GAMEUI_W, row, GAMEUI_W * 2);
}

void gameui_overlays_direct(uint16_t *fb, const char *fps_text, int volume)
{
	if (fps_text && *fps_text) gameui_fps(fb, fps_text);
	if (volume >= 0) gameui_volume(fb, volume);
}
