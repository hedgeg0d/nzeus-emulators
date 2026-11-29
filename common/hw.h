/* hw.h - the console's sound card, for the players (hw_sound.c). */
#ifndef NZEUS_HW_H
#define NZEUS_HW_H

#include <stddef.h>
#include <stdint.h>

int hw_set_volume(int percent);       /* 0..100 (the card's "Master Playback Volume", squared) */
int hw_get_volume(void);              /* 0..100, or -1 = no sound card */
size_t hw_pcm_write(const int16_t *frames, size_t count);   /* stereo frames; returns how many the card took */
void hw_pcm_set_rate(unsigned rate);                        /* 44100 (default) or 48000 */
int hw_pcm_fill(void);                                      /* 0..100 = how full the card's buffer is; -1 = not playing */

#endif
