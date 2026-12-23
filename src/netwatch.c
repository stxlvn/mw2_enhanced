// Network co-op watch (Vlad, 2026-11-19: "a friend hosted; there were moments when on his screen I was already dead while I played on through the level on mine,
// and the other way round. An on-screen notice when the other player shows no sign of life for more than 3 seconds would help: now there is a 12 s answer check
// only when the lobby gathers, none during the game itself").
//
// The network co-op is the game's own lockstep (docs/native-splitscreen-research/coop-host-frame.md): the host builds a frame of both players' usercmds every
// server tick and both PCs execute the same frames. Nothing corrects a divergence: once the two simulations differ (one PC's player dies, the other's does not),
// each PC goes on with its own game. Two checks, both shown in the game's own message window (top left: CG_GameMessage, this PC only; nothing of the lockstep game
// changes, so the check itself cannot make the PCs differ) and written to the log:
//
//  1. Silence: no packet from the partner for 3 s while a level runs here (the client state 6 or more); the time is said again every 5 s, and once more when his
//     packets come back.
//  2. Divergence: the game keeps a running state hash on both PCs (64: rva 0x192d7e4, 32: VA 0x1a7f0e0): in every server frame each player and each actor adds
//     its number, health, position and angles (G_RunFrameForEntity, 64: rva 0x174920). The host writes its hash into the header of every lockstep frame
//     (64: rva 0x22f830; serverId, hash, frame number, validate byte), and the partner's game reads it and ignores it. Here the partner reads it when it starts
//     executing a frame (the frame executor, 64: rva 0x2302d0, 32: VA 0x40c4f0) and takes the difference to its own hash: while both PCs play the same game, both
//     hashes take the same additions and the difference stays the same (whatever it started at: a restart, a loaded checkpoint). The frame where it changes is
//     the first that differed: logged, told to the host (packet mw2coop_desync), shown on both PCs. When the difference holds still again for 10 s (a checkpoint
//     restart brought the games together), that is said too. Games that differ from a level's or a checkpoint's first frames are not brought together by loading
//     it again: with different files of the mission on the two PCs (mapcheck.c) the players are told that at once, else after two loads.
//
// [netwatch] in settings.ini is not needed: the checks are on in every network co-op session; [native] netwatch=0 turns both off, netwatchlog=1 logs every
// frame's hashes (QA).
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "hook.h"
#include "localize.h"
#include "log.h"
#include "mapcheck.h"
#include "menus.h"
#include "scrdebug_stack.h"
#include "net.h"
#include "netwatch.h"
#include "saves.h"
#include "settings.h"

static int cfg(const char *key, int def) // [native] in settings.ini, as native.c reads it
{
	return (int)GetPrivateProfileIntA("native", key, def, settings_ini_path());
}

#ifdef _WIN64
#define NW_EXEC XR(0x2302d0)          // void (int serverId, int time): execute the lockstep frame stamped `time`
#define NW_RING XR(0x192d380)         // the frame ring: 20 entries {int frameNo; int serverId; msg_t msg (data pointer at +8)}
#define NW_RING_STRIDE 0x38
#define NW_HASH XR(0x192d7e4)         // int: the running state hash
#define NW_IS_HOST XR(0x1905302)      // uint8: this PC is the host of the lockstep session
#define NW_GAME_MESSAGE XR(0xa6400)   // void CG_GameMessage(int localClientNum, const char *text, int flags): channel 2 (gamenotify), message window 0
#define NW_CLS_STATE XR(0x533cb8)     // int: the client's connection state; 6 and up: a level runs
#define NW_PUMP XR(0x2308a0)          // void (void): the UDP-only co-op packet dispatcher of the engine's waiting loops (0x22e7a0, 0x22e920): the host's frames go into the ring
#define NW_PUMP_RESOLVED() addr_resolved(0x2308a0)
static const uint8_t exec_bytes[] = {0x89, 0x54, 0x24, 0x10, 0x53, 0x41, 0x57, 0x48, 0x81, 0xec, 0x88, 0x08, 0x00, 0x00}; // mov [rsp+10],edx; push rbx; push r15; sub rsp,0x888
#else
#define NW_EXEC XR(0xc4f0)            // VA 0x40c4f0, cdecl
#define NW_RING (XV(0x1a6ad00) - 0x400000u)
#define NW_RING_STRIDE 0x30
#define NW_HASH (XV(0x1a7f0e0) - 0x400000u)
#define NW_IS_HOST (XV(0x1a7f0d9) - 0x400000u)
#define NW_GAME_MESSAGE XR(0x87010)   // VA 0x487010, cdecl (localClientNum, text, flags)
#define NW_CLS_STATE XR(0x525bc0)
#define NW_PUMP XR(0xacca0)           // VA 0x4acca0, cdecl (void): the same dispatcher (the partner's wait 0x49d360 calls it first)
#define NW_PUMP_RESOLVED() addr_resolved(0xacca0)
static const uint8_t exec_bytes[] = {0x51, 0x53, 0x8b, 0x5c, 0x24, 0x0c, 0x55, 0x8b, 0x6c, 0x24, 0x14}; // push ecx; push ebx; mov ebx,[esp+0xc]; push ebp; mov ebp,[esp+0x14]
#endif
#define NW_RING_ENTRIES 20
static uint8_t *base; // the game's image (netwatch_install)

static int enabled = -1;
static volatile LONG last_packet;	  // GetTickCount of the partner's last packet (net.c)
static volatile LONG last_exec;		  // GetTickCount of the last lockstep frame executed here
static volatile LONG pending;		  // the notice the main thread is to show (NOTE_*)
static volatile LONG pending_secs;	  // its number of seconds
static volatile LONG partner_desync_time; // the host: the level time the client reported a divergence at (packet), 0 none
static volatile LONG desync_since;	  // the client: the level time of the first differing frame (0: they agree)
static volatile LONG desync_state;	  // the client: 1 found (the host is told), 2 the host loads the common checkpoint, 3 it cannot, 4 the PCs' files differ, 5 no load helps
static volatile LONG desync_agreed;	  // the client: how many frames agreed before the first differing one
static volatile LONG partner_agreed;	  // the host: the same, as the client reported it (-1: not known)
static volatile LONG resync_wait;	  // the client: a checkpoint load for this is on its way: say so when the hashes agree after it
static volatile LONG partner_insync;	  // the host: the client says the games agree again
static volatile LONG desync_sid;	  // the client: the lockstep frames' serverId of the level where it found the difference (sent with the report)
static volatile LONG exec_sid;		  // the serverId of the last lockstep frame executed here
static volatile LONG switching;		  // a restart or a load runs here (netwatch_level_switch) and no frame of the level after it has been executed yet
static volatile LONG switch_sid, switch_time; // the last frame's serverId and level time when it began
static volatile LONG level_gen;		  // the number of level switches
enum { NOTE_NONE, NOTE_SILENT, NOTE_BACK, NOTE_DESYNC, NOTE_INSYNC, NOTE_RESYNC, NOTE_RESYNCFAIL, NOTE_RESYNCED, NOTE_FILES, NOTE_USELESS };
#define EARLY_FRAMES 100 // games that go apart within so many frames (5 s) of a level's start or a load differed from its start
#define EARLY_LOADS 2	 // how often the checkpoint is loaded for that on one map
#define REPEAT_MS(shown) ((shown) >= 3 ? 120000u : 15000u) // how long until NOTE_FILES / NOTE_USELESS is shown again: three times, then every 2 minutes

// --- what went into the hash (2026-11-21, issue 27; 64 bits first, the 32-bit build and iw4x-sp the same day) ---
// The hash takes, between its on and off functions (64: 0x22dec0 / 0x22ded0): for each player, vehicle and actor (G_RunFrameForEntity, 64: 0x174920, 32: VA 0x5bfdb0)
// its type, number and health (the int adder: 64 0x22dee0 at 0x174a82, 0x174a98, 0x174ab0; 32 VA 0x47af10 at 0x5bfe44, 0x5bfe58, 0x5bfe6e) and its position and angles
// (the vector adder: 64 0x22dfb0 at 0x174ac9, 0x174ae2; 32 VA 0x422950 at 0x5bfe84, 0x5bfe9a); four values of the level step (64: 0x171370 at 0x1714d2, 0x171607,
// 0x17161d, 0x171633; 32: VA 0x4bf8b0 at 0x4bfa01, 0x4bfb4d, 0x4bfb61, 0x4bfb75) and strings (the string adder: 64 0x22df10 at 0x190ee9 and the script's GetDvar
// 0x231026, 0x23103b; 32 VA 0x42ecc0 at GetDvar's 0x4e4cd7, 0x4e4ce7). All are (value, file, line); on 32 bits cdecl, the caller pops. Each addition is kept in a ring
// with the level time of the lockstep frame executed last; when the games go apart, both PCs write the additions of the step before the first differing frame to the
// log (the client when it finds it, the host when the client tells it): the two logs side by side name the entity and the value. This diagnostic recorder is off by
// default; [native] netwatchrec=1 enables its twelve call-site hooks and per-addition ring writes for a desync investigation (GetDvar's two are
// hooked in any case: they keep the request number out of the hash, nw_private_dvar).
// The byte that says the hash takes additions (64: rva 0x192d8f9, 32: VA 0x1a93324) is read where the int adder reads it: it begins with `cmp byte [addr], 0` (80 3d,
// 64: rip+disp32, 32: an absolute address), so the resolver needs no signature for it. When the adder does not begin so, every call is recorded.
#ifdef _WIN64
#define NW_ADD_INT XR(0x22dee0)
#define NW_ADD_VEC XR(0x22dfb0)
#define NW_ADD_STR XR(0x22df10)
#else
#define NW_ADD_INT XR(0x7af10)
#define NW_ADD_VEC XR(0x22950)
#define NW_ADD_STR XR(0x2ecc0)
#endif
static const volatile uint8_t *nw_accum;
typedef struct {
	int time;
	uint32_t site; // the return address's rva: which addition
	int v[3];
	char s[16];
	uint32_t where[5]; // a string addition (a script's GetDvar): the script function and its callers (code offsets, scrdebug_stack.c)
} nw_rec_t;
#define NW_REC 65536
static nw_rec_t *nw_rec;
static unsigned nw_rec_n;
static int nw_cur_time, nw_dumps;
static uint32_t nw_ret_type, nw_ret_str[3]; // the return addresses (rva) of the entity block's first addition and of the string additions
static void nw_record(uintptr_t ret, const int *v, int n, const char *s)
{
	if (!nw_rec || (nw_accum && !*nw_accum))
		return;
	nw_rec_t *r = &nw_rec[nw_rec_n++ % NW_REC];
	r->time = nw_cur_time;
	r->site = (uint32_t)(ret - (uintptr_t)base);
	r->v[0] = n > 0 ? v[0] : 0, r->v[1] = n > 1 ? v[1] : 0, r->v[2] = n > 2 ? v[2] : 0;
	r->s[0] = 0;
	memset(r->where, 0, sizeof(r->where));
	if (s) {
		lstrcpynA(r->s, s, sizeof(r->s));
		scrdebug_stack_offsets(r->where, 5);
	}
}
static void (*nw_add_int_original)(int, const char *, int);
static void nw_add_int(int v, const char *file, int line)
{
	nw_record((uintptr_t)__builtin_return_address(0), &v, 1, NULL);
	nw_add_int_original(v, file, line);
}
static void (*nw_add_vec_original)(const int *, const char *, int);
static void nw_add_vec(const int *v, const char *file, int line)
{
	nw_record((uintptr_t)__builtin_return_address(0), v, 3, NULL);
	nw_add_vec_original(v, file, line);
}
// The script's GetDvar adds the dvar's name, then its value (two calls in a row, no branch between: 64 0x231026 / 0x23103b, 32 VA 0x4e4cd7 / 0x4e4ce7). A dvar that
// only carries the scripts' messages to this DLL and may hold another value on the other PC is left out of the hash, name and value: mw2coop_cmd_n, the requests'
// number (maps\_mw2coop::send_requests reads it to number the next request). It counts on each PC by itself, and a PC that never executed a frame with a request
// (the host carried out a "restart" before the client got to that frame) kept a number one lower for the rest of the process: from then on every checkpoint or
// restart request was a "divergence" (only the number's string differed), and the resync loaded the checkpoint again and again (a friend's session, 2026-11-25:
// Cliffhanger, 32 times, the airport's level change broke the link). The number decides nothing in the game.
static uint32_t nw_getdvar_name_ret, nw_getdvar_value_ret; // the return addresses (rva) of GetDvar's two additions
static int nw_skip_value;							   // the next value addition is left out (the main thread runs the scripts)
// mw2coop_lang, the game's language (loc_language, which a co-op script cannot read; control.c sets it): the Endgame fix
// maps\_mw2fix_af_chase::gloat_subtitle_b reads it to time a subtitle by the voice (2026-12-19). Two PCs with other languages play the same
// game, and only a sound's start depends on it there.
static int nw_private_dvar(const char *s)
{
	return s && (strcmp(s, "mw2coop_cmd_n") == 0 || strcmp(s, "mw2coop_lang") == 0);
}
static void nw_dv_read(const char *name, const char *value, uint32_t added); // "the scripts' dvar reads" below
static char nw_dv_name[48];   // the name GetDvar added last (its value follows)
static uint32_t nw_dv_name_c; // what that name added to the hash
// maps\_utility::missionFailedWrapper in co-op reads the dvar mw2coop_failstack (patch _utility.gsc.patch 2) to name the script functions that failed the mission: a
// failure whose own death quote was not set showed the last failure's (a player's log, 2026-11-26: Arcadia failed with Favela's "the runner got away")
static void nw_failed_by(void)
{
	uint32_t where[4];
	char f[4][80], line[400] = ""; // (the first callers only: further frames are not this thread's)
	const int n = scrdebug_stack_offsets(where, 4);
	for (int k = 1; k < n; k++) { // (0 is missionFailedWrapper itself)
		scrdebug_stack_name(where[k], f[k], sizeof(f[k]));
		if (f[k][0] && (k == 1 || strcmp(f[k], f[k - 1]) != 0)) // (a function that calls itself again, or a frame of the same one, once)
			snprintf(line + strlen(line), sizeof(line) - strlen(line), "%s%s", line[0] ? " < " : "", f[k]);
	}
	log_printf("netwatch: the mission is failed by %s", line[0] ? line : "a script thread of its own (no caller on its stack)");
}
static void (*nw_add_str_original)(const char *, const char *, int);
static void nw_add_str(const char *s, const char *file, int line)
{
	const uint32_t ret = (uint32_t)((uintptr_t)__builtin_return_address(0) - (uintptr_t)base);
	if (ret == nw_getdvar_value_ret && nw_skip_value) {
		nw_skip_value = 0;
		return;
	}
	nw_skip_value = 0;
	const int name = ret == nw_getdvar_name_ret, value = ret == nw_getdvar_value_ret;
	if (name && nw_private_dvar(s)) {
		nw_skip_value = 1;
		return;
	}
	if (name && s && strcmp(s, "mw2coop_failstack") == 0)
		nw_failed_by();
	nw_record((uintptr_t)__builtin_return_address(0), NULL, 0, s);
	// A script's dvar read: what its name and its value add to the hash is measured and kept with the frame (nw_dv_read). The hash is a sum, so an addition's
	// part is the hash after it less the hash before it; while the hash is off (outside a level's step) that is nothing, and the read is not kept.
	const uint32_t before = *(const uint32_t *)(base + NW_HASH);
	nw_add_str_original(s, file, line);
	const uint32_t added = *(const uint32_t *)(base + NW_HASH) - before;
	if (name) {
		lstrcpynA(nw_dv_name, s ? s : "", sizeof(nw_dv_name));
		nw_dv_name_c = added;
	} else if (value) {
		nw_dv_read(nw_dv_name, s ? s : "", nw_dv_name_c + added);
		nw_dv_name[0] = 0, nw_dv_name_c = 0;
	}
}
static void nw_rng_install(void);
static void nw_rec_install(void)
{
	const int rec = cfg("netwatchrec", 0);
#ifdef _WIN64
	uint8_t *const ints[] = {base + XR(0x1714d2), base + XR(0x171607), base + XR(0x17161d), base + XR(0x171633), base + XR(0x174a82), base + XR(0x174a98), base + XR(0x174ab0)};
	uint8_t *const vecs[] = {base + XR(0x174ac9), base + XR(0x174ae2)};
	uint8_t *const strs[] = {base + XR(0x190ee9), base + XR(0x231026), base + XR(0x23103b)};
#else
	uint8_t *const ints[] = {base + XR(0xbfa01), base + XR(0xbfb4d), base + XR(0xbfb61), base + XR(0xbfb75), base + XR(0x1bfe44), base + XR(0x1bfe58), base + XR(0x1bfe6e)};
	uint8_t *const vecs[] = {base + XR(0x1bfe84), base + XR(0x1bfe9a)};
	uint8_t *const strs[] = {base + XR(0xe4cd7), base + XR(0xe4ce7)};
#endif
	const int nstrs = (int)(sizeof(strs) / sizeof(strs[0]));
	const int getdvar = nstrs - 2; // GetDvar's two string additions are the last two (the private dvars are left out of the hash also with netwatchrec=0)
	int ok = 0, want = 0, getdvar_ok = 0;
	for (size_t i = 0; rec && i < sizeof(ints) / sizeof(ints[0]); i++, want++)
		ok += ints[i][0] == 0xe8 && *(const int32_t *)(ints[i] + 1) + (intptr_t)(ints[i] + 5) == (intptr_t)(base + NW_ADD_INT) && hook_call(ints[i], (void *)nw_add_int, (void **)&nw_add_int_original);
	for (size_t i = 0; rec && i < sizeof(vecs) / sizeof(vecs[0]); i++, want++)
		ok += vecs[i][0] == 0xe8 && *(const int32_t *)(vecs[i] + 1) + (intptr_t)(vecs[i] + 5) == (intptr_t)(base + NW_ADD_VEC) && hook_call(vecs[i], (void *)nw_add_vec, (void **)&nw_add_vec_original);
	for (int i = rec ? 0 : getdvar; i < nstrs; i++, want++) {
		const int hooked = strs[i][0] == 0xe8 && *(const int32_t *)(strs[i] + 1) + (intptr_t)(strs[i] + 5) == (intptr_t)(base + NW_ADD_STR) && hook_call(strs[i], (void *)nw_add_str, (void **)&nw_add_str_original);
		ok += hooked;
		getdvar_ok += i >= getdvar && hooked;
	}
	if (getdvar_ok == 2) {
		nw_getdvar_name_ret = (uint32_t)(strs[getdvar] + 5 - base);
		nw_getdvar_value_ret = (uint32_t)(strs[getdvar + 1] + 5 - base);
	}
	log_printf("netwatch: the request number mw2coop_cmd_n and the language mw2coop_lang %s", getdvar_ok == 2 ? "are left out of the hash" : "are NOT left out of the hash (GetDvar's additions not found)");
	if (!rec) {
		log_printf("netwatch: detailed hash-addition recording is off ([native] netwatchrec=1 enables it)");
		return;
	}
	nw_ret_type = (uint32_t)(ints[4] + 5 - base);
	for (int i = 0; i < nstrs; i++)
		nw_ret_str[i] = (uint32_t)(strs[i] + 5 - base);
	const uint8_t *adder = base + NW_ADD_INT; // cmp byte [addr], 0: 80 3d <4 bytes> 00
	if (adder[0] == 0x80 && adder[1] == 0x3d && adder[6] == 0x00)
#ifdef _WIN64
		nw_accum = adder + 7 + *(const int32_t *)(adder + 2); // (rip-relative)
#else
		nw_accum = (const uint8_t *)(uintptr_t) * (const uint32_t *)(adder + 2); // (absolute)
#endif
	if (ok == want)
		nw_rec = (nw_rec_t *)calloc(NW_REC, sizeof(nw_rec_t));
	log_printf("netwatch: the hash's additions are %s (%d of %d calls hooked; the hash's on-byte %s)", nw_rec ? "recorded for a divergence" : "NOT recorded", ok, want,
		   nw_accum ? "read from the adder's code" : "not found: every call is recorded");
	if (nw_rec)
		nw_rng_install();
}
// --- the game's random numbers (2026-12-06, issue 34; 64 bits) ---
// The scripts' RandomInt / RandomFloat and the engine's own draws take one generator: an MS LCG whose seed is at rva 0x3c33a0, drawn by crandom 0x1a0bc0,
// flrand 0x1a0c00, irand 0x1a0c40, rand 0x1a0c70 and random 0x1a0c90, set by srand 0x1a0cc0. A PC that draws once more than the other (code that runs on one
// PC only: its own view, sound or effects) gives the two lockstep games other numbers from then on, and nothing in the hash shows it until a script waits a
// random time (The Gulag's fly-in: its drones, QA 2026-12-06: the scenario rngprobe saw the numbers part at level time 42950, the hash's additions of that step
// alike on both PCs). With [native] netwatchrng=1 (needs netwatchrec=1) the six functions are replaced by the same arithmetic that also records each draw: the
// level time of the step, the kind, the thread, the seed after it, the first four return addresses and, for a script's draw, its script functions. A divergence
// dumps them after the hash's additions: the block of the two PCs side by side names the extra draw. A diagnostic: off by default.
#ifdef _WIN64
#define NW_RNG_SEED XR(0x3c33a0)
typedef struct {
	int time;
	uint32_t kind, thread, seed;
	uint64_t ret[4];
	uint32_t where[5];
} nw_rng_t;
#define NW_RNG 65536
static nw_rng_t *nw_rng;
static volatile LONG nw_rng_n;
static volatile uint32_t *nw_seed;
static float nw_c1, nw_c2;
static DWORD nw_main_thread;
static uint32_t nw_scr_rng_lo, nw_scr_rng_hi; // the scripts' RandomInt .. RandomFloatRange (a draw from there is a script's: its functions are recorded)
static const char *const nw_rng_kind[] = {"crandom", "flrand", "irand", "rand", "random", "srand"};

