// The 64-bit game's music after a checkpoint: it starts again from the beginning (32-bit: it goes on where the save was). Report 2026-12-18 (a video review of the
// 64-bit release). Found with Ghidra on the Steam exe (RVAs of the reference build):
//   The save keeps a fraction for every playing stream (SND_GetStreamChannelSaveInfo 0x2ac300, the getter 0x2ac1f0), the restore passes it to the stream's start, and
//   the stream reader 0x2aeec0 turns it into a start time in 0x2ae5e0 (call at 0x2af0eb). For a WAV it seeks to the 64 KB block before it (the PlayBegin that should
//   trim the rest, stream+0x80, is never set: up to 0.37 s early); for an MP3, and all the music is MP3, it drops the start and reads from byte 0.
//   The saved fraction is bytes played / file bytes, counted per 64 KB buffer (0x10000 added per buffer while reads move 0xf000): seconds off, and bytes are not time
//   in these VBR files.
// Here, for the streams only (channels 0x28..0x33; the loaded sounds keep the game's own way):
//   start  after 0x2ae5e0, an MP3 with IW's seek table (ID3 v2.3, a PRIV frame first: +0x14 total samples, +0x18 frames, +0x1c each frame's byte offset from the
//          first frame; the game's parser 0x2a6b80 reads it and keeps it unused) is read from two frames before the start frame, with the decoder's bit reservoir
//          made full of zeros so that the first frame decodes, and PlayBegin trims to the exact sample (the two frames before it are cut away). A WAV gets the
//          PlayBegin the game left out.
//   save   the fraction is the sample the voice is on: where it started plus XAudio2's SamplesPlayed (counted on across the END_OF_STREAM an unpause marks).
// Each PC's own sound, like src/sndfx.c: no game state changes, lockstep co-op is as it was.
#ifdef _WIN64
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "addr.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "sndpos.h"

#define REF_SNDPOS_START_CALL 0x2af0eb // call 0x2ae5e0 (bool (stream *, format *): the start position) in the stream reader 0x2aeec0
#define REF_SNDPOS_START_FN 0x2ae5e0
#define REF_SNDPOS_FRAC_CALL 0x2ac31e // call 0x2ac1f0 (float (int channel, bool wrap): the played fraction) in SND_GetStreamChannelSaveInfo 0x2ac300
#define REF_SNDPOS_FRAC_FN 0x2ac1f0
#define REF_SNDPOS_STREAMS 0x401a0f8 // the streams' states, 0x1ab0 bytes each, channel 0x28 first (+0x44 alias flags: 1 looping; +0x4c bytes; +0x54 read position;
				     // +0x58 bytes played; +0x74 start fraction; +0x7c PlayBegin wanted, +0x80 PlayBegin; +0x84 file size; +0x9c the next buffer's
				     // overlap left; +0xa0 the MP3 decoder, 0x1a0c bytes: +0x1800 reservoir bytes, +0x1808 last header)
#define REF_SNDPOS_FORMATS 0x4019fd8 // their formats, 0x18 bytes each: +0 rate, +8 total samples, +0x14 block align, +0x16 type (1 PCM, 5 MP3)
#define REF_SNDPOS_HEAD 0x402e540    // the reader's buffer: the file's first 0x40000 bytes while the header is read
#define REF_SNDPOS_CHANNELS 0x1a2a4f8 // the channels' info, 0xd0 bytes each: +0 state (2: playing)
#define REF_SNDPOS_VOICES 0x40192a8  // IXAudio2SourceVoice * by channel

#define FIRST 0x28
#define NSTREAM 12
#define STREAM_SIZE 0x1ab0
#define HEAD_SIZE 0x40000

static uint8_t *exe;
static uint8_t (*start_orig)(uint8_t *s, uint8_t *fmt);
static float (*frac_orig)(int ch, uint8_t wrap);

typedef struct {
	volatile LONG valid;
	uint32_t start;	     // the sample the voice began on
	void *voice;	     // the voice counted (a new one starts the count again)
	uint64_t base, last; // SamplesPlayed before its resets, and its last value
} Pos;
static Pos pos[NSTREAM];
static volatile LONG seeks, seek_fails, saves_counted, music_logs;

