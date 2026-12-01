/* hw_ge.h - the HiChip 2D engine (GE) stretches a picture onto the screen.
 *
 * For the game players, which draw the 640x480 screen in 16-bit RGB565: the
 * player writes the picture once at its own size into the unused upper half
 * of the screen memory (hw_ge_src), and the GE stretches it into a rectangle
 * of the visible screen. The processor no longer writes the full-size picture.
 *
 * Through the kernel driver /dev/hc16xx-ge when the kernel has it, otherwise
 * through /dev/mem (root). Everything here fails safe: when the GE cannot be
 * opened, hw_ge_ready() is 0 and the player draws the old way. */
#ifndef NZEUS_HW_GE_H
#define NZEUS_HW_GE_H

#include <stddef.h>
#include <stdint.h>

/* fb: the player's mapping of /dev/fb0 (16-bit, 640x480 visible), fb_size its length */
int hw_ge_open(int fb_fd, uint16_t *fb, size_t fb_size);	/* 0 = ready */
void hw_ge_close(void);
int hw_ge_ready(void);

/* where to write the source picture, and how many bytes fit there */
uint16_t *hw_ge_src(size_t *room);

/* the source picture's pixels: 0 = RGB565 (the default, set again by
 * hw_ge_open), 1 = the PS1's BGR555 (red in bits 0-4, the top bit ignored) */
void hw_ge_src_bgr555(int on);

/* With the kernel driver only: 1 MiB that the GE reads without a copy, for an
 * emulator's own video memory. Cached like ordinary memory, with `before` and
 * `after` bytes of ordinary memory around it (guards). NULL when there is none;
 * it stays for the life of the process. Can be called before hw_ge_open(). */
void *hw_ge_buffer(size_t before, size_t after);
/* write [offset, offset + size) of it back from the CPU caches: before the GE reads it */
void hw_ge_buffer_sync(size_t offset, size_t size);
/* Physical address of the picture buffer (0 before hw_ge_buffer): for the AVP drawing split */
uint32_t hw_ge_buffer_phys(void);
int hw_ge_use_buffer(void *va, uint32_t phys, size_t size);	/* 0 = ok */
/* the GE copies w x h PS1 pixels (BGR555, pitch in pixels) from the buffer at
 * offset into hw_ge_src() as RGB565, and this waits for it: a still picture,
 * for a stretch with hw_ge_src_bgr555(0). 0 = done */
int hw_ge_copy_from_buffer(size_t offset, unsigned w, unsigned h, unsigned pitch);
int hw_ge_copy_from_buffer_async(size_t offset, unsigned w, unsigned h, unsigned pitch);

/* wait until the GE has finished the last picture (it reads the source) */
void hw_ge_wait(void);
int hw_ge_idle(void);	/* the last kick finished (no wait); 0 also when it cannot tell */

/* stretch the w x h RGB565 picture at hw_ge_src() (pitch: pixels per row)
 * into the screen rectangle (dx, dy, dw, dh). Returns at once. */
void hw_ge_stretch(unsigned w, unsigned h, unsigned pitch, unsigned dx, unsigned dy, unsigned dw, unsigned dh);

/* Small pictures laid over the game picture (the FPS counter, the volume
 * pop-up): drawn by the player into a slot, and copied onto the screen by the
 * GE right after the game picture, in the same go - so the screen never shows
 * the picture without them. */
#define HW_GE_OVL_SLOTS 2
#define HW_GE_OVL_BYTES 0x6800			/* per slot: 13312 RGB565 or 6656 ARGB8888 pixels */
/* alpha = 0: an RGB565 picture, copied as it is; alpha = 1: ARGB8888 (0xAARRGGBB),
 * mixed over the game picture by its alpha (0 = not drawn). The picture is
 * stretched in bands so that an overlay near the top is laid right after the
 * band under it, not after the whole picture. */
typedef struct { unsigned slot, w, h, x, y, alpha; } HwGeOverlay;
void *hw_ge_overlay(unsigned slot);		/* where to draw it (pitch = its width) */
void hw_ge_stretch_with(unsigned w, unsigned h, unsigned pitch, unsigned dx, unsigned dy, unsigned dw, unsigned dh,
			const HwGeOverlay *ov, unsigned n);

#endif