__attribute__((noinline)) static void nw_rng_rec(uint32_t kind, uint32_t seed)
{
	if (!nw_rng)
		return;
	nw_rng_t *r = &nw_rng[(unsigned)(InterlockedIncrement(&nw_rng_n) - 1) % NW_RNG];
	r->time = nw_cur_time;
	r->kind = kind;
	r->thread = GetCurrentThreadId();
	r->seed = seed;
	void *fr[4] = {0};
	const USHORT n = RtlCaptureStackBackTrace(2, 4, fr, NULL); // (0 this function, 1 the replacement, 2 the game's caller of the generator)
	for (int k = 0; k < 4; k++)
		r->ret[k] = k < n ? (uint64_t)(uintptr_t)fr[k] : 0;
	memset(r->where, 0, sizeof(r->where));
	const uint64_t at = r->ret[0] - (uint64_t)(uintptr_t)base;
	if (r->thread == nw_main_thread && at >= nw_scr_rng_lo && at < nw_scr_rng_hi)
		scrdebug_stack_offsets(r->where, 5);
}
static inline uint32_t nw_next(void)
{
	const uint32_t s = *nw_seed * 0x343fdu + 0x269ec3u;
	*nw_seed = s;
	return s;
}
__attribute__((noinline)) static float nw_crandom(void)
{
	const uint32_t s = nw_next();
	nw_rng_rec(0, s);
	float f = (float)(int)(s >> 17);
	f = f * nw_c1;
	f = f + f;
	return f - nw_c2;
}
__attribute__((noinline)) static float nw_flrand(float lo, float hi)
{
	const uint32_t s = nw_next();
	nw_rng_rec(1, s);
	float f = (float)(int)(s >> 17);
	f = f * (hi - lo);
	f = f * nw_c1;
	return f + lo;
}
__attribute__((noinline)) static int nw_irand(int lo, int hi)
{
	const uint32_t s = nw_next();
	nw_rng_rec(2, s);
	int64_t p = (int64_t)(int32_t)((uint32_t)hi - (uint32_t)lo) * (int64_t)(s >> 17);
	p >>= 15;
	return (int)((uint32_t)p + (uint32_t)lo);
}
__attribute__((noinline)) static int nw_rand(void)
{
	const uint32_t s = nw_next();
	nw_rng_rec(3, s);
	return (int)(s >> 17);
}
__attribute__((noinline)) static float nw_random(void)
{
	const uint32_t s = nw_next();
	nw_rng_rec(4, s);
	return (float)(int)(s >> 17) * nw_c1;
}
__attribute__((noinline)) static void nw_srand(int seed)
{
	const uint32_t s = 0x098520c4u - (uint32_t)seed * 0x2200afafu;
	nw_rng_rec(5, s); // (before the store: a call left last would be a tail call, and the caller's address one frame off)
	*nw_seed = s;
}
// each function: its rva, the rva of the 4-byte rip-relative operand that must point at the seed (0: srand, checked by its bytes), the replacement
static void nw_rng_install(void)
{
	if (!cfg("netwatchrng", 0))
		return;
	static const struct {
		uint32_t fn, disp_at;
		void *with;
	} f[] = {{0x1a0bc0, 2, (void *)nw_crandom}, {0x1a0c00, 2, (void *)nw_flrand}, {0x1a0c40, 3, (void *)nw_irand},
		 {0x1a0c70, 2, (void *)nw_rand},    {0x1a0c90, 2, (void *)nw_random}, {0x1a0cc0, 0, (void *)nw_srand}};
	static const uint8_t srand_bytes[] = {0x69, 0xc1, 0xaf, 0xaf, 0x00, 0x22, 0xb9, 0xc4, 0x20, 0x85, 0x09};
	uint8_t *const seed = base + NW_RNG_SEED;
	int ok = 1;
	for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) {
		const uint8_t *p = base + XR(f[i].fn);
		if (!f[i].disp_at)
			ok &= memcmp(p, srand_bytes, sizeof(srand_bytes)) == 0;
		else // imul eax|r8d, [rip+disp], 0x343fd: the operand ends 4 bytes (the immediate) before the instruction does
			ok &= p + f[i].disp_at + 4 + 4 + *(const int32_t *)(p + f[i].disp_at) == seed && *(const uint32_t *)(p + f[i].disp_at + 4) == 0x343fdu;
	}
	if (!ok) {
		log_printf("netwatch: the random number generator is not where it was expected: its draws are NOT recorded");
		return;
	}
	nw_seed = (volatile uint32_t *)seed;
	nw_c1 = *(const float *)(base + XR(0x324630));
	nw_c2 = *(const float *)(base + XR(0x385a54));
	nw_scr_rng_lo = XR(0x1899e0), nw_scr_rng_hi = XR(0x189b00);
	nw_rng = (nw_rng_t *)calloc(NW_RNG, sizeof(nw_rng_t));
	if (!nw_rng)
		return;
	for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++)
		hook_jump(base + XR(f[i].fn), 14, f[i].with, 0xcc);
	log_printf("netwatch: the random number generator's draws are recorded (6 functions replaced; constants %g %g)", (double)nw_c1, (double)nw_c2);
}
static void nw_addr_name(uint64_t a, char *out, size_t size)
{
	HMODULE m = NULL;
	char path[MAX_PATH];
	if (!a) {
		lstrcpynA(out, "-", (int)size);
		return;
	}
	if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)a, &m) && m &&
	    GetModuleFileNameA(m, path, sizeof(path))) {
		const char *b = strrchr(path, '\\');
		snprintf(out, size, "%s+0x%llx", b ? b + 1 : path, (unsigned long long)(a - (uint64_t)(uintptr_t)m));
	} else
		snprintf(out, size, "0x%llx", (unsigned long long)a);
}
static void nw_rng_dump(int from, int to, const char *who)
{
	if (!nw_rng)
		return;
	const unsigned n = (unsigned)nw_rng_n, first = n > NW_RNG ? n - NW_RNG : 0;
	int lines = 0;
	for (unsigned i = first; i < n && lines < 2000; i++) {
		const nw_rng_t *r = &nw_rng[i % NW_RNG];
		if (r->time < from || r->time > to)
			continue;
		char a[4][96], f[5][80], scr[440] = "";
		for (int k = 0; k < 4; k++)
			nw_addr_name(r->ret[k], a[k], sizeof(a[k]));
		for (int k = 0; k < 5 && r->where[k]; k++)
			snprintf(scr + strlen(scr), sizeof(scr) - strlen(scr), "%s%s", k ? " < " : " script ", scrdebug_stack_name(r->where[k], f[k], sizeof(f[k])));
		log_printf("netwatch: rng t %d %s seed %08x thread %s%lu from %s < %s < %s < %s%s", r->time, nw_rng_kind[r->kind % 6], (unsigned)r->seed,
			   r->thread == nw_main_thread ? "main " : "", (unsigned long)r->thread, a[0], a[1], a[2], a[3], scr);
		lines++;
	}
	log_printf("netwatch: %s: %d draws of the random number generator", who, lines);
}
#else
static void nw_rng_install(void)
{
}
static void nw_rng_dump(int from, int to, const char *who)
{
	(void)from, (void)to, (void)who;
}
#endif
// The additions of the steps whose frames were executed at level times from..to, one line per entity (type, number, health, position, angles as the hash took
// them, raw and as numbers) and one per other addition. At most four dumps a level.
static void nw_dump(int from, int to, const char *who)
{
	if (!nw_rec || nw_dumps >= 4)
		return;
	nw_dumps++;
	log_printf("netwatch: %s: the hash's additions of the steps after the frames %d..%d (compare this block with the other PC's log):", who, from, to);
	const unsigned n = nw_rec_n, first = n > NW_REC ? n - NW_REC : 0;
	int lines = 0;
	char line[640];
	for (unsigned i = first; i < n && lines < 3000; i++) {
		const nw_rec_t *r = &nw_rec[i % NW_REC];
		if (r->time < from || r->time > to)
			continue;
		if (r->site == nw_ret_type && i + 4 < n) { // an entity's block: type (0x174a82), number, health, position, angles
			const nw_rec_t *e = &nw_rec[(i + 1) % NW_REC], *h = &nw_rec[(i + 2) % NW_REC], *o = &nw_rec[(i + 3) % NW_REC], *a = &nw_rec[(i + 4) % NW_REC];
			float of[3], af[3];
			memcpy(of, o->v, sizeof(of));
			memcpy(af, a->v, sizeof(af));
			snprintf(line, sizeof(line), "netwatch: add t %d ent %d type %d health %d pos %08x %08x %08x (%.3f %.3f %.3f) angles %08x %08x %08x (%.3f %.3f %.3f)", r->time, e->v[0], r->v[0], h->v[0],
				 (unsigned)o->v[0], (unsigned)o->v[1], (unsigned)o->v[2], (double)of[0], (double)of[1], (double)of[2], (unsigned)a->v[0], (unsigned)a->v[1], (unsigned)a->v[2],
				 (double)af[0], (double)af[1], (double)af[2]);
			i += 4;
		} else if (r->s[0] || r->site == nw_ret_str[0] || r->site == nw_ret_str[1] || r->site == nw_ret_str[2])
		{
			char f[5][80];
			for (int k = 0; k < 5; k++)
				scrdebug_stack_name(r->where[k], f[k], sizeof(f[k]));
			snprintf(line, sizeof(line), "netwatch: add t %d at %x string \"%s\"%s%s%s%s%s%s%s%s%s%s", r->time, r->site, r->s, r->where[0] ? " in " : "", f[0],
				 r->where[1] ? " < " : "", f[1], r->where[2] ? " < " : "", f[2], r->where[3] ? " < " : "", f[3], r->where[4] ? " < " : "", f[4]);
		}
		else
			snprintf(line, sizeof(line), "netwatch: add t %d at %x value %d %d %d", r->time, r->site, r->v[0], r->v[1], r->v[2]);
		log_printf("%s", line);
		lines++;
	}
	log_printf("netwatch: %s: %d lines", who, lines);
	nw_rng_dump(from, to, who);
}

