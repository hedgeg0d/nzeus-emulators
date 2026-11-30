/* hw_sound.c - the console's sound card for the players: the volume and
 * 16-bit stereo out, with the kernel's own ALSA ioctls (no alsa-lib).
 *
 * Taken from NZEUS Deck's apps/nzeus-gui/hw_modern.c (GPL-3.0, the same
 * license as this project), only the parts the players use, plus
 * hw_pcm_fill() for the cores' frameskip, and the copy for Bluetooth headphones
 * (btcopy.c), as in the Deck. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>
#include "btcopy.h"
#include "hw.h"

/* ---- Sound: the ALSA card "R36S" ----
 * Volume: NZEUS's 0..100 % is SQUARED onto the card's 0..255 volume byte, so
 * the steps sound even (50 % = 64 = a quarter of the byte, 100 % = 255). */
static const char *const hw_ctl_dev = "/dev/snd/controlC0";
static const char *const hw_pcm_dev = "/dev/snd/pcmC0D0p";
#define VOLUME_CONTROL "Master Playback Volume"

/* read (set = 0) or write the volume byte; returns it (0..255) or -1 */
static int ctl_volume(int set, int value)
{
    struct snd_ctl_elem_value v;
    int fd = open(hw_ctl_dev, O_RDWR | O_CLOEXEC), r;
    if (fd < 0) return -1;
    memset(&v, 0, sizeof v);
    v.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    snprintf((char *)v.id.name, sizeof v.id.name, "%s", VOLUME_CONTROL);
    if (set) {
        v.value.integer.value[0] = value;
        r = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &v);
    } else {
        r = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &v);
    }
    close(fd);
    return r < 0 ? -1 : (int)v.value.integer.value[0];
}

int hw_set_volume(int percent)
{
    FILE *f;
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    /* The Bluetooth service uses the same volume curve as the sound card. */
    f = fopen("/tmp/nzeus-bt-audio.volume", "w");
    if (f) {
        fprintf(f, "%d\n", percent);
        fclose(f);
    }
    return ctl_volume(1, (percent * percent * 255 + 5000) / 10000) < 0 ? -1 : 0;
}

int hw_get_volume(void)
{
    int byte = ctl_volume(0, 0), p = 0;
    if (byte < 0) return -1;
    /* back from the square: the smallest percent that gives this byte (0-4 % all give 0: that is 0 %) */
    while (p < 100 && (p * p * 255 + 5000) / 10000 < byte) p++;
    return p;
}

/* Sound out: NZEUS's stereo at 44.1 kHz (48 kHz for 48 kHz songs, played as
 * they are), 1024-frame periods x 4. The device is opened at the first sound;
 * writes never block. The caller keeps frames that do not fit yet.
 * After half a second of pure silence the card is stopped AND closed: the amp
 * goes off (no hiss between songs or while paused) and other programs (aplay,
 * a terminal's sound test) can use the one sound card meanwhile. The next
 * sound opens it again. */
#define PCM_PERIOD  1024
#define PCM_PERIODS 4
static int pcm_fd = -1;
static long pcm_retry_at;                                  /* seconds (no card / busy: try again later) */
static unsigned pcm_rate = 44100;
static size_t pcm_silent;                                  /* silent frames in a row */

void hw_pcm_set_rate(unsigned rate)
{
    if (rate == pcm_rate) return;
    pcm_rate = rate;
    if (pcm_fd >= 0) { close(pcm_fd); pcm_fd = -1; }       /* (the card's PLL changes at the next open) */
    pcm_retry_at = 0;
}

static void hp_mask(struct snd_pcm_hw_params *p, int param, unsigned bit)
{
    struct snd_mask *m = &p->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m, 0, sizeof *m);
    m->bits[bit >> 5] = 1u << (bit & 31);
}
static void hp_value(struct snd_pcm_hw_params *p, int param, unsigned value)
{
    struct snd_interval *i = &p->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
    memset(i, 0, sizeof *i);
    i->min = i->max = value;
    i->integer = 1;
}

