// The 64-bit game's lost sound effects, made again on its XAudio2 back end: the rooms' reverb (setReverb), its fade, the dry level, and the equalizer
// (seteq, eqbands, deactivateeq, seteqlerp). Report 2026-12-18 (a video review of the 64-bit release, owner: "fix the 64-bit game's own bugs from it"): on
// Endgame's credits the 32-bit game plays only the music, the 64-bit one the sandstorm and the text sounds too; caves (Just Like Old Times) have no echo.
//
// What the 64-bit build lost (Ghidra on the Steam exe; RVAs of the reference build). The 32-bit game drives Miles: AIL_set_room_type for the room,
// AIL_set_sample_reverb_levels(dry, wet) for every sample, and MW2's own Miles filter milesEq.flt for the equalizer. The 64-bit build plays through XAudio2 2.7,
// and every one of those platform calls is the one empty function 0xa650 (`ret`):
//   SND_SetRoomtype(room)                                calls at 0x23d23c (SND_SetEnvironmentEffects), 0x23821b (deactivate), 0x23bfab (a saved game read), 0x23d4cd (console)
//   SND_UpdateRoomEffects(msec)                          0x23edec in SND_Update (the dry/wet fade itself is SND_Update's own code after it, 0x23f16e)
//   SND_SetEqParams(ent, eq, band, type, gain, freq, q)  0x23d562 ("eq" and "eqbands" from the scripts), 0x23db46 (console snd_setEq)
//   SND_DisableEq(ent, eq, band)                         0x238039, 0x238087, 0x238390 ("deactivateeq"), 0x23845d, 0x238497 (console), 0x23ec89 (a level's sound reset)
//   SND_SetEqLerp(lerp)                                  0xb53c1 ("eqLerp": SetEqLerp(l, 0) sends l, SetEqLerp(l, 1) sends 1 - l)
//   SND_SaveEq / SND_RestoreEq(memfile)                  0x23c846 / 0x23f079 (a saved game's load: SND_Update's deferred restore), 0x23bf51 (the sound
//                                                        system's own restart); the 64-bit saved game has no equalizer in it
// The voices (one IXAudio2SourceVoice per playing sound: 0x2aea50 makes it for a loaded sound, 0x2aec00 for a stream; [0x4019280] the engine, [0x402e520] the
// mastering voice, [0x40192a8] the voices by channel) send only to the mastering voice and have no effect. The 2D and 3D mixers (0x2b0110, 0x2af300) work out
// the dry-scaled matrix into a scratch buffer and pass the unscaled one to SetOutputMatrix.
//
// What the 32-bit game does, and this file does the same (the 32-bit exe, milesEq.flt and mss32.dll 7.0w read with Ghidra, 2026-12-18):
//   reverb  a sample's dry level is 1 when its alias has flag 0x8 (full dry level), else the effect's drylevel; its wet level is 0 when snd_enableReverb is off
//           or the alias has flag 0x10 (no wet level), else the effect's wetlevel. The effect fades from the old levels to the new by rate * msec every frame
//           (KisakCOD's SND_UpdateRoomEffects; the 64-bit game still does that part itself). The room picks Miles's preset: its master wet level, decay time,
//           damping and predelay (table below).
//   eq      two tracks of three bands per entchannel ({type, gain, freq, q, enabled}; lowpass, highpass, lowshelf, highshelf, bell: RBJ cookbook biquads); the
//           output is track0(lerp * x) + track1((1 - lerp) * x): a track with no enabled band passes its share, one whose share is under 0.001 gives nothing and
//           keeps its history. A channel with no band enabled in either track is not filtered. Clamps: gain -30..30 dB, freq 0..20000 Hz, q 0.01..100.
//           A changed band starts with empty history. Applied to every sample before its reverb send. snd_enableEq off: no equalizer.
//
// Here: the engine's IXAudio2 object gets a copy of its method table with CreateSourceVoice wrapped. A voice the game makes then gets this file's equalizer
// (an XAPO, one per voice) and a second send, to a submix voice holding XAudio2's own reverb; the voices' table copy wraps SetOutputMatrix (the dry level on
// the mastering send, the wet level on the reverb send, panned like the dry one) and DestroyVoice. The mastering voice's DestroyVoice takes the reverb down
// first (XAudio2 does not destroy a voice that others still send to). The sound is each PC's own: nothing here touches the game's state, so lockstep co-op is
// as it was. The checkpoints: a saved game's equalizer is kept by the map and level time of the save, in memory and in mw2coop\sndeq.txt (a save loaded
// after the game was closed), and put back when that save is loaded. On 5.1 speakers the reverb comes out of all of them.
#ifdef _WIN64
#include <windows.h>
#include <mmreg.h>
#include <objbase.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "addr.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "sndfx.h"
#include "sndpos.h"

#define REF_SND_XAUDIO2 0x4019280 // IXAudio2 *
#define REF_SND_MASTER 0x402e520  // IXAudio2MasteringVoice *
#define REF_SND_CHANINFO 0x1a2a588 // the channels' info, 0xd0 bytes each: the playing alias first (its flags at +0x50, entchannel in bits 9..14)
#define REF_SND_EFFECT 0x1a28f40   // snd_envEffect *g_snd.effect: {room, dry, drygoal, dryrate, wet, wetgoal, wetrate, active}
#define REF_SND_MKVOICE 0x2aea50   // void (int channel, const WAVEFORMATEX *): the voice of a loaded sound
#define REF_SND_MKSTREAM 0x2aec00  // void (int channel): a stream's start, its voice included
#define REF_SND_EMPTY 0x00a650	   // the empty function every one of the calls below goes to
#define REF_SND_ROOMFX 0x23edec	   // SND_UpdateRoomEffects(msec)
#define REF_SND_ROOM1 0x23d23c	   // SND_SetRoomtype(room): SND_SetEnvironmentEffects
#define REF_SND_ROOM2 0x23821b	   //   SND_DeactivateEnvironmentEffects
#define REF_SND_ROOM3 0x23bfab	   //   a saved game's sound state read
#define REF_SND_ROOM4 0x23d4cd	   //   console snd_setEnvironmentEffects
#define REF_SND_EQSET1 0x23d562	   // SND_SetEqParams: "eq", "eqbands"
#define REF_SND_EQSET2 0x23db46	   //   console snd_setEq
#define REF_SND_EQOFF1 0x238039	   // SND_DisableEq: "deactivateeq i"
#define REF_SND_EQOFF2 0x238087	   //   "deactivateeq i chan"
#define REF_SND_EQOFF3 0x238390	   //   "deactivateeq i chan band"
#define REF_SND_EQOFF4 0x23845d	   //   console snd_deactivateEq
#define REF_SND_EQOFF5 0x238497	   //   console snd_deactivateEq
#define REF_SND_EQRESET 0x23ec89   //   the level's sound reset (every channel, both tracks)
#define REF_SND_EQLERP 0x0b53c1	   // SND_SetEqLerp(lerp)
#define REF_SND_EQSAVE 0x23c846	   // SND_SaveEq(memfile)
#define REF_SND_EQLOAD 0x23bf51	   // SND_RestoreEq(memfile): the sound system's own restart
#define REF_SND_EQLOAD2 0x23f079   //   SND_Update's deferred restore: a saved game's load (a checkpoint after a failed mission, Continue, a save from the menu)
#define REF_SND_LEVELTIME 0xd96ec8 // int: the level time (saves.c's RVA_LEVEL_TIME)

#define NCHAN 64 // the game's channels (52: 8 + 32 loaded, 12 streams)

static uint8_t *exe;

// ---------------------------------------------------------------------------------------------------------------- XAudio2 2.7, by hand (the headers here are 2.8+)
#pragma pack(push, 1)
typedef struct {
	uint32_t flags;
	void *voice;
} XaSend; // XAUDIO2_SEND_DESCRIPTOR
typedef struct {
	uint32_t count;
	XaSend *sends;
} XaSends; // XAUDIO2_VOICE_SENDS
typedef struct {
	void *effect;
	BOOL initial;
	uint32_t channels;
} XaEffect; // XAUDIO2_EFFECT_DESCRIPTOR
typedef struct {
	uint32_t count;
	XaEffect *effects;
} XaChain; // XAUDIO2_EFFECT_CHAIN
typedef struct {
	uint32_t flags, channels, rate;
} XaDetails; // XAUDIO2_VOICE_DETAILS (2.7: no ActiveFlags)
typedef struct {
	float WetDryMix;
	uint32_t ReflectionsDelay;
	uint8_t ReverbDelay, RearDelay, PositionLeft, PositionRight, PositionMatrixLeft, PositionMatrixRight, EarlyDiffusion, LateDiffusion, LowEQGain, LowEQCutoff,
	    HighEQGain, HighEQCutoff;
	float RoomFilterFreq, RoomFilterMain, RoomFilterHF, ReflectionsGain, ReverbGain, DecayTime, Density, RoomSize;
} XaReverb; // XAUDIO2FX_REVERB_PARAMETERS of 2.7 (no SideDelay, no DisableLateField): 52 bytes
typedef struct {
	GUID clsid;
	WCHAR name[256], copyright[256];
	uint32_t major, minor, flags, min_in, max_in, min_out, max_out;
} XapoReg; // XAPO_REGISTRATION_PROPERTIES
typedef struct {
	const WAVEFORMATEX *format;
	uint32_t max_frames;
} XapoLock; // XAPO_LOCKFORPROCESS_BUFFER_PARAMETERS
typedef struct {
	void *buffer;
	uint32_t flags; // XAPO_BUFFER_SILENT 0, XAPO_BUFFER_VALID 1
	uint32_t frames;
} XapoBuf; // XAPO_PROCESS_BUFFER_PARAMETERS
#pragma pack(pop)