// --- which entities differ, named in the first report (2026-12-22; CoD4 Enhanced keeps each tick's hash inputs always, carried over) ---
// The recorder above is off by default, so a player's first report of a divergence held a level time and two hashes and nothing else: he had to switch the
// recorder on and meet the divergence again. Now each lockstep frame, on both PCs and at the same point (before the frame's commands run), the values the hash
// takes of each player, vehicle and actor (G_RunFrameForEntity: the type +0 of 1, 9 or 13, the number +0x7e, the value +0x90, the position +0xe8, the angles +0xf4;
// the same offsets in both builds) are kept in a ring of the last 320 frames (16 s). At the first differing frame the client sends the host a digest of that
// frame (per entity its number and 32 bits of its values); the host compares it with its own values of the frame, writes which entities differ with their values
// of that frame and of the frame before, and names them to the client, which writes its own values of them: the two logs of a bug report then hold both sides.
// Nothing is hooked for it and the game's memory is only read. When no entity differs the cause is one of the hash's other additions: a dvar a script read
// (compared and named too: "the scripts' dvar reads" below) or the level step's four values (the recorder above is still the tool for those).
// (each address is written out inside XR(): tools/gen_addr159.py and the signature files collect them from the source)
#ifdef _WIN64
#define NW_GENTS XR(0xd9e070) // gentity[] (native.c RVA_GENTITIES) and the number of them in use (RVA_LEVEL_NUM_ENT)
#define NW_GENTS_OK() addr_resolved(0xd9e070)
#define NW_GENT_SIZE 0x2a0
#define NW_NUM_ENTS XR(0xd96e80)
#define NW_NUM_ENTS_OK() addr_resolved(0xd96e80)
#else
#define NW_GENTS XR(0xaa76b8)
#define NW_GENTS_OK() addr_resolved(0xaa76b8)
#define NW_GENT_SIZE 0x270
#define NW_NUM_ENTS XR(0xca3c18)
#define NW_NUM_ENTS_OK() addr_resolved(0xca3c18)
#endif
// The seed of the game's random numbers (the scripts' RandomInt and the engine's own draws: one generator, see "the game's random numbers" above). It is not
// in the game's hash: a PC that draws once more than the other gives the two games other numbers from then on, and the hash shows nothing until something moves
// differently. CoD4 Enhanced's hash takes it (holdrand); here it is kept with each frame and named in the first report (and compared on request: QA below).
#ifdef _WIN64
#define NW_SEED XR(0x3c33a0)
#define NW_SEED_OK() addr_resolved(0x3c33a0)
#else
#define NW_SEED XR(0x332420) // VA 0x732420: mov eax,[0x732420]; imul eax,0x343fd; add eax,0x269ec3 (0x4127c2, 0x45f671, 0x46dd45, 0x4aa112)
#define NW_SEED_OK() addr_resolved(0x332420)
#endif
static int nw_seed_ok;
typedef struct {
	uint16_t num;
	uint8_t type;
	int value, pos[3], ang[3];
} nw_ent_t;
#define NW_ENT_TICKS 320
#define NW_ENT_MAX 256	  // entities kept of one frame (a level has far fewer players, vehicles and actors at once)
#define NW_ENT_PART 180	  // entities in one digest packet (Steam's unreliable packets take 1200 bytes)
#define NW_ENT_NAMED 24	  // entities named in one answer
// a dvar the scripts read while the frame's step ran ("the scripts' dvar reads" below)
typedef struct {
	char name[48], value[32]; // (cut; the value read last)
	uint32_t sum, last;	  // what its reads added to the hash together, and the last of them alone
	uint16_t count;
} nw_dv_t;
#define NW_DV_MAX 24 // dvars kept of one frame (QA 2026-12-23, The Pit: 7 to 13 reads in the frames compared, 25 reads in one frame on iw4x-sp)
typedef struct {
	int sid, time, n, more; // more: entities of the frame that found no room
	uint32_t seed;		// the random numbers' seed as the frame begins
	uint32_t dv_sum;	// what the scripts' dvar reads of this frame's step added to the hash
	int dv_reads, dv_n, dv_more; // how many reads, of how many dvars; reads of dvars that found no room
	nw_dv_t dv[NW_DV_MAX];
	nw_ent_t e[NW_ENT_MAX];
} nw_tick_t;
static nw_tick_t *nw_ticks;
static unsigned nw_tick_n;
static nw_tick_t *nw_tick_cur; // the frame whose step runs now (main thread)
static CRITICAL_SECTION nw_ent_lock; // the ring: written on the main thread, read where the partner's packet is handled
static int nw_ent_ready;

static uint32_t nw_ent_hash(const nw_ent_t *e)
{
	uint32_t h = 2166136261u;
	const uint8_t *parts[] = {(const uint8_t *)&e->type, (const uint8_t *)&e->num, (const uint8_t *)&e->value, (const uint8_t *)e->pos, (const uint8_t *)e->ang};
	const int sizes[] = {1, 2, 4, 12, 12};
	for (int p = 0; p < 5; p++)
		for (int i = 0; i < sizes[p]; i++)
			h = (h ^ parts[p][i]) * 16777619u;
	return h;
}

// main thread, each lockstep frame before its commands run
static void nw_ents_record(int sid, int time)
{
	nw_tick_cur = NULL;
	if (!nw_ent_ready || !net_partner_known())
		return;
	if (!nw_ticks && !(nw_ticks = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(nw_tick_t) * NW_ENT_TICKS)))
		return;
	int count = *(const int *)(base + NW_NUM_ENTS);
	if (count < 0 || count > 2048)
		return;
	EnterCriticalSection(&nw_ent_lock);
	nw_tick_t *k = &nw_ticks[nw_tick_n++ % NW_ENT_TICKS];
	k->sid = sid, k->time = time, k->n = 0, k->more = 0;
	k->dv_sum = 0, k->dv_reads = 0, k->dv_n = 0, k->dv_more = 0;
	nw_tick_cur = k;
	k->seed = nw_seed_ok ? *(const uint32_t *)(base + NW_SEED) : 0;
	const uint8_t *g = base + NW_GENTS;
	for (int i = 0; i < count; i++, g += NW_GENT_SIZE) {
		const uint8_t type = g[0];
		if (type != 1 && type != 9 && type != 13)
			continue;
		if (k->n == NW_ENT_MAX) {
			k->more++;
			continue;
		}
		nw_ent_t *e = &k->e[k->n++];
		e->type = type;
		e->num = *(const uint16_t *)(g + 0x7e);
		e->value = *(const int *)(g + 0x90);
		memcpy(e->pos, g + 0xe8, 12);
		memcpy(e->ang, g + 0xf4, 12);
	}
	LeaveCriticalSection(&nw_ent_lock);
}

// (nw_ent_lock held) the kept frame of that time, or the one kept right before it. The newest first: after a checkpoint load the same level time comes again,
// and the frames of before the load are still there for a packet that is late.
static const nw_tick_t *nw_tick_find(int sid, int time, int before)
{
	if (!nw_ticks || !time)
		return NULL;
	for (unsigned j = 1; j <= NW_ENT_TICKS && j <= nw_tick_n; j++) {
		const nw_tick_t *k = &nw_ticks[(nw_tick_n - j) % NW_ENT_TICKS];
		if (k->sid != sid || k->time != time)
			continue;
		if (!before)
			return k;
		if (j + 1 > NW_ENT_TICKS || j + 1 > nw_tick_n)
			return NULL;
		const nw_tick_t *b = &nw_ticks[(nw_tick_n - j - 1) % NW_ENT_TICKS];
		return b->sid == sid && b->time && b->time < time ? b : NULL;
	}
	return NULL;
}

static const nw_ent_t *nw_tick_ent(const nw_tick_t *k, int num)
{
	for (int i = 0; k && i < k->n; i++)
		if (k->e[i].num == num)
			return &k->e[i];
	return NULL;
}

static void nw_ent_text(const nw_ent_t *e, char *out, size_t size)
{
	if (!e) {
		snprintf(out, size, "not one of the hash's entities");
		return;
	}
	float p[3], a[3];
	memcpy(p, e->pos, 12);
	memcpy(a, e->ang, 12);
	snprintf(out, size, "type %d value %d pos %08x %08x %08x (%.3f %.3f %.3f) angles %08x %08x %08x (%.3f %.3f %.3f)", e->type, e->value, (unsigned)e->pos[0], (unsigned)e->pos[1],
		 (unsigned)e->pos[2], (double)p[0], (double)p[1], (double)p[2], (unsigned)e->ang[0], (unsigned)e->ang[1], (unsigned)e->ang[2], (double)a[0], (double)a[1], (double)a[2]);
}

// (nw_ent_lock held) one entity's values of the frame and of the frame before, into the log: the same line on both PCs (tools/netwatch_compare.py pairs them)
static void nw_ent_log(int sid, int time, int num, const char *who)
{
	const nw_tick_t *k = nw_tick_find(sid, time, 0), *b = nw_tick_find(sid, time, 1);
	char now[240], was[240];
	nw_ent_text(nw_tick_ent(k, num), now, sizeof(now));
	nw_ent_text(nw_tick_ent(b, num), was, sizeof(was));
	log_printf("netwatch: differs t %d ent %d %s: %s; the frame before (%d): %s", time, num, who, now, b ? b->time : 0, was);
}

// (nw_ent_lock held) one kept frame's digest to the host; the number of packets it took
static int nw_ents_send_tick(const nw_tick_t *k)
{
	const int sid = k->sid, time = k->time;
	uint8_t pkt[64 + NW_ENT_PART * 6];
	int parts = 0;
	for (int first = 0; first < k->n || !parts; first += NW_ENT_PART, parts++) {
		const int n = k->n - first < NW_ENT_PART ? k->n - first : NW_ENT_PART;
		// each part says which entity numbers it covers: the host looks for its own entities in that range that the part does not name
		const int lo = first ? k->e[first].num : 0, hi = first + n < k->n ? k->e[first + n].num - 1 : 65535;
		int h = snprintf((char *)pkt, 64, "\xff\xff\xff\xffmw2coop_ents %d %d %d %d %d %08x ", sid, time, lo, hi, n > 0 ? n : 0, (unsigned)k->seed);
		for (int i = 0; i < n; i++) {
			const nw_ent_t *e = &k->e[first + i];
			const uint32_t d = nw_ent_hash(e);
			memcpy(pkt + h, &e->num, 2);
			memcpy(pkt + h + 2, &d, 4);
			h += 6;
		}
		net_send_mod_bin(pkt, h);
	}
	return parts;
}

static void nw_dv_send_query(int sid, int time, const nw_tick_t *b);
// the client, at the first differing frame (and again with each repeat of its report): the digests of that frame and of the frame before it go to the host.
// The hash compared at a frame sums the steps before it, and G_RunFrameForEntity takes an entity's values as its step begins: a difference seen at frame T came
// into the hash during the step T-1 -> T, so the values kept at T-1 are the nearest to what was hashed, and those kept at T show what an earlier entity's step
// changed in a later one. Both are compared.
static void nw_ents_send(int sid, int time)
{
	if (!nw_ent_ready || !net_partner_has_token()) // (an older mod on the host does not know the packet)
		return;
	EnterCriticalSection(&nw_ent_lock);
	const nw_tick_t *k = nw_tick_find(sid, time, 0), *b = nw_tick_find(sid, time, 1);
	if (!k) {
		LeaveCriticalSection(&nw_ent_lock);
		return;
	}
	const int n = k->n, more = k->more, before = b ? b->time : 0;
	int parts = 0;
	if (b)
		parts += nw_ents_send_tick(b);
	parts += nw_ents_send_tick(k);
	if (b && net_partner_level() >= 2) // the dvars the scripts read in that step: the host names those that differ
		nw_dv_send_query(sid, time, b);
	LeaveCriticalSection(&nw_ent_lock);
	static int said;
	if (said++ < 4)
		log_printf("netwatch: this PC's values of %d entities at level time %d and of the frame before (%d) go to the host in %d packet(s) to be compared%s", n, time,
			   before, parts, more ? " (more entities than the ring keeps of one frame: the rest is not compared)" : "");
}