static int pcm_open(void)
{
    struct snd_pcm_hw_params hp;
    struct snd_pcm_sw_params sp;
    int fd, k;

    fd = open(hw_pcm_dev, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    memset(&hp, 0, sizeof hp);
    for (k = 0; k <= SNDRV_PCM_HW_PARAM_LAST_MASK - SNDRV_PCM_HW_PARAM_FIRST_MASK; k++)
        memset(&hp.masks[k], 0xff, sizeof hp.masks[k]);
    for (k = 0; k <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; k++)
        hp.intervals[k].max = ~0u;
    hp.rmask = ~0u;
    hp.info = ~0u;
    hp_mask(&hp, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    hp_mask(&hp, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
    hp_mask(&hp, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    hp_value(&hp, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
    hp_value(&hp, SNDRV_PCM_HW_PARAM_RATE, pcm_rate);
    hp_value(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, PCM_PERIOD);
    hp_value(&hp, SNDRV_PCM_HW_PARAM_PERIODS, PCM_PERIODS);
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp) < 0) { close(fd); return -1; }
    memset(&sp, 0, sizeof sp);
    sp.period_step = 1;
    sp.avail_min = PCM_PERIOD;
    sp.xfer_align = 1;
    sp.start_threshold = 2 * PCM_PERIOD;                   /* start with 46 ms queued */
    sp.stop_threshold = PCM_PERIOD * PCM_PERIODS;          /* empty = stop (the amp goes off) */
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sp) < 0 || ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Return frames accepted by ALSA; the caller retries the remaining suffix.
 * With no sound card, consume the sound deliberately so the UI keeps going. */
size_t hw_pcm_write(const int16_t *frames, size_t count)
{
    struct snd_xferi x;
    size_t i, taken = 0;
    int recoveries = 0, interrupts = 0;

    if (!count) return 0;
    for (i = 0; i < count * 2 && !frames[i]; i++) {}
    if (i < count * 2) {
        pcm_silent = 0;
    } else if (pcm_fd < 0 && pcm_silent > pcm_rate / 2) {
        return count;                                              /* still quiet, card already let go: nothing to do */
    } else if ((pcm_silent += count) > pcm_rate / 2) {             /* long silence: stop the card now */
        if (pcm_fd >= 0) {                                         /* (once: stopped = amp off at once) */
            ioctl(pcm_fd, SNDRV_PCM_IOCTL_DROP);
            close(pcm_fd);                                         /* let other programs have the card */
            pcm_fd = -1;
        }
        return count;
    }
    if (pcm_fd < 0) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (ts.tv_sec < pcm_retry_at) { btcopy_send(frames, count, pcm_rate); return count; }
        pcm_fd = pcm_open();
        if (pcm_fd < 0) {
            pcm_retry_at = ts.tv_sec + 2;
            btcopy_send(frames, count, pcm_rate);                  /* (Bluetooth headphones still get it) */
            return count;
        }
    }
    while (taken < count) {
        memset(&x, 0, sizeof x);
        x.buf = (void *)(frames + taken * 2);
        x.frames = count - taken;
        if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) == 0) {
            if (x.result <= 0 || (size_t)x.result > count - taken) break;
            taken += (size_t)x.result;
            continue;
        }
        if (errno == EINTR && interrupts++ < 4) continue;
        if ((errno != EPIPE && errno != ESTRPIPE && errno != EBADFD) || recoveries++ >= 2) break;
        if (ioctl(pcm_fd, SNDRV_PCM_IOCTL_PREPARE) < 0) break;
    }
    btcopy_send(frames, taken, pcm_rate);                          /* the same sound to Bluetooth headphones (btcopy.c) */
    return taken;
}

/* How full the sound card's buffer is, in percent (the frames still waiting to
 * play, from the driver's own delay figure). -1 when the card is not open, so
 * a player can tell "not playing" from "almost empty". */
int hw_pcm_fill(void)
{
    long delay = 0;
    if (pcm_fd < 0 || ioctl(pcm_fd, SNDRV_PCM_IOCTL_DELAY, &delay) < 0) return -1;
    if (delay < 0) delay = 0;
    delay = delay * 100 / (PCM_PERIOD * PCM_PERIODS);
    return delay > 100 ? 100 : (int)delay;
}
