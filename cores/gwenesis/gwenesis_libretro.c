/* gwenesis_libretro.c - a libretro core around Gwenesis (github.com/bzhxx/gwenesis,
 * AGPL-3.0). The frame loop below follows main_gwenesis.c of bzhxx's
 * game-and-watch-retro-go (GPL-3.0); everything specific to the Game & Watch
 * (LCD, DMA audio, menus, flash) is replaced by libretro calls.
 *
 * Mono sound at 53267 Hz (one frame = 888 samples), picture 256/320 x 224, RGB565.
 * NTSC only for now (the PAL branch is disabled in the original too). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro.h"
#include "m68k.h"
#include "z80inst.h"
#include "ym2612.h"
#include "gwenesis_sn76489.h"
#include "gwenesis_bus.h"
#include "gwenesis_io.h"
#include "gwenesis_vdp.h"

/* globals the core expects from the frontend (main_gwenesis.c has them) */
int lines_per_frame = LINES_PER_FRAME_NTSC;
int system_clock;
int scan_line;
int ym2612_clock, ym2612_index, sn76489_clock, sn76489_index;
int16_t gwenesis_ym2612_buffer[GWENESIS_AUDIO_BUFFER_LENGTH_PAL];	/* one frame of sound each (the PAL length is the larger) */
int16_t gwenesis_sn76489_buffer[GWENESIS_AUDIO_BUFFER_LENGTH_PAL];

/* Save states: the core's own save/load functions (gwenesis_save_state / gwenesis_load_state) talk to a
 * "SaveState" store; here the store is memory. A record is  key length (1 byte), "section/tag", data length
 * (4 bytes, little-endian), data. retro_serialize adds a header: "NZG1" and the length of the records. */
#include <stdlib.h>
#include "gwenesis_savestate.h"
struct SaveState { char name[24]; };
static struct SaveState ss_pool[16];
static int ss_pool_n, ss_ok;
static unsigned char *ss_buf;				/* writing: grows */
static size_t ss_len, ss_cap;
static const unsigned char *ss_in;			/* reading: the records inside the caller's buffer */
static size_t ss_in_len;

static void ss_begin(void) { ss_pool_n = 0; ss_len = 0; ss_ok = 1; }
static SaveState *ss_open(const char *f)
{
	SaveState *s = &ss_pool[ss_pool_n++ % 16];

	snprintf(s->name, sizeof s->name, "%s", f ? f : "");
	return s;
}
static void ss_append(const void *d, size_t n)
{
	if (ss_len + n > ss_cap) {
		size_t cap = ss_cap ? ss_cap : 4096;
		unsigned char *nb;

		while (cap < ss_len + n) cap *= 2;
		nb = realloc(ss_buf, cap);
		if (!nb) { ss_ok = 0; return; }
		ss_buf = nb;
		ss_cap = cap;
	}
	memcpy(ss_buf + ss_len, d, n);
	ss_len += n;
}
static void ss_put(SaveState *s, const char *tag, const void *d, size_t n)
{
	char key[64];
	unsigned char kl, l4[4] = { n & 255, (n >> 8) & 255, (n >> 16) & 255, (n >> 24) & 255 };

	if (!s || !ss_ok) return;
	kl = (unsigned char)snprintf(key, sizeof key, "%s/%s", s->name, tag);
	ss_append(&kl, 1);
	ss_append(key, kl);
	ss_append(l4, 4);
	ss_append(d, n);
}
/* the data of a record, or NULL */
static const unsigned char *ss_find(SaveState *s, const char *tag, size_t *n)
{
	char key[64];
	size_t p = 0, kl;

	if (!s || !ss_in) return NULL;
	kl = (size_t)snprintf(key, sizeof key, "%s/%s", s->name, tag);
	while (p + 1 < ss_in_len) {
		size_t k = ss_in[p], d;

		if (p + 1 + k + 4 > ss_in_len) break;
		d = ss_in[p + 1 + k] | ss_in[p + 2 + k] << 8 | ss_in[p + 3 + k] << 16 | (size_t)ss_in[p + 4 + k] << 24;
		if (p + 1 + k + 4 + d > ss_in_len) break;
		if (k == kl && !memcmp(ss_in + p + 1, key, kl)) { *n = d; return ss_in + p + 1 + k + 4; }
		p += 1 + k + 4 + d;
	}
	return NULL;
}
SaveState *saveGwenesisStateOpenForRead(const char *f) { return ss_open(f); }
SaveState *saveGwenesisStateOpenForWrite(const char *f) { return ss_open(f); }
int saveGwenesisStateGet(SaveState *s, const char *t)
{
	size_t n;
	const unsigned char *d = ss_find(s, t, &n);

	if (!d || n < 4) return 0;
	return (int)(d[0] | d[1] << 8 | d[2] << 16 | (unsigned)d[3] << 24);
}
void saveGwenesisStateSet(SaveState *s, const char *t, int v)
{
	unsigned char b[4] = { v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >> 24) & 255 };

	ss_put(s, t, b, 4);
}
void saveGwenesisStateGetBuffer(SaveState *s, const char *t, void *b, int n)
{
	size_t have;
	const unsigned char *d = ss_find(s, t, &have);

	if (d && have == (size_t)n) memcpy(b, d, n);	/* (a record of another size is left alone) */
}
void saveGwenesisStateSetBuffer(SaveState *s, const char *t, void *b, int n) { ss_put(s, t, b, (size_t)n); }
extern unsigned char button_state[];
extern unsigned char gwenesis_vdp_regs[0x20];
extern unsigned short gwenesis_vdp_status;		/* (the original main file declares these wider than they are) */
extern int screen_width, screen_height;
extern int hint_pending;

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_audio_sample_t audio_cb_unused;

