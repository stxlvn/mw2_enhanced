// Cinematic look ([display] cinematic=<0-100>, the Enhanced page's row; 0 = off, the default): a colour grade over the world picture, never over the HUD,
// the menus or the movies (owner 2026-12-01: "for DX9 the first way, for DX11 and 12 the second").
//
// Direct3D 9 (every build): the game's own film post effect, nudged from the level's values before the frame's film constants are made from them. The view's
// set-up fills the refdef's film block each frame from the level's vision set (or the r_filmTweak* dvars), applies r_desaturation / r_contrast / r_brightness, puts
// in identity values when the vision set has no film, and then calls the function that turns the block into shader constants (64-bit rva 0x4440: rcx = the
// refdef, only rcx is read; 32-bit official VA 0x505630 / iw4x-sp 1.0.159 VA 0x505f80: ecx = the refdef, ends with a plain ret). That call is the hook:
//   64-bit:  call 0x4440 at rva 0x4f3c (the film block at refdef +0x220)
//   32-bit:  the tail jump to it at official rva 0x105a88 (VA 0x505a88; 1.0.159 VA 0x5063d8, after `mov ecx, eax; add esp, 4`; the block at refdef +0x218)
// The block (both builds, from its first byte): +0 enable (byte), +4 brightness, +8 contrast (around mid grey: the constant is brightness + 0.5 - contrast / 2),
// +0xc desaturation, +0x10 desaturation of the dark end, +0x14 invert (byte), +0x18 dark tint, +0x24 medium tint, +0x30 light tint (rgb multipliers by
// luminance). The block is filled again every frame, so the nudge never adds up. A level without film gets the film switched on with the game's identity values
// and then the same nudge.
//
// The mod's own DirectX 11 / 12 renderers: the film block stays the level's (the game's film pass runs there too), and the mod draws its own grade over the
// view (src/dx/natdraw11.c / natdraw12.c nd_grade, called at the start of the frame's 2D list by src/native.c), with a vignette the film cannot do.
#include <windows.h>
#include <stdint.h>

#include "addr.h"
#include "cinema.h"
#include "dx/natboot.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "settings.h"

#ifdef _WIN64
#define REF_CIN_FILM_CALL 0x4f3c // call 0x4440 (the film constants), rcx = the refdef
#define FILM_OFF 0x220
typedef void (*film_fn)(uint8_t *);
#define FILM_CC
#else
#define REF_CIN_FILM_CALL 0x105a88 // VA 0x505a88: jmp 0x505630 (the film constants), ecx = the refdef
#define FILM_OFF 0x218
#define FILM_CC __fastcall
typedef void(__fastcall *film_fn)(uint8_t *);
#endif

static film_fn film_orig;
static volatile LONG film_calls, film_graded;

// the level's film, nudged by s (0..1): more contrast, a little less colour, cooler shadows, warmer highlights
static void grade_block(uint8_t *f, float s)
{
	float *v = (float *)f;
	if (!f[0])
		f[0] = 1; // (the game put identity values in: brightness 0, contrast 1, no desaturation, tints 1)
	v[1] -= 0.012f * s;			 // brightness: slightly deeper blacks
	v[2] *= 1.0f + 0.15f * s;		 // contrast
	v[3] += (1.0f - v[3]) * 0.18f * s; // desaturation (the extra contrast alone makes the colours stronger)
	float *dark = (float *)(f + 0x18), *light = (float *)(f + 0x30);
	dark[0] *= 1.0f - 0.08f * s;
	dark[1] *= 1.0f - 0.01f * s;
	dark[2] *= 1.0f + 0.08f * s;
	light[0] *= 1.0f + 0.06f * s;
	light[1] *= 1.0f + 0.015f * s;
	light[2] *= 1.0f - 0.07f * s;
}

static void FILM_CC film_hook(uint8_t *refdef)
{
	const int pct = settings_cinematic();
	InterlockedIncrement(&film_calls);
	if (pct > 0 && !natboot_active()) {
		grade_block(refdef + FILM_OFF, (float)pct / 100.0f);
		InterlockedIncrement(&film_graded);
	}
	film_orig(refdef);
}

void cinema_install(void)
{
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	if (!addr_resolved(REF_CIN_FILM_CALL)) {
		log_printf("cinema: the film constants' call was not found in this build: no cinematic look on Direct3D 9");
		return;
	}
	uint8_t *site = base + XR(REF_CIN_FILM_CALL);
#ifdef _WIN64
	const uint8_t want = 0xe8; // call
#else
	const uint8_t want = 0xe9; // jmp (a tail call)
#endif
	if (site[0] != want || !hook_call(site, (void *)film_hook, (void **)&film_orig)) {
		log_printf("cinema: rva 0x%x is not the film constants' %s (byte %02x): no cinematic look on Direct3D 9", (unsigned)XR(REF_CIN_FILM_CALL), want == 0xe8 ? "call" : "jump", site[0]);
		return;
	}
	log_printf("cinema: the game's film goes through the mod ([display] cinematic=%d)", settings_cinematic());
}

// The native renderers' grade (src/dx/natdraw11.c GRADE_PS): k[0..3] strength, S-curve mix, saturation, vignette; k[4..6] the shadows' tint (k[7] unused);
// k[8..10] the highlights' tint. 0 when the look is off.
int cinema_native_k(float k[12])
{
	const int pct = settings_cinematic();
	if (pct <= 0)
		return 0;
	const float s = (float)(pct > 100 ? 100 : pct) / 100.0f;
	k[0] = s;
	k[1] = 0.25f * s;	 // contrast: the mix towards a smoothstep S-curve
	k[2] = 1.0f - 0.12f * s; // saturation
	k[3] = 0.25f * s;	 // vignette: the corners this much darker
	k[4] = -0.018f * s;	 // shadows: cooler (teal-blue)
	k[5] = 0.004f * s;
	k[6] = 0.030f * s;
	k[7] = 0.0f;
	k[8] = 0.030f * s;	 // highlights: warmer
	k[9] = 0.012f * s;
	k[10] = -0.025f * s;
	k[11] = 0.0f;
	return 1;
}

// QA: how often the film constants were made, and how often graded (the log's frame lines)
void cinema_counts(long *calls, long *graded)
{
	*calls = InterlockedCompareExchange(&film_calls, 0, 0);
	*graded = InterlockedCompareExchange(&film_graded, 0, 0);
}
