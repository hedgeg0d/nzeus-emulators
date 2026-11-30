/* Taken unchanged from NZEUS Deck's apps/nzeus-gui/btcopy.c (GPL-3.0, the same license
 * as this project), so the players' sound reaches Bluetooth headphones too. */
/* btcopy.c - a copy of the sound for Bluetooth headphones (see btcopy.h). */
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "btcopy.h"

#define OUT_RATE 44100u           /* what the audio service takes */
#define PIECE    1024             /* frames per datagram (the service reads 4 KB) */

const char *btcopy_sock_path = "/tmp/nzeus-bt-audio.sock";
int (*btcopy_wanted)(void);

static int sock_fd = -1;
static long quiet_until_ms;       /* (no service: don't try again before this) */

/* the rate converter's state, kept between calls so the pieces join up */
static unsigned conv_rate;        /* the input rate it is set up for */
static uint32_t conv_pos;         /* where the next output frame is, between prev and the next input frame (16.16) */
static int16_t prev[2];           /* the last input frame of the call before */

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* one datagram of `n` frames; 0 = sent (or dropped because the service is busy) */
static int send_piece(const int16_t *frames, size_t n)
{
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, btcopy_sock_path, sizeof sa.sun_path - 1);
    if (sendto(sock_fd, frames, n * 4, MSG_DONTWAIT | MSG_NOSIGNAL, (struct sockaddr *)&sa, sizeof sa) >= 0) return 0;
    /* nobody there (no socket, or the service has stopped): stop trying for a while */
    if (errno == ENOENT || errno == ECONNREFUSED || errno == ENOTCONN) return -1;
    return 0;                                     /* (full: this piece is dropped, the next may go) */
}

/* send frames that are already 44.1 kHz, in pieces */
static void send_all(const int16_t *frames, size_t count)
{
    while (count > 0) {
        size_t n = count > PIECE ? PIECE : count;
        if (send_piece(frames, n) < 0) {
            if (!btcopy_wanted) quiet_until_ms = now_ms() + 1000;
            return;
        }
        frames += n * 2;
        count -= n;
    }
}

void btcopy_send(const int16_t *frames, size_t count, unsigned rate)
{
    static int16_t out[PIECE * 2];
    if (!count || !rate) return;
    if (btcopy_wanted ? !btcopy_wanted() : now_ms() < quiet_until_ms) return;
    if (sock_fd < 0) {
        sock_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (sock_fd < 0) return;
    }
    if (rate == OUT_RATE) { send_all(frames, count); return; }

    /* another rate: one output frame every `step` input frames, each a mix of
     * the two input frames around it (linear). Input frame -1 is `prev`. */
    if (conv_rate != rate) { conv_rate = rate; conv_pos = 0; prev[0] = prev[1] = 0; }
    uint32_t step = (uint32_t)(((uint64_t)rate << 16) / OUT_RATE);
    size_t n = 0;
    for (;;) {
        size_t i = conv_pos >> 16;                /* between input frame i-1 and i */
        if (i >= count) break;
        uint32_t f = conv_pos & 0xffff;
        for (int c = 0; c < 2; c++) {
            int a = i ? frames[(i - 1) * 2 + c] : prev[c], b = frames[i * 2 + c];
            out[n * 2 + c] = (int16_t)(a + (int)(((int64_t)(b - a) * f) >> 16));
        }
        if (++n == PIECE) { send_all(out, n); n = 0; }
        conv_pos += step;
    }
    if (n) send_all(out, n);
    conv_pos -= (uint32_t)count << 16;            /* (the next call starts at its own frame 0) */
    prev[0] = frames[(count - 1) * 2];
    prev[1] = frames[(count - 1) * 2 + 1];
}