static uint16_t screen[320 * 240];	/* the picture the VDP draws into (always 320 wide) */
static int16_t audio_out[GWENESIS_AUDIO_BUFFER_LENGTH_NTSC * 2];
static uint8_t *rom_copy;

void gwenesis_io_get_buttons(void)
{
	static const struct { unsigned retro; int pad; } map[] = {
		{ RETRO_DEVICE_ID_JOYPAD_UP, PAD_UP },     { RETRO_DEVICE_ID_JOYPAD_DOWN, PAD_DOWN },
		{ RETRO_DEVICE_ID_JOYPAD_LEFT, PAD_LEFT }, { RETRO_DEVICE_ID_JOYPAD_RIGHT, PAD_RIGHT },
		{ RETRO_DEVICE_ID_JOYPAD_Y, PAD_A },       { RETRO_DEVICE_ID_JOYPAD_B, PAD_B },
		{ RETRO_DEVICE_ID_JOYPAD_A, PAD_C },       { RETRO_DEVICE_ID_JOYPAD_START, PAD_S },
	};
	unsigned bits = 0, i;

	for (i = 0; i < sizeof map / sizeof *map; i++)
		if (input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, map[i].retro)) bits |= 1u << map[i].pad;
	button_state[0] = (unsigned char)~bits;		/* the pad lines are active low */
}

/* A .smd dump has a 512-byte header and 16 KB blocks with the odd bytes in the
 * first half and the even bytes in the second half. Returns the new size. */
static size_t smd_to_bin(uint8_t *buf, size_t size)
{
	size_t blocks, b, i;
	uint8_t tmp[16384];

	if ((size & 0x3fff) != 512 || buf[8] != 0xaa || buf[9] != 0xbb) return size;
	blocks = (size - 512) / 16384;
	for (b = 0; b < blocks; b++) {
		uint8_t *in = buf + 512 + b * 16384;

		for (i = 0; i < 8192; i++) {
			tmp[2 * i + 1] = in[i];
			tmp[2 * i] = in[8192 + i];
		}
		memcpy(buf + b * 16384, tmp, 16384);
	}
	return blocks * 16384;
}

unsigned retro_api_version(void) { return RETRO_API_VERSION; }
void retro_set_environment(retro_environment_t cb) { environ_cb = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { audio_cb_unused = cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state_cb = cb; }
void retro_init(void) {}
void retro_deinit(void) {}
void retro_set_controller_port_device(unsigned port, unsigned device) { (void)port; (void)device; }

void retro_get_system_info(struct retro_system_info *info)
{
	memset(info, 0, sizeof *info);
	info->library_name = "Gwenesis";
	info->library_version = "git";
	info->valid_extensions = "md|gen|smd|bin";
	info->need_fullpath = false;
	info->block_extract = false;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
	memset(info, 0, sizeof *info);
	info->geometry.base_width = 320;
	info->geometry.base_height = 224;
	info->geometry.max_width = 320;
	info->geometry.max_height = 240;
	info->geometry.aspect_ratio = 4.0f / 3.0f;
	info->timing.fps = 60.0;
	info->timing.sample_rate = GWENESIS_AUDIO_FREQ_NTSC;
}

bool retro_load_game(const struct retro_game_info *game)
{
	enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_RGB565;
	size_t size;

	if (!game || !game->data || game->size < 0x200 || game->size > MAX_ROM_SIZE + 512) return false;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt)) return false;
	rom_copy = malloc(game->size);
	if (!rom_copy) return false;
	memcpy(rom_copy, game->data, game->size);
	size = smd_to_bin(rom_copy, game->size);
	if (size > MAX_ROM_SIZE) return false;

	load_cartridge(rom_copy, size);
	memset(gwenesis_sn76489_buffer, 0, GWENESIS_AUDIO_BUFFER_LENGTH_NTSC * sizeof(int16_t));
	memset(gwenesis_ym2612_buffer, 0, GWENESIS_AUDIO_BUFFER_LENGTH_NTSC * sizeof(int16_t));
	power_on();
	reset_emulation();
	memset(screen, 0, sizeof screen);
	gwenesis_vdp_set_buffer(screen);
	return true;
}

