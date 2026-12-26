// The HUD on a screen wider than 16:9 (21:9, 32:9).
//
// At every video start the game picks the picture's ratio from three: 4:3, 16:10 and 16:9 (r_aspectRatio; "auto" takes 16:9 for anything wider). From it come the field of view, the size of a
// pixel (screen height * ratio / screen width: 1 when the ratio is the screen's) and from that the scale of all 2D: the HUD is as wide as height * 4/3 / pixel. With 16:9 on a 32:9 monitor
// a pixel counts as 0.5, so in full screen everything 2D was drawn twice as wide as high (1.33 times at 21:9); in a window the pixel is always 1. The view itself the mod has corrected since
// 2026-11-06 (native.c, the cgame's ratio), on 64 bits only: the 32-bit addresses were wrong (found 2026-12-26).
// The ratio is put right where the game has just picked it, before anything is made from it: after its call that sets the dvar "wideScreen" the game reads the ratio back from memory. The
// CoD4 mod does the same. DirectX 11 / 12: src/dx/natstart.c, the mod's copy of this code. [display] wide_aspect=0: the game's choice.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hook.h"
#include "log.h"
#include "settings.h"
#include "widescreen.h"

typedef struct {
	int32_t site; // rva of the call; found before the address table is there, so the code around it is checked
} build_t;

typedef struct {
	int16_t at;
	uint8_t len, bytes[4];
} opcode_t;

// the code around the call: its opcodes, and where the operands with the globals are (offsets from the call)
#ifdef _WIN64
static const build_t builds[] = {{0x10729}}; // raw-ok: before the address table; the bytes are checked
static const opcode_t shape[] = {
	{-0x8c, 3, {0x44, 0x38, 0x15}}, {-0x83, 3, {0x44, 0x8b, 0x05}}, {-0x7c, 3, {0x44, 0x8b, 0x0d}}, {0x00, 1, {0xe8}}, {0x05, 2, {0x83, 0x3d}},
	{0x0f, 2, {0x8b, 0x05}}, {0x18, 4, {0xf3, 0x0f, 0x10, 0x15}}, {0x25, 2, {0x8b, 0x05}}, {0x54, 4, {0x66, 0x0f, 0x6e, 0x0d}}, {0x5c, 4, {0x66, 0x0f, 0x6e, 0x05}},
};
enum { AT_MODE = 0x07, AT_H = 0x11, AT_ASPECT = 0x1c, AT_W = 0x27, AT_DESK_H = 0x58, AT_DESK_W = 0x60, TAIL_MODE = 1, MODE_FULL = 0 };

static void *operand(uint8_t *site, int at, int tail) // relative to the next instruction, `tail` bytes behind the operand
{
	int32_t rel;
	memcpy(&rel, site + at, 4);
	return site + at + 4 + tail + rel;
}
#else
static const build_t builds[] = {{0x10a5dc}, {0x10af0c}}; // the official build, the iw4x-sp client's; raw-ok: before the address table; the bytes are checked
static const opcode_t shape[] = {
	{-0x95, 2, {0x80, 0x3d}}, {-0x8c, 2, {0x8b, 0x0d}}, {-0x86, 2, {0x8b, 0x15}}, {0x00, 1, {0xe8}}, {0x05, 2, {0xdb, 0x05}},
	{0x1e, 2, {0xd9, 0x05}}, {0x24, 2, {0x8b, 0x15}}, {0x3e, 2, {0x83, 0x3d}}, {0x7d, 2, {0xda, 0x0d}}, {0x83, 2, {0xda, 0x35}},
};
enum { AT_MODE = 0x40, AT_H = 0x07, AT_ASPECT = 0x20, AT_W = 0x26, AT_DESK_H = 0x7f, AT_DESK_W = 0x85, TAIL_MODE = 1, MODE_FULL = 1 };

static void *operand(uint8_t *site, int at, int tail)
{
	uint32_t v;
	(void)tail;
	memcpy(&v, site + at, 4);
	return (void *)(uintptr_t)v;
}
#endif

