/* Taken unchanged from NZEUS Deck's apps/nzeus-gui/btcopy.h (GPL-3.0). */
#ifndef NZEUS_BTCOPY_H
#define NZEUS_BTCOPY_H
#include <stddef.h>
#include <stdint.h>

/* btcopy.c - a copy of the sound for Bluetooth headphones and speakers.
 *
 * nzeus-bt's audio service (core/deck-modern/bt, "nzeus-bt audio ADDR") reads
 * raw 44.1 kHz 16-bit stereo from the datagram socket /tmp/nzeus-bt-audio.sock
 * and sends it to the headphones. hw_pcm_write() (hw_modern.c) gives every
 * piece of sound it plays to btcopy_send() as well.
 *
 * Only libc: the game players that are built with hw_modern.c (or a copy of
 * it) link this file too, so their sound reaches the headphones like the
 * Deck's own (a game writes straight to the sound card and never goes
 * through /etc/asound.conf).
 *
 * Never waits and never fails: when nobody listens the copy is dropped (the
 * speaker still plays). Other rates than 44.1 kHz (a 48 kHz song, a game
 * core's own rate) are converted (linear, good enough for a copy). */

extern const char *btcopy_sock_path;      /* /tmp/nzeus-bt-audio.sock (tests: elsewhere) */

/* Who decides whether to send: NULL (the game players) = try, and after a
 * failed send (no service) wait 1 s before trying again; the Deck sets it to
 * "are headphones chosen" (btaudio.c), so it tries every time they are. */
extern int (*btcopy_wanted)(void);

/* `count` stereo frames at `rate` Hz (interleaved left, right) */
void btcopy_send(const int16_t *frames, size_t count, unsigned rate);

#endif
