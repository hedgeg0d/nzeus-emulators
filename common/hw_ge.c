/* hw_ge.c - the HiChip 2D engine (GE) stretches a picture onto the screen (see hw_ge.h).
 *
 * What is known (checked on the console, 2026-11-27):
 *   registers   0x18806000, 0x2000 bytes; 0x00 control, 0x04 start (bits 1:0 = 2),
 *               0x08 status (top bit = busy), 0x10 queue read pointer, 0x14 address
 *               of the last queue word, 0xac version (0x02050100 here)
 *   clock       0x18800064 bit 4, set = stopped (off after boot)
 *   reset       0x18800080 bit 4, a pulse (the stock kernel holds it 100 us)
 *   formats     6 = RGB565, 5 = ARGB1555, 1 = ARGB8888 (in the pitch words);
 *               4 = RGB555, and 4 with bit 17 set = BGR555 (red in the low bits,
 *               the top bit ignored: the PS1's own pixels; libge's table, checked
 *               on the console 2026-11-27, exact at 1:1)
 *   blending    word 15 of a node: 0x4000 = copy, 0x8056 = mix by the source's
 *               alpha (source factor 5 = its alpha, destination 6 = 1 - it;
 *               libge's DSBLIT_BLEND_ALPHACHANNEL, checked on the console)
 * The command words were taken from the vendor libge.so (H.OS), run under qemu
 * against a fake /dev/ge, and checked against what the engine draws. The
 * stretch filters between pixels: format 6 must be used for RGB565 (format 5
 * mixes the colour bits and leaves green specks). Never send an unknown format
 * code: format 7 left the engine in a state only a power cycle cleared.
 *
 * With the kernel driver (/dev/hc16xx-ge, ports/r36s-hichip/ge) the queue is the
 * driver's, started and waited for by ioctl (the wait sleeps until the GE's
 * interrupt), and the driver's picture buffer can hold an emulator's own video
 * memory (hw_ge_buffer). Without it, the registers are reached through
 * /dev/mem as before. */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <string.h>
#include <sys/cachectl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "hw_ge.h"
#include "hc16xx-ge.h"		/* the driver's interface (a copy of NZEUS Deck's ports/r36s-hichip/ge/hc16xx-ge.h) */

#define SCR_W 640
#define SCR_H 480
#define GE_PHYS		0x18806000u
#define SYS_PHYS	0x18800000u
#define SYS_CLK_GATE1	0x64
#define SYS_RESET1	0x80
#define GE_CTL		0x00
#define GE_KICK		0x04
#define GE_STATUS	0x08
#define GE_Q_PTR	0x10
#define GE_Q_END	0x14
#define FMT_RGB565	6u
#define FMT_ARGB8888	1u
#define FMT_BGR555	0x24u		/* format 4, and bit 5 of the field (bit 17 of the word): red and blue swapped */
#define BLEND_COPY	0x00004000u
#define BLEND_ALPHA	0x00008056u

static volatile uint32_t *ge, *sysc;	/* /dev/mem: the registers */
static int drv = -1;			/* or the driver */
static uint32_t *drv_q;			/* its queue (uncached) */
static size_t drv_q_size;
static uint32_t drv_kicks;		/* our HC16XX_GE_KICKs: done when HC16XX_GE_DONE_OFFSET says so */
static uint8_t *buf;			/* its picture buffer, mapped (hw_ge_buffer) */
static uint32_t buf_phys;
static size_t buf_size = HC16XX_GE_BUF_SIZE;
static int buf_ext;		/* picture buffer given by hw_ge_use_buffer, not the driver's */
static int ready;
static uint16_t *fbm;
static uint32_t fb_phys, src_off, band_off, ovl_off, q_off, q_end, gate_saved;
static uint32_t slot_off;		/* hw_ge_src_at: where in the source room the picture is */

/* The rows of the screen under an overlay (the counter, the volume pop-up) are
 * put together off the screen first - the picture's part, the overlay over it -
 * and then copied onto the screen at once: the screen is not in step with the
 * engine, and would otherwise sometimes show those rows without the overlay. */