// the same packet comes again with each repeat of the client's report (and the host's answer with it): each is handled once a level
static int nw_ents_seen(int kind, int sid, int time, int lo)
{
	static struct {
		unsigned gen;
		int kind, sid, time, lo;
	} seen[16];
	static unsigned at;
	static volatile LONG lock;
	const unsigned gen = (unsigned)level_gen;
	while (InterlockedExchange(&lock, 1))
		Sleep(0);
	int was = 0;
	for (int i = 0; i < 16 && !was; i++)
		was = seen[i].kind == kind && seen[i].gen == gen && seen[i].sid == sid && seen[i].time == time && seen[i].lo == lo;
	if (!was) {
		seen[at % 16].kind = kind, seen[at % 16].gen = gen, seen[at % 16].sid = sid, seen[at % 16].time = time, seen[at % 16].lo = lo;
		at++;
	}
	InterlockedExchange(&lock, 0);
	return was;
}

// --- the scripts' dvar reads, beside the entities (2026-12-23; CoD4 Enhanced compares them beside its state hash and names the dvar: carried over) ---
// The game's hash takes every dvar a script reads, the name and the value as text (GetDvar, GetDvarInt, GetDvarFloat and GetDvarVector go through one function:
// 64 0x230fc0, called at 0x185712, 0x185792, 0x185812 and 0x185893). A dvar that holds another value on the two PCs therefore counted as the games going apart
// at every read, the report had nothing to name it by ("other additions"), and the checkpoint loaded for it cured nothing: the dvar still differed after the
// load (the request number above: 32 loads in one session).
// Now each frame keeps what its step's reads added to the hash, per dvar (nw_dv_read). The hash is a sum (an int adds v*0xae7+0xae7, a string the same of the
// sum of its characters: 64 0x22dee0, 0x22df10), so when the difference between the host's hash and this PC's changes at a frame by some amount, the two PCs'
// reads of the step before it either account for that amount exactly or they do not:
//  - the client sends the host its reads of that step ("mw2coop_dvq"); the host compares them with its own, writes the dvars that differ to its log with both
//    PCs' values, and answers with its own values of them and the sum of all its reads ("mw2coop_dva"); the client writes the same to its log;
//  - when both PCs read the same dvars as often, and the host's sum less the client's is exactly what the difference changed by, nothing but those values
//    differed: the games are not apart, no notice is shown and no checkpoint is loaded. The host's value of such a dvar is remembered (nw_dv_known), so the
//    same reads in later frames are accounted for without asking again (a dvar a script polls every frame);
//  - anything else (an entity differed too, a dvar read on one PC only or more often, no answer within 1.5 s) is a divergence as before, 1.5 s later at
//    most, and its report now names the dvars.
// Only the client's verdict changes: the hash and the frames stay the game's own, so nothing has to be agreed between the PCs, and a host with an older mod
// is not asked (the hello's level, net.c): with it every change is a divergence, as before. QA MW2COOP_QA_NODVSPLIT=1: that rule in this build (the mutant).
#define NW_DV_PKT 1150	   // a packet's length at most (Steam sends up to 1200 bytes unreliably)
#define NW_DV_WAIT_MS 1500 // how long the client waits for the host's answer
#define NW_DV_HOLDS 8	   // changes of the difference whose answer is waited for at once
#define NW_DV_KNOWN 16
#define NW_DV_LOGGED 12 // dvars written to the log of one comparison
typedef struct {
	char name[48], value[32];
	uint32_t last; // what one read of it adds to the host's hash
} nw_dvk_t;
typedef struct {
	int used, sid, time, before;   // the frame the difference changed at, and the frame before it, whose step's reads are compared
	int was, now, host_hash, ours; // (as diverged() takes them)
	uint32_t delta, mine;	       // what the difference changed by; the sum of this PC's reads of that step
	DWORD since, sent;
	int answered, verdict; // the host's answer: 0 it keeps the frame no more, 1 the same reads, 2 the same dvars as often with other values, 3 other dvars or counts
	uint32_t theirs;       // the sum of the host's reads
	nw_dvk_t learnt[4];
	int nlearnt;
} nw_dv_hold_t;
static nw_dv_hold_t nw_dv_hold[NW_DV_HOLDS]; // (nw_ent_lock)
static nw_dvk_t nw_dv_known[NW_DV_KNOWN];    // the client: the host's value of a dvar that differs
static unsigned nw_dv_known_n;
static int nw_dv_off = -1;		     // QA MW2COOP_QA_NODVSPLIT=1
static unsigned nw_dv_explained, nw_dv_asked; // the client, this level: changes the dvar reads accounted for; questions to the host

// Is a comparison left out of the log? The question comes again while the client waits and with each repeat of a report, and the answer with it: the first of a
// frame is written. A dvar whose value is another one in every frame would fill the log: the first eight comparisons of a level are written, then every 200th
static int nw_dv_quiet(int kind, int sid, int time, int before)
{
	static unsigned told, told_gen;
	if (nw_ents_seen(kind, sid, time, before))
		return 1;
	if (told_gen != (unsigned)level_gen)
		told_gen = (unsigned)level_gen, told = 0;
	told++;
	return told > 8 && told % 200 != 0;
}

// main thread, from GetDvar's two additions (nw_add_str): a script read a dvar in the step of the frame that runs now; `added` is what the hash took of it
static void nw_dv_read(const char *name, const char *value, uint32_t added)
{
	nw_tick_t *k = nw_tick_cur;
	if (!k || !added)
		return;
	EnterCriticalSection(&nw_ent_lock);
	k->dv_sum += added;
	k->dv_reads++;
	nw_dv_t *d = NULL;
	for (int i = 0; i < k->dv_n && !d; i++)
		if (strncmp(k->dv[i].name, name, sizeof(k->dv[i].name) - 1) == 0)
			d = &k->dv[i];
	if (!d && k->dv_n < NW_DV_MAX) {
		d = &k->dv[k->dv_n++];
		memset(d, 0, sizeof(*d));
		lstrcpynA(d->name, name, sizeof(d->name));
	}
	if (d) {
		d->sum += added, d->last = added, d->count++;
		lstrcpynA(d->value, value, sizeof(d->value));
	} else
		k->dv_more++;
	const int n = k->dv_n + (k->dv_more != 0), time = k->time;
	LeaveCriticalSection(&nw_ent_lock);
	// (how many dvars one frame's scripts read at most: said at 12, 18 and when a frame had more than are kept, for the next choice of NW_DV_MAX)
	static int most;
	if (n > most && (n == 12 || n == 18 || n > NW_DV_MAX)) {
		most = n;
		log_printf("netwatch: the scripts read %s%d dvars in the step of one frame (level time %d; %d are kept of a frame%s)", n > NW_DV_MAX ? "more than " : "",
			   n > NW_DV_MAX ? NW_DV_MAX : n, time, NW_DV_MAX, n > NW_DV_MAX ? ": such a frame's reads are not compared" : "");
	}
}

static const nw_dv_t *nw_dv_find(const nw_dv_t *list, int n, const char *name)
{
	for (int i = 0; i < n; i++)
		if (strcmp(list[i].name, name) == 0)
			return &list[i];
	return NULL;
}

// one dvar into a packet: name, value (each with its length before it), the number of reads, their sum, the last read's part
static int nw_dv_put(uint8_t *pkt, int h, const char *name, const char *value, uint16_t count, uint32_t sum, uint32_t last)
{
	const int nl = (int)strlen(name), vl = (int)strlen(value);
	if (h + 2 + nl + vl + 10 > NW_DV_PKT)
		return 0;
	pkt[h++] = (uint8_t)nl;
	memcpy(pkt + h, name, nl), h += nl;
	pkt[h++] = (uint8_t)vl;
	memcpy(pkt + h, value, vl), h += vl;
	memcpy(pkt + h, &count, 2), memcpy(pkt + h + 2, &sum, 4), memcpy(pkt + h + 6, &last, 4);
	return h + 10;
}

// the list of a packet (after its head): one byte (the number of dvars, +128: the list is cut), then the dvars. The number read, -1: not such a list.
// The partner's text goes into this PC's log: anything that is not a printable character becomes '?'
static int nw_dv_take(const uint8_t *p, const uint8_t *end, nw_dv_t *out, int *cut)
{
	if (p >= end)
		return -1;
	const int n = *p & 127;
	*cut = *p >> 7;
	p++;
	if (n > NW_DV_MAX)
		return -1;
	for (int i = 0; i < n; i++) {
		char *const text[2] = {out[i].name, out[i].value};
		const int room[2] = {(int)sizeof(out[i].name), (int)sizeof(out[i].value)};
		for (int t = 0; t < 2; t++) {
			if (p >= end)
				return -1;
			const int l = *p++;
			if (l >= room[t] || p + l > end)
				return -1;
			for (int c = 0; c < l; c++)
				text[t][c] = p[c] >= 0x20 && p[c] != 0x7f ? (char)p[c] : '?';
			text[t][l] = 0;
			p += l;
		}
		if (p + 10 > end)
			return -1;
		memcpy(&out[i].count, p, 2), memcpy(&out[i].sum, p + 2, 4), memcpy(&out[i].last, p + 6, 4);
		p += 10;
	}
	return n;
}

// (nw_ent_lock held) the client: its reads of the step of the kept frame b go to the host; `time` is the frame the difference changed at
static void nw_dv_send_query(int sid, int time, const nw_tick_t *b)
{
	uint8_t pkt[NW_DV_PKT + 16];
	int h = snprintf((char *)pkt, 96, "\xff\xff\xff\xffmw2coop_dvq %d %d %d %08x %d ", sid, time, b->time, (unsigned)b->dv_sum, b->dv_reads);
	const int at = h++;
	int n = 0, cut = b->dv_more != 0;
	for (int i = 0; i < b->dv_n; i++) {
		const nw_dv_t *d = &b->dv[i];
		const int to = nw_dv_put(pkt, h, d->name, d->value, d->count, d->sum, d->last);
		if (!to) {
			cut = 1;
			break;
		}
		h = to, n++;
	}
	pkt[at] = (uint8_t)(n | (cut ? 128 : 0));
	net_send_mod_bin(pkt, h);
}

// the host: the client's reads of a step ("<serverId> <time> <frame before> <sum> <reads> " and the list). They are compared with this PC's of that frame, the
// dvars that differ are written to the log with both values, and the client is told this PC's values of them
static void nw_dv_on_query(const char *buf, int len, int skip)
{
	char head[96] = "";
	memcpy(head, buf + skip, len - skip < 95 ? len - skip : 95);
	int sid = 0, time = 0, before = 0, his_reads = 0, used = 0, his_cut = 0;
	unsigned his_sum = 0;
	if (!base[NW_IS_HOST] || sscanf(head, "%d %d %d %x %d%n", &sid, &time, &before, &his_sum, &his_reads, &used) < 5)
		return;
	nw_dv_t his[NW_DV_MAX];
	const int his_n = nw_dv_take((const uint8_t *)buf + skip + used + 1, (const uint8_t *)buf + len, his, &his_cut);
	if (his_n < 0)
		return;
	static int mute = -1; // QA MW2COOP_QA_NODVANSWER=1: the host answers nothing (as when every answer is lost): the client must report the divergence by itself
	if (mute < 0)
		mute = GetEnvironmentVariableA("MW2COOP_QA_NODVANSWER", NULL, 0) != 0;
	if (mute)
		return;
	const int quiet = nw_dv_quiet(3, sid, time, before); // (every copy of the question is answered; the first of a frame is written to the log)
	uint8_t list[NW_DV_PKT + 16], out[NW_DV_PKT + 16];
	int verdict = 0, n = 0, h = 0, cut = 0, differ = 0, uneven = 0, mine_reads = 0, nlines = 0;
	uint32_t mine_sum = 0;
	char lines[NW_DV_LOGGED][240];
	EnterCriticalSection(&nw_ent_lock);
	const nw_tick_t *k = nw_tick_find(sid, before, 0);
	if (k) {
		mine_sum = k->dv_sum, mine_reads = k->dv_reads;
		uneven = his_cut || k->dv_more;
		for (int i = 0; i < his_n + k->dv_n; i++) { // his dvars, then this PC's that he does not name
			const nw_dv_t *theirs = i < his_n ? &his[i] : nw_dv_find(his, his_n, k->dv[i - his_n].name);
			const nw_dv_t *mine = i < his_n ? nw_dv_find(k->dv, k->dv_n, his[i].name) : &k->dv[i - his_n];
			if ((i >= his_n && theirs) || (mine && theirs && mine->count == theirs->count && mine->sum == theirs->sum))
				continue;
			differ++;
			uneven |= !mine || !theirs || mine->count != theirs->count;
			const char *name = mine ? mine->name : theirs->name;
			if (nlines < NW_DV_LOGGED)
				snprintf(lines[nlines++], sizeof(lines[0]), "netwatch: dvar read differs t %d \"%s\": here (the host) %s%s%s %d times, there %s%s%s %d times", before, name,
					 mine ? "\"" : "", mine ? mine->value : "not read", mine ? "\"" : "", mine ? mine->count : 0, theirs ? "\"" : "", theirs ? theirs->value : "not read",
					 theirs ? "\"" : "", theirs ? theirs->count : 0);
			// (the list is built 100 bytes into its buffer, so that the packet's length limit counts the head that will come before it)
			const int to = n < NW_DV_MAX ? nw_dv_put(list, 100 + h, name, mine ? mine->value : "", mine ? mine->count : 0, mine ? mine->sum : 0, mine ? mine->last : 0) : 0;
			if (to)
				h = to - 100, n++;
			else
				cut = 1;
		}
		if (!differ && his_sum != mine_sum)
			uneven = 1; // (two names alike in their first 47 characters)
		verdict = uneven ? 3 : differ ? 2 : 1;
	}
	LeaveCriticalSection(&nw_ent_lock);
	int o = snprintf((char *)out, 100, "\xff\xff\xff\xffmw2coop_dva %d %d %d %08x %d %d ", sid, time, before, (unsigned)mine_sum, mine_reads, verdict);
	out[o++] = (uint8_t)(n | (cut ? 128 : 0));
	memcpy(out + o, list + 100, h);
	net_send_mod_bin(out, o + h);
	if (quiet)
		return;
	if (!verdict)
		log_printf("netwatch: the client sent the dvars its scripts read before level time %d to be compared, but this PC's frame %d is not kept any more", time, before);
	else if (verdict == 1)
		log_printf("netwatch: the dvars the scripts read in the step before level time %d (frame %d): the same on both PCs (%d reads)", time, before, mine_reads);
	else
		log_printf("netwatch: the dvars the scripts read in the step before level time %d (frame %d) differ between the two PCs: %d dvars (%d reads here, %d there); %s", time,
			   before, differ, mine_reads, his_reads,
			   verdict == 2 ? "the same dvars as often, with other values" : "not the same dvars or not as often: the scripts ran differently");
	for (int i = 0; i < nlines; i++)
		log_printf("%s", lines[i]);
}

