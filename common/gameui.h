/* gameui.h - what the game players draw over a game: the menu (hold SELECT),
 * the FPS counter and the volume pop-up. In the colours of the Deck's theme,
 * with anti-aliased text (gamefont.c).
 *
 * Everything is drawn straight into a 640x480 RGB565 screen (pitch 640
 * pixels), over what is there. The theme comes in NZ_UI (the Games app sets
 * it from the Deck's theme, games.c); without it the Original theme is used. */
#ifndef NZEUS_GAMEUI_H
#define NZEUS_GAMEUI_H

#include <stdint.h>
#include "gamefont.h"

#define GAMEUI_W 640
#define GAMEUI_H 480

typedef struct {
	uint32_t bg, surface, surface_hi, border, accent, on_accent, text, muted;	/* 0xRRGGBB */
	int radius;
} GameTheme;

void gameui_init(void);				/* reads NZ_UI */
const GameTheme *gameui_theme(void);

/* "bg surface surface_hi border accent on_accent text muted radius", hex colours */
void gameui_theme_string(const GameTheme *t, char *out, unsigned n);

int gameui_text_width(const char *s, const GameFont *f);
/* y = the top of the text line */
void gameui_text(uint16_t *fb, int x, int y, const char *s, const GameFont *f, uint32_t rgb);
void gameui_text_clip(uint16_t *fb, int x, int y, const char *s, const GameFont *f, uint32_t rgb, int left, int right);
/* alpha 0..255 */
void gameui_round_rect(uint16_t *fb, int x, int y, int w, int h, int r, uint32_t rgb, int alpha);
void gameui_dim(uint16_t *fb);			/* darkens the whole screen (behind the menu) */

/* the counter in the top left corner, e.g. "FPS 60": plain pixel-font text, no box */
void gameui_fps(uint16_t *fb, const char *text);
/* the pop-up at the bottom: speaker, bar, percent */
void gameui_volume(uint16_t *fb, int percent);
/* the rectangles they cover (to restore the picture under them) */
void gameui_fps_box(const char *text, int *x, int *y, int *w, int *h);
void gameui_volume_box(int *x, int *y, int *w, int *h);

/* The battery (charge as the Deck shows it: bars or percent), its right edge at RIGHT, centred in
 * the band TOP .. TOP + H. Returns its left edge; draws nothing if the level is unknown. */
int gameui_battery(uint16_t *fb, int right, int top, int h);
void gameui_battery_refresh(void);
extern const char *gameui_batt_capacity, *gameui_batt_charger, *gameui_batt_levels, *gameui_batt_conf;	/* (the tests) */

typedef struct {
	const char *label;
	const char *value;		/* NULL: a button (Back, Quit), else shown as < value > */
} GameMenuItem;

void gameui_menu(uint16_t *fb, const char *title, const GameMenuItem *items, int n, int sel, const char *hint);
void gameui_menu_box(int n, int *x, int *y, int *w, int *h);	/* the rectangle the menu covers */

/* Draw into ordinary memory first, then put only the changed rectangle on the
 * screen: the screen memory is slow and is shown while it is written, so
 * drawing straight into it makes the drawing visible (flicker). */
void gameui_copy_rect(uint16_t *dst, const uint16_t *src, int x, int y, int w, int h);

/* The counter (fps_text, NULL = none) and the volume pop-up (volume < 0 = none)
 * for the next picture: drawn into the GE's overlay slots (hw_ge.h); fills ov,
 * returns how many. 0 when the GE is not there (then draw them with
 * gameui_overlays_direct after the picture). */
#include "hw_ge.h"
unsigned gameui_overlays_ge(const char *fps_text, int volume, HwGeOverlay *ov);
void gameui_overlays_direct(uint16_t *fb, const char *fps_text, int volume);

/* Without the GE, the same with no flicker: the player builds each screen row
 * in ordinary memory and hands it over (a full 640-pixel row) with gameui_row,
 * top to bottom. Rows under an overlay are held back and go onto the screen
 * together, with the overlay drawn over them; other rows go at once.
 * gameui_row_wanted: whether row y must be handed over even when the player
 * would leave it alone (a border row under an overlay). */
void gameui_rows_begin(const char *fps_text, int volume);
int gameui_row_wanted(int y);
void gameui_row(uint16_t *fb, const uint16_t *row, int y);

#endif