#define BANDS 2
#define BAND_MAX 64			/* rows; 64 leaves >= 384 KiB in ge_room for 368x480 PS1 frames */
#define BAND_BYTES (SCR_W * BAND_MAX * 2)
static int busy;
static unsigned src_fmt = FMT_RGB565;	/* of the picture at hw_ge_src() */

#define RD(b, o)	((b)[(o) / 4])
#define WR(b, o, v)	((b)[(o) / 4] = (v))

static long long mono_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* the kernel driver, when there is one: 0 = open */
static int open_driver(void)
{
	struct hc16xx_ge_info info;
	void *p;

	if (drv >= 0) return 0;
	if ((drv = open("/dev/hc16xx-ge", O_RDWR | O_CLOEXEC)) < 0) return -1;
	if (ioctl(drv, HC16XX_GE_GET_INFO, &info) == 0 &&
	    (p = mmap(NULL, info.queue_size, PROT_READ | PROT_WRITE, MAP_SHARED, drv, 0)) != MAP_FAILED) {
		drv_q = p;
		drv_q_size = info.queue_size;
		/* (the driver counts finished queues from its start, not ours) */
		drv_kicks = *(volatile uint32_t *)((uint8_t *)drv_q + HC16XX_GE_DONE_OFFSET);
		return 0;
	}
	close(drv);
	drv = -1;
	return -1;
}

void *hw_ge_buffer(size_t before, size_t after)
{
	struct hc16xx_ge_buffer b;
	uint8_t *area, *at;
	size_t size = before + 0x10000 + HC16XX_GE_BUF_SIZE + after;	/* (64 KiB to align it) */

	if (buf) return buf;
	if (open_driver() || ioctl(drv, HC16XX_GE_BUFFER, &b)) return NULL;
	area = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (area == MAP_FAILED) return NULL;
	/* at a 64 KiB boundary, as the driver's mapping offset: the cache's page colours must match */
	at = (uint8_t *)(((uintptr_t)area + before + 0xffff) & ~(uintptr_t)0xffff);
	if (mmap(at, HC16XX_GE_BUF_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, drv, HC16XX_GE_BUF_OFFSET) == MAP_FAILED) {
		munmap(area, size);
		return NULL;
	}
	buf = at;
	buf_phys = b.phys;
	return buf;
}

/* Use the caller's physically contiguous memory as the picture buffer (cached view + physical
 * address), e.g. a VRAM the AVP also draws into. The GE reads it by physical address. */
int hw_ge_use_buffer(void *va, uint32_t phys, size_t size)
{
	if (buf || !va || !phys || open_driver()) return -1;
	buf = va;
	buf_phys = phys;
	buf_size = size;
	buf_ext = 1;
	return 0;
}

uint32_t hw_ge_buffer_phys(void)
{
	return buf ? buf_phys : 0;
}

void hw_ge_buffer_sync(size_t offset, size_t size)
{
	struct hc16xx_ge_sync s = { (uint32_t)offset, (uint32_t)size };

	if (buf_ext) {			/* our own memory: write the lines back ourselves */
		if (size) cacheflush((uint8_t *)buf + offset, size, DCACHE);
		return;
	}
	if (buf && ioctl(drv, HC16XX_GE_SYNC, &s)) fprintf(stderr, "GE sync: %s\n", strerror(errno));
}

static void kick_drv(const uint32_t *cmd, unsigned len);

/* A still copy of the picture: the GE copies it 1:1 out of the buffer into
 * hw_ge_src() as RGB565, and this waits for that. The emulator goes on
 * drawing into its video memory right away, and a stretch straight out of it
 * (about 4 ms for 512x240) would show half-drawn frames. */
static int copy_from_buffer(size_t offset, unsigned w, unsigned h, unsigned pitch, int wait);

int hw_ge_copy_from_buffer(size_t offset, unsigned w, unsigned h, unsigned pitch)
{
	return copy_from_buffer(offset, w, h, pitch, 1);
}

/* The same copy, started and not waited for: the caller must hw_ge_wait() before the buffer's
 * pixels change and before hw_ge_src() is read (a stretch kicked after hw_ge_wait() is fine). */