// the client: the host's answer ("<serverId> <time> <frame before> <its sum> <its reads> <verdict> " and its values of the dvars that differ). Written to the
// log beside this PC's own values; a change of the difference that waits for it gets its verdict (nw_dv_holds_run decides on the main thread)
static void nw_dv_on_answer(const char *buf, int len, int skip)
{
	char head[96] = "";
	memcpy(head, buf + skip, len - skip < 95 ? len - skip : 95);
	int sid = 0, time = 0, before = 0, his_reads = 0, verdict = 0, used = 0, his_cut = 0;
	unsigned his_sum = 0;
	if (base[NW_IS_HOST] || sscanf(head, "%d %d %d %x %d %d%n", &sid, &time, &before, &his_sum, &his_reads, &verdict, &used) < 6)
		return;
	nw_dv_t his[NW_DV_MAX];
	const int his_n = nw_dv_take((const uint8_t *)buf + skip + used + 1, (const uint8_t *)buf + len, his, &his_cut);
	if (his_n < 0)
		return;
	const int quiet = nw_dv_quiet(4, sid, time, before);
	char lines[NW_DV_LOGGED][240];
	int nlines = 0, mine_reads = 0;
	EnterCriticalSection(&nw_ent_lock);
	const nw_tick_t *k = nw_tick_find(sid, before, 0);
	mine_reads = k ? k->dv_reads : 0;
	for (int i = 0; i < his_n && nlines < NW_DV_LOGGED; i++) {
		const nw_dv_t *mine = k ? nw_dv_find(k->dv, k->dv_n, his[i].name) : NULL;
		snprintf(lines[nlines++], sizeof(lines[0]), "netwatch: dvar read differs t %d \"%s\": here (the client) %s%s%s %d times, there %s%s%s %d times", before, his[i].name,
			 mine ? "\"" : "", mine ? mine->value : k ? "not read" : "not kept", mine ? "\"" : "", mine ? mine->count : 0, his[i].count ? "\"" : "",
			 his[i].count ? his[i].value : "not read", his[i].count ? "\"" : "", his[i].count);
	}
	for (int i = 0; i < NW_DV_HOLDS; i++) {
		nw_dv_hold_t *w = &nw_dv_hold[i];
		if (!w->used || w->answered || w->sid != sid || w->time != time || w->before != before)
			continue;
		w->answered = 1, w->verdict = verdict, w->theirs = his_sum, w->nlearnt = 0; // (a list the host had to cut: fewer values are learnt; its verdict and sum are whole)
		for (int j = 0; j < his_n && w->nlearnt < (int)(sizeof(w->learnt) / sizeof(w->learnt[0])); j++) {
			if (!his[j].count)
				continue;
			nw_dvk_t *l = &w->learnt[w->nlearnt++];
			lstrcpynA(l->name, his[j].name, sizeof(l->name));
			lstrcpynA(l->value, his[j].value, sizeof(l->value));
			l->last = his[j].last;
		}
	}
	LeaveCriticalSection(&nw_ent_lock);
	if (quiet)
		return;
	if (!verdict)
		log_printf("netwatch: the host does not keep the frame %d any more: the dvars its scripts read before level time %d are not compared", before, time);
	else if (verdict == 1)
		log_printf("netwatch: the dvars the scripts read in the step before level time %d (frame %d): the same on both PCs (the host compared; %d reads)", time, before, mine_reads);
	else
		log_printf("netwatch: the dvars the scripts read in the step before level time %d (frame %d) differ between the two PCs (the host compared): %d dvars (%d reads here, %d "
			   "there); %s",
			   time, before, his_n, mine_reads, his_reads,
			   verdict == 2 ? "the same dvars as often, with other values" : "not the same dvars or not as often: the scripts ran differently");
	for (int i = 0; i < nlines; i++)
		log_printf("%s", lines[i]);
}

// The seed of the game's random numbers is not in the game's state hash: a draw too many on one PC shows only when some entity moves another way, seconds
// later. Once a second the client sends its seed of a frame ("mw2coop_entseed <serverId> <time> <seed>"); the host compares it with its own of that frame
// and writes the first difference of a level to its log, with the level time. It is a note, not a divergence: nothing is reloaded for it (CoD4 Enhanced
// has the seed in its hash; here it is first measured in players' sessions, since a seed that differed between two games that stay together would make
// every session "out of sync"). QA (MW2COOP_QA_SEEDCHECK=1): the host also writes the count every 20 checks.
static int nw_seedcheck = -1;
static void nw_seed_qa(int sid, int time)
{
	if (nw_seedcheck < 0)
		nw_seedcheck = GetEnvironmentVariableA("MW2COOP_QA_SEEDCHECK", NULL, 0) != 0;
	static int n;
	if (!nw_seed_ok || !nw_ent_ready || base[NW_IS_HOST] || ++n % 20 || !net_partner_has_token()) // (an older mod does not know the packet)
		return;
	char text[80];
	snprintf(text, sizeof(text), "mw2coop_entseed %d %d %08x", sid, time, (unsigned)*(const uint32_t *)(base + NW_SEED));
	net_send_mod(text);
}
static void nw_seed_qa_packet(const char *text)
{
	int sid = 0, time = 0;
	unsigned his = 0;
	if (!base[NW_IS_HOST] || sscanf(text, "%d %d %x", &sid, &time, &his) != 3)
		return;
	static int alike, differ, gone, told_sid = -1, last_alike = -1;
	EnterCriticalSection(&nw_ent_lock);
	const nw_tick_t *k = nw_tick_find(sid, time, 0);
	const int have = k != NULL;
	const uint32_t mine = k ? k->seed : 0;
	LeaveCriticalSection(&nw_ent_lock);
	if (!have)
		gone++;
	else if (mine == his) {
		alike++;
		if (told_sid != sid)
			last_alike = time;
	} else {
		differ++;
		if (told_sid != sid) { // (once a level: after the first difference every later frame differs too)
			told_sid = sid;
			log_printf("netwatch: the random numbers' seed differs between the two PCs at level time %d (here %08x, the partner %08x); it was last seen "
				   "alike at level time %d. A note only: the games count as apart when an entity differs",
				   time, (unsigned)mine, his, last_alike);
			last_alike = -1;
		}
	}
	if (nw_seedcheck > 0 && (alike + differ + gone) % 20 == 0)
		log_printf("netwatch: QA seed check: %d frames alike, %d different, %d not kept any more (up to level time %d)", alike, differ, gone, time);
}

// net.c: the partner's packets about it. The host: the client's digest; the client: the host's list of the entities that differ
int netwatch_on_ents_packet(const char *buf, int len)
{
	static const char ents[] = "\xff\xff\xff\xffmw2coop_ents ", diff[] = "\xff\xff\xff\xffmw2coop_entdiff ", seedq[] = "\xff\xff\xff\xffmw2coop_entseed ";
	if (len > (int)sizeof(seedq) - 1 && memcmp(buf, seedq, sizeof(seedq) - 1) == 0) {
		char t[48] = "";
		memcpy(t, buf + sizeof(seedq) - 1, len - (int)(sizeof(seedq) - 1) < 47 ? len - (int)(sizeof(seedq) - 1) : 47);
		if (nw_ent_ready)
			nw_seed_qa_packet(t);
		return 1;
	}
	static const char dvq[] = "\xff\xff\xff\xffmw2coop_dvq ", dva[] = "\xff\xff\xff\xffmw2coop_dva ";
	const int is_dvq = len > (int)sizeof(dvq) - 1 && memcmp(buf, dvq, sizeof(dvq) - 1) == 0;
	if (is_dvq || (len > (int)sizeof(dva) - 1 && memcmp(buf, dva, sizeof(dva) - 1) == 0)) {
		if (nw_ent_ready && is_dvq)
			nw_dv_on_query(buf, len, (int)sizeof(dvq) - 1);
		else if (nw_ent_ready)
			nw_dv_on_answer(buf, len, (int)sizeof(dva) - 1);
		return 1;
	}
	const int is_ents = len > (int)sizeof(ents) - 1 && memcmp(buf, ents, sizeof(ents) - 1) == 0;
	const int is_diff = !is_ents && len > (int)sizeof(diff) - 1 && memcmp(buf, diff, sizeof(diff) - 1) == 0;
	if (!is_ents && !is_diff)
		return 0;
	if (!nw_ent_ready)
		return 1;
	char head[80] = "";
	const int skip = (int)(is_ents ? sizeof(ents) : sizeof(diff)) - 1;
	memcpy(head, buf + skip, len - skip < 79 ? len - skip : 79);
	if (is_diff) { // "<serverId> <time> <host's count> <n1,n2,...|->"
		int sid = 0, time = 0, theirs = 0, used = 0;
		if (base[NW_IS_HOST] || sscanf(head, "%d %d %d %n", &sid, &time, &theirs, &used) < 3)
			return 1;
		int first = -1;
		sscanf(head + used, "%d", &first);
		if (nw_ents_seen(2, sid, time, first))
			return 1;
		EnterCriticalSection(&nw_ent_lock);
		const nw_tick_t *k = nw_tick_find(sid, time, 0);
		if (!k)
			log_printf("netwatch: the host named the entities that differ at level time %d, but this PC's values of that frame are not kept any more", time);
		else if (head[used] == '-')
			log_printf("netwatch: what differed at level time %d (the host compared): none of the %d entities the hash takes (the host has %d): the difference is in the hash's "
				   "other additions: the dvars the scripts read (compared too: the lines \"dvar read differs\") or the level step's values ([native] netwatchrec=1 "
				   "records those)",
				   time, k->n, theirs);
		else {
			log_printf("netwatch: what differed at level time %d (the host compared; this PC has %d entities the hash takes, the host %d); this PC's values:", time, k->n, theirs);
			const char *s = buf + skip + used, *end = buf + len;
			for (int shown = 0; s < end && shown < NW_ENT_NAMED; shown++) {
				int num = 0;
				while (s < end && *s >= '0' && *s <= '9')
					num = num * 10 + (*s++ - '0');
				nw_ent_log(sid, time, num, "here (the client)");
				if (s >= end || *s++ != ',')
					break;
			}
		}
		LeaveCriticalSection(&nw_ent_lock);
		return 1;
	}
	// the host: "<serverId> <time> <lo> <hi> <n> " and n times (number, 2 bytes; digest, 4 bytes)
	int sid = 0, time = 0, lo = 0, hi = 0, n = 0, used = 0;
	unsigned his_seed = 0;
	// (the list begins one byte after the last number: a blank at the format's end would also take the list's first bytes when they are white space, 9..13 or 32)
	if (!base[NW_IS_HOST] || sscanf(head, "%d %d %d %d %d %x%n", &sid, &time, &lo, &hi, &n, &his_seed, &used) < 6 || n < 0 || n > NW_ENT_PART || skip + ++used + n * 6 > len)
		return 1;
	if (nw_ents_seen(1, sid, time, lo))
		return 1; // (the client sends it again with each repeat of its report)
	const uint8_t *d = (const uint8_t *)buf + skip + used;
	char list[NW_ENT_NAMED * 6 + 8] = "";
	int named = 0, differ = 0, only_here = 0, only_there = 0, here = 0;
	EnterCriticalSection(&nw_ent_lock);
	const nw_tick_t *k = nw_tick_find(sid, time, 0);
	if (!k) {
		LeaveCriticalSection(&nw_ent_lock);
		log_printf("netwatch: the client sent its entities' values of level time %d to be compared, but this PC's values of that frame are not kept any more", time);
		return 1;
	}
	if (lo == 0 && nw_seed_ok) // (once a frame: its first part)
		log_printf("netwatch: the random numbers' seed at level time %d: %s (here %08x, there %08x)%s", time, k->seed == his_seed ? "the same on both PCs" : "DIFFERENT",
			   (unsigned)k->seed, his_seed, k->seed == his_seed ? "" : ": one PC drew a number the other did not, before this frame");
	int nums[NW_ENT_NAMED];
	#define NW_NAME(num) do { if (named < NW_ENT_NAMED) nums[named++] = (num); } while (0)
	for (int i = 0; i < n; i++) { // his entities: the same here?
		uint16_t num;
		uint32_t dig;
		memcpy(&num, d + i * 6, 2);
		memcpy(&dig, d + i * 6 + 2, 4);
		const nw_ent_t *e = nw_tick_ent(k, num);
		if (!e) {
			only_there++;
			NW_NAME(num);
		} else if (nw_ent_hash(e) != dig) {
			differ++;
			NW_NAME(num);
		}
	}
	for (int i = 0; i < k->n; i++) { // this PC's entities of the part's range that he does not have
		const int num = k->e[i].num;
		if (num < lo || num > hi)
			continue;
		here++;
		int his = 0;
		for (int j = 0; j < n && !his; j++) {
			uint16_t x;
			memcpy(&x, d + j * 6, 2);
			his = x == num;
		}
		if (!his) {
			only_here++;
			NW_NAME(num);
		}
	}
	#undef NW_NAME
	int ln = 0;
	for (int i = 0; i < named; i++)
		ln += snprintf(list + ln, sizeof(list) - ln, "%s%d", i ? "," : "", nums[i]);
	if (!named)
		log_printf("netwatch: what differed at level time %d: none of the entities the hash takes (%d here, %d there, numbers %d..%d): the difference is in the hash's other "
			   "additions: the dvars the scripts read (compared too: the lines \"dvar read differs\") or the level step's values ([native] netwatchrec=1 records those)",
			   time, here, n, lo, hi);
	else {
		log_printf("netwatch: what differed at level time %d: %d entities of %d here and %d there (other values %d, here only %d, there only %d)%s; this PC's values:", time,
			   differ + only_here + only_there, here, n, differ, only_here, only_there, differ + only_here + only_there > named ? ", the first of them named" : "");
		for (int i = 0; i < named; i++)
			nw_ent_log(sid, time, nums[i], "here (the host)");
	}
	LeaveCriticalSection(&nw_ent_lock);
	char text[240];
	snprintf(text, sizeof(text), "mw2coop_entdiff %d %d %d %s", sid, time, here, named ? list : "-");
	net_send_mod(text);
	return 1;
}

// --- divergence (the frame executor's hook: main thread, every lockstep frame) ---
static void (*exec_original)(int, int);
static struct {
	int server_id, last_time, last_frame, have_diff, diff, frames, changes, said;
	DWORD steady_since;
	unsigned long long matched;
} dv;

