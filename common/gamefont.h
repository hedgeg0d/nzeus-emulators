/* gamefont.h - anti-aliased Montserrat text for the game players (gamefont.c,
 * made by tools/make_game_font.py). Characters 32..126; each pixel is a 4-bit
 * coverage value (0 = none, 15 = full), two to a byte, rows run on. */
#ifndef NZEUS_GAMEFONT_H
#define NZEUS_GAMEFONT_H

typedef struct {
	unsigned short offset;		/* where its pixels start in the bitmap */
	unsigned char advance;		/* pen moves this far (pixels) */
	unsigned char w, h;		/* its box */
	signed char x, y;		/* the box's place: x from the pen, y from the baseline up */
} GameGlyph;

typedef struct {
	const unsigned char *bitmap;
	const GameGlyph *glyphs;	/* [95], characters 32..126 */
	int line_height, base_line;	/* base_line: from the bottom of the line */
} GameFont;

extern const GameFont gamefont_16, gamefont_22;

#endif