_Static_assert(sizeof(XaReverb) == 52, "XAudio2 2.7 reverb parameters");
_Static_assert(sizeof(XaSend) == 12 && sizeof(XaChain) == 12 && sizeof(XaEffect) == 16, "XAudio2 packing");

// method slots: IXAudio2 (IUnknown first), IXAudio2Voice (no IUnknown), IXAudio2SourceVoice after it
enum { XA_CREATE_SOURCE = 8, XA_CREATE_SUBMIX = 9 };
enum { VO_DETAILS = 0, VO_SET_OUTPUTS = 1, VO_SET_CHAIN = 2, VO_SET_EFFECT_PARAMS = 6, VO_SET_MATRIX = 16, VO_DESTROY = 18 };
#define XA_VT_SLOTS 24
#define VO_VT_SLOTS 32

typedef HRESULT (*CreateSourceFn)(void *xa, void **voice, const WAVEFORMATEX *fmt, UINT32 flags, float maxfr, void *cb, const XaSends *sends, const XaChain *chain);
typedef HRESULT (*CreateSubmixFn)(void *xa, void **voice, UINT32 channels, UINT32 rate, UINT32 flags, UINT32 stage, const XaSends *sends, const XaChain *chain);
typedef void (*DetailsFn)(void *v, XaDetails *d);
typedef HRESULT (*SetOutputsFn)(void *v, const XaSends *sends);
typedef HRESULT (*SetChainFn)(void *v, const XaChain *chain);
typedef HRESULT (*SetEffectParamsFn)(void *v, UINT32 index, const void *p, UINT32 size, UINT32 op);
typedef HRESULT (*SetMatrixFn)(void *v, void *dest, UINT32 src, UINT32 dst, const float *m, UINT32 op);
typedef void (*DestroyFn)(void *v);

static void *const *vt_of(void *obj) { return *(void *const **)obj; }

// ------------------------------------------------------------------------------------------------------------------------------------- the equalizer's state
typedef struct {
	int enabled, type; // type: 0 lowpass, 1 highpass, 2 lowshelf, 3 highshelf, 4 bell
	float gain, freq, q;
} Band;

static Band eqb[2][NCHAN][3];	   // [track][entchannel][band], written by the game's thread only
static volatile LONG eq_seq;	   // even when eqb is whole (the audio thread copies it out when the generation changed)
static volatile LONG eq_gen;	   // +1 on every change
static volatile float eq_lerp = 1; // track 0's share (MSS: 1.0 at start)
static volatile LONG eq_enabled = 1, reverb_enabled = 1; // snd_enableEq, snd_enableReverb