void retro_unload_game(void) { free(rom_copy); rom_copy = NULL; }
void retro_reset(void) { reset_emulation(); }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
bool retro_load_game_special(unsigned t, const struct retro_game_info *g, size_t n) { (void)t; (void)g; (void)n; return false; }
size_t retro_serialize_size(void)
{
	static size_t size;

	if (!size) { ss_begin(); gwenesis_save_state(); if (ss_ok) size = 8 + ss_len; }
	return size;
}
bool retro_serialize(void *d, size_t n)
{
	unsigned char *o = d;

	if (!retro_serialize_size() || n < 8) return false;
	ss_begin();
	gwenesis_save_state();
	if (!ss_ok || 8 + ss_len > n) return false;
	memset(o, 0, n);
	memcpy(o, "NZG1", 4);
	o[4] = ss_len & 255; o[5] = (ss_len >> 8) & 255; o[6] = (ss_len >> 16) & 255; o[7] = (ss_len >> 24) & 255;
	memcpy(o + 8, ss_buf, ss_len);
	return true;
}
bool retro_unserialize(const void *d, size_t n)
{
	const unsigned char *i = d;
	size_t len;

	if (n < 8 || memcmp(i, "NZG1", 4)) return false;
	len = i[4] | i[5] << 8 | i[6] << 16 | (size_t)i[7] << 24;
	if (8 + len > n) return false;
	ss_begin();
	ss_in = i + 8;
	ss_in_len = len;
	gwenesis_load_state();
	ss_in = NULL;
	return true;
}
void retro_cheat_reset(void) {}
void retro_cheat_set(unsigned i, bool e, const char *c) { (void)i; (void)e; (void)c; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }

void retro_run(void)
{
	int hint_counter = gwenesis_vdp_regs[10], vert_offset, i;

	input_poll_cb();

	screen_height = REG1_PAL ? 240 : 224;
	screen_width = REG12_MODE_H40 ? 320 : 256;
	lines_per_frame = REG1_PAL ? LINES_PER_FRAME_PAL : LINES_PER_FRAME_NTSC;
	vert_offset = REG1_PAL ? 0 : 320 * (240 - 224) / 2;
	gwenesis_vdp_set_buffer(&screen[vert_offset]);
	gwenesis_vdp_render_config();

	/* clocks and audio indexes restart every frame */
	system_clock = 0;
	zclk = 0;
	ym2612_clock = 0;
	ym2612_index = 0;
	sn76489_clock = 0;
	sn76489_index = 0;
	scan_line = 0;

	while (scan_line < lines_per_frame) {
		m68k_run(system_clock + VDP_CYCLES_PER_LINE);
		z80_run(system_clock + VDP_CYCLES_PER_LINE);
		if (GWENESIS_AUDIO_ACCURATE == 0) {
			gwenesis_SN76489_run(system_clock + VDP_CYCLES_PER_LINE);
			ym2612_run(system_clock + VDP_CYCLES_PER_LINE);
		}
		gwenesis_vdp_render_line(scan_line);

		/* the line counter interrupt is reloaded on these lines */
		if (scan_line == 0 || scan_line > screen_height) hint_counter = REG10_LINE_COUNTER;
		if (--hint_counter < 0) {
			if (REG0_LINE_INTERRUPT != 0 && scan_line <= screen_height) {
				hint_pending = 1;
				if ((gwenesis_vdp_status & STATUS_VIRQPENDING) == 0) m68k_update_irq(4);
			}
			hint_counter = REG10_LINE_COUNTER;
		}
		scan_line++;

		if (scan_line == screen_height) {		/* vertical blank starts */
			if (REG1_VBLANK_INTERRUPT != 0) {
				gwenesis_vdp_status |= STATUS_VIRQPENDING;
				m68k_set_irq(6);
			}
			z80_irq_line(1);
		}
		if (scan_line == screen_height + 1) z80_irq_line(0);
		system_clock += VDP_CYCLES_PER_LINE;
	}

	if (GWENESIS_AUDIO_ACCURATE == 1) {			/* finish the audio up to the end of the frame */
		gwenesis_SN76489_run(system_clock);
		ym2612_run(system_clock);
	}
	m68k.cycles -= system_clock;

	for (i = 0; i < GWENESIS_AUDIO_BUFFER_LENGTH_NTSC; i++) {
		int v = (gwenesis_ym2612_buffer[i] + gwenesis_sn76489_buffer[i]) / 2;

		v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
		audio_out[2 * i] = audio_out[2 * i + 1] = (int16_t)v;	/* the sound is mono */
	}
	video_cb(&screen[vert_offset], 320, screen_height, 320 * sizeof(uint16_t));	/* (a 256-wide picture is already stretched to 320 by the VDP code) */
	audio_batch_cb(audio_out, GWENESIS_AUDIO_BUFFER_LENGTH_NTSC);
}