static void diverged(int time, int was, int now, int host_hash, int ours)
{
	dv.changes++;
	if (dv.changes <= 20 || dv.changes % 200 == 0)
		log_printf("netwatch: the games differ from level time %d on: the host's state hash %08x, ours %08x (the difference was %08x, now %08x; %llu frames agreed before, change %d)", time,
			   (unsigned)host_hash, (unsigned)ours, (unsigned)was, (unsigned)now, dv.matched, dv.changes);
	const unsigned long long agreed = dv.matched;
	dv.matched = 0;
	dv.steady_since = GetTickCount();
	nw_dump(dv.last_frame - 50, dv.last_frame, "this PC (the client, it found the difference)"); // the step after the frame before: its additions made the difference
	if (!dv.said) {
		dv.said = 1;
		InterlockedExchange(&desync_sid, dv.server_id);
		InterlockedExchange(&desync_agreed, agreed < 1000000 ? (LONG)agreed : 1000000);
		InterlockedExchange(&desync_since, time ? time : 1); // netwatch_poll shows it and tells the host, who loads the common checkpoint (saves_resync)
		InterlockedExchange(&desync_state, 1);
		nw_ents_send(dv.server_id, time); // (before the report: the host compares the entities while it still holds the frame)
	}
}

// The client, main thread: the difference between the host's hash and this PC's changed at the frame `time`, from `was` to `now` ("the scripts' dvar reads"
// above). 0: reads of dvars known to hold another value on the host account for the change exactly: the frame counts as agreeing; 1: the host is asked what
// its scripts read in the step before (nw_dv_holds_run gives the verdict); 2: a divergence at once (no dvar was read in that step, or the host cannot be asked)
static int nw_dv_judge(int sid, int time, int was, int now, int host_hash, int ours)
{
	if (nw_dv_off < 0) {
		nw_dv_off = GetEnvironmentVariableA("MW2COOP_QA_NODVSPLIT", NULL, 0) != 0;
		if (nw_dv_off)
			log_printf("netwatch: QA: every change of the hash difference is a divergence, the scripts' dvar reads are not asked about (the rule before)");
	}
	if (nw_dv_off || dv.said || !nw_ent_ready)
		return 2;
	const uint32_t delta = (uint32_t)now - (uint32_t)was;
	int res = 2;
	char known[160] = "";
	EnterCriticalSection(&nw_ent_lock);
	const nw_tick_t *b = nw_tick_find(sid, time, 1);
	if (b && b->dv_reads && !b->dv_more) {
		uint32_t expect = 0;
		for (int i = 0; i < b->dv_n; i++)
			for (int j = 0; j < NW_DV_KNOWN; j++)
				if (nw_dv_known[j].name[0] && strcmp(nw_dv_known[j].name, b->dv[i].name) == 0) {
					expect += (uint32_t)b->dv[i].count * nw_dv_known[j].last - b->dv[i].sum;
					if (!known[0])
						snprintf(known, sizeof(known), "\"%s\": here \"%s\", the host \"%s\"", b->dv[i].name, b->dv[i].value, nw_dv_known[j].value);
					break;
				}
		if (known[0] && expect == delta) {
			res = 0;
			nw_dv_explained++;
		} else if (net_partner_level() >= 2) {
			for (int i = 0; i < NW_DV_HOLDS && res == 2; i++) {
				nw_dv_hold_t *w = &nw_dv_hold[i];
				if (w->used)
					continue;
				memset(w, 0, sizeof(*w));
				w->used = 1, w->sid = sid, w->time = time, w->before = b->time;
				w->was = was, w->now = now, w->host_hash = host_hash, w->ours = ours;
				w->delta = delta, w->mine = b->dv_sum;
				w->since = w->sent = GetTickCount();
				nw_dv_send_query(sid, time, b);
				nw_dv_asked++;
				res = 1;
			}
		}
	}
	LeaveCriticalSection(&nw_ent_lock);
	if (res == 0 && (nw_dv_explained <= 2 || nw_dv_explained % 1200 == 0))
		log_printf("netwatch: the hash difference changed at level time %d by %08x: the scripts' reads of a dvar known to differ (%s) account for it exactly: not a divergence "
			   "(%u such changes in this level)",
			   time, (unsigned)delta, known, nw_dv_explained);
	else if (res == 1 && (nw_dv_asked <= 8 || nw_dv_asked % 200 == 0))
		log_printf("netwatch: the hash difference changed at level time %d by %08x (the host's state hash %08x, ours %08x); scripts read dvars in the step before: the host is "
			   "asked what its scripts read there",
			   time, (unsigned)delta, (unsigned)host_hash, (unsigned)ours);
	return res;
}

// The client, main thread, each frame: the changes that wait for the host's answer. The reads account for the change exactly: forgotten, and the host's values
// are remembered; they do not, or no answer came in time: the divergence is reported now, for the frame it was found at
static void nw_dv_holds_run(int sid)
{
	const DWORD t = GetTickCount();
	for (int i = 0; i < NW_DV_HOLDS; i++) {
		if (!nw_dv_hold[i].used) // (set on this thread only)
			continue;
		EnterCriticalSection(&nw_ent_lock);
		nw_dv_hold_t *w = &nw_dv_hold[i];
		const nw_dv_hold_t h = *w;
		int act = 0; // 1: accounted for, 2: a divergence
		if (h.sid != sid || dv.said)
			w->used = 0; // (another level, or the games are apart already)
		else if (h.answered) {
			act = h.verdict == 2 && h.theirs - h.mine == h.delta ? 1 : 2;
			w->used = 0;
			for (int j = 0; act == 1 && j < h.nlearnt; j++) {
				int at = -1;
				for (int x = 0; x < NW_DV_KNOWN && at < 0; x++)
					if (strcmp(nw_dv_known[x].name, h.learnt[j].name) == 0)
						at = x;
				nw_dv_known[at >= 0 ? at : (int)(nw_dv_known_n++ % NW_DV_KNOWN)] = h.learnt[j];
			}
		} else if (t - h.since > NW_DV_WAIT_MS) {
			act = 2;
			w->used = 0;
		} else if (t - h.sent > 400) { // (the question or the answer may have been lost)
			const nw_tick_t *b = nw_tick_find(h.sid, h.before, 0);
			if (b)
				nw_dv_send_query(h.sid, h.time, b);
			w->sent = t;
		}
		LeaveCriticalSection(&nw_ent_lock);
		if (act == 1) {
			nw_dv_explained++;
			log_printf("netwatch: the change of the hash difference at level time %d (%08x) is the scripts' dvar reads alone: the host's reads added %08x to its hash and "
				   "this PC's %08x to its own, the same dvars as often. The games are not apart: no checkpoint is loaded for it",
				   h.time, (unsigned)h.delta, (unsigned)h.theirs, (unsigned)h.mine);
		} else if (act == 2) {
			if (!h.answered)
				log_printf("netwatch: the host did not say within %d ms what its scripts read before level time %d: the change counts as a divergence", NW_DV_WAIT_MS, h.time);
			else
				log_printf("netwatch: the scripts' dvar reads do not account for the change of the hash difference at level time %d (%08x; the host's reads added %08x, this "
					   "PC's %08x; %s): a divergence",
					   h.time, (unsigned)h.delta, (unsigned)h.theirs, (unsigned)h.mine,
					   h.verdict == 2 ? "something else differed too" : h.verdict == 1 ? "the reads were the same" : h.verdict == 3 ? "not the same dvars or not as often" :
					   "the host keeps that frame no more");
			diverged(h.time, h.was, h.now, h.host_hash, h.ours);
		}
	}
}

static int ring_has(int server_id, int time)
{
	const uint8_t *e = base + NW_RING;
	for (int i = 0; i < NW_RING_ENTRIES; i++, e += NW_RING_STRIDE)
		if (*(const int *)e == time && *(const int *)(e + 4) == server_id)
			return 1;
	return 0;
}

// The partner's first frame after a checkpoint load (Favela, network tour 2026-11-23): the partner runs the frame executor for its own level time each frame
// (64: 0x15c9e0 -> 0x2302d0, 32: 0x5b3790 -> 0x40c4f0) and its step loop waits for the host's frame (0x22e120 / 0x22e7a0 look at the ring), but the
// first frame after the load runs at once: a client that loaded faster than the host asked for a frame the host had not sent yet, and the engine ended the
// session ("Unable to find player data for server time 350, serverId 19"; the 9 loads where the host was first were fine). NOT REPRODUCED that way: with the
// host held 400 ms after its load (dvar mw2coop_qa_loaddelay), after a resync load and after a real failed mission, the client waited for the host's frame by
// itself. So this is a guard, and the ring is logged when the frame is missing, for the next case: the frame is waited for here (the packets are taken in
// until it is in the ring, at most 5 s; the engine's own error follows after that).
static void wait_for_frame(int server_id, int time)
{
	if (base[NW_IS_HOST] || ring_has(server_id, time))
		return;
	char ring[NW_RING_ENTRIES * 24] = "";
	size_t n = 0;
	const uint8_t *e = base + NW_RING;
	for (int i = 0; i < NW_RING_ENTRIES && n + 24 < sizeof(ring); i++, e += NW_RING_STRIDE)
		if (*(const int *)e)
			n += (size_t)snprintf(ring + n, sizeof(ring) - n, " %d/%d", *(const int *)e, *(const int *)(e + 4));
	log_printf("netwatch: the frame %d (serverId %d) this partner runs is not in its ring (time/serverId:%s)", time, server_id, n ? ring : " empty");
	static int pump_ok = -1;
	if (pump_ok < 0) // (QA: MW2COOP_QA_NOFRAMEWAIT=1 leaves the wait out, to see the engine's error again)
		pump_ok = NW_PUMP_RESOLVED() && !GetEnvironmentVariableA("MW2COOP_QA_NOFRAMEWAIT", NULL, 0);
	if (!pump_ok)
		return;
	const DWORD t0 = GetTickCount();
	int got = 0;
	while (GetTickCount() - t0 < 5000) {
		((void (*)(void))(base + NW_PUMP))();
		if (ring_has(server_id, time)) {
			got = 1;
			break;
		}
		Sleep(1);
	}
	log_printf("netwatch: the host's frame %d (serverId %d) was not here yet: %s after %lu ms", time, server_id, got ? "it came" : "still missing, the engine stops the session",
		   (unsigned long)(GetTickCount() - t0));
}

// QA (issue 34 hunt, 2026-12-06; 64 bits): [native] turretdump_from / turretdump_to (level times, 0 = off): at the start of each lockstep frame in that window,
// every turret (an entity with turret info, gentity +0x128) as hex: the entity (0x140 bytes: its state with the gun's angles at +0x58) and its turret info
// (0xc0 bytes: the fire state at +0x3c, the flags at +0x4, the target's time and place at +0x60 / +0x44). The two PCs' logs side by side name the first field
// that differs; the scripts see none of it.
static void nw_turret_dump(int time)
{
#ifdef _WIN64
	static int from = -1, to;
	if (from < 0)
		from = cfg("turretdump_from", 0), to = cfg("turretdump_to", 0);
	if (!to || time < from || time > to)
		return;
	const int n = *(const int *)(base + XR(0xd96e80)); // level.num_entities
	for (int i = 0; i < n && i < 2048; i++) {
		const uint8_t *g = base + XR(0xd9e070) + (size_t)i * 0x2a0;
		const uint8_t *ti = *(const uint8_t *const *)(g + 0x128);
		if (!ti)
			continue;
		char hg[0x140 * 2 + 1], ht[0xc0 * 2 + 1];
		for (int k = 0; k < 0x140; k++)
			snprintf(hg + 2 * k, 3, "%02x", g[k]);
		for (int k = 0; k < 0xc0; k++)
			snprintf(ht + 2 * k, 3, "%02x", ti[k]);
		log_printf("netwatch: turret t %d ent %d g %s ti %s", time, i, hg, ht);
	}
#else
	(void)time;
#endif
}

#ifdef _WIN64
// ... and in the same window every call of the turret's aim at a point (rva 0x1b4670: the entity, the point, out: the world position of tag_aim_animated and
// the angles to the point; true when the point is in range and in the turret's arcs) and of its fire state (rva 0x1b7ce0: the entity, whether to fire, the
// angles wanted; 0 -> 2 when the gun is within 5 degrees of them or the target is 250 ms old, 2 -> 1 when its time has come), with the gun's angles (+0x58).
static uint8_t (*nw_taim_orig)(uint8_t *, const float *, float *, float *);
static void (*nw_tfire_orig)(uint8_t *, int, const float *);
static int nw_tq_on(void)
{
	static int from = -1, to;
	if (from < 0)
		from = cfg("turretdump_from", 0), to = cfg("turretdump_to", 0);
	return to && nw_cur_time >= from && nw_cur_time <= to && GetCurrentThreadId() == nw_main_thread;
}
static int nw_ent_num(const uint8_t *ent)
{
	return (int)((ent - (base + XR(0xd9e070))) / 0x2a0);
}
static uint8_t nw_taim_hook(uint8_t *ent, const float *point, float *tag, float *ang)
{
	if (!nw_tq_on())
		return nw_taim_orig(ent, point, tag, ang);
	float a0[2] = {ang[0], ang[1]};
	const uint8_t r = nw_taim_orig(ent, point, tag, ang);
	const float *g = (const float *)(ent + 0x58), *ea = (const float *)(ent + 0xf4);
	log_printf("netwatch: taim t %d ent %d point %.9g %.9g %.9g tag %.9g %.9g %.9g -> %d angles %.9g %.9g (were %.9g %.9g) gun %.9g %.9g %.9g ent angles %.9g %.9g %.9g",
		   nw_cur_time, nw_ent_num(ent), (double)point[0], (double)point[1], (double)point[2], (double)tag[0], (double)tag[1], (double)tag[2], r, (double)ang[0],
		   (double)ang[1], (double)a0[0], (double)a0[1], (double)g[0], (double)g[1], (double)g[2], (double)ea[0], (double)ea[1], (double)ea[2]);
	return r;
}
static void nw_tfire_hook(uint8_t *ent, int want, const float *desired)
{
	if (!nw_tq_on()) {
		nw_tfire_orig(ent, want, desired);
		return;
	}
	const uint8_t *ti = *(const uint8_t *const *)(ent + 0x128);
	const int s0 = ti ? *(const int *)(ti + 0x3c) : -1;
	nw_tfire_orig(ent, want, desired);
	const float *g = (const float *)(ent + 0x58);
	log_printf("netwatch: tfire t %d ent %d want %d desired %.9g %.9g gun %.9g %.9g %.9g state %d -> %d (ti+0x60 %d +0x64 %d +0x7c %d flags %08x)", nw_cur_time, nw_ent_num(ent),
		   want, desired ? (double)desired[0] : 0.0, desired ? (double)desired[1] : 0.0, (double)g[0], (double)g[1], (double)g[2], s0, ti ? *(const int *)(ti + 0x3c) : -1,
		   ti ? *(const int *)(ti + 0x60) : 0, ti ? *(const int *)(ti + 0x64) : 0, ti ? *(const int *)(ti + 0x7c) : 0, ti ? *(const unsigned *)(ti + 0x4) : 0u);
}
static void nw_turret_hooks_install(void)
{
	if (!cfg("turretdump_to", 0))
		return;
	static const uint8_t aim_b[15] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
	static const uint8_t fire_b[15] = {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x6c, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x30};
	const int a = hook_function(base + XR(0x1b4670), aim_b, sizeof(aim_b), (void *)nw_taim_hook, (void **)&nw_taim_orig);
	const int f = hook_function(base + XR(0x1b7ce0), fire_b, sizeof(fire_b), (void *)nw_tfire_hook, (void **)&nw_tfire_orig);
	log_printf("netwatch: QA turret calls logged in the turretdump window (aim %s, fire state %s)", a ? "hooked" : "NOT hooked", f ? "hooked" : "NOT hooked");
}
#else
static void nw_turret_hooks_install(void)
{
}
#endif