int hw_ge_copy_from_buffer_async(size_t offset, unsigned w, unsigned h, unsigned pitch)
{
	return copy_from_buffer(offset, w, h, pitch, 0);
}

static int copy_from_buffer(size_t offset, unsigned w, unsigned h, unsigned pitch, int wait)
{
	uint32_t d = fb_phys + src_off + slot_off, s = buf_phys + (uint32_t)offset;

	if (!ready || drv < 0 || !buf || !w || !h || w > 0xfff || h > 0xfff || pitch > 0xfff ||
	    offset + ((size_t)(h - 1) * pitch + w) * 2 > buf_size || slot_off + (size_t)w * h * 2 > band_off - src_off)
		return -1;
	{
		const uint32_t cmd[] = {
			0x8100c002, 0x80020000, d, 0x02000307, 1, 0x10100000, 0x1002, 0x10100000, 0x1002, 0, 0x00010002, 0,
			0x0206870f, 0x00a03009, d, (FMT_RGB565 << 12) | w, d, (FMT_RGB565 << 12) | w,
			s, 0x40000000u | (FMT_BGR555 << 12) | pitch,
			0, (h << 16) | w, 0, 0, (h << 16) | w, BLEND_COPY, 0, 0x80,
			0x10000, 0, w << 15, 0, 0x10000, h << 15,	/* 1:1 */
		};

		hw_ge_wait();				/* the last stretch may still read hw_ge_src() */
		kick_drv(cmd, sizeof cmd / 4);
	}
	if (wait) hw_ge_wait();
	return 0;
}

int hw_ge_open(int fb_fd, uint16_t *fb, size_t fb_size)
{
	struct fb_fix_screeninfo fix;
	void *g, *sp;
	int mem;

	if (ready) return 0;
	if (fb_fd < 0 || !fb || ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix)) return -1;
	if (fb_size < (size_t)SCR_W * SCR_H * 2 + 0x1000 + HW_GE_OVL_SLOTS * HW_GE_OVL_BYTES + BANDS * BAND_BYTES + 0x40000) return -1;	/* no room above the 16-bit screen */
	fbm = fb;
	fb_phys = (uint32_t)fix.smem_start;
	src_off = SCR_W * SCR_H * 2;
	slot_off = 0;
	q_off = (uint32_t)fb_size - 0x1000;
	ovl_off = q_off - HW_GE_OVL_SLOTS * HW_GE_OVL_BYTES;
	band_off = ovl_off - BANDS * BAND_BYTES;
	busy = 0;
	src_fmt = FMT_RGB565;
	if (drv >= 0 || open_driver() == 0) {
		ready = 1;
		fprintf(stderr, "GE ready (driver), screen at %#x\n", fb_phys);
		return 0;
	}
	if ((mem = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC)) < 0) return -1;
	g = mmap(NULL, 0x2000, PROT_READ | PROT_WRITE, MAP_SHARED, mem, GE_PHYS);
	sp = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, mem, SYS_PHYS);
	close(mem);
	if (g == MAP_FAILED || sp == MAP_FAILED) {
		if (g != MAP_FAILED) munmap(g, 0x2000);
		if (sp != MAP_FAILED) munmap(sp, 0x1000);
		return -1;
	}
	ge = g;
	sysc = sp;
	gate_saved = RD(sysc, SYS_CLK_GATE1) & (1u << 4);
	WR(sysc, SYS_CLK_GATE1, RD(sysc, SYS_CLK_GATE1) & ~(1u << 4));	/* clock on */
	WR(sysc, SYS_RESET1, RD(sysc, SYS_RESET1) | (1u << 4));		/* reset pulse */
	usleep(1000);
	WR(sysc, SYS_RESET1, RD(sysc, SYS_RESET1) & ~(1u << 4));
	usleep(1000);
	WR(ge, 0xf0, 0);
	WR(ge, GE_CTL, RD(ge, GE_CTL) | 0x20000);
	WR(ge, GE_CTL, RD(ge, GE_CTL) | 0x80000000u);
	ready = 1;
	fprintf(stderr, "GE %08x ready (/dev/mem), screen at %#x\n", RD(ge, 0xac), fb_phys);
	return 0;
}

int hw_ge_ready(void) { return ready; }