static uint8_t *stream(int i) { return exe + XR(REF_SNDPOS_STREAMS) + (size_t)i * STREAM_SIZE; }
static uint8_t *format(int i) { return exe + XR(REF_SNDPOS_FORMATS) + (size_t)i * 0x18; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// SamplesPlayed of a source voice (XAudio2 2.7: GetState(XAUDIO2_VOICE_STATE *), pack(1): {context, BuffersQueued, UINT64 SamplesPlayed at +0xc})
static uint64_t samples_played(void *voice)
{
	uint8_t st[32] = {0};
	void (*get)(void *, void *) = (void (*)(void *, void *))(*(void ***)voice)[0xc8 / 8];
	get(voice, st);
	uint64_t n;
	memcpy(&n, st + 0xc, 8);
	return n;
}

// an MP3 with the seek table: read from frame k0 = start frame - 2, PlayBegin the rest. 0: not seekable here (the game's way stays)
static int seek_mp3(uint8_t *s, const uint8_t *fmt, uint32_t target, uint32_t *start)
{
	const uint8_t *h = exe + XR(REF_SNDPOS_HEAD);
	uint32_t valid = *(const uint32_t *)(s + 0x84);
	if (valid > HEAD_SIZE)
		valid = HEAD_SIZE;
	if (valid < 0x40 || memcmp(h, "ID3", 3) != 0 || h[3] != 3 || memcmp(h + 0x0a, "PRIV", 4) != 0)
		return 0;
	uint32_t tag = ((uint32_t)(h[6] & 0x7f) << 21 | (uint32_t)(h[7] & 0x7f) << 14 | (uint32_t)(h[8] & 0x7f) << 7 | (h[9] & 0x7f)) + 10;
	uint32_t total = be32(h + 0x14), n = be32(h + 0x18);
	if (total != *(const uint32_t *)(fmt + 8) || total >= 0x80000000u || n == 0 || 0x1c + 4ull * n > tag || tag + 4 > valid)
		return 0;
	const uint8_t *f = h + tag; // the first frame's header: MPEG 1 layer 3 (1152 samples a frame), the only kind the game's decoder plays
	if (f[0] != 0xff || (f[1] & 0xfe) != 0xfa)
		return 0;
	uint32_t k = target / 1152;
	if (k < 2 || k >= n)
		return 0; // (the first 2 frames: from the beginning, as before)
	uint32_t k0 = k - 2, at = tag + be32(h + 0x1c + 4 * k0);
	if (at >= *(const uint32_t *)(s + 0x4c))
		return 0;
	uint8_t *dec = s + 0xa0;
	memset(dec, 0, 0x1a0c);
	*(int *)(dec + 0x1800) = 511; // the bit reservoir: full (of zeros), so frame k0 decodes whatever its main data begin; the decoder resyncs unless the last header is set
	memcpy(dec + 0x1808, f, 4);
	*(uint32_t *)(s + 0x54) = at;
	*(uint32_t *)(s + 0x58) = at;
	*(int *)(s + 0x9c) = 0x1000; // the first buffer has no earlier one to overlap: nothing skipped
	*(int *)(s + 0x7c) = 1;
	*(uint32_t *)(s + 0x80) = target - k0 * 1152;
	*start = target;
	return 1;
}

static uint8_t start_hook(uint8_t *s, uint8_t *fmt)
{
	uint8_t r = start_orig(s, fmt);
	ptrdiff_t d = s - stream(0);
	int i = (int)(d / STREAM_SIZE);
	if (d < 0 || d % STREAM_SIZE || i >= NSTREAM)
		return r;
	Pos *p = &pos[i];
	InterlockedExchange(&p->valid, 0);
	p->start = 0;
	p->voice = NULL;
	p->base = p->last = 0;
	if (!_strnicmp((const char *)s, "music\\", 6) && InterlockedIncrement(&music_logs) <= 20) // (which music a level played: a file the install lacks never gets here)
		log_printf("sndpos: channel %d plays %s%s", FIRST + i, (const char *)s, r ? "" : " (it did not start)");
	if (!r)
		return r;
	float frac = *(const float *)(s + 0x74);
	uint32_t total = *(const uint32_t *)(fmt + 8), rate = *(const uint32_t *)fmt;
	uint8_t type = fmt[0x16];
	if (frac > 0 && frac < 1 && total) {
		uint32_t target = (uint32_t)((double)frac * total + 0.5);
		if (type == 5) {
			if (target < total && seek_mp3(s, fmt, target, &p->start)) {
				InterlockedIncrement(&seeks);
				log_printf("sndpos: channel %d (%s) goes on at %.2f s of %.2f s", FIRST + i, (const char *)s, rate ? (double)target / rate : 0,
					   rate ? (double)total / rate : 0);
			} else {
				InterlockedIncrement(&seek_fails);
				log_printf("sndpos: channel %d (%s): no seek table, from the beginning (fraction %.3f)", FIRST + i, (const char *)s, frac);
			}
		} else if (type == 1) {
			uint32_t frame = *(const uint32_t *)(s + 0x7c), block = *(const uint32_t *)(s + 0x54), ba = *(const uint16_t *)(fmt + 0x14);
			// (a whole 64 KB buffer after the block: PlayBegin must fall inside the first one)
			if (frame && ba && frame >= block / ba && *(const uint32_t *)(s + 0x4c) >= block + 0x10000) {
				*(uint32_t *)(s + 0x80) = frame - block / ba;
				if (block)
					*(int *)(s + 0x9c) = 0x1000;
				p->start = frame;
			} else
				p->start = block / (ba ? ba : 1); // (the game's own rounding: from the block)
		}
	}
	MemoryBarrier();
	InterlockedExchange(&p->valid, 1);
	return r;
}

static void count(Pos *p, void *voice)
{
	uint64_t n = samples_played(voice);
	if (voice != p->voice) {
		p->voice = voice;
		p->base = 0;
	} else if (n < p->last)
		p->base += p->last; // (reset by the END_OF_STREAM an unpause marks: 0x2ad360 calls Discontinuity)
	p->last = n;
}

void sndpos_frame(void)
{
	if (!exe)
		return;
	void *const *voices = (void *const *)(exe + XR(REF_SNDPOS_VOICES));
	for (int i = 0; i < NSTREAM; i++) {
		Pos *p = &pos[i];
		void *v = voices[FIRST + i];
		if (p->valid && v && *(const int *)(exe + XR(REF_SNDPOS_CHANNELS) + (size_t)(FIRST + i) * 0xd0) == 2)
			count(p, v);
	}
}

static float frac_hook(int ch, uint8_t wrap)
{
	float r = frac_orig(ch, wrap);
	int i = ch - FIRST;
	if (i < 0 || i >= NSTREAM || !pos[i].valid)
		return r;
	void *v = ((void *const *)(exe + XR(REF_SNDPOS_VOICES)))[ch];
	uint32_t total = *(const uint32_t *)(format(i) + 8);
	if (!v || !total || *(const int *)(exe + XR(REF_SNDPOS_CHANNELS) + (size_t)ch * 0xd0) != 2)
		return r; // (still starting: the game's own answer is the start it was asked for)
	Pos *p = &pos[i];
	count(p, v);
	uint64_t at = p->start + p->base + p->last;
	if (stream(i)[0x44] & 1)
		at %= total;
	else if (at >= total)
		return r;
	float f = (float)((double)at / total);
	if (InterlockedIncrement(&saves_counted) <= 40) {
		uint32_t rate = *(const uint32_t *)format(i);
		log_printf("sndpos: channel %d (%s) saved at %.2f s (fraction %.4f; the game's own %.4f)", ch, (const char *)stream(i), rate ? (double)at / rate : 0, f, r);
	}
	return f;
}

void sndpos_install(void)
{
	exe = (uint8_t *)GetModuleHandleW(NULL);
	static const unsigned refs[] = {REF_SNDPOS_START_CALL, REF_SNDPOS_START_FN, REF_SNDPOS_FRAC_CALL, REF_SNDPOS_FRAC_FN, REF_SNDPOS_STREAMS, REF_SNDPOS_FORMATS,
					REF_SNDPOS_HEAD,       REF_SNDPOS_CHANNELS, REF_SNDPOS_VOICES};
	for (size_t k = 0; k < sizeof(refs) / sizeof(refs[0]); k++)
		if (!addr_resolved(refs[k])) {
			log_printf("sndpos: address 0x%x not known for this build: the music starts from the beginning after a load, as before", refs[k]);
			exe = NULL;
			return;
		}
	uint8_t *a = exe + XR(REF_SNDPOS_START_CALL), *b = exe + XR(REF_SNDPOS_FRAC_CALL);
	if (a[0] != 0xe8 || a + 5 + *(const int32_t *)(a + 1) != exe + XR(REF_SNDPOS_START_FN) || b[0] != 0xe8 ||
	    b + 5 + *(const int32_t *)(b + 1) != exe + XR(REF_SNDPOS_FRAC_FN)) {
		log_printf("sndpos: the stream calls are not the ones this file knows: not hooked");
		exe = NULL;
		return;
	}
	void *o1 = NULL, *o2 = NULL;
	if (!hook_call(a, (void *)start_hook, &o1)) {
		log_printf("sndpos: the stream start could not be hooked");
		exe = NULL;
		return;
	}
	start_orig = (uint8_t (*)(uint8_t *, uint8_t *))o1;
	if (hook_call(b, (void *)frac_hook, &o2))
		frac_orig = (float (*)(int, uint8_t))o2;
	else
		log_printf("sndpos: the save's stream position could not be hooked (the game's own fraction is saved)");
	log_printf("sndpos: music and streams go on from a saved game's position");
}
#endif