static void exec_hook(int server_id, int time)
{
	wait_for_frame(server_id, time);
	nw_ents_record(server_id, time);
	nw_seed_qa(server_id, time);
	InterlockedExchange(&last_exec, (LONG)GetTickCount());
	static int rec_last;
	if (time < rec_last)
		nw_dumps = 0; // (a new level or a load)
	rec_last = time;
	nw_cur_time = time; // the additions that follow belong to the step of this frame
	nw_turret_dump(time);
#ifdef _WIN64
	nw_main_thread = GetCurrentThreadId();
#endif
	InterlockedExchange(&exec_sid, server_id);
	if (switching && (server_id != switch_sid || time < switch_time))
		InterlockedExchange(&switching, 0); // the first frame of the level after the restart or the load
	if (enabled && !base[NW_IS_HOST]) {
		if (server_id != dv.server_id || time < dv.last_time) { // a new session or a new level: begin again
			if (dv.frames)
				log_printf("netwatch: %d frames compared in the last level (%d changes of the hash difference)", dv.frames, dv.changes);
			if (nw_dv_explained || nw_dv_asked)
				log_printf("netwatch: of the changes of the hash difference in the last level, %u were the scripts' dvar reads alone (the host was asked %u times)",
					   nw_dv_explained, nw_dv_asked);
			memset(&dv, 0, sizeof(dv));
			dv.server_id = server_id;
			InterlockedExchange(&desync_since, 0);
			InterlockedExchange(&desync_sid, 0);
			InterlockedExchange(&desync_state, 0); // (a checkpoint load for it keeps resync_wait: the comparison after it says whether it worked)
			EnterCriticalSection(&nw_ent_lock);
			memset(nw_dv_hold, 0, sizeof(nw_dv_hold)); // (a question about the level before the restart or the load: dropped, as a report about it is)
			LeaveCriticalSection(&nw_ent_lock);
			nw_dv_explained = nw_dv_asked = 0;
		}
		nw_dv_holds_run(server_id);
		dv.last_frame = dv.last_time;
		dv.last_time = time;
		const uint8_t *e = base + NW_RING;
		for (int i = 0; i < NW_RING_ENTRIES; i++, e += NW_RING_STRIDE) {
			if (*(const int *)e != time || *(const int *)(e + 4) != server_id)
				continue;
			const uint8_t *data = *(const uint8_t *const *)(e + 0x10);
			if (!data || *(const int *)data != server_id) // the header begins with the serverId: else the layout is not what this reads
				break;
			const int host_hash = *(const int *)(data + 4), ours = *(const int *)(base + NW_HASH);
			const int d = host_hash - ours;
			int what = 0;
			dv.frames++;
			static int frame_log = -1;
			if (frame_log < 0)
				frame_log = cfg("netwatchlog", 0);
			if (frame_log && dv.frames % 20 == 1)
				log_printf("netwatch: frame %d host %08x ours %08x difference %08x", time, (unsigned)host_hash, (unsigned)ours, (unsigned)d);
			if (!dv.have_diff) {
				dv.have_diff = 1, dv.diff = d, dv.steady_since = GetTickCount();
				// (the hash sums every step's additions and is not reset at a level change: a difference here that stays is a step that differed once
				// before, as the last frame of the level before, which one PC ran and the other did not (QA 2026-12-16: the next level's start was the
				// same on both, addition for addition). Only its changes count.)
				log_printf("netwatch: comparing the host's state hash with ours from level time %d on (difference %08x%s)", time, (unsigned)d,
					   d ? ": left from before; only its changes count" : "");
			} else if (d != dv.diff && (what = nw_dv_judge(server_id, time, dv.diff, d, host_hash, ours)) != 0) {
				if (what == 2)
					diverged(time, dv.diff, d, host_hash, ours);
				else
					dv.steady_since = GetTickCount(); // (the host is asked: "they agree again" waits for the verdict)
				dv.diff = d;
			} else {
				dv.diff = d; // (the same, or the reads of a dvar known to differ moved it)
				dv.matched++;
				if (resync_wait && !dv.said && GetTickCount() - dv.steady_since > 3000) { // the checkpoint loaded for it: the hashes agree for 3 s
					InterlockedExchange(&resync_wait, 0);
					log_printf("netwatch: after the checkpoint load the games agree again (level time %d, %llu frames)", time, dv.matched);
					InterlockedExchange(&pending, NOTE_RESYNCED);
					net_send_mod("mw2coop_nw resynced");
				}
				if (dv.said && GetTickCount() - dv.steady_since > 10000) { // the same for 10 s again: together again (a checkpoint restart)
					dv.said = 0;
					InterlockedExchange(&desync_since, 0);
					log_printf("netwatch: the hashes agree again from level time %d on (%llu frames)", time, dv.matched);
					InterlockedExchange(&pending, NOTE_INSYNC);
				}
			}
			break;
		}
	}
	exec_original(server_id, time);
}

// --- silence (net.c and the control thread) ---
void netwatch_partner_packet(void)
{
	InterlockedExchange(&last_packet, (LONG)GetTickCount());
}

// A report about the level before a restart or a load is dropped: the restart brings both games back to one start anyway, and the checkpoint load it would ask for
// came on top of that restart as a second one (2026-11-21, network tour of Roadkill: the client found the games apart in the last frames before the tour's
// restart, its report reached the host 220 ms after that restart, and the host restarted the level again 1.7 s into it and crashed in the entity spawn).
void netwatch_on_desync_packet(int time, int sid, int agreed)
{
	if (switching || (sid && exec_sid && sid != exec_sid)) {
		static DWORD said;
		if (GetTickCount() - said > 5000) // (three copies of each report, and the client repeats it every 15 s)
			log_printf("netwatch: the partner's report of a difference at level time %d is about the level before the restart or load here (%s): left alone", time,
				   switching ? "the next level is not running yet" : "another server id");
		said = GetTickCount();
		return;
	}
	log_printf("netwatch: the partner's PC says the games differ from level time %d on", time);
	nw_dump(time - 100, time - 50, "this PC (the host, told by the client)");
	InterlockedExchange(&partner_agreed, agreed);
	InterlockedExchange(&partner_desync_time, time ? time : 1);
}

// the client: the games differed from the level's or the checkpoint's start, and the two PCs' files of this mission differ
static int early_files(void)
{
	return desync_agreed < EARLY_FRAMES && mapcheck_differs() > 0;
}

// "mw2coop_nw <word> [n]": the host could not bring the games together (fail; files: the two PCs' files of the mission differ; useless: loads do not help), the
// client says they agree again (insync), the partner's files of the mission (map)
void netwatch_on_packet(const char *text)
{
	if (!strncmp(text, "map ", 4)) {
		mapcheck_on_packet(text + 4);
	} else if (!strncmp(text, "files", 5) || !strncmp(text, "useless", 7)) {
		const int files = text[0] == 'f', to = files ? 4 : 5;
		const LONG was = InterlockedExchange(&desync_state, to);
		if (was != to) {
			log_printf("netwatch: the host loads no checkpoint for this: %s", files ? "the two PCs' files of this mission differ" : "the games differ from its start each time");
			if (!(files && early_files())) // (else netwatch_poll has shown it already)
				InterlockedExchange(&pending, files ? NOTE_FILES : NOTE_USELESS);
		}
	} else if (!strncmp(text, "fail", 4)) {
		static DWORD at;
		if (GetTickCount() - at > 5000) // (one a report)
			log_printf("netwatch: the host cannot load a common checkpoint for this");
		at = GetTickCount();
		if (InterlockedExchange(&desync_state, 3) != 3) { // the notice at once (then every 15 s with the report's repeats)
			InterlockedExchange(&pending_secs, desync_since / 1000);
			InterlockedExchange(&pending, NOTE_RESYNCFAIL);
		}
	} else if (!strncmp(text, "resynced", 8)) {
		log_printf("netwatch: the partner's PC says the games agree again after the checkpoint load");
		InterlockedExchange(&partner_insync, 2);
	} else if (!strncmp(text, "insync", 6)) {
		log_printf("netwatch: the partner's PC says the games agree again");
		InterlockedExchange(&partner_insync, 1);
	}
}

// The client: the host's mw2coop_resync came (saves.c): both PCs load the common checkpoint
void netwatch_resync_started(void)
{
	InterlockedExchange(&desync_state, 2);
	InterlockedExchange(&resync_wait, 1);
	InterlockedExchange(&pending_secs, desync_since / 1000);
	InterlockedExchange(&pending, NOTE_RESYNC);
}

static int level_runs(void)
{
	return *(volatile int *)(base + NW_CLS_STATE) >= 6;
}

// The game drops a co-op session when a PC has waited coop_maxServerLoadWaitTime (90 s) for the other one to finish loading the level (the host: 64-bit rva
// 0x22eb41, "COOP_CLIENTDROP"; the client the same at 0x22e98a). A PC whose DirectX 11 / 12 renderer compiles the level's shaders on a first run stays on its
// loading screen until they are made (shadergate.c), so the PC that waits for it, on any renderer and in either build, gets more patience. The dvar has no flags
// and no upper limit; only its int is written here.
#define LOAD_WAIT_MS 240000
static void load_wait_patience(void)
{
	static dvar_t *d;
	if (!d && !(d = game_find_dvar("coop_maxServerLoadWaitTime")))
		return; // (not registered yet)
	if (d->type != DVAR_TYPE_INT || d->current.integer >= LOAD_WAIT_MS)
		return;
	static int logged;
	if (logged++ < 3)
		log_printf("netwatch: coop_maxServerLoadWaitTime %d -> %d ms (a partner whose renderer compiles the level's shaders is waited for)", d->current.integer, LOAD_WAIT_MS);
	d->current.integer = d->latched.integer = LOAD_WAIT_MS;
}

// The host: the client's report that the games went apart at level time pd (control thread).
static int early_count; // how many times the games differed from the start on this map
static int told_kind, told_times;  // the notice this PC's player gets in place of a checkpoint (NOTE_FILES, NOTE_USELESS; 0: none), and how often it was shown
static unsigned told_gen;	   // ... on this level
static DWORD told_at;
static void partner_report(LONG pd, DWORD now)
{
	static char early_map[64];
	static unsigned early_gen;
	static DWORD held_at;
	const LONG agreed = partner_agreed;
	const int early = agreed >= 0 && agreed < EARLY_FRAMES, differs = mapcheck_differs();
	if (early && differs < 0) { // his files of this mission are not known yet: his packet is waited for a moment
		if (!held_at)
			held_at = now ? now : 1;
		if (now - held_at < 4000) {
			InterlockedCompareExchange(&partner_desync_time, pd, 0);
			return;
		}
	}
	held_at = 0;
	char map[64] = "";
	game_dvar_raw("mapname", map, sizeof(map));
	if (strcmp(map, early_map) != 0) {
		lstrcpynA(early_map, map, sizeof(early_map));
		early_count = 0;
	}
	if (early && (!early_count || early_gen != (unsigned)level_gen)) { // (his report comes again every 15 s: counted once a level)
		early_gen = (unsigned)level_gen;
		early_count++;
	}
	int stop = !early ? NOTE_NONE : differs > 0 ? NOTE_FILES : early_count > EARLY_LOADS ? NOTE_USELESS : NOTE_NONE;
	if (!stop) {
		char why[200] = "";
		const int r = saves_resync(pd, why, sizeof(why));
		if (r != 0)
			InterlockedExchange(&pending_secs, pd / 1000);
		if (r > 0)
			InterlockedExchange(&pending, NOTE_RESYNC);
		if (r >= 0)
			return;
		log_printf("netwatch: the games cannot be brought together: %s", why);
		if (differs <= 0) {
			InterlockedExchange(&pending, NOTE_RESYNCFAIL);
			net_send_mod("mw2coop_nw fail");
			return;
		}
		stop = NOTE_FILES;
	}
	log_printf("netwatch: no checkpoint is loaded for this: %s (%ld frames agreed before, time %d on this map)",
		   stop == NOTE_FILES ? "the two PCs' files of this mission differ" : "the games differ from its start each time", (long)agreed, early_count);
	InterlockedExchange(&pending, stop);
	if (told_kind != stop || told_gen != (unsigned)level_gen)
		told_times = 1;
	told_kind = stop, told_gen = (unsigned)level_gen, told_at = now;
	net_send_mod(stop == NOTE_FILES ? "mw2coop_nw files" : "mw2coop_nw useless");
}

// Both PCs tell each other which files of the mission they have (mapcheck.c): from the moment the level loads, often at first
static void send_map(int peer, DWORD now)
{
	static char last[64];
	static DWORD next;
	static int sent;
	char text[160], map[64] = "";
	if (!peer || !mapcheck_packet(text, sizeof(text)))
		return;
	sscanf(text, "mw2coop_nw map %63s", map);
	if (strcmp(map, last) != 0) {
		lstrcpynA(last, map, sizeof(last));
		sent = 0;
	} else if ((int)(now - next) < 0)
		return;
	else if (sent >= 15 && !level_runs())
		return; // (no level runs any more)
	next = now + (++sent < 15 ? 2000 : 30000);
	net_send_mod(text);
}

