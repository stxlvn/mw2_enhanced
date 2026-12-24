// At each start the game compares the computer with what it wrote into the player's config the last time: the graphics card's name (sys_gpu), the memory (sys_sysMB) and
// the processor's speed (sys_configureGHz). If one differs it asks in a Windows box, before its own window, whether to set "optimal settings"; 10 % is enough for the speed.
// The 64-bit game takes the speed Windows names, which stays the same. The 32-bit game (iw4x-sp too) runs a short speed test instead, and a processor with other work to do
// gives a lower result: on one laptop 15.7 to 16.6 at rest, 12.1 to 15.9 under load (2026-12-24, six starts each). So the box comes up on a computer nobody changed, often
// behind other windows, where the game seems not to start. Its Yes puts 1024x768 in place of the player's resolution
// (seen on 64 bits and with iw4x-sp).
//
// The call of the comparison goes through here: with the same card and the same memory a different speed alone is no question any more. Another card or another amount of
// memory is asked about as before, by the game's own code. The config keeps the speed it had.
//
// All addresses are read out of the comparison itself, whose instructions are checked first: on a build with other code nothing is changed.

#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "game.h"
#include "hook.h"
#include "log.h"
#include "startbox.h"

typedef unsigned char (*compare_t)(void); // 1: set the optimal settings (something differs and the player said Yes)
typedef void (*register_t_)(void);        // makes the dvars; what the config holds is in them afterwards

static compare_t compare_game;
static register_t_ register_dvars;
static uint8_t **ghz_dvar, **mb_dvar, **gpu_dvar; // the config's values
static const double *ghz_now;                     // the computer's
static const int32_t *mb_now;
static const char *gpu_now;
#define DVAR_CURRENT 0x10 // where a dvar's value is, in both bitnesses

static unsigned char compare_hook(void)
{
	register_dvars();
	const uint8_t *g = *ghz_dvar, *m = *mb_dvar, *c = *gpu_dvar;
	if (g && m && c) {
		float ghz;
		int32_t mb;
		const char *gpu;
		memcpy(&ghz, g + DVAR_CURRENT, sizeof(ghz));
		memcpy(&mb, m + DVAR_CURRENT, sizeof(mb));
		memcpy(&gpu, c + DVAR_CURRENT, sizeof(gpu));
		const int same_ghz = ghz <= *ghz_now * 1.1 && ghz >= *ghz_now * 0.9; // (the game's own limits, here and below)
		const int same_mb = mb <= *mb_now + 32 && mb >= *mb_now - 32;
		const int same_gpu = gpu && strcmp(gpu, gpu_now) == 0;
		if (!same_ghz && same_mb && same_gpu && ghz > 0) {
			log_printf("startbox: the processor's speed was measured as %.2f, the config has %.2f; the card and the memory are the same: the game does not ask about optimal settings",
				   *ghz_now, ghz);
			return 0;
		}
		if (!same_mb || !same_gpu)
			log_printf("startbox: the computer differs from the config (card '%s', was '%s'; memory %d MB, was %d): the game asks about optimal settings",
				   gpu_now, gpu ? gpu : "", (int)*mb_now, (int)mb);
	}
	return compare_game();
}

typedef struct {
	uint32_t site, compare; // the call and the function it calls
} build_t;

typedef struct {
	uint8_t at, len, bytes[4];
} opcode_t;

#ifdef _WIN64
static const build_t builds[] = {{0x1fd0c6, 0x290b90}}; // raw-ok: before the address table; the bytes are checked
static const opcode_t shape[] = {
	{0x00, 4, {0x48, 0x83, 0xec, 0x28}}, {0x04, 1, {0xe8}}, {0x09, 3, {0x48, 0x8b, 0x05}}, {0x10, 4, {0xf2, 0x0f, 0x10, 0x0d}},
	{0x3f, 3, {0x48, 0x8b, 0x05}}, {0x46, 2, {0x8b, 0x15}}, {0x5d, 3, {0x48, 0x8b, 0x05}}, {0x64, 3, {0x4c, 0x8d, 0x05}},
};
enum { AT_REGISTER = 0x05, AT_GHZ_DVAR = 0x0c, AT_GHZ = 0x14, AT_MB_DVAR = 0x42, AT_MB = 0x48, AT_GPU_DVAR = 0x60, AT_GPU = 0x67 };

static void *operand(uint8_t *fn, int at) // relative to the next instruction, which begins right after it
{
	int32_t rel;
	memcpy(&rel, fn + at, 4);
	return fn + at + 4 + rel;
}
#else
static const build_t builds[] = {{0x201930, 0x04d280}, {0x204170, 0x09ce00}}; // the official build, the iw4x-sp client's; raw-ok: before the address table; the bytes are checked
static const opcode_t shape[] = {
	{0x00, 1, {0xe8}}, {0x05, 2, {0x8b, 0x0d}}, {0x0b, 3, {0xd9, 0x41, 0x10}}, {0x0e, 2, {0xdd, 0x05}},
	{0x3b, 1, {0xa1}}, {0x40, 2, {0x8b, 0x0d}}, {0x57, 1, {0xa1}}, {0x5f, 1, {0xba}},
};
enum { AT_REGISTER = 0x01, AT_GHZ_DVAR = 0x07, AT_GHZ = 0x10, AT_MB_DVAR = 0x3c, AT_MB = 0x42, AT_GPU_DVAR = 0x58, AT_GPU = 0x60 };

static void *operand(uint8_t *fn, int at)
{
	uint32_t v;
	memcpy(&v, fn + at, 4);
	return at == AT_REGISTER ? (void *)(fn + at + 4 + (int32_t)v) : (void *)(uintptr_t)v;
}
#endif

static int looks_right(uint8_t *site, uint8_t *fn)
{
	int32_t rel;
	if (IsBadReadPtr(site, 5) || IsBadReadPtr(fn, 0x80) || site[0] != 0xe8)
		return 0;
	memcpy(&rel, site + 1, 4);
	if (site + 5 + rel != fn)
		return 0;
	for (size_t i = 0; i < sizeof(shape) / sizeof(shape[0]); i++)
		if (memcmp(fn + shape[i].at, shape[i].bytes, shape[i].len) != 0)
			return 0;
	return 1;
}

void startbox_install(void)
{
	static LONG done;
	if (InterlockedExchange(&done, 1))
		return;
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	for (size_t i = 0; i < sizeof(builds) / sizeof(builds[0]); i++) {
		uint8_t *site = base + builds[i].site, *fn = base + builds[i].compare;
		if (!looks_right(site, fn))
			continue;
		register_dvars = (register_t_)operand(fn, AT_REGISTER);
		ghz_dvar = operand(fn, AT_GHZ_DVAR);
		mb_dvar = operand(fn, AT_MB_DVAR);
		gpu_dvar = operand(fn, AT_GPU_DVAR);
		ghz_now = operand(fn, AT_GHZ);
		mb_now = operand(fn, AT_MB);
		gpu_now = operand(fn, AT_GPU);
		compare_game = (compare_t)fn;
		void *original = NULL;
		if (!hook_call(site, (void *)compare_hook, &original))
			log_printf("startbox: the call of the game's comparison could not be changed: the game asks about optimal settings by itself");
		return;
	}
	log_printf("startbox: the game's comparison of the computer with the config is not where it is known to be: the game asks by itself");
}