void hw_ge_src_bgr555(int on) { src_fmt = on ? FMT_BGR555 : FMT_RGB565; }

int hw_ge_src_at(size_t offset)
{
	if (!ready || offset > band_off - src_off || (offset & 63)) return -1;
	slot_off = (uint32_t)offset;
	return 0;
}

uint16_t *hw_ge_src(size_t *room)
{
	if (room) *room = ready ? band_off - src_off : 0;
	return ready ? fbm + src_off / 2 : NULL;
}

void hw_ge_wait(void)
{
	long long t0;

	if (!ready || !busy) return;
	if (drv >= 0 && hw_ge_present_ok()) {	/* our own queue only, not a picture the driver started */
		volatile uint32_t *done = (volatile uint32_t *)((uint8_t *)drv_q + HC16XX_GE_DONE_OFFSET);

		t0 = mono_ns();
		while (*done != drv_kicks && mono_ns() - t0 < 50000000LL)
			usleep(50);
		if (*done == drv_kicks) { busy = 0; return; }
	}
	if (drv >= 0) {
		if (ioctl(drv, HC16XX_GE_WAIT)) fprintf(stderr, "GE wait: %s\n", strerror(errno));
		busy = 0;
		return;
	}
	t0 = mono_ns();
	while (RD(ge, GE_Q_PTR) != q_end + 4 || (RD(ge, GE_STATUS) & 0x80000000u))
		if (mono_ns() - t0 > 50000000LL) {
			fprintf(stderr, "GE timeout ptr=%08x st=%08x\n", RD(ge, GE_Q_PTR), RD(ge, GE_STATUS));
			break;
		}
	busy = 0;
}

/* The last kick finished? No waiting, no system call: with the driver the registers are read
 * through a read-only /dev/mem view (0 when that view is not there: then only hw_ge_wait tells). */
int hw_ge_idle(void)
{
	static volatile uint32_t *rg;
	static int tried;

	if (!ready || !busy) return 1;
	if (drv >= 0 && hw_ge_present_ok())	/* the driver counts our finished queues */
		return *(volatile uint32_t *)((uint8_t *)drv_q + HC16XX_GE_DONE_OFFSET) == drv_kicks;
	if (!rg && drv < 0) rg = ge;
	if (!rg && !tried) {
		int mem = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
		void *g = mem < 0 ? MAP_FAILED : mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, mem, GE_PHYS);
		tried = 1;
		if (mem >= 0) close(mem);
		if (g != MAP_FAILED) rg = g;
	}
	if (!rg) return 0;
	return !(RD(rg, GE_STATUS) & 0x80000000u) && RD(rg, GE_Q_PTR) == RD(rg, GE_Q_END) + 4;
}

void hw_ge_close(void)
{
	if (!ready) return;
	hw_ge_wait();
	ready = 0;
	fbm = NULL;
	if (drv >= 0) {
		if (buf) return;	/* the buffer still holds someone's memory: the driver stays open */
		munmap(drv_q, drv_q_size);
		close(drv);
		drv = -1;
		return;
	}
	if (gate_saved) WR(sysc, SYS_CLK_GATE1, RD(sysc, SYS_CLK_GATE1) | gate_saved);	/* as it was */
	munmap((void *)ge, 0x2000);
	munmap((void *)sysc, 0x1000);
	ge = sysc = NULL;
}

void *hw_ge_overlay(unsigned slot)
{
	return ready && slot < HW_GE_OVL_SLOTS ? (uint8_t *)fbm + ovl_off + slot * HW_GE_OVL_BYTES : NULL;
}

/* one stretch command: source (w x h, pitch in pixels, format sfmt) at src -> the rectangle
 * of a 640-pixel-wide RGB565 picture at base (the screen or the band) */
