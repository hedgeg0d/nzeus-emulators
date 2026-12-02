/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * HiChip HC16xx 2D graphics engine: user-space interface.
 *
 * mmap() at offset 0 maps one DMA-coherent command queue, and no more than
 * that. It is uncached, so words written by the CPU are visible to the engine
 * at once without cache maintenance. The engine reads pictures from the
 * framebuffer, whose memory userspace already has mapped and whose physical
 * address comes from FBIOGET_FSCREENINFO, or from the picture buffer below.
 *
 * A queue is a list of 32-bit words consumed by the engine. Every word that
 * holds an address is physical: queue offsets use queue_phys, framebuffer
 * offsets use fix.smem_start. This driver does not interpret the words; the
 * players document them. Nothing checks those addresses, so open() needs
 * CAP_SYS_RAWIO.
 */
#ifndef _UAPI_LINUX_HC16XX_GE_H
#define _UAPI_LINUX_HC16XX_GE_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define HC16XX_GE_QUEUE_SIZE	0x10000
/*
 * The last word of the queue mapping is the driver's: the number of
 * HC16XX_GE_KICK queues finished so far (a picture queue does not count), so
 * a player can see that its own queue is done without a system call. Queues
 * must not use it.
 */
#define HC16XX_GE_DONE_OFFSET	(HC16XX_GE_QUEUE_SIZE - 4)

/*
 * The picture buffer: physically contiguous memory that the CPU maps cached,
 * so that an emulator can draw its frames there and the engine can read them
 * without a copy. It is mapped at this offset of the device; HC16XX_GE_BUFFER
 * allocates it first. Since the CPU caches it, HC16XX_GE_SYNC must write a
 * range back before the engine reads it. The buffer is freed when the device
 * is closed and no longer mapped.
 */
#define HC16XX_GE_BUF_OFFSET	0x10000
#define HC16XX_GE_BUF_SIZE	0x100000

struct hc16xx_ge_info {
	__u32 version;		/* engine version register */
	__u32 queue_phys;	/* physical address of the mapped queue */
	__u32 queue_size;
};

/*
 * One queue, as byte offsets into the mapping: start is the first word, end
 * the last one (the engine's end-of-queue register takes the address of the
 * last word, not one past it). Both must be 4-byte aligned, and end must not
 * exceed queue_size - 4.
 */
struct hc16xx_ge_kick {
	__u32 start;
	__u32 end;
};

struct hc16xx_ge_buffer {
	__u32 phys;		/* physical address of the picture buffer */
	__u32 size;
};

/* A byte range of the picture buffer, written back from the CPU caches. */
struct hc16xx_ge_sync {
	__u32 offset;
	__u32 size;
};

/*
 * A queue that puts a picture on the screen, started by the driver at the
 * display's vertical blank (HC16XX_GE_PRESENT). The screen is scanned out
 * while the engine writes it, so a picture written at any other moment shows
 * part old, part new (tearing). The engine writes the screen several times
 * faster than it is scanned out, so a queue started from shortly before the
 * blank until shortly after it stays clear of the scan-out; the driver starts
 * each one in that window, one per blank, oldest first, from a timer. Up to
 * HC16XX_GE_PRESENT_MAX wait; one more drops the oldest. start and end are
 * as for HC16XX_GE_KICK; the words must stay unchanged until the queue has
 * run or been cancelled. cookie names it for HC16XX_GE_PRESENT_CANCEL.
 * HC16XX_GE_PRESENT_NEXT: not in the window open now, but the next one (a
 * picture shown one frame later, so a late frame does not show). Without the
 * display driver's line counter, HC16XX_GE_PRESENT fails with ENODEV.
 *
 * HC16XX_GE_PRESENT_CANCEL: 0 = it was waiting and is not shown; ENOENT =
 * nothing waits under that cookie; EBUSY = it runs now (HC16XX_GE_WAIT before
 * its words are changed).
 *
 * HC16XX_GE_KICK does not wait for a picture queue that is running: it
 * leaves its queue to the driver, which starts it when the engine is free
 * (only one such; a second HC16XX_GE_KICK waits). HC16XX_GE_WAIT waits for
 * all of it.
 */
#define HC16XX_GE_PRESENT_MAX	2
#define HC16XX_GE_PRESENT_NEXT	1

struct hc16xx_ge_present {
	__u32 start;
	__u32 end;
	__u32 flags;
	__u32 cookie;
};

struct hc16xx_ge_present_stats {
	__u32 shown;		/* pictures started */
	__u32 dropped;		/* replaced by a newer one while waiting */
	__u32 cancelled;
	__u32 busy;		/* windows the engine was still busy at first */
	__s32 min_us;		/* the starts, in us after the blank began */
	__s32 max_us;
	__u32 pending;		/* waiting now */
	__u32 reserved;
};

#define HC16XX_GE_IOC_MAGIC	'g'
#define HC16XX_GE_GET_INFO	_IOR(HC16XX_GE_IOC_MAGIC, 0x10, struct hc16xx_ge_info)
#define HC16XX_GE_KICK		_IOW(HC16XX_GE_IOC_MAGIC, 0x11, struct hc16xx_ge_kick)
#define HC16XX_GE_WAIT		_IO(HC16XX_GE_IOC_MAGIC, 0x12)
#define HC16XX_GE_RESET		_IO(HC16XX_GE_IOC_MAGIC, 0x13)
#define HC16XX_GE_BUFFER	_IOR(HC16XX_GE_IOC_MAGIC, 0x14, struct hc16xx_ge_buffer)
#define HC16XX_GE_SYNC		_IOW(HC16XX_GE_IOC_MAGIC, 0x15, struct hc16xx_ge_sync)
#define HC16XX_GE_PRESENT	_IOW(HC16XX_GE_IOC_MAGIC, 0x16, struct hc16xx_ge_present)
#define HC16XX_GE_PRESENT_CANCEL _IOW(HC16XX_GE_IOC_MAGIC, 0x17, __u32)
#define HC16XX_GE_PRESENT_STATS	_IOR(HC16XX_GE_IOC_MAGIC, 0x18, struct hc16xx_ge_present_stats)

#endif /* _UAPI_LINUX_HC16XX_GE_H */