static void eq_begin(void) { InterlockedIncrement(&eq_seq); }
static void eq_end(void)
{
	InterlockedIncrement(&eq_gen);
	InterlockedIncrement(&eq_seq);
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static int eq_log_left = 40; // the first equalizer changes of a run go to the log
static void eq_set(int ent, int track, int band, int type, float gain, float freq, float q)
{
	if ((unsigned)ent >= NCHAN || (unsigned)track > 1 || (unsigned)band > 2 || (unsigned)type > 4)
		return;
	eq_begin();
	Band *b = &eqb[track][ent][band];
	b->enabled = 1;
	b->type = type;
	b->gain = clampf(gain, -30, 30);
	b->freq = clampf(freq, 0, 20000);
	b->q = clampf(q, 0.01f, 100);
	eq_end();
	if (eq_log_left > 0) {
		eq_log_left--;
		log_printf("sndfx: eq track %d entchannel %d band %d: type %d gain %.1f dB freq %.0f q %.2f", track, ent, band, type, gain, freq, q);
	}
}

static void eq_disable(int ent, int track, int band)
{
	if ((unsigned)ent >= NCHAN || (unsigned)track > 1 || (unsigned)band > 2 || !eqb[track][ent][band].enabled)
		return;
	eq_begin();
	eqb[track][ent][band].enabled = 0;
	eq_end();
}

// the level's sound reset: every band of both tracks off (the game's loop), and the lerp back to track 0 (the 32-bit default)
static void eq_reset_hook(int ent, int track, int band)
{
	if (ent == 0 && track == 0 && band == 0) {
		eq_lerp = 1;
		eq_log_left = 40;
	}
	eq_disable(ent, track, band);
}

static void eq_lerp_hook(float lerp)
{
	float l = clampf(lerp, 0, 1);
	if (l != eq_lerp && eq_log_left > 0 && (l == 0 || l == 1)) {
		eq_log_left--;
		log_printf("sndfx: eq lerp %.2f", l);
	}
	eq_lerp = l;
}

// ----------------------------------------------------------------------------------------------------------- the equalizer: an XAPO on every voice of the game
typedef struct {
	double b0, b1, b2, a1, a2;
	int mute; // a lowpass at 0 Hz: milesEq.flt's coefficients give exactly nothing there
} Coef;

typedef struct EqFx {
	const void *const *vt;
	volatile LONG refs;
	int ent;    // the entchannel, -1 none, -2: the reverb's level meter
	uint32_t rate, nch;
	LONG gen;  // the eq_gen the coefficients belong to
	int any;   // a band of this entchannel is enabled in a track
	int on[2]; // per track
	Band band[2][3];
	Coef c[2][3];
	float h[2][3][8][4]; // x1 x2 y1 y2 per track, band, channel
	float lerp;	     // the lerp the last buffer ended with
} EqFx;

// QA: the energy that went into / out of the equalizer per entchannel, and out of the reverb (the audio thread adds, the console command reads and clears)
static volatile double meter_in[NCHAN], meter_out[NCHAN], meter_rev, meter_rev_in, meter_rev_rear; // (rear: the back speakers of a 5.1 reverb)
static volatile LONG meter_frames_rev;
// the mastering voice's meter (ent -4, the report): its energy, the peak and the samples beyond full scale (the device clips them)
static volatile double meter_master;
static volatile LONG master_frames, master_over;
static volatile float master_peak;
static UINT32 master_ch = 2;

static const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID IID_IXAPO27 = {0xA90BC001, 0xE897, 0xE897, {0x55, 0xE4, 0x9E, 0x47, 0x00, 0x00, 0x00, 0x00}};
static const GUID IID_IXAPO28 = {0xA410B984, 0x9839, 0x4819, {0xA0, 0xBE, 0x28, 0x56, 0xAE, 0x6B, 0x3A, 0xDB}};
static const GUID CLSID_EqFx = {0x3f1c2a7e, 0x5b0d, 0x4e86, {0x9a, 0x41, 0x6d, 0x2e, 0x8c, 0x17, 0xb5, 0x03}}; // this file's own
static const GUID CLSID_AudioReverb27 = {0x6A93130E, 0x1D53, 0x41D1, {0xA9, 0xCF, 0xE7, 0x58, 0x80, 0x0B, 0xB1, 0x79}};
static const GUID IID_IClassFactory_ = {0x00000001, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

static void *(WINAPI *co_alloc)(SIZE_T);

static int float_format(const WAVEFORMATEX *f)
{
	if (!f || f->wBitsPerSample != 32 || f->nChannels < 1 || f->nChannels > 64 || f->nSamplesPerSec < 1000 || f->nSamplesPerSec > 200000)
		return 0;
	if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
		return 1;
	return f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22 && ((const WAVEFORMATEXTENSIBLE *)f)->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
}

static HRESULT suggest(const WAVEFORMATEX *like, WAVEFORMATEX **out)
{
	if (out && like && co_alloc) {
		WAVEFORMATEX *f = co_alloc(sizeof(WAVEFORMATEXTENSIBLE));
		if (f) {
			memset(f, 0, sizeof(WAVEFORMATEXTENSIBLE));
			f->wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
			f->nChannels = like->nChannels;
			f->nSamplesPerSec = like->nSamplesPerSec;
			f->wBitsPerSample = 32;
			f->nBlockAlign = (WORD)(4 * like->nChannels);
			f->nAvgBytesPerSec = f->nBlockAlign * like->nSamplesPerSec;
		}
		*out = f;
	}
	return (HRESULT)0x88970001; // XAPO_E_FORMAT_UNSUPPORTED
}

static HRESULT STDMETHODCALLTYPE fx_query(EqFx *f, REFIID riid, void **out)
{
	if (IsEqualGUID(riid, &IID_IUnknown_) || IsEqualGUID(riid, &IID_IXAPO27) || IsEqualGUID(riid, &IID_IXAPO28)) {
		InterlockedIncrement(&f->refs);
		*out = f;
		return S_OK;
	}
	*out = NULL;
	return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE fx_addref(EqFx *f) { return (ULONG)InterlockedIncrement(&f->refs); }
static ULONG STDMETHODCALLTYPE fx_release(EqFx *f)
{
	LONG n = InterlockedDecrement(&f->refs);
	if (n == 0)
		free(f);
	return (ULONG)n;
}
static HRESULT STDMETHODCALLTYPE fx_registration(EqFx *f, XapoReg **out)
{
	(void)f;
	if (!co_alloc || !(*out = co_alloc(sizeof(XapoReg))))
		return E_OUTOFMEMORY;
	XapoReg *r = *out;
	memset(r, 0, sizeof(*r));
	r->clsid = CLSID_EqFx;
	lstrcpyW(r->name, L"mw2coop equalizer");
	lstrcpyW(r->copyright, L"MW2 Enhanced, GPL-3.0-or-later");
	r->major = 1;
	r->flags = 0x1f; // channels, frame rate, bits per sample and buffer count must match; in place supported
	r->min_in = r->max_in = r->min_out = r->max_out = 1;
	return S_OK;
}
static HRESULT STDMETHODCALLTYPE fx_in_ok(EqFx *f, const WAVEFORMATEX *out_fmt, const WAVEFORMATEX *in, WAVEFORMATEX **sup)
{
	(void)f;
	if (float_format(in) && (!out_fmt || (out_fmt->nChannels == in->nChannels && out_fmt->nSamplesPerSec == in->nSamplesPerSec))) {
		if (sup)
			*sup = NULL;
		return S_OK;
	}
	return suggest(out_fmt ? out_fmt : in, sup);
}
static HRESULT STDMETHODCALLTYPE fx_out_ok(EqFx *f, const WAVEFORMATEX *in_fmt, const WAVEFORMATEX *out, WAVEFORMATEX **sup)
{
	return fx_in_ok(f, in_fmt, out, sup);
}
static HRESULT STDMETHODCALLTYPE fx_init(EqFx *f, const void *data, UINT32 size)
{
	(void)f, (void)data, (void)size;
	return S_OK;
}
static void STDMETHODCALLTYPE fx_reset(EqFx *f) { memset(f->h, 0, sizeof(f->h)); }
static HRESULT STDMETHODCALLTYPE fx_lock(EqFx *f, UINT32 nin, const XapoLock *in, UINT32 nout, const XapoLock *out)
{
	(void)nout, (void)out;
	if (nin < 1 || !in || !in->format)
		return E_INVALIDARG;
	f->rate = in->format->nSamplesPerSec;
	f->nch = in->format->nChannels;
	f->gen = -1; // coefficients for this rate
	memset(f->h, 0, sizeof(f->h));
	return S_OK;
}
static void STDMETHODCALLTYPE fx_unlock(EqFx *f) { (void)f; }
static UINT32 STDMETHODCALLTYPE fx_calc_in(EqFx *f, UINT32 n) { (void)f; return n; }
static UINT32 STDMETHODCALLTYPE fx_calc_out(EqFx *f, UINT32 n) { (void)f; return n; }

// RBJ audio EQ cookbook (R. Bristow-Johnson), as milesEq.flt computes them: w0 = 2 pi f / rate, alpha = sin(w0) / 2q, A = 10^(gain / 40), shelves with 2 sqrt(A) alpha
static void band_coef(Coef *c, const Band *b, uint32_t rate)
{
	double fs = rate ? rate : 48000, f = b->freq, q = b->q, A = pow(10.0, b->gain / 40.0);
	memset(c, 0, sizeof(*c));
	if (b->type == 0 && f < 1) {
		c->mute = 1;
		return;
	}
	if (f < 10)
		f = 10; // (lower: poles at z = 1; the other types are a plain gain or nothing there)
	if (f > fs * 0.49)
		f = fs * 0.49;
	double w0 = 2 * 3.14159265358979323846 * f / fs, cw = cos(w0), sw = sin(w0), alpha = sw / (2 * q), ta = 2 * sqrt(A) * alpha;
	double b0, b1, b2, a0, a1, a2;
	switch (b->type) {
	case 0: // lowpass
		b0 = (1 - cw) / 2, b1 = 1 - cw, b2 = (1 - cw) / 2, a0 = 1 + alpha, a1 = -2 * cw, a2 = 1 - alpha;
		break;
	case 1: // highpass
		b0 = (1 + cw) / 2, b1 = -(1 + cw), b2 = (1 + cw) / 2, a0 = 1 + alpha, a1 = -2 * cw, a2 = 1 - alpha;
		break;
	case 2: // lowshelf
		b0 = A * ((A + 1) - (A - 1) * cw + ta), b1 = 2 * A * ((A - 1) - (A + 1) * cw), b2 = A * ((A + 1) - (A - 1) * cw - ta);
		a0 = (A + 1) + (A - 1) * cw + ta, a1 = -2 * ((A - 1) + (A + 1) * cw), a2 = (A + 1) + (A - 1) * cw - ta;
		break;
	case 3: // highshelf
		b0 = A * ((A + 1) + (A - 1) * cw + ta), b1 = -2 * A * ((A - 1) + (A + 1) * cw), b2 = A * ((A + 1) + (A - 1) * cw - ta);
		a0 = (A + 1) - (A - 1) * cw + ta, a1 = 2 * ((A - 1) - (A + 1) * cw), a2 = (A + 1) - (A - 1) * cw - ta;
		break;
	default: // bell
		b0 = 1 + alpha * A, b1 = -2 * cw, b2 = 1 - alpha * A, a0 = 1 + alpha / A, a1 = -2 * cw, a2 = 1 - alpha / A;
		break;
	}
	c->b0 = b0 / a0, c->b1 = b1 / a0, c->b2 = b2 / a0, c->a1 = a1 / a0, c->a2 = a2 / a0;
}

// (the audio thread) the entchannel's bands, when the game changed any
static void fx_refresh(EqFx *f)
{
	LONG gen = eq_gen;
	if (gen == f->gen || f->ent < 0)
		return;
	Band now[2][3];
	for (int tries = 0;; tries++) {
		LONG s = eq_seq;
		MemoryBarrier();
		if (!(s & 1)) {
			memcpy(now, eqb[0][f->ent], sizeof(now[0]));
			memcpy(now[1], eqb[1][f->ent], sizeof(now[1]));
			MemoryBarrier();
			if (eq_seq == s)
				break;
		}
		if (tries > 50)
			return; // (being written: the next buffer)
		YieldProcessor();
	}
	f->any = 0;
	for (int t = 0; t < 2; t++) {
		f->on[t] = 0;
		for (int b = 0; b < 3; b++) {
			Band *o = &f->band[t][b], *n = &now[t][b];
			if (f->gen == -1 || o->type != n->type || o->gain != n->gain || o->freq != n->freq || o->q != n->q) {
				band_coef(&f->c[t][b], n, f->rate);
				memset(f->h[t][b], 0, sizeof(f->h[t][b])); // (milesEq.flt: a changed band starts from nothing; turning it on or off keeps the history)
			}
			*o = *n;
			f->on[t] |= n->enabled;
		}
		f->any |= f->on[t];
	}
	f->gen = gen;
}

static float run_track(EqFx *f, int t, int ch, float v)
{
	for (int b = 0; b < 3; b++) {
		if (!f->band[t][b].enabled)
			continue;
		const Coef *c = &f->c[t][b];
		float *h = f->h[t][b][ch];
		if (c->mute) {
			v = 0;
			continue;
		}
		float y = (float)(c->b0 * v + c->b1 * h[0] + c->b2 * h[1] - c->a1 * h[2] - c->a2 * h[3]);
		if (fabsf(y) < 1e-20f)
			y = 0;
		h[1] = h[0], h[0] = v, h[3] = h[2], h[2] = y;
		v = y;
	}
	return v;
}

static void STDMETHODCALLTYPE fx_process(EqFx *f, UINT32 nin, const XapoBuf *in, UINT32 nout, XapoBuf *out, BOOL enabled)
{
	if (nin < 1 || !in)
		return;
	float *x = in->buffer, *y = (nout >= 1 && out) ? out->buffer : x;
	uint32_t n = in->frames, nch = f->nch;
	if (nout >= 1 && out) {
		out->flags = in->flags;
		out->frames = in->frames;
	}
	if (in->flags == 0) { // silent: the filters' history goes with it
		memset(f->h, 0, sizeof(f->h));
		return;
	}
	if (f->ent == -4) { // the mastering voice's meter
		double e = 0;
		float pk = master_peak;
		LONG over = 0;
		for (uint32_t i = 0; i < n * nch; i++) {
			float a = fabsf(x[i]);
			e += (double)a * a;
			if (a > pk)
				pk = a;
			over += a > 1.0f;
		}
		meter_master += e;
		master_frames += n;
		master_over += over;
		master_peak = pk;
		if (y != x)
			memcpy(y, x, (size_t)n * nch * 4);
		return;
	}
	if (f->ent == -2 || f->ent == -3) { // the reverb's meters: what comes out of it (-2), what goes in (-3)
		double e = 0;
		for (uint32_t i = 0; i < n * nch; i++)
			e += (double)x[i] * x[i];
		if (f->ent == -3)
			meter_rev_in += e;
		else
			meter_rev += e, meter_frames_rev += n;
		if (f->ent == -2 && nch == 6) { // 5.1: FL FR FC LFE BL BR
			double r = 0;
			for (uint32_t i = 0; i < n; i++)
				r += (double)x[i * 6 + 4] * x[i * 6 + 4] + (double)x[i * 6 + 5] * x[i * 6 + 5];
			meter_rev_rear += r;
		}
		if (y != x)
			memcpy(y, x, (size_t)n * nch * 4);
		return;
	}
	fx_refresh(f);
	float l1 = eq_lerp, l0 = f->lerp;
	f->lerp = l1;
	if (!enabled || !eq_enabled || !f->any || nch > 8 || f->ent < 0) {
		if (y != x)
			memcpy(y, x, (size_t)n * nch * 4);
		if (f->ent >= 0 && f->ent < NCHAN) { // (the meter of an unfiltered channel: out = in)
			double e = 0;
			for (uint32_t i = 0; i < n * nch; i++)
				e += (double)x[i] * x[i];
			meter_in[f->ent] += e;
			meter_out[f->ent] += e;
		}
		return;
	}
	double ein = 0, eout = 0;
	for (uint32_t i = 0; i < n; i++) {
		float l = n > 1 ? l0 + (l1 - l0) * (float)i / (float)(n - 1) : l1; // (milesEq.flt steps the lerp once a frame; here over the buffer)
		for (uint32_t ch = 0; ch < nch; ch++) {
			float s = x[i * nch + ch], o = 0;
			ein += (double)s * s;
			if (l >= 0.001f)
				o += f->on[0] ? run_track(f, 0, ch, s * l) : s * l;
			if (1 - l >= 0.001f)
				o += f->on[1] ? run_track(f, 1, ch, s * (1 - l)) : s * (1 - l);
			y[i * nch + ch] = o;
			eout += (double)o * o;
		}
	}
	meter_in[f->ent] += ein;
	meter_out[f->ent] += eout;
}

static const void *const fx_vt[] = {
    (void *)fx_query, (void *)fx_addref, (void *)fx_release, (void *)fx_registration, (void *)fx_in_ok, (void *)fx_out_ok, (void *)fx_init,
    (void *)fx_reset, (void *)fx_lock,	(void *)fx_unlock, (void *)fx_process, (void *)fx_calc_in, (void *)fx_calc_out,
};

static EqFx *fx_new(int ent)
{
	EqFx *f = calloc(1, sizeof(EqFx));
	if (!f)
		return NULL;
	f->vt = fx_vt;
	f->refs = 1;
	f->ent = ent;
	f->gen = -1;
	f->lerp = eq_lerp;
	return f;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------- the reverb
// Miles's rooms (mss32.dll 7.0w's table, the EAX 1 environments): its master wet level, decay time (s), damping, predelay (s); and the shape of the I3DL2
// preset of the same name (XAudio2's xaudio2fx.h, the EAX 2 environments): RoomHF, Reflections, Reverb (mB), ReverbDelay (s), Diffusion, Density.
typedef struct {
	float wet, decay, damping, predelay;
	short roomhf, refl, rev;
	float revdelay, diffusion, density;
} Room;
static const char *const room_names[26] = {"generic", "paddedcell", "room", "bathroom", "livingroom", "stoneroom", "auditorium", "concerthall", "cave",
					   "arena", "hangar", "carpetedhallway", "hallway", "stonecorridor", "alley", "forest", "city", "mountains", "quarry",
					   "plain", "parkinglot", "sewerpipe", "underwater", "drugged", "dizzy", "psychotic"};
static const Room rooms[26] = {
    {0, 1.493f, 0.5f, 0.011f, -100, -2602, 200, 0.011f, 100, 100},	  {0.25f, 0.1f, 0.1f, 0.002f, -6000, -1204, 207, 0.002f, 100, 100},
    {0.417f, 0.4f, 0.666f, 0.003f, -454, -1646, 53, 0.003f, 100, 100}, {0.75f, 1.499f, 0.166f, 0.011f, -1200, -370, 1030, 0.011f, 100, 60},
    {0.208f, 0.478f, 0.1f, 0.004f, -6000, -1376, -1104, 0.004f, 100, 100}, {0.3f, 2.309f, 0.68f, 0.017f, -300, -711, 83, 0.017f, 100, 100},
    {0.403f, 4.279f, 0.5f, 0.03f, -476, -789, -289, 0.03f, 100, 100},	  {0.5f, 3.961f, 0.5f, 0.029f, -500, -1230, -2, 0.029f, 100, 100},
    {0.5f, 2.886f, 1.304f, 0.022f, 0, -602, -302, 0.022f, 100, 100},	  {0.361f, 7.284f, 0.332f, 0.03f, -698, -1166, 16, 0.03f, 100, 100},
    {0.5f, 10, 0.3f, 0.03f, -1000, -602, 198, 0.03f, 100, 100},		  {0.153f, 0.259f, 0.55f, 0.03f, -4000, -1831, -1630, 0.03f, 100, 100},
    {0.361f, 1.493f, 0.5f, 0.011f, -300, -1219, 441, 0.011f, 100, 100},  {0.444f, 2.697f, 0.638f, 0.02f, -237, -1214, 395, 0.02f, 100, 100},
    {0.25f, 1.752f, 0.776f, 0.011f, -270, -1204, -4, 0.011f, 100, 100},  {0.111f, 3.145f, 0.472f, 0.088f, -3300, -2560, -613, 0.088f, 79, 100},
    {0.111f, 2.767f, 0.224f, 0.011f, -800, -2273, -2217, 0.011f, 50, 100}, {0.2f, 0.8f, 0.2f, 0.3f, -2500, -2780, -2014, 0.1f, 27, 100},
    {0.55f, 3, 0.55f, 0.043f, -1000, -10000, 500, 0.025f, 100, 100},	  {0.12f, 0.8f, 0.18f, 0.1f, -2000, -2466, -2514, 0.1f, 21, 100},
    {0.208f, 1.652f, 1.5f, 0.012f, 0, -1363, -1153, 0.012f, 100, 100},	  {0.652f, 2.886f, 0.25f, 0.021f, -1000, 429, 648, 0.021f, 80, 60},
    {1, 1.499f, 0.1f, 0.011f, -4000, -449, 1700, 0.011f, 100, 100},	  {0.875f, 8.392f, 1.388f, 0.011f, 0, -115, 985, 0.03f, 50, 43},
    {0.139f, 10, 1.5f, 0.011f, -400, -1713, -613, 0.03f, 60, 36},	  {0.486f, 7.563f, 2.5f, 0.011f, -151, -626, 774, 0.03f, 50, 6},
};

// the native parameters: Miles's master wet as the room level (I3DL2 Room = 20 log10 wet), its decay, damping (as the HF decay ratio) and predelay, and the
// rest of the I3DL2 preset, through xaudio2fx.h's ReverbConvertI3DL2ToNative (the 2.7 layout: rear delay 5)
static void room_params(int room, XaReverb *p)
{
	const Room *r = &rooms[(unsigned)room < 26 ? room : 0];
	memset(p, 0, sizeof(*p));
	p->WetDryMix = 100;
	p->RearDelay = 5;
	p->PositionLeft = p->PositionRight = 6;
	p->PositionMatrixLeft = p->PositionMatrixRight = 27;
	p->RoomSize = 100;
	p->LowEQCutoff = 4;
	p->HighEQCutoff = 6;
	double main_mb = r->wet > 0.0001f ? 2000 * log10(r->wet) : -10000;
	p->RoomFilterMain = clampf((float)(main_mb / 100), -100, 0);
	p->RoomFilterHF = clampf(r->roomhf / 100.0f, -100, 0);
	p->RoomFilterFreq = 5000;
	float ratio = clampf(r->damping, 0.1f, 2), decay = r->decay;
	if (ratio >= 1) {
		int index = (int)(-4.0 * log10(ratio));
		if (index < -8)
			index = -8;
		p->LowEQGain = (uint8_t)(index < 0 ? index + 8 : 8);
		p->HighEQGain = 8;
		decay *= ratio;
	} else {
		int index = (int)(4.0 * log10(ratio));
		if (index < -8)
			index = -8;
		p->LowEQGain = 8;
		p->HighEQGain = (uint8_t)(index < 0 ? index + 8 : 8);
	}
	p->DecayTime = decay < 0.1f ? 0.1f : decay;
	float refl = r->predelay * 1000;
	p->ReflectionsDelay = (uint32_t)(refl >= 300 ? 299 : refl <= 1 ? 1 : refl);
	float rev = r->revdelay * 1000;
	p->ReverbDelay = (uint8_t)(rev >= 85 ? 84 : rev < 0 ? 0 : rev);
	p->ReflectionsGain = clampf(r->refl / 100.0f, -100, 20);
	p->ReverbGain = clampf(r->rev / 100.0f, -100, 20);
	p->EarlyDiffusion = p->LateDiffusion = (uint8_t)(15 * r->diffusion / 100);
	p->Density = r->density;
}

// -------------------------------------------------------------------------------------------------------------------------------------- voices and the engine
typedef struct {
	void *voice; // NULL: free
	int chan;
	uint32_t aflags; // the alias's flags when the voice was made
	int sends;	 // it sends to the reverb too
	uint32_t src, dst; // the last matrix the game gave it for the mastering voice (0: none yet)
	float m[64];
} Rec;

static Rec recs[NCHAN];
static CRITICAL_SECTION lock;
static int pending_chan = -1; // the channel whose voice 0x2aea50 / 0x2aec00 is making (the game's sound thread)
static DWORD pending_thread;

static void *xa_vt[XA_VT_SLOTS], *const *xa_vt_orig;
static void *vo_vt[VO_VT_SLOTS], *const *vo_vt_orig;
static void *ma_vt[VO_VT_SLOTS], *const *ma_vt_orig;
static void *submix, *submix_engine; // the reverb's voice, and the engine it belongs to
static uint32_t submix_ch, submix_out; // the reverb's channels in (the sends) and out (to the mastering voice)
static int room_applied = -1;
static float dry_applied = -1, wet_applied = -1;
static LONG voices_made, voices_fx, voices_failed;
static void (*mkvoice_orig)(int, const WAVEFORMATEX *);
static void (*mkstream_orig)(int);

static void **engine(void) { return *(void ***)(exe + XR(REF_SND_XAUDIO2)); }
static void *master(void) { return *(void **)(exe + XR(REF_SND_MASTER)); }
static float *effect(void) { return *(float **)(exe + XR(REF_SND_EFFECT)); }
static uint32_t alias_flags(int chan)
{
	const uint8_t *alias = *(const uint8_t **)(exe + XR(REF_SND_CHANINFO) + (size_t)chan * 0xd0);
	return alias ? *(const uint32_t *)(alias + 0x50) : 0;
}

static Rec *rec_of(void *voice)
{
	for (int i = 0; i < NCHAN; i++)
		if (recs[i].voice == voice)
			return &recs[i];
	return NULL;
}

static float dry_level(const Rec *r)
{
	const float *e = effect();
	return (r->aflags & 0x8) || !e ? 1.0f : clampf(e[1], 0, 1);
}
static float wet_level(const Rec *r)
{
	const float *e = effect();
	return !reverb_enabled || (r->aflags & 0x10) || !e ? 0.0f : clampf(e[4], 0, 1);
}

// the game's matrix for the mastering voice, times the dry level; and to the reverb, the wet level times the loudness the dry matrix gives each side
static HRESULT rec_apply(Rec *r, UINT32 op)
{
	SetMatrixFn set = (SetMatrixFn)vo_vt_orig[VO_SET_MATRIX];
	uint32_t src = r->src, dst = r->dst;
	float m[64], send[2 * 8];
	float dry = dry_level(r);
	for (uint32_t i = 0; i < src * dst; i++)
		m[i] = r->m[i] * dry;
	HRESULT hr = set(r->voice, master(), src, dst, m, op);
	if (!r->sends || !submix)
		return hr;
	float wet = wet_level(r);
	for (uint32_t c = 0; c < src; c++) {
		float left = 0, right = 0;
		for (uint32_t d = 0; d < dst; d++) {
			float v = r->m[d * src + c];
			v *= v;
			if (dst >= 6 && d == 3)
				continue; // LFE
			if (dst == 1 || (dst >= 6 && d == 2))
				left += v * 0.5f, right += v * 0.5f; // mono, centre
			else if (d % 2 == 0)
				left += v;
			else
				right += v;
		}
		left = sqrtf(left) * wet, right = sqrtf(right) * wet;
		if (submix_ch == 2)
			send[0 * src + c] = left, send[1 * src + c] = right;
		else
			send[c] = sqrtf((left * left + right * right) * 0.5f);
	}
	set(r->voice, submix, src, submix_ch, send, op);
	return hr;
}

static HRESULT vo_set_matrix(void *voice, void *dest, UINT32 src, UINT32 dst, const float *m, UINT32 op)
{
	EnterCriticalSection(&lock);
	Rec *r = rec_of(voice);
	void *ma = master();
	if (!r || (dest && dest != ma) || !m || src * dst > 64 || src > 8) {
		LeaveCriticalSection(&lock);
		return ((SetMatrixFn)vo_vt_orig[VO_SET_MATRIX])(voice, dest ? dest : (r && r->sends ? ma : dest), src, dst, m, op);
	}
	r->src = src, r->dst = dst;
	memcpy(r->m, m, sizeof(float) * src * dst);
	HRESULT hr = rec_apply(r, op);
	LeaveCriticalSection(&lock);
	return hr;
}

static void vo_destroy(void *voice)
{
	EnterCriticalSection(&lock);
	Rec *r = rec_of(voice);
	if (r)
		memset(r, 0, sizeof(*r));
	LeaveCriticalSection(&lock);
	((DestroyFn)vo_vt_orig[VO_DESTROY])(voice);
}

// the mastering voice goes (the sound system shuts down or restarts): the reverb first, or XAudio2 keeps the mastering voice
static void ma_destroy(void *voice)
{
	EnterCriticalSection(&lock);
	if (submix) {
		XaSend one = {0, voice};
		XaSends only = {1, &one};
		for (int i = 0; i < NCHAN; i++)
			if (recs[i].voice && recs[i].sends) {
				((SetOutputsFn)vo_vt_orig[VO_SET_OUTPUTS])(recs[i].voice, &only);
				recs[i].sends = 0;
			}
		((DestroyFn)vt_of(submix)[VO_DESTROY])(submix);
		submix = NULL;
		submix_engine = NULL;
		room_applied = -1;
		log_printf("sndfx: the sound system shuts down: reverb voice destroyed");
	}
	*(void *const **)voice = ma_vt_orig;
	LeaveCriticalSection(&lock);
	((DestroyFn)ma_vt_orig[VO_DESTROY])(voice);
}

static void apply_room(int room)
{
	if (!submix || room == room_applied)
		return;
	XaReverb p;
	room_params(room, &p);
	HRESULT hr = ((SetEffectParamsFn)vt_of(submix)[VO_SET_EFFECT_PARAMS])(submix, 0, &p, sizeof(p), 0);
	log_printf("sndfx: room %s (%d): decay %.2f s, level %.1f dB, predelay %u ms%s", room_names[(unsigned)room < 26 ? room : 0], room, p.DecayTime,
		   p.RoomFilterMain, p.ReflectionsDelay, SUCCEEDED(hr) ? "" : " - XAudio2 refused it");
	room_applied = room;
}

static int make_submix(void **xa)
{
	HMODULE m = GetModuleHandleW(L"XAudio2_7.dll");
	HRESULT(WINAPI * get)(REFCLSID, REFIID, void **) = m ? (HRESULT(WINAPI *)(REFCLSID, REFIID, void **))(void *)GetProcAddress(m, "DllGetClassObject") : NULL;
	IClassFactory *cf = NULL;
	IUnknown *fx = NULL;
	if (!get || FAILED(get(&CLSID_AudioReverb27, &IID_IClassFactory_, (void **)&cf)) || !cf) {
		log_printf("sndfx: XAudio2 2.7's reverb is not there (XAudio2_7.dll %p): no reverb", (void *)m);
		return 0;
	}
	HRESULT hr = cf->lpVtbl->CreateInstance(cf, NULL, &IID_IUnknown_, (void **)&fx);
	cf->lpVtbl->Release(cf);
	if (FAILED(hr) || !fx) {
		log_printf("sndfx: the reverb could not be made (0x%08lx): no reverb", (unsigned long)hr);
		return 0;
	}
	EqFx *meter = fx_new(-2), *meter_in_fx = fx_new(-3);
	XaDetails md = {0};
	((DetailsFn)vt_of(master())[VO_DETAILS])(master(), &md);
	void *sub = NULL;
	// XAudio2's reverb takes mono or stereo and gives the same, or 5.1: on a 5.1 mastering voice (the game's "5.1 speakers", or Windows set to 5.1) it fills
	// all the speakers (owner, 2026-12-19); its own output goes to the mastering voice as it is
	for (uint32_t ch = 2; ch >= 1 && !sub; ch--) { // stereo, else mono (the SDK's own sample runs it mono)
		for (int surround = md.channels == 6; surround >= 0 && !sub; surround--) {
			const uint32_t out = surround ? 6 : ch;
			XaEffect fxs[3] = {{meter_in_fx, TRUE, ch}, {fx, TRUE, out}, {meter, TRUE, out}};
			XaChain chain = {3, fxs};
			if (!meter || !meter_in_fx)
				chain.count = 1, chain.effects = &fxs[1];
			hr = ((CreateSubmixFn)xa_vt_orig[XA_CREATE_SUBMIX])(xa, &sub, ch, md.rate ? md.rate : 48000, 0, 0, NULL, &chain);
			if (SUCCEEDED(hr) && sub)
				submix_ch = ch, submix_out = out;
			else
				sub = NULL;
		}
	}
	fx->lpVtbl->Release(fx);
	if (meter)
		fx_release(meter);
	if (meter_in_fx)
		fx_release(meter_in_fx);
	if (!sub) {
		log_printf("sndfx: the reverb voice could not be made (0x%08lx): no reverb", (unsigned long)hr);
		return 0;
	}
	submix = sub;
	submix_engine = xa;
	room_applied = -1;
	log_printf("sndfx: reverb voice made: %u channel(s) in, %u out, at %u Hz (the mastering voice: %u channels)", submix_ch, submix_out, md.rate, md.channels);
	master_ch = md.channels;
	return 1;
}

// A level meter on the mastering voice (the report: how loud the whole mix is and how much of it the device clips). Put on by the
// first report only (mw2coop_sndfx), never in a plain game: a QA measurement, not a part of the sound.
static void master_meter_on(void)
{
	static int tried;
	if (tried || !submix || !master() || !master_ch)
		return;
	tried = 1;
	EqFx *mm = fx_new(-4);
	if (!mm)
		return;
	XaEffect me = {mm, TRUE, master_ch};
	XaChain mc = {1, &me};
	HRESULT mh = ((SetChainFn)vt_of(master())[VO_SET_CHAIN])(master(), &mc);
	log_printf("sndfx: the mastering voice's level meter %s (0x%08lx): the next report says how loud the mix is", SUCCEEDED(mh) ? "is on" : "could not be set", (unsigned long)mh);
	fx_release(mm);
}

static HRESULT xa_create_source(void *xa, void **voice, const WAVEFORMATEX *fmt, UINT32 flags, float maxfr, void *cb, const XaSends *sends, const XaChain *chain)
{
	CreateSourceFn orig = (CreateSourceFn)xa_vt_orig[XA_CREATE_SOURCE];
	int chan = GetCurrentThreadId() == pending_thread ? pending_chan : -1;
	if (chan < 0 || chan >= NCHAN || sends || chain || !voice || !fmt || !master())
		return orig(xa, voice, fmt, flags, maxfr, cb, sends, chain);
	uint32_t af = alias_flags(chan);
	int ent = (int)((af >> 9) & 0x3f);
	EqFx *fx = fx_new(ent);
	XaSend sd[2] = {{0, master()}, {0, submix}};
	XaSends vs = {submix ? 2 : 1, sd};
	XaEffect ed = {fx, TRUE, fmt->nChannels};
	XaChain ec = {1, &ed};
	HRESULT hr = orig(xa, voice, fmt, flags, maxfr, cb, &vs, fx ? &ec : NULL);
	int with_fx = fx != NULL, with_sends = submix != NULL;
	if (FAILED(hr) && fx) { // the equalizer refused: the reverb alone
		with_fx = 0;
		hr = orig(xa, voice, fmt, flags, maxfr, cb, &vs, NULL);
	}
	if (FAILED(hr)) {
		if (InterlockedIncrement(&voices_failed) <= 3)
			log_printf("sndfx: a voice with the effects could not be made (0x%08lx, %u ch %u Hz tag %u): made without", (unsigned long)hr, fmt->nChannels,
				   (unsigned)fmt->nSamplesPerSec, fmt->wFormatTag);
		if (fx)
			fx_release(fx);
		return orig(xa, voice, fmt, flags, maxfr, cb, NULL, NULL);
	}
	if (fx)
		fx_release(fx); // (the voice holds it)
	void *v = *voice;
	InterlockedIncrement(&voices_made);
	if (with_fx)
		InterlockedIncrement(&voices_fx);
	EnterCriticalSection(&lock);
	if (!vo_vt_orig) {
		vo_vt_orig = vt_of(v);
		memcpy(vo_vt, vo_vt_orig, sizeof(vo_vt));
		vo_vt[VO_SET_MATRIX] = (void *)vo_set_matrix;
		vo_vt[VO_DESTROY] = (void *)vo_destroy;
	}
	if (vt_of(v) == vo_vt_orig) {
		Rec *r = &recs[chan];
		memset(r, 0, sizeof(*r));
		r->voice = v;
		r->chan = chan;
		r->aflags = af;
		r->sends = with_sends;
		*(void **)v = vo_vt;
		if (with_sends) { // nothing to the reverb until the game sets the voice's matrix
			float zero[2 * 8] = {0};
			((SetMatrixFn)vo_vt_orig[VO_SET_MATRIX])(v, submix, fmt->nChannels <= 8 ? fmt->nChannels : 1, submix_ch, zero, 0);
		}
	}
	LeaveCriticalSection(&lock);
	return hr;
}

// (the game's sound thread, before it makes a voice) the engine's methods, the reverb voice and the mastering voice's DestroyVoice, for the engine there is now
static void ensure_engine(void)
{
	void **xa = engine();
	void *ma = master();
	if (!xa || !ma)
		return;
	EnterCriticalSection(&lock);
	if (vt_of(xa) != (void *const *)xa_vt) {
		if (!xa_vt_orig || vt_of(xa) != xa_vt_orig) {
			xa_vt_orig = vt_of(xa);
			memcpy(xa_vt, xa_vt_orig, sizeof(xa_vt));
			xa_vt[XA_CREATE_SOURCE] = (void *)xa_create_source;
		}
		*(void **)xa = xa_vt;
		log_printf("sndfx: the game's XAudio2 engine %p: new voices get the equalizer and the reverb send", (void *)xa);
	}
	if (!submix || submix_engine != xa) {
		submix = NULL;
		make_submix(xa);
	}
	if (vt_of(ma) != (void *const *)ma_vt) {
		ma_vt_orig = vt_of(ma);
		memcpy(ma_vt, ma_vt_orig, sizeof(ma_vt));
		ma_vt[VO_DESTROY] = (void *)ma_destroy;
		*(void **)ma = ma_vt;
	}
	const float *e = effect();
	if (e)
		apply_room(*(const int *)e);
	LeaveCriticalSection(&lock);
}

static void mkvoice_hook(int chan, const WAVEFORMATEX *fmt)
{
	ensure_engine();
	pending_thread = GetCurrentThreadId();
	pending_chan = chan;
	mkvoice_orig(chan, fmt);
	pending_chan = -1;
}

static void mkstream_hook(int chan)
{
	ensure_engine();
	pending_thread = GetCurrentThreadId();
	pending_chan = chan;
	mkstream_orig(chan);
	pending_chan = -1;
}

// ---------------------------------------------------------------------------------------------------- the game's empty calls, now doing what the 32-bit game does
static void room_hook(int room)
{
	EnterCriticalSection(&lock);
	apply_room(room);
	LeaveCriticalSection(&lock);
}

static DWORD dvars_at;
static int fade_ms = -1;		      // the game time the running fade has taken so far (-1: none runs)
static float fade_dry0, fade_wet0;	      // its levels when it began
// SND_UpdateRoomEffects(msec), the platform's part: every voice of the game gets the effect's dry and wet levels. The fade of those levels to their goals is
// SND_Update's own code right after this call (0x23f16e, rate * msec a frame); this file faded them too until 2026-12-19, and every fade ran twice as fast
// (found comparing a community sound fix DLL with this file). The log says how long each fade took in game time: setReverb's fade time.
static void room_effects_hook(int msec)
{
	sndpos_frame(); // (the streams' played counts: src/sndpos.c)
	DWORD now = GetTickCount();
	if (now - dvars_at > 1000) {
		char v[32];
		dvars_at = now;
		if (game_dvar_raw("snd_enableReverb", v, sizeof(v)))
			reverb_enabled = atoi(v) != 0;
		if (game_dvar_raw("snd_enableEq", v, sizeof(v)))
			eq_enabled = atoi(v) != 0;
	}
	float *e = effect();
	if (!e)
		return;
	const float *dry = &e[1], *dryrate = &e[3], *wet = &e[4], *wetrate = &e[6];
	if (*dryrate != 0 || *wetrate != 0) { // (the game moves the levels by this frame's msec after this call)
		if (fade_ms < 0)
			fade_ms = 0, fade_dry0 = *dry, fade_wet0 = *wet;
		fade_ms += msec;
	} else if (fade_ms >= 0) {
		log_printf("sndfx: a reverb fade took %d ms of game time (dry %.2f -> %.2f, wet %.2f -> %.2f)", fade_ms, fade_dry0, *dry, fade_wet0, *wet);
		fade_ms = -1;
	}
	EnterCriticalSection(&lock);
	apply_room(*(const int *)e);
	float w = reverb_enabled ? *wet : 0;
	if (*dry != dry_applied || w != wet_applied) {
		if (fabsf(*dry - dry_applied) > 0.05f || fabsf(w - wet_applied) > 0.05f || *dryrate == 0)
			; // (logged below when the fade ends)
		dry_applied = *dry, wet_applied = w;
		for (int i = 0; i < NCHAN; i++)
			if (recs[i].voice && recs[i].src)
				rec_apply(&recs[i], 0);
		if (*dryrate == 0 && *wetrate == 0)
			log_printf("sndfx: reverb levels dry %.2f wet %.2f", *dry, w);
	}
	LeaveCriticalSection(&lock);
}

// ------------------------------------------------------------------------------------------------------------------------------- saved games and checkpoints
// The 32-bit game writes the lerp and the whole table into the saved game (SND_SaveEq). Writing them into the 64-bit one would make its saves unreadable for
// the game without the mod; so the table is kept here instead, by the map and level time of the save: in memory, and in mw2coop\sndeq.txt for a save loaded
// after the game was closed (Continue, a save from the menu). The restore runs from the first sound update after the save's server state is back
// (0x23f079); until 2026-12-19 only the sound system's own restart (0x23bf51) was hooked, and a loaded checkpoint never got its equalizer back.
// The file: "S <map> <level time> <lerp>" per save, newest last, then a "B <track> <entchannel> <band> <type> <gain> <freq> <q>" line per enabled band.
typedef struct {
	int used, time;
	char map[64];
	float lerp;
	Band b[2][NCHAN][3];
} Snap;
#define NSNAPS 32
static Snap snaps[NSNAPS]; // a ring; the file holds them oldest first
static int snap_next, snaps_read;

static int level_time(void);
static void current_map(char *out, int size)
{
	if (!game_dvar_raw("mapname", out, size))
		out[0] = 0;
}

static int map_name_ok(const char *s)
{
	if (!*s)
		return 0;
	for (; *s; s++)
		if (!(*s == '_' || (*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')))
			return 0;
	return 1;
}

static void snaps_path(char *out, int size)
{
	char dir[MAX_PATH];
	DWORD n = GetModuleFileNameA(NULL, dir, sizeof(dir));
	while (n > 0 && dir[n - 1] != '\\')
		n--;
	dir[n] = 0;
	snprintf(out, (size_t)size, "%smw2coop\\sndeq.txt", dir);
}

static void snaps_read_file(void)
{
	snaps_read = 1;
	char path[MAX_PATH], line[256];
	snaps_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	Snap *cur = NULL;
	int n = 0;
	while (fgets(line, sizeof(line), f)) {
		char map[64];
		int time, t, c, k, type;
		float lerp, gain, freq, q;
		if (sscanf(line, "S %63s %d %f", map, &time, &lerp) == 3 && map_name_ok(map)) {
			for (int i = 0; i < NSNAPS; i++) // (a file written before saves of the same map and time replaced each other)
				if (snaps[i].used && snaps[i].time == time && strcmp(snaps[i].map, map) == 0)
					snaps[i].used = 0;
			cur = &snaps[snap_next];
			snap_next = (snap_next + 1) % NSNAPS;
			memset(cur, 0, sizeof(*cur));
			cur->used = 1, cur->time = time, cur->lerp = clampf(lerp, 0, 1);
			lstrcpynA(cur->map, map, sizeof(cur->map));
			n++;
		} else if (cur && sscanf(line, "B %d %d %d %d %f %f %f", &t, &c, &k, &type, &gain, &freq, &q) == 7 && t >= 0 && t < 2 && c >= 0 && c < NCHAN && k >= 0 &&
			   k < 3 && type >= 0 && type <= 4) {
			Band *band = &cur->b[t][c][k];
			band->enabled = 1, band->type = type, band->gain = clampf(gain, -30, 30), band->freq = clampf(freq, 0, 20000), band->q = clampf(q, 0.01f, 100);
		}
	}
	fclose(f);
	log_printf("sndfx: %d saved games' equalizers read from %s", n, path);
}

static void snaps_write_file(void)
{
	char path[MAX_PATH], tmp[MAX_PATH + 8];
	snaps_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f)
		return;
	for (int i = 0; i < NSNAPS; i++) {
		const Snap *sn = &snaps[(snap_next + i) % NSNAPS];
		if (!sn->used || !map_name_ok(sn->map))
			continue;
		fprintf(f, "S %s %d %.4f\n", sn->map, sn->time, sn->lerp);
		for (int t = 0; t < 2; t++)
			for (int c = 0; c < NCHAN; c++)
				for (int k = 0; k < 3; k++)
					if (sn->b[t][c][k].enabled)
						fprintf(f, "B %d %d %d %d %g %g %g\n", t, c, k, sn->b[t][c][k].type, sn->b[t][c][k].gain, sn->b[t][c][k].freq, sn->b[t][c][k].q);
	}
	int ok = fclose(f) == 0;
	if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
		DeleteFileA(tmp);
		log_printf("sndfx: the saved games' equalizers could not be written to %s", path);
	}
}

static void eq_save_hook(void *memfile)
{
	(void)memfile;
	if (!snaps_read)
		snaps_read_file();
	char map[64];
	const int t = level_time();
	current_map(map, sizeof(map));
	for (int i = 0; i < NSNAPS; i++) // a save of the same map at the same level time (each level's first autosave, a session played again) takes the old one's place
		if (snaps[i].used && snaps[i].time == t && strcmp(snaps[i].map, map) == 0)
			snaps[i].used = 0;
	Snap *s = &snaps[snap_next];
	snap_next = (snap_next + 1) % NSNAPS;
	s->used = 1;
	s->time = t;
	lstrcpynA(s->map, map, sizeof(s->map));
	s->lerp = eq_lerp;
	memcpy(s->b, eqb, sizeof(eqb));
	int bands = 0;
	for (int t = 0; t < 2; t++)
		for (int c = 0; c < NCHAN; c++)
			for (int k = 0; k < 3; k++)
				bands += eqb[t][c][k].enabled;
	snaps_write_file();
	log_printf("sndfx: the equalizer of a saved game kept (%s, level time %d, lerp %.2f, %d bands on)", s->map, s->time, s->lerp, bands);
}

static void eq_load(const char *how)
{
	if (!snaps_read)
		snaps_read_file();
	char map[64];
	int t = level_time();
	current_map(map, sizeof(map));
	Snap *best = NULL;
	for (int i = 0; i < NSNAPS; i++) {
		Snap *s = &snaps[(snap_next + i) % NSNAPS]; // (oldest first: of two at the same time, the newer wins)
		// the save's own time, or a little before now: the restore runs from the first sound update after the load, a frame or two on
		if (s->used && strcmp(s->map, map) == 0 && s->time <= t + 100 && t - s->time <= 3000 && (!best || s->time >= best->time))
			best = s;
	}
	if (!best) {
		log_printf("sndfx: %s: a saved game of %s (level time %d) the equalizer was not kept for: left as it is", how, map, t);
		return;
	}
	eq_begin();
	memcpy(eqb, best->b, sizeof(eqb));
	eq_end();
	eq_lerp = best->lerp;
	int bands = 0;
	for (int k = 0; k < 2 * NCHAN * 3; k++)
		bands += (&eqb[0][0][0])[k].enabled;
	log_printf("sndfx: %s: the saved game's equalizer is back (%s, level time %d, saved at %d, lerp %.2f, %d bands on)", how, map, t, best->time, best->lerp, bands);
}
static void eq_load_hook(void *memfile)
{
	(void)memfile;
	eq_load("a saved game's load");
}
static void eq_restart_hook(void *memfile)
{
	(void)memfile;
	eq_load("the sound system's restart");
}

// ----------------------------------------------------------------------------------------------------------------------------------------------- QA command
static double db(double e, double frames)
{
	return e > 0 && frames > 0 ? 10 * log10(e / frames) : -200;
}

static void report_f(void)
{
	master_meter_on();
	const float *e = effect();
	int live = 0, sends = 0, wet = 0;
	EnterCriticalSection(&lock);
	for (int i = 0; i < NCHAN; i++)
		if (recs[i].voice)
			live++, sends += recs[i].sends, wet += recs[i].sends && wet_level(&recs[i]) > 0;
	LeaveCriticalSection(&lock);
	int bands = 0;
	for (int t = 0; t < 2; t++)
		for (int c = 0; c < NCHAN; c++)
			for (int b = 0; b < 3; b++)
				bands += eqb[t][c][b].enabled;
	log_printf("sndfx report: engine hooked %d, reverb voice %p (%u ch in, %u out; back speakers %.1f dB), room %d, dry %.2f wet %.2f (reverb %s, eq %s), eq lerp %.2f, bands on %d; voices made %ld "
		   "(with eq %ld, failed %ld), live %d (reverb sends %d, wet now %d); reverb in %.1f dB, out %.1f dB over %ld frames",
		   xa_vt_orig != NULL, submix, submix_ch, submix_out, db(meter_rev_rear, meter_frames_rev), e ? *(const int *)e : -1, e ? e[1] : 0, e ? e[4] : 0, reverb_enabled ? "on" : "off",
		   eq_enabled ? "on" : "off", eq_lerp, bands, voices_made, voices_fx, voices_failed, live, sends, wet, db(meter_rev_in, meter_frames_rev), db(meter_rev, meter_frames_rev),
		   meter_frames_rev);
	for (int c = 0; c < NCHAN; c++)
		if (meter_in[c] > 0)
			log_printf("sndfx report: entchannel %d: in %.1f dB, out %.1f dB (%+.1f)", c, 10 * log10(meter_in[c]), meter_out[c] > 0 ? 10 * log10(meter_out[c]) : -200,
				   meter_out[c] > 0 ? 10 * log10(meter_out[c] / meter_in[c]) : -200);
	if (master_frames)
		log_printf("sndfx report: master %.1f dB, peak %.1f dBFS, %ld samples beyond full scale (%.3f%%) in %ld frames", db(meter_master, master_frames),
			   master_peak > 0 ? 20 * log10(master_peak) : -200, (long)master_over, master_frames ? 100.0 * master_over / ((double)master_frames * master_ch) : 0, (long)master_frames);
	meter_master = 0;
	master_frames = master_over = 0;
	master_peak = 0;
	memset((void *)meter_in, 0, sizeof(meter_in));
	memset((void *)meter_out, 0, sizeof(meter_out));
	meter_rev = meter_rev_in = meter_rev_rear = 0;
	meter_frames_rev = 0;
}
static cmd_function_t report_cmd = {NULL, "mw2coop_sndfx", NULL, NULL, report_f CMD_NODE_FLAG};

// ------------------------------------------------------------------------------------------------------------------------------------------------- install
static int hook_empty_call(unsigned site_ref, void *fn, const char *what)
{
	uint8_t *site = exe + XR(site_ref);
	void *orig = NULL;
	if (!addr_resolved(site_ref) || site[0] != 0xe8 || site + 5 + *(const int32_t *)(site + 1) != exe + XR(REF_SND_EMPTY) || !hook_call(site, fn, &orig)) {
		log_printf("sndfx: %s (rva 0x%x) is not the empty call this file knows: not hooked", what, site_ref);
		return 0;
	}
	return 1;
}

static int level_time(void) { return *(const int *)(exe + XR(REF_SND_LEVELTIME)); }

void sndfx_install(void)
{
	exe = (uint8_t *)GetModuleHandleA(NULL);
	InitializeCriticalSection(&lock);
	HMODULE ole = GetModuleHandleA("ole32.dll");
	if (!ole)
		ole = LoadLibraryA("ole32.dll");
	co_alloc = ole ? (void *(WINAPI *)(SIZE_T))(void *)GetProcAddress(ole, "CoTaskMemAlloc") : NULL;
	static const uint8_t mkvoice_bytes[] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x40, 0x48, 0x63, 0xd9, 0x45, 0x33, 0xc9, 0x8d, 0x43, 0xd8, 0x83, 0xf8, 0x0b};
	static const uint8_t mkstream_bytes[] = {0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
	if (!co_alloc || !addr_resolved(REF_SND_LEVELTIME) || !addr_resolved(REF_SND_XAUDIO2) || !addr_resolved(REF_SND_MASTER) || !addr_resolved(REF_SND_CHANINFO) || !addr_resolved(REF_SND_EFFECT) ||
	    !addr_resolved(REF_SND_MKVOICE) || !addr_resolved(REF_SND_MKSTREAM) || !addr_resolved(REF_SND_EMPTY)) {
		log_printf("sndfx: the sound system's addresses are not all known in this build: no reverb or equalizer");
		return;
	}
	if (!hook_function(exe + XR(REF_SND_MKVOICE), mkvoice_bytes, sizeof(mkvoice_bytes), (void *)mkvoice_hook, (void **)&mkvoice_orig) ||
	    !hook_function(exe + XR(REF_SND_MKSTREAM), mkstream_bytes, sizeof(mkstream_bytes), (void *)mkstream_hook, (void **)&mkstream_orig)) {
		log_printf("sndfx: the voice functions are not as expected: no reverb or equalizer");
		return;
	}
	int n = 0;
	n += hook_empty_call(REF_SND_ROOMFX, (void *)room_effects_hook, "SND_UpdateRoomEffects");
	n += hook_empty_call(REF_SND_ROOM1, (void *)room_hook, "SND_SetRoomtype (set)");
	n += hook_empty_call(REF_SND_ROOM2, (void *)room_hook, "SND_SetRoomtype (deactivate)");
	n += hook_empty_call(REF_SND_ROOM3, (void *)room_hook, "SND_SetRoomtype (load)");
	n += hook_empty_call(REF_SND_ROOM4, (void *)room_hook, "SND_SetRoomtype (console)");
	n += hook_empty_call(REF_SND_EQSET1, (void *)eq_set, "SND_SetEqParams");
	n += hook_empty_call(REF_SND_EQSET2, (void *)eq_set, "SND_SetEqParams (console)");
	n += hook_empty_call(REF_SND_EQOFF1, (void *)eq_disable, "SND_DisableEq (all)");
	n += hook_empty_call(REF_SND_EQOFF2, (void *)eq_disable, "SND_DisableEq (channel)");
	n += hook_empty_call(REF_SND_EQOFF3, (void *)eq_disable, "SND_DisableEq (band)");
	n += hook_empty_call(REF_SND_EQOFF4, (void *)eq_disable, "SND_DisableEq (console)");
	n += hook_empty_call(REF_SND_EQOFF5, (void *)eq_disable, "SND_DisableEq (console band)");
	n += hook_empty_call(REF_SND_EQRESET, (void *)eq_reset_hook, "SND_DisableEq (level reset)");
	n += hook_empty_call(REF_SND_EQLERP, (void *)eq_lerp_hook, "SND_SetEqLerp");
	n += hook_empty_call(REF_SND_EQSAVE, (void *)eq_save_hook, "SND_SaveEq");
	n += hook_empty_call(REF_SND_EQLOAD, (void *)eq_restart_hook, "SND_RestoreEq (the sound system's restart)");
	n += hook_empty_call(REF_SND_EQLOAD2, (void *)eq_load_hook, "SND_RestoreEq (a saved game's load)");
	game_add_command(&report_cmd);
	log_printf("sndfx: reverb and equalizer hooked (%d of 17 calls); they come in with the next sound the game starts", n);
}
#endif