static unsigned node(uint32_t *c, uint32_t base, uint32_t src, unsigned sfmt, uint32_t blend, unsigned w, unsigned h,
		     unsigned pitch, unsigned dx, unsigned dy, unsigned dw, unsigned dh)
{
	uint32_t dst = base + (dy * SCR_W + dx) * 2;
	const uint32_t n[] = {
		0x0206870f, 0x00a03009,
		dst, (FMT_RGB565 << 12) | SCR_W,		/* destination: address, format | pitch */
		dst, (FMT_RGB565 << 12) | SCR_W,
		src, 0x40000000u | (sfmt << 12) | pitch,	/* source */
		0, (dh << 16) | dw,				/* destination size */
		0, 0, (h << 16) | w,				/* source size */
		blend, 0, 0x00000080,
		(w << 16) / dw, 0, w << 15,			/* horizontal step (16.16) and centre */
		0, (h << 16) / dh, h << 15,			/* vertical */
	};
	memcpy(c, n, sizeof n);
	return sizeof n / 4;
}

/* the overlay as a node over the picture at base (0 when it does not fit) */
static unsigned overlay_node(uint32_t *c, uint32_t base, const HwGeOverlay *o)
{
	unsigned bpp = o->alpha ? 4 : 2;

	if (o->slot >= HW_GE_OVL_SLOTS || !o->w || !o->h || o->w * o->h * bpp > HW_GE_OVL_BYTES ||
	    o->x + o->w > SCR_W || o->y + o->h > SCR_H) return 0;
	return node(c, base, fb_phys + ovl_off + o->slot * HW_GE_OVL_BYTES, o->alpha ? FMT_ARGB8888 : FMT_RGB565,
		    o->alpha ? BLEND_ALPHA : BLEND_COPY, o->w, o->h, o->w, o->x, o->y, o->w, o->h);
}

/* A band: screen rows [y0, y1); its picture part is the picture's rows [q0, q1)
 * (relative to dy), chosen so that q * h / dh is whole at both ends: the part is
 * then the same stretch over whole source rows. mask: its overlays. */
typedef struct { unsigned y0, y1, q0, q1, mask; } Band;

static int make_band(Band *b, unsigned y0, unsigned y1, unsigned h, unsigned dy, unsigned dh)
{
	unsigned q0, q1;

	if (y1 <= dy || y0 >= dy + dh) {		/* all in the border */
		b->q0 = b->q1 = y1 <= dy ? 0 : dh;
	} else {
		q0 = y0 > dy ? y0 - dy : 0;
		while (q0 && q0 * h % dh) q0--;
		q1 = y1 < dy + dh ? y1 - dy : dh;
		while (q1 < dh && q1 * h % dh) q1++;
		b->q0 = q0; b->q1 = q1;
		if (y0 > dy + q0) y0 = dy + q0;
		if (y1 < dy + q1) y1 = dy + q1;
	}
	b->y0 = y0; b->y1 = y1;
	return y1 - y0 <= BAND_MAX;
}

/* one part of the picture, its rows [qa, qb), at base (screen coordinates) */
static unsigned picture_part(uint32_t *c, uint32_t base, unsigned w, unsigned h, unsigned pitch,
			     unsigned dx, unsigned dy, unsigned dw, unsigned dh, unsigned qa, unsigned qb)
{
	unsigned sa = qa * h / dh, sb = qb * h / dh;

	if (qb <= qa || sb <= sa) return 0;
	return node(c, base, fb_phys + src_off + slot_off + sa * pitch * 2, src_fmt, BLEND_COPY, w, sb - sa, pitch,
		    dx, dy + qa, dw, qb - qa);
}

/* the band's parts outside the picture (the borders) to black: an overlay
 * would otherwise be mixed over what it left there last time */
static void band_borders(unsigned k, const Band *b, unsigned dx, unsigned dy, unsigned dw, unsigned dh)
{
	volatile uint16_t *p = (volatile uint16_t *)((uint8_t *)fbm + band_off + k * BAND_BYTES);
	unsigned y, x;

	for (y = b->y0; y < b->y1; y++)
		for (x = 0; x < SCR_W; x++)
			if (y < dy || y >= dy + dh || x < dx || x >= dx + dw) p[(y - b->y0) * SCR_W + x] = 0;
}

#define STRETCH_WORDS (16 + 22 * (3 + 3 * BANDS + HW_GE_OVL_SLOTS))

/* The words of a stretch (see hw_ge_stretch_with) into cmd: their number, 0 = nothing to do.
 * The borders of the bands are drawn here when wait_first: after the engine is free. */