// Every 250 ms (control.c): decides the notices; the main thread shows them (netnotice_f).
void netwatch_poll(void)
{
	load_wait_patience();
	if (enabled <= 0)
		return;
	static int silent_said, silent_secs;
	static DWORD silent_next;
	const DWORD now = GetTickCount(), pkt = (DWORD)last_packet, ex = (DWORD)last_exec;
	const int peer = net_partner_known();
	// Silence is counted from his last packet, at the earliest from the moment the level is played here: the loading screen and the briefing are passed in silence
	// on both PCs, and the one who skipped the film first was told "no sign of your partner for 78 s" before the first packet after it came (a player's report, 2026-12-11)
	static DWORD played_since;
	const int ui = menus_ui_state(), plays = level_runs() && ui != 3 && ui != 6; // (3: the briefing, 6: the loading screen)
	if (!plays)
		played_since = 0;
	else if (!played_since)
		played_since = now ? now : 1;
	const DWORD quiet = !plays ? 0 : now - pkt < now - played_since ? now - pkt : now - played_since;
	// silence: the level ran here when his packets stopped (this PC executed lockstep frames within 2 s of his last packet), and a level still runs here
	if (peer && pkt && quiet > 3000 && (int)(ex - pkt) > -2000) {
		const int secs = (int)(quiet / 1000);
		if (!silent_said || (int)(now - silent_next) >= 0) {
			if (!silent_said)
				log_printf("netwatch: no packet from the partner for %d s while the level runs", secs);
			silent_said = 1, silent_secs = secs, silent_next = now + 5000;
			InterlockedExchange(&pending_secs, secs);
			InterlockedExchange(&pending, NOTE_SILENT);
		}
	} else if (silent_said && pkt && now - pkt < 1000) {
		log_printf("netwatch: the partner's packets are back after about %d s", silent_secs);
		InterlockedExchange(&pending_secs, silent_secs);
		InterlockedExchange(&pending, NOTE_BACK);
		silent_said = 0;
	} else if (silent_said && !plays)
		silent_said = 0; // (the level ended meanwhile: a load)
	// the host: the client found the games apart: both load the last checkpoint they hold in common (saves.c), or the players are told they cannot
	const LONG pd = InterlockedExchange(&partner_desync_time, 0);
	if (pd)
		partner_report(pd, now);
	const LONG pi = InterlockedExchange(&partner_insync, 0);
	if (pi) {
		InterlockedExchange(&pending, pi == 2 ? NOTE_RESYNCED : NOTE_INSYNC);
		early_count = 0;
		told_kind = NOTE_NONE;
	}
	if (told_kind && (told_gen != (unsigned)level_gen || !peer || !level_runs()))
		told_kind = NOTE_NONE; // (a level later, or the session is over)
	else if (told_kind && now - told_at >= REPEAT_MS(told_times)) { // (the first one can be lost behind the level's briefing)
		told_at = now;
		told_times++;
		InterlockedExchange(&pending, told_kind);
	}
	send_map(peer, now);
	// the client: until the host has answered, the report again every 15 s; when it cannot, the notice again every 15 s (the game's message stays about 5 s)
	static DWORD desync_at;
	static int desync_shown;
	const LONG ds = desync_since, st = desync_state;
	if (st < 4)
		desync_shown = 0;
	if (ds && st != 2 && (!desync_at || now - desync_at >= REPEAT_MS(desync_shown))) {
		desync_at = now ? now : 1;
		desync_shown += st >= 4;
		InterlockedExchange(&pending_secs, ds / 1000);
		InterlockedExchange(&pending, st == 4 || (st == 1 && early_files()) ? NOTE_FILES : st == 5 ? NOTE_USELESS : st == 3 ? NOTE_RESYNCFAIL : NOTE_DESYNC);
		if (st == 1) {
			char text[160];
			if (mapcheck_packet(text, sizeof(text))) // (first: the host loads no checkpoint when the files differ)
				net_send_mod(text);
			nw_ents_send((int)desync_sid, (int)ds); // (again while the frame is kept: the first one may have been lost)
			snprintf(text, sizeof(text), "mw2coop_desync %ld %ld %ld", (long)ds, (long)desync_sid, (long)desync_agreed);
			net_send_mod(text);
		}
	} else if (!ds)
		desync_at = 0;
	if (pending != NOTE_NONE && level_runs())
		game_cbuf_addtext("mw2coop_netnotice\n");
}

// report.c: a line in the game's message window while a level runs (main thread); the log has it either way
void netwatch_say(const char *text)
{
	log_printf("netwatch: say: %s", text);
	if (base && level_runs())
		((void (*)(int, const char *, int))(base + NW_GAME_MESSAGE))(0, text, 0);
}

// --- the notice (console command, main thread) ---
static void notice_f(void)
{
	const LONG kind = InterlockedExchange(&pending, NOTE_NONE);
	if (kind == NOTE_NONE || !level_runs())
		return;
	const int secs = (int)pending_secs;
	const char *name = kind == NOTE_SILENT ? "MW2COOP_NET_SILENT_FMT" : kind == NOTE_BACK ? "MW2COOP_NET_BACK_FMT" : kind == NOTE_DESYNC ? "MW2COOP_NET_DESYNC_FMT" :
			   kind == NOTE_RESYNC ? "MW2COOP_NET_RESYNC_FMT" : kind == NOTE_RESYNCFAIL ? "MW2COOP_NET_RESYNCFAIL_FMT" : kind == NOTE_RESYNCED ? "MW2COOP_NET_RESYNCED" :
			   kind == NOTE_FILES ? "MW2COOP_NET_FILES" : kind == NOTE_USELESS ? "MW2COOP_NET_USELESS" : "MW2COOP_NET_INSYNC";
	const char *fmt = localize_text(name);
	char text[400];
	if (!fmt)
		fmt = name;
	if (kind == NOTE_INSYNC || kind == NOTE_RESYNCED || kind == NOTE_FILES || kind == NOTE_USELESS)
		lstrcpynA(text, fmt, sizeof(text));
	else
		snprintf(text, sizeof(text), fmt, secs);
	((void (*)(int, const char *, int))(base + NW_GAME_MESSAGE))(0, text, 0); // (0: the whole line at once; 0x11, the game's "Game saved", types it out letter by letter)
	const char *more = kind == NOTE_FILES ? localize_text("MW2COOP_NET_FILES2") : kind == NOTE_USELESS ? localize_text("MW2COOP_NET_USELESS2") : NULL;
	if (more)
		((void (*)(int, const char *, int))(base + NW_GAME_MESSAGE))(0, more, 0);
	log_printf("netwatch: shown: %s", name);
}
// QA: mw2coop_netpause <ms> (this PC sends the partner nothing for that long: net.c asks netwatch_send_paused), mw2coop_netqa_desync (64 bits: player 1's
// health changes on this PC only, one of the values the state hash takes: the two games go apart on purpose)
static volatile LONG pause_until;
int netwatch_send_paused(void)
{
	const LONG u = pause_until;
	return u && (LONG)(GetTickCount() - (DWORD)u) < 0;
}
static void netpause_f(void)
{
	const int ms = atoi(game_cmd_argv(1));
	InterlockedExchange(&pause_until, (LONG)(GetTickCount() + (DWORD)(ms > 0 ? ms : 5000)));
	log_printf("netwatch: QA: nothing is sent to the partner for %d ms", ms > 0 ? ms : 5000);
}
// QA: mw2coop_netqa_recvpause <ms>: this PC reads none of the partner's game packets for that long (they are dropped; the game's out-of-band ones still come). A client
// then waits for the host's frames in the engine's loop, which sends the host a packet each time round: the host's frames fill up with them, and the message that
// carries the frames the client has not acknowledged grows past the game's fragment buffer (the owner's session 2026-11-26, after a briefing; src/net.c).
static volatile LONG recv_pause_until;
int netwatch_recv_paused(void)
{
	const LONG u = recv_pause_until;
	return u && (LONG)(GetTickCount() - (DWORD)u) < 0;
}
static void netqa_recvpause_f(void)
{
	const int ms = atoi(game_cmd_argv(1));
	InterlockedExchange(&recv_pause_until, (LONG)(GetTickCount() + (DWORD)(ms > 0 ? ms : 2500)));
	log_printf("netwatch: QA: the partner's game packets are not read for %d ms", ms > 0 ? ms : 2500);
}
static void netqa_desync_f(void)
{
#ifdef _WIN64
	int *health = (int *)(base + XR(0xd9e070) + 0x90); // gentity 0 (player 1), +0x90: the value G_RunFrameForEntity puts in the hash after the number and +0x7e
#else
	int *health = (int *)(base + XR(0xaa76b8) + 0x90); // (32 bits: the gentities at VA 0xea76b8, the same +0x90 the hash takes, VA 0x5bfe5d)
#endif
	log_printf("netwatch: QA: player 1's entity value at +0x90 %d -> %d on this PC only", *health, *health - 3);
	*health -= 3;
}
static void netqa_say_f(void) // QA: mw2coop_netqa_say <flags> <text name>: one of the notices at once, with those flags of CG_GameMessage
{
	const char *t = localize_text(game_cmd_argv(2));
	((void (*)(int, const char *, int))(base + NW_GAME_MESSAGE))(0, t ? t : game_cmd_argv(2), atoi(game_cmd_argv(1)));
}
static cmd_function_t commands[] = {
	{NULL, "mw2coop_netnotice", NULL, NULL, notice_f CMD_NODE_FLAG},
	{NULL, "mw2coop_netpause", NULL, NULL, netpause_f CMD_NODE_FLAG},
	{NULL, "mw2coop_netqa_desync", NULL, NULL, netqa_desync_f CMD_NODE_FLAG},
	{NULL, "mw2coop_netqa_recvpause", NULL, NULL, netqa_recvpause_f CMD_NODE_FLAG},
	{NULL, "mw2coop_netqa_tokreset", NULL, NULL, net_qa_token_reset CMD_NODE_FLAG},
	{NULL, "mw2coop_netqa_say", NULL, NULL, netqa_say_f CMD_NODE_FLAG},
};

#ifdef _WIN64
// Issue 34 (The Gulag's fly-in went apart in every network run of the 64-bit game, at level time 42950; found 2026-12-06): the engine's turret code hands its
// fire state angles it never wrote. The turret's aim at a point (rva 0x1b4670: the entity, the point, out: the world position of tag_aim_animated and the angles
// to the point) writes the angles only when it succeeds (the tag is there, the point is in range and in the turret's arcs); so does the check whether it can aim at a
// target (rva 0x1b47c0, the angles its 6th argument; only a missing tag leaves them unwritten). The aim at a manual target that is not a sentient (rva 0x1b4190)
// gives the first its own stack slot and the check of rva 0x1b42d0 gives the second its caller's buffer, and on failure both still pass the angles to the fire
// state (rva 0x1b7ce0), which from the idle state starts the spin-up when the gun (+0x58, +0x5c) is within 5 degrees of them in pitch and in yaw. The slot held
// the address of the turret's info from an earlier call, an address in the exe's data, which Windows loads at another place in each 64-bit process; so the same
// turret began to fire in one game and not in the other. QA 2026-12-06 (the scenario rngprobe, these calls logged in the frames 42000..43000): a helicopter's two
// turrets aimed at a point about 11700 units away, the aim failed alike on both PCs, the angles passed on were 26560.8 / 0.0 on the host (no fire) and
// 1.1e-18 / 0.0 on the client (fire); the client's _mgturret::burst_fire_unmanned took two random numbers more, and from then on the drones' random waits
// differed. These two calls get the angles filled in before they run: the gun's own angles turned by 180 degrees, so a failed aim never counts as on target
// (the callers clear the turret's on-target flag, +0x4 bit 0x20, on that path too), the same on both PCs and in every game. A call that succeeds writes its
// own angles over them. [native] turretfix=0 leaves the engine as it is. (32 bits: the exe always loads at the same address; not changed.)
static uint8_t (*tfix_aim_orig)(uint8_t *, const float *, float *, float *);
static uint8_t (*tfix_can_orig)(uint8_t *, void *, void *, void *, float *, float *);
static void tfix_fill(const uint8_t *ent, float *ang)
{
	const float *gun = (const float *)(ent + 0x58);
	ang[0] = gun[0] + 180.0f;
	ang[1] = gun[1] + 180.0f;
}
static uint8_t tfix_aim(uint8_t *ent, const float *point, float *tag, float *ang)
{
	tfix_fill(ent, ang);
	return tfix_aim_orig(ent, point, tag, ang);
}
static uint8_t tfix_can(uint8_t *ent, void *target, void *a3, void *a4, float *tag, float *ang)
{
	tfix_fill(ent, ang);
	return tfix_can_orig(ent, target, a3, a4, tag, ang);
}
static int tfix_site(uint32_t site_rva, uint32_t callee_rva, void *replacement, void **original)
{
	uint8_t *site = base + XR(site_rva);
	return site[0] == 0xe8 && site + 5 + *(const int32_t *)(site + 1) == base + XR(callee_rva) && hook_call(site, replacement, original);
}
static void nw_turret_fix_install(void)
{
	if (!cfg("turretfix", 1)) {
		log_printf("netwatch: [native] turretfix=0: a turret's failed aim hands its fire state the angles left on the stack, as in the game (issue 34)");
		return;
	}
	const int a = tfix_site(0x1b41ff, 0x1b4670, (void *)tfix_aim, (void **)&tfix_aim_orig); // in 0x1b4190: call the aim at a point
	const int c = tfix_site(0x1b4325, 0x1b47c0, (void *)tfix_can, (void **)&tfix_can_orig); // in 0x1b42d0: call the check whether it can aim
	log_printf("netwatch: a turret's failed aim counts as off target, the same on both PCs (issue 34): manual target %s, target check %s", a ? "fixed" : "NOT fixed (bytes differ)",
		   c ? "fixed" : "NOT fixed (bytes differ)");
}
#else
static void nw_turret_fix_install(void)
{
}
#endif

void netwatch_install(void)
{
	if (enabled >= 0)
		return;
	base = (uint8_t *)GetModuleHandleA(NULL);
	enabled = cfg("netwatch", 1) != 0;
	if (enabled)
		for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++)
			game_add_command(&commands[i]);
	nw_turret_fix_install(); // (the watch on or off)
	// (hooked with the watch off too: the hook also makes the partner wait for the host's frame, wait_for_frame)
	if (!hook_function(base + NW_EXEC, exec_bytes, sizeof(exec_bytes), (void *)exec_hook, (void **)&exec_original)) {
		log_printf("netwatch: the lockstep frame executor is not as expected: no divergence check (the silence check stays), no wait for the host's frame");
		return;
	}
	if (!enabled) {
		log_printf("netwatch: off ([native] netwatch=0); the partner still waits for the host's frame after a load");
		return;
	}
	log_printf("netwatch: the partner's silence (3 s) and the games' divergence (the host's state hash in each frame) are watched");
	InitializeCriticalSection(&nw_ent_lock);
	nw_ent_ready = NW_GENTS_OK() && NW_NUM_ENTS_OK() && !GetEnvironmentVariableA("MW2COOP_QA_NOENTREC", NULL, 0);
	nw_seed_ok = NW_SEED_OK();
	log_printf("netwatch: the hash's entity values of the last %d frames are %s", NW_ENT_TICKS,
		   nw_ent_ready ? "kept: a divergence names the entities that differ" : "not kept (the entity table was not found, or QA switched it off)");
	nw_rec_install();
	nw_turret_hooks_install();
}

// saves.c: a fast_restart or a map command runs here (any session): until the first frame of the level after it, a report of a difference is about the level before
void netwatch_level_switch(void)
{
	InterlockedExchange(&switch_sid, exec_sid);
	InterlockedExchange(&switch_time, nw_cur_time);
	InterlockedExchange(&switching, 1);
	InterlockedIncrement(&level_gen);
}
unsigned netwatch_level_gen(void)
{
	return (unsigned)level_gen;
}

int netwatch_this_pc_hosts(void)
{
	return base && base[NW_IS_HOST];
}