static volatile int *g_mode, *g_w, *g_h, *g_desk_w, *g_desk_h; // the game's: MODE_FULL full screen, else a window (the flag means the opposite on 32 bits); the picture's size; the monitor's mode
static volatile float *g_aspect;
typedef void (*set_wide_t)(void *dvar, int wide);
static set_wide_t set_wide_original;

int widescreen_qa_desktop(int *w, int *h)
{
	static int state, qw, qh;
	if (!state) {
		const char *s = getenv("MW2COOP_QA_DESKTOP");
		state = s && sscanf(s, "%dx%d", &qw, &qh) == 2 && qw > 0 && qh > 0 ? 1 : -1;
	}
	if (state < 0)
		return 0;
	*w = qw;
	*h = qh;
	return 1;
}

static int full_screen(void)
{
	return (*g_mode != 0) == MODE_FULL;
}

static int size_ok(int w, int h)
{
	return w >= 160 && h >= 120 && w <= 16384 && h <= 16384;
}

float widescreen_ratio(int *w, int *h)
{
	if (!g_w)
		return 0.0f;
	int pw = *g_w, ph = *g_h;
	if (full_screen() && size_ok(*g_desk_w, *g_desk_h))
		pw = *g_desk_w, ph = *g_desk_h;
	if (!size_ok(pw, ph))
		return 0.0f;
	if (w)
		*w = pw;
	if (h)
		*h = ph;
	return (float)pw / (float)ph;
}

float widescreen_units(void)
{
	const float r = widescreen_ratio(NULL, NULL);
	return !(r > 0.0f) ? 0.0f : 480.0f * (full_screen() ? *g_aspect : r); // (full screen: a pixel is as wide as the game's ratio makes it)
}

static void set_wide_hook(void *dvar, int wide)
{
	set_wide_original(dvar, wide);
	int w, h;
	if (widescreen_qa_desktop(&w, &h)) {
		*g_mode = MODE_FULL;
		*g_desk_w = w;
		*g_desk_h = h;
		log_printf("widescreen: QA: counted as full screen on a %dx%d monitor", w, h);
	}
	if (!settings_wide_aspect() || !(widescreen_ratio(&w, &h) > 0.0f))
		return;
	const float game = *g_aspect, r = widescreen_pick(game, w, h);
	if (r == game)
		return;
	*g_aspect = r;
	log_printf("widescreen: the %s is %dx%d: ratio %.4f in place of the game's %.4f (the HUD's shape)", full_screen() ? "monitor" : "window", w, h, (double)r, (double)game);
}

static int looks_right(const uint8_t *site)
{
	if (IsBadReadPtr(site - 0x95, 0x95 + 0x89))
		return 0;
	for (size_t i = 0; i < sizeof(shape) / sizeof(shape[0]); i++)
		if (memcmp(site + shape[i].at, shape[i].bytes, shape[i].len) != 0)
			return 0;
	return 1;
}

void widescreen_install(void)
{
	static LONG done;
	if (InterlockedExchange(&done, 1))
		return;
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	for (size_t i = 0; i < sizeof(builds) / sizeof(builds[0]); i++) {
		uint8_t *site = base + builds[i].site;
		if (!looks_right(site))
			continue;
		g_mode = operand(site, AT_MODE, TAIL_MODE);
		g_h = operand(site, AT_H, 0);
		g_aspect = operand(site, AT_ASPECT, 0);
		g_desk_w = operand(site, AT_DESK_W, 0);
		g_desk_h = operand(site, AT_DESK_H, 0);
		g_w = operand(site, AT_W, 0);
		if (!settings_wide_aspect())
			log_printf("widescreen: off ([display] wide_aspect=0): the game counts a screen wider than 16:9 as 16:9");
		if (!hook_call(site, (void *)set_wide_hook, (void **)&set_wide_original))
			log_printf("widescreen: the game's choice of the ratio could not be hooked: the HUD is stretched in full screen on a screen wider than 16:9");
		return;
	}
	log_printf("widescreen: the game's choice of the ratio is not where it is known to be: the HUD is stretched in full screen on a screen wider than 16:9");
}