static unsigned build_stretch(uint32_t *cmd, unsigned w, unsigned h, unsigned pitch, unsigned dx, unsigned dy,
			      unsigned dw, unsigned dh, const HwGeOverlay *ov, unsigned n, int wait_first)
{
	Band band[BANDS];
	unsigned len = 0, i, k, nb = 0, cur = 0, order[HW_GE_OVL_SLOTS], plain = 0;

	if (!ready || !w || !h || !dw || !dh || w > 0xfff || h > 0xfff || pitch > 0xfff) return 0;
	if (dx + dw > SCR_W || dy + dh > SCR_H) return 0;
	if (n > HW_GE_OVL_SLOTS) n = HW_GE_OVL_SLOTS;
	{
		const uint32_t pre[] = {
			0x8100c002, 0x80020000, fb_phys + (dy * SCR_W + dx) * 2,
			0x02000307, 0x00000001, 0x10100000, 0x00001002, 0x10100000, 0x00001002, 0, 0x00010002, 0,
		};
		memcpy(cmd, pre, sizeof pre);
		len = sizeof pre / 4;
	}
	/* the bands, top to bottom: one per overlay, joined when they meet */
	for (i = 0; i < n; i++) order[i] = i;
	if (n == 2 && ov[1].y < ov[0].y) { order[0] = 1; order[1] = 0; }
	for (i = 0; i < n; i++) {
		const HwGeOverlay *o = &ov[order[i]];
		Band b;

		if (o->y + o->h > SCR_H || !make_band(&b, o->y, o->y + o->h, h, dy, dh)) { plain |= 1u << order[i]; continue; }
		b.mask = 1u << order[i];
		if (nb && b.y0 < band[nb - 1].y1) {	/* meets the band above: one band for both */
			Band m;

			if (make_band(&m, band[nb - 1].y0, b.y1, h, dy, dh)) { m.mask = band[nb - 1].mask | b.mask; band[nb - 1] = m; }
			else plain |= b.mask;
			continue;
		}
		band[nb++] = b;
	}
	for (k = 0; k < nb; k++) {
		const Band *b = &band[k];
		uint32_t at = fb_phys + band_off + k * BAND_BYTES, base = at - b->y0 * SCR_W * 2;	/* screen coordinates */

		len += picture_part(cmd + len, fb_phys, w, h, pitch, dx, dy, dw, dh, cur, b->q0);	/* the picture above it */
		len += picture_part(cmd + len, base, w, h, pitch, dx, dy, dw, dh, b->q0, b->q1);	/* its part, off the screen */
		for (i = 0; i < n; i++)
			if (b->mask & (1u << i)) len += overlay_node(cmd + len, base, &ov[i]);
		len += node(cmd + len, fb_phys, at, FMT_RGB565, BLEND_COPY, SCR_W, b->y1 - b->y0, SCR_W,	/* onto the screen */
			    0, b->y0, SCR_W, b->y1 - b->y0);
		if (b->q1 > cur) cur = b->q1;
	}
	len += picture_part(cmd + len, fb_phys, w, h, pitch, dx, dy, dw, dh, cur, dh);	/* the rest of the picture */
	for (i = 0; i < n; i++)
		if (plain & (1u << i)) len += overlay_node(cmd + len, fb_phys, &ov[i]);	/* no band: after the picture */
	if (wait_first) hw_ge_wait();
	for (k = 0; k < nb; k++)
		if (dx || dy || dw < SCR_W || dh < SCR_H) band_borders(k, &band[k], dx, dy, dw, dh);
	return len;
}

void hw_ge_stretch_with(unsigned w, unsigned h, unsigned pitch, unsigned dx, unsigned dy, unsigned dw, unsigned dh,
			const HwGeOverlay *ov, unsigned n)
{
	uint32_t cmd[STRETCH_WORDS], q;
	unsigned len = build_stretch(cmd, w, h, pitch, dx, dy, dw, dh, ov, n, 1), i;

	if (!len) return;
	if (drv >= 0) {
		kick_drv(cmd, len);
		return;
	}
	{
		volatile uint32_t *qv = (volatile uint32_t *)((uint8_t *)fbm + q_off);
		for (i = 0; i < len; i++) qv[i] = cmd[i];
	}
	q = fb_phys + q_off;
	q_end = q + len * 4 - 4;
	WR(ge, GE_Q_PTR, q);
	WR(ge, GE_Q_END, q_end);
	WR(ge, GE_CTL, RD(ge, GE_CTL) | 0x80000000u);
	WR(ge, GE_CTL, RD(ge, GE_CTL) | 0x20000);
	WR(ge, GE_KICK, (RD(ge, GE_KICK) & ~3u) | 2);
	busy = 1;
}

/* Pictures at the vertical blank (the driver's HC16XX_GE_PRESENT). Their words live in the upper
 * half of the driver's queue, one place per slot, and stay there until the driver started them. */
#define PRESENT_Q_OFF	0x8000u
#define PRESENT_Q_BYTES	0x2000u

int hw_ge_present_ok(void)
{
	static int ok = -1;
	struct hc16xx_ge_present_stats st;

	if (ok < 0) ok = ready && drv >= 0 && drv_q_size >= PRESENT_Q_OFF + HW_GE_PRESENT_SLOTS * PRESENT_Q_BYTES &&
		!ioctl(drv, HC16XX_GE_PRESENT_STATS, &st);
	return ok;
}

int hw_ge_present_with(unsigned slot, int next, unsigned w, unsigned h, unsigned pitch, unsigned dx, unsigned dy,
		       unsigned dw, unsigned dh, const HwGeOverlay *ov, unsigned n)
{
	uint32_t cmd[STRETCH_WORDS];
	unsigned len;
	struct hc16xx_ge_present p;

	if (!hw_ge_present_ok() || slot >= HW_GE_PRESENT_SLOTS) return -1;
	if (ioctl(drv, HC16XX_GE_PRESENT_CANCEL, &slot) && errno == EBUSY)	/* its words are rewritten now: */
		ioctl(drv, HC16XX_GE_WAIT);					/* not while the engine reads them */
	len = build_stretch(cmd, w, h, pitch, dx, dy, dw, dh, ov, n, 0);
	if (!len || len * 4 > PRESENT_Q_BYTES) return -1;
	p.start = PRESENT_Q_OFF + slot * PRESENT_Q_BYTES;
	p.end = p.start + len * 4 - 4;
	p.flags = next ? HC16XX_GE_PRESENT_NEXT : 0;
	p.cookie = slot;
	memcpy((uint8_t *)drv_q + p.start, cmd, len * 4);
	if (ioctl(drv, HC16XX_GE_PRESENT, &p)) { fprintf(stderr, "GE present: %s\n", strerror(errno)); return -1; }
	return 0;
}

int hw_ge_present_cancel(unsigned slot)
{
	if (!hw_ge_present_ok()) return -1;
	return ioctl(drv, HC16XX_GE_PRESENT_CANCEL, &slot) ? -1 : 0;
}

int hw_ge_present_stats(unsigned *shown, unsigned *dropped, unsigned *cancelled, unsigned *busy_windows,
			int *min_us, int *max_us)
{
	struct hc16xx_ge_present_stats st;

	if (!hw_ge_present_ok() || ioctl(drv, HC16XX_GE_PRESENT_STATS, &st)) return -1;
	*shown = st.shown; *dropped = st.dropped; *cancelled = st.cancelled; *busy_windows = st.busy;
	*min_us = st.min_us; *max_us = st.max_us;
	return 0;
}

static void kick_drv(const uint32_t *cmd, unsigned len)
{
	struct hc16xx_ge_kick kick = { 0, len * 4 - 4 };

	memcpy(drv_q, cmd, len * 4);
	if (ioctl(drv, HC16XX_GE_KICK, &kick)) { fprintf(stderr, "GE kick: %s\n", strerror(errno)); return; }
	drv_kicks++;
	busy = 1;
}

void hw_ge_stretch(unsigned w, unsigned h, unsigned pitch, unsigned dx, unsigned dy, unsigned dw, unsigned dh)
{
	hw_ge_stretch_with(w, h, pitch, dx, dy, dw, dh, NULL, 0);
}
