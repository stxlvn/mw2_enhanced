// Guards against crashes seen in the field (64-bit game): the game's own code trusts a pointer the mod cannot always make true.
//
// Weapon definition of a predicted entity (rva 0x9ea20, the cgame's per local client entity switch; its case for entity type 2 at 0x9eaff): the weapon index
// (word at +0x164, modulo 200) goes through the table of weapon definition pointers (rva 0x3ee320, the function at 0x85850) and the entity is drawn from
// def->slots[(index / 200) & 0xff] (+0x2e0). v0.6.0 report (player 2 picks a weapon up, the change of weapon goes on): the table held a pointer that was not a
// definition (an unaligned heap address), the read of def+0x2e0 faulted at rva 0x9eb2b. The lookup at the call site 0x9eb1c is wrapped: a result whose slot
// array cannot be read is replaced by an empty definition (its slots are all null: the entity is skipped, as the game does for a weapon without a model), and the
// index is logged, which is what is still missing to find out how the table got that value.
//
// View weapon sway (rva 0x27f9e0, the cgame's per frame view/weapon offset calculation): it takes the weapon definition of the player's current weapon from the
// table at rva 0x1b761f0 (32 entries, the function at 0x2805b0; entry 0 and the entries of weapons the level did not load stay null) and reads its sway fields (+0x1a0..0x1c0)
// at once. Spec Ops snowmobile races (so_snowrace1/2_cliffhanger, Vlad, split screen, right after the load): the player's weapon is none or its index is outside the table,
// the result is null or wild and the read faulted at rva 0x27ff89. The call at 0x27fa7e is wrapped: a result that is not readable becomes an all-zero definition (no sway).
//
// Removed entities (rva 0xb06a0, the cgame's loop over the local client's entities that are being removed, stride 0x1a8): for each one without a pointer at +0x20 the
// loop fetches the entity's DObj (0x1fece0, handle word at +0x13e), sets its flag (0x299ee0), traces from it, spawns the effect and frees it (0x92c00). Split screen: both
// contexts run as local client 0 and share the DObj table, so when both contexts remove the same entity the second finds no DObj, and the flag write faulted at 0x299ee0
// (read of 0xf; Vlad, Cliffhanger, the moment the ice axes are handed out, GSC thread _gameskill::playerhealthregen). The fetch's result is tested: without a DObj the entity is
// skipped (the first context already did the work).
//
// A weapon swapped for one on the floor (rva 0x16fa70, the item pickup called from 0x170094): with both weapon slots full the weapon in the player's hands is dropped
// (0x16f010) and the one on the floor taken. The drop raises a fatal error when the dropped weapon has no world model ("No world model loaded for entity %i with item
// index %i, weap index %i, model %i (%s)", 0x16f26b), and the 64-bit game's flare has none: Whiskey Hotel, with the flare in his hands the player swapped it for a rifle on
// the floor and the game dropped to the main menu (a video review of the 64-bit game, 2026-12-18; reproduced, QA flareswap). The 32-bit game keeps the flare in his hands
// (the same test, no swap). The pickup is wrapped: when the weapon the swap would drop has no world model, nothing is picked up, as in the 32-bit game. Each PC's game
// runs the same check on the same state, so a network game stays in step; it is a fix of the game, not of the co-op, and is on in every session.
// The swap's hint comes from the server's cursor hints (rva 0x1ac1b0, the weapon item case at 0x1ac3f9): a weapon in the hands that is not a primary (inventory type
// at def+0x60 not 0 or 3) gives no hint once two primaries are carried. The 32-bit game's flare is not a primary, so it shows no hint there and no swap; the 64-bit
// flare is a primary without a world model. At 0x1ac46e the inventory type read for the hint goes through held_inventory(), which calls such a weapon an item.
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "game.h"
#include "guards.h"
#include "hook.h"
#include "settings.h"
#include "log.h"

static volatile LONG cache_generation;

#ifdef _WIN64
static uint8_t *base;
static void *(*wdef_original)(uint64_t);
static struct {
	uint8_t pad[0x2e0];
	void *slots;
} wdef_empty;
static void *wdef_empty_slots[256];

// The two checks below run for every entity of every frame (a big fight: thousands of calls a frame), and a VirtualQuery each cost a third of the frame time there (Invasion's diner:
// 53 and 102 fps with the guards, 144 without). The answer of a query is the whole region (base, size), so the regions found are kept for a millisecond per thread: a pointer inside one
// needs no query. A region that goes away is noticed within that millisecond (the level's teardown is the case these guards are for, and it takes longer).
#define READABLE_SPANS 4
static _Thread_local struct {
	uintptr_t lo[READABLE_SPANS], hi[READABLE_SPANS];
	int n, next;
	LONGLONG stamp;
} spans;
static LONGLONG qpc_ms;

static LONGLONG readable_now(void)
{
	if (!qpc_ms) {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		qpc_ms = f.QuadPart / 1000 ? f.QuadPart / 1000 : 1;
	}
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return now.QuadPart;
}

static int readable_at(const void *p, size_t n, LONGLONG now)
{
	if (now - spans.stamp > qpc_ms) {
		spans.n = 0;
		spans.stamp = now;
	}
	uintptr_t from = (uintptr_t)p, to = from + n;
	for (int i = 0; i < spans.n; i++)
		if (from >= spans.lo[i] && to <= spans.hi[i])
			return 1;
	const uint8_t *at = p;
	size_t left = n;
	while (left) {
		MEMORY_BASIC_INFORMATION mbi;
		if (!VirtualQuery(at, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
			return 0;
		size_t room = (size_t)((const uint8_t *)mbi.BaseAddress + mbi.RegionSize - at);
		if (room >= left) {
			if (at == (const uint8_t *)p) { // the whole range in one region: kept
				int slot = spans.n < READABLE_SPANS ? spans.n++ : (spans.next++ % READABLE_SPANS);
				spans.lo[slot] = (uintptr_t)mbi.BaseAddress;
				spans.hi[slot] = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
			}
			return 1;
		}
		at += room;
		left -= room;
	}
	return 1;
}

static int readable(const void *p, size_t n)
{
	return readable_at(p, n, readable_now());
}

// Weapon definitions and their slot arrays are zone assets. Their memory-region mapping stays valid for
// the lifetime of the loaded zones; zones.c advances cache_generation before a level-zone rebuild or
// vid_restart. Unlike the renderer owner check below, this per-entity path therefore needs no clock read
// or 1 ms expiry on every weapon lookup. A cache miss still goes through VirtualQuery before any read.
#define ZONE_READABLE_SPANS 8
static _Thread_local struct {
	uintptr_t lo[ZONE_READABLE_SPANS], hi[ZONE_READABLE_SPANS];
	int n, next;
	uintptr_t last_lo, last_hi;
	LONG generation;
} zone_spans;
static void zone_spans_refresh(void)
{
	LONG generation = __atomic_load_n(&cache_generation, __ATOMIC_RELAXED);
	if (zone_spans.generation != generation) {
		zone_spans.generation = generation;
		zone_spans.n = 0;
		zone_spans.next = 0;
		zone_spans.last_lo = zone_spans.last_hi = 0;
	}
}
static int zone_readable(const void *p, size_t n)
{
	uintptr_t from = (uintptr_t)p, to = from + n;
	if (from >= zone_spans.last_lo && to <= zone_spans.last_hi)
		return 1;
	for (int i = 0; i < zone_spans.n; i++)
		if (from >= zone_spans.lo[i] && to <= zone_spans.hi[i]) {
			zone_spans.last_lo = zone_spans.lo[i];
			zone_spans.last_hi = zone_spans.hi[i];
			return 1;
		}
	const uint8_t *at = p;
	size_t left = n;
	while (left) {
		MEMORY_BASIC_INFORMATION mbi;
		if (!VirtualQuery(at, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
			return 0;
		size_t room = (size_t)((const uint8_t *)mbi.BaseAddress + mbi.RegionSize - at);
		if (room >= left) {
			if (at == (const uint8_t *)p) {
				int slot = zone_spans.n < ZONE_READABLE_SPANS ? zone_spans.n++ : (zone_spans.next++ % ZONE_READABLE_SPANS);
				zone_spans.lo[slot] = (uintptr_t)mbi.BaseAddress;
				zone_spans.hi[slot] = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
				zone_spans.last_lo = zone_spans.lo[slot];
				zone_spans.last_hi = zone_spans.hi[slot];
			}
			return 1;
		}
		at += room;
		left -= room;
	}
	return 1;
}

static void *wdef_hook(uint64_t index)
{
	void *def = wdef_original(index);
	if (def) {
		zone_spans_refresh();
		// This lookup runs on entity draws. The zone-generation cache avoids a QPC sample and two
		// 1 ms expiry checks per entity; level-zone reload / vid_restart invalidates it explicitly.
		if (zone_readable((const uint8_t *)def + 0x2e0, 8)) { // (zone memory is 4-byte aligned: no alignment test)
			void *slots = *(void **)((const uint8_t *)def + 0x2e0);
			if (slots && zone_readable(slots, sizeof(wdef_empty_slots)))
				return def;
		}
	}
	static LONG logged;
	if (InterlockedIncrement(&logged) <= 8)
		log_printf("guards: the weapon definition of index %llu is %p, not a definition: the entity is skipped", (unsigned long long)index, def);
	wdef_empty.slots = wdef_empty_slots;
	return &wdef_empty;
}

static void (*sway_view_original)(uint64_t, const uint8_t *, float *, float *);
static void sway_view_hook(uint64_t a, const uint8_t *b, float *c, float *d)
{
	// The per client state of the vehicle camera (vehCam, rva 0x1b761a8, stride 0x38) has one entry, for local client 0; right after it are a dvar pointer (0x1b761e0) and the vehicle
	// definition table (0x1b761f0). b is the cgame struct (rva 0x40caa0) and b + 4 its local client number (the engine audit of 2026-11-17 corrected this note): context 1's is 1, so
	// player 2 of a split screen would read and write past the table. It is run as client 0: entry 0 is each context's own (native.c swaps it, RANGE_RIDE).
	const int cn = *(const int *)(b + 4);
	if (cn != 0) {
		static LONG logged;
		if (InterlockedIncrement(&logged) <= 3)
			log_printf("guards: the view sway of client %d runs as client 0 (the state table has one entry)", cn);
		int *slot = (int *)(b + 4);
		*slot = 0;
		sway_view_original(a, b, c, d);
		*slot = cn;
		return;
	}
	sway_view_original(a, b, c, d);
}
static void *(*sway_wdef_original)(const uint8_t *);
static uint8_t sway_empty_def[0x800];
static void *sway_wdef_hook(const uint8_t *weapon_state)
{
	const int index = *(const int *)(weapon_state + 4);
	void *def = index >= 0 && index < 32 ? sway_wdef_original(weapon_state) : NULL;
	zone_spans_refresh();
	if (def && zone_readable(def, 0x400))
		return def;
	static LONG logged;
	if (InterlockedIncrement(&logged) <= 8)
		log_printf("guards: the view sway's weapon definition for weapon index %d is %p, not a definition: no sway", index, def);
	return sway_empty_def;
}
#endif

// Invalidate the renderer-table fast path before level-zone teardown / rebuild. The counter is
// shared across builds; only the official x64 client has the entity-table cache that reads it.
void guards_invalidate_caches(void)
{
	InterlockedIncrement(&cache_generation);
}

// Keep the hardware-gamma setting applied while the renderer and its dvars come up.
static DWORD WINAPI hwgamma_thread(LPVOID unused)
{
	(void)unused;
	if (!settings_hwgamma()) { // [display] hwgamma=0: the hardware gamma ramp of exclusive full screen is ignored (r_ignorehwgamma), as the windowed modes have none
		for (int tries = 0; tries < 40; tries++) {
			dvar_t *g = game_find_dvar("r_ignorehwgamma");
			if (g) {
				g->current.enabled = 1;
				g->modified = 1;
				log_printf("guards: r_ignorehwgamma set (hwgamma=0)");
				break;
			}
			Sleep(500);
		}
	}
	return 0;
}

#ifdef _WIN64
// rva 0x2a70: (index & 0xffffffff) * 0x3c + *(*(base + 0x4115920) + 0x168), the table of 0x3c-byte entries that the entity code (0x9ed44: the case of the per-client entity switch that
// adds a weapon / model effect) takes one from. The renderer owner (`g`) and its table pointer are stable between level-zone loads; the global becomes zero when renderer device data
// is gone (the level shut down while the client frame was still adding entities: v0.6.0 crash at iw4sp.exe+0x2a7d, read of 0x168). Cache the table for that lifetime instead of calling
// QueryPerformanceCounter and scanning the readable spans for every entity. Invalidate before a new zone load and vid_restart; a null owner still immediately returns the empty entry.
// A zero entry makes the caller (0x2a90: "if (entry->count == 0) return") do nothing.
static uint8_t empty_entry[0x40];
static _Thread_local LONG table_cache_generation;
static _Thread_local uint8_t *table_cache_owner;
static _Thread_local uint8_t *table_cache;
static intptr_t table_entry_guarded(uint64_t index)
{
	LONG generation = __atomic_load_n(&cache_generation, __ATOMIC_RELAXED);
	if (table_cache_generation != generation) {
		table_cache_generation = generation;
		table_cache_owner = NULL;
		table_cache = NULL;
	}
	uint8_t *g = *(uint8_t **)(base + XR(0x4115920));
	if (!g) {
		if (table_cache_owner) // the renderer's device data is gone (the level shut down): every thread's cached zone regions go with it, not only this thread's table
			InterlockedIncrement(&cache_generation);
		table_cache_owner = NULL;
		table_cache = NULL;
		return (intptr_t)empty_entry;
	}
	if (g != table_cache_owner || !table_cache) {
		table_cache_owner = g;
		table_cache = readable(g + 0x168, 8) ? *(uint8_t **)(g + 0x168) : NULL;
	}
	if (!table_cache)
		return (intptr_t)empty_entry;
	return (intptr_t)(table_cache + (index & 0xffffffffu) * 0x3c);
}
static const uint8_t table_entry_bytes[21] = {0x8b, 0xc1, 0x48, 0x8b, 0x0d, 0xa7, 0x2e, 0x11, 0x04, 0x48, 0x6b, 0xc0, 0x3c, 0x48, 0x03, 0x81, 0x68, 0x01, 0x00, 0x00, 0xc3};
#endif

#ifdef _WIN64
// The same list unlink in the 64-bit game (rva 0x1cb9f0; the node is in rcx, the pointer to the previous link at +0x10, the faulting write at 0x1cba87 `mov [rax], rcx`): a Favela
// test with several failures in a row crashed there three seconds into a restart (thread other than the script's, GSC position maps/_gameskill::playerhealthregen). See the
// iw4x-sp note below; [native] unlinkguard=0 switches it off.
static void (*unlink64_original)(void *);
static void unlink64_guarded(void *node)
{
	if (node && !*(void **)((uint8_t *)node + 0x10)) {
		static LONG seen;
		if (InterlockedIncrement(&seen) < 6)
			log_printf("guards: a list node %p that is not in a list was left alone", node);
		return;
	}
	unlink64_original(node);
}
#endif
#ifndef _WIN64
// 32-bit: the view of a player who rides a vehicle (VA 0x4cbb00, cdecl (local client, cgame struct, ...); the 64-bit build's 0x27f9e0, sway_view_hook above). Its state is a table by
// the cgame struct's local client number (+4) at VA 0x1b99808 with room for client 0 only, and the vehicles' client blocks follow it (VA 0x1b99848). Context 1's number is 1: player 2's
// view state went into vehicle slot 0's block, whose definition index became a float, and the next vehicle update faulted (Cliffhanger's snowmobiles the moment the split began,
// official 32-bit and iw4x-sp, 2026-11-21: write caught with !watchw at rva 0xcc174). It runs as client 0; each context keeps its own entry 0 (native.c, RANGE_RIDE).
static void (*ride_view32_original)(int, uint8_t *, void *, void *);
static void ride_view32_hook(int lc, uint8_t *cg, void *a, void *b)
{
	const int cn = *(const int *)(cg + 4);
	if (cn != 0) {
		static LONG logged;
		if (InterlockedIncrement(&logged) <= 3)
			log_printf("guards: the rider view of client %d runs as client 0 (the state table has one entry)", cn);
		*(int *)(cg + 4) = 0;
		ride_view32_original(lc, cg, a, b);
		*(int *)(cg + 4) = cn;
		return;
	}
	ride_view32_original(lc, cg, a, b);
}
#endif
#ifndef _WIN64
// The official 32-bit game (rva 0xfb410): `const char *lookup(int index)` reads the first word of the entry that a table of pointers (absolute address in the instruction at +7) holds for the
// index. The level load's client setup (rva 0x1c5ba7: the index is a word of the client state at +0xacbc, the result goes into a format call) called it for an entry that does not exist
// yet / any more, and the read of the entry faulted at 0xfb41b (null): two of four 32-bit runs of the mission-hop bot scenario (Trainer, Roadkill, Cliffhanger) crashed there or at
// the next load. An entry that is missing gives the empty string the caller uses for index 0.
static const void *const *name_table;
static const char *name_lookup_guarded(int index)
{
	const char *const *entry = (const char *const *)name_table[index];
	if (entry)
		return *entry;
	static LONG seen;
	if (InterlockedIncrement(&seen) < 6)
		log_printf("guards: the entry %d of the name table is missing, an empty text is used", index);
	return "";
}
#endif
#ifndef _WIN64
// The iw4x-sp client (1.0.159 image, rva 0xb2700): the game's unlink of a node from a doubly linked list (next at +4, the pointer to the previous link at +8; called by the function
// at 0xc6e10 that moves an object between two lists under critical section 0x17). A node whose back pointer is null has been unlinked already: the write through it
// (rva 0xb276f, `mov [edx], eax`) faulted, three seconds after "mission failed" when the level was torn down for the restart (a test with several failures in a row, the thread
// that runs the animation scripts, `animscripts/run::updatemoveanimweights`). Such a node is left alone. [native] unlinkguard=0 switches it off.
static void (*unlink_original)(void *);
static void unlink_guarded(void *node)
{
	if (node && !*(void **)((uint8_t *)node + 8)) {
		static LONG seen;
		if (InterlockedIncrement(&seen) < 6)
			log_printf("guards: a list node %p that is not in a list was left alone", node);
		return;
	}
	unlink_original(node);
}
#endif

// The text of the objective pointers ("Follow", "Protect" over a squadmate or a place) and the names over other players are big next to the rest of the HUD (owner, 2026-11-04):
// their font sizes (dvars objectiveFontSize for the labels: [display] hudtextscale percent, default 50; friendlyNameFontSize and its split screen twin for the names: nametagscale,
// default 70) are brought to that part of the game's own, whenever the dvar holds the game's default: a size the player or his config set (different from the default the first time it is seen) is left alone. The game registers these
// dvars again when a level's cgame starts, which puts the default back (a first version that scaled once at the start showed the full-size text in the level: the "2.0m" over the
// weapon table of the Trainer), so the dvars are looked at twice a second for as long as the game runs.
static DWORD WINAPI hud_text_thread(LPVOID unused)
{
	(void)unused;
	// coopNameFontSize / coopNameFontSizeSplitscreen are the names over the other local or co-op player ("Alpha", "Bravo": the loop at rva 0x93ac0 reads coopNameFontSize); only the
	// popup friendly name ("Sgt. Foley") has the friendlyName* pair. The coop pair was never scaled, so in the split screen (whose placement is now 1.5 times bigger, hudsplitscale) the
	// names were the biggest text on the screen: they take [display] nametagscale too (2026-11-16, owner's screenshots).
	static const char *const names[] = {"objectiveFontSize", "friendlyNameFontSize", "friendlyNameFontSizeSplitscreen", "coopNameFontSize", "coopNameFontSizeSplitscreen"};
	// (the percents are read in every round: the options page, enhopts.c, changes them while the game runs)
	int own[5] = {0, 0, 0, 0, 0}; // the first value seen was not the default: the player's own, left alone
	float applied[5] = {0, 0, 0, 0, 0}; // the value this thread wrote last
	int seen[5] = {0, 0, 0, 0, 0};
	int logged = 0;
	for (;;) {
		for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
			int pct = i == 0 ? settings_hudtextscale() : settings_nametagscale();
			if (own[i])
				continue;
			dvar_t *d = game_find_dvar(names[i]);
			if (!d || d->type != DVAR_TYPE_FLOAT || d->reset.value <= 0.0f)
				continue;
			if (!seen[i]) {
				seen[i] = 1;
				if (d->current.value != d->reset.value) {
					own[i] = 1;
					log_printf("guards: %s is %.3f, not the game's %.3f: left alone", names[i], (double)d->current.value, (double)d->reset.value);
					continue;
				}
			}
			const float want = d->reset.value * (float)pct / 100.0f;
			if (d->current.value == want || (d->current.value != d->reset.value && d->current.value != applied[i]))
				continue; // already there, or a value neither the game nor this thread put there
			d->current.value = want;
			applied[i] = want;
			d->modified = 1;
			if (logged++ < 12)
				log_printf("guards: %s %.3f -> %.3f (%d percent)", names[i], (double)d->reset.value, (double)d->current.value, pct);
		}
		Sleep(500);
	}
	return 0;
}

#ifdef _WIN64
static void (*dobj_flag_original)(void *, int);
static void dobj_flag_guarded(void *dobj, int on)
{
	if (dobj)
		dobj_flag_original(dobj, on);
}
#endif

#ifdef _WIN64
typedef int (*pickup_t)(uint8_t *item, uint8_t *ent, int weapon, uint8_t flag, void **dropped);
static pickup_t pickup_original;
static void *(*pickup_wdef)(uint64_t);			// 0x85850: the weapon definition of an index
static uint8_t (*pickup_full)(const uint8_t *ps);	// 0x86990: the player's weapon slots are full (the pickup is a swap)
static int (*pickup_has)(const uint8_t *ps, int weapon); // 0x74230
static uint8_t (*pickup_model)(const uint8_t *ps, int weapon); // 0x86620: the model index the player's weapon is drawn with
static volatile LONG pickup_refused, pickup_hints;

static int pickup_hook(uint8_t *item, uint8_t *ent, int weapon, uint8_t flag, void **dropped)
{
	// The checks of 0x16fa70 that lead to the drop of the weapon in the player's hands (0x16fad2..0x16fb9d), then the drop's own model test (0x16f22c)
	const uint8_t *ps = *(uint8_t *const *)(ent + 0x108);
	if (ps && *(const int *)((const uint8_t *)pickup_wdef((uint64_t)weapon) + 0x60) == 0 && pickup_full(ps)) {
		int held = *(const int *)(ps + 0x2b4);
		if (held && *(const int *)((const uint8_t *)pickup_wdef((uint64_t)held) + 0x60) == 3) // (an alternate mode: the weapon it belongs to)
			held = *(const int *)(ps + 0x2b8);
		const uint8_t *def = held ? (const uint8_t *)pickup_wdef((uint64_t)held) : NULL;
		if (def && *(const int *)(def + 0x60) == 0 && pickup_has(ps, held)) {
			void *const *models = *(void *const *const *)(def + 0x2e0);
			if (!models || !models[pickup_model(ps, held)]) {
				if (InterlockedIncrement(&pickup_refused) <= 5)
					log_printf("guards: weapon %d in the hands has no world model: not swapped for weapon %d on the floor (the game would drop to the menu)", held, weapon);
				return 0;
			}
		}
	}
	return pickup_original(item, ent, weapon, flag, dropped);
}

// The inventory type of the weapon in the hands, for the cursor hint of a weapon on the floor (0x1ac476): a primary without a world model counts as an item
static int held_inventory(const uint8_t *ps, const uint8_t *def)
{
	int type = *(const int *)(def + 0x60);
	if (type == 0) {
		int held = *(const int *)(ps + 0x2b4);
		void *const *models = *(void *const *const *)(def + 0x2e0);
		if (held && (!models || !models[pickup_model(ps, held)])) {
			if (InterlockedIncrement(&pickup_hints) <= 3)
				log_printf("guards: weapon %d in the hands has no world model: no swap hint", held);
			return 2;
		}
	}
	return type;
}
#endif

void guards_install(void)
{
	CreateThread(NULL, 0, hud_text_thread, NULL, 0, NULL);
#ifdef _WIN64
	CreateThread(NULL, 0, hwgamma_thread, NULL, 0, NULL);
	base = (uint8_t *)GetModuleHandleA(NULL);
	if (!settings_hotguards()) {
		log_printf("guards: [native] hotguards=0: the entity table and weapon definition lookups are not guarded");
	} else if (!addr_resolved(0x4115920)) { // the renderer's device data pointer the guard reads: unresolved it reads as NULL and the guard would hand out empty entries for every lookup
		log_printf("guards: the entity table guard needs the renderer's device pointer (reference rva 0x4115920), which was not found in this build: not installed");
	} else if (!memcmp(base + XR(0x2a70), table_entry_bytes, sizeof(table_entry_bytes))) {
		hook_jump(base + XR(0x2a70), sizeof(table_entry_bytes), (const void *)table_entry_guarded, 0xcc);
		log_printf("guards: the entity table lookup at 0x2a70 is guarded");
	} else
		log_printf("guards: the entity table lookup at 0x2a70 is not as expected, not guarded");
	if (settings_unlinkguard()) {
		static const uint8_t unlink_bytes[15] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20}; // mov [rsp+8], rbx; mov [rsp+0x10], rsi; push rdi; sub rsp, 0x20
		log_printf("guards: the list unlink at rva 0x1cb9f0 %s", hook_function(base + XR(0x1cb9f0), unlink_bytes, sizeof(unlink_bytes), (void *)unlink64_guarded, (void **)&unlink64_original) ? "is guarded" : "is not as expected, not guarded");
	}
	{
		uint8_t *site = base + XR(0x170094); // call 0x14016fa70 (the item pickup)
		if (site[0] != 0xe8 || site + 5 + *(int32_t *)(site + 1) != base + XR(0x16fa70)) {
			log_printf("guards: the weapon swap at 0x170094 is not as expected, not guarded");
		} else {
			pickup_wdef = (void *(*)(uint64_t))(base + XR(0x85850));
			pickup_full = (uint8_t (*)(const uint8_t *))(base + XR(0x86990));
			pickup_has = (int (*)(const uint8_t *, int))(base + XR(0x74230));
			pickup_model = (uint8_t (*)(const uint8_t *, int))(base + XR(0x86620));
			log_printf("guards: the weapon swap at 0x170094 %s", hook_call(site, (void *)pickup_hook, (void **)&pickup_original) ? "keeps a weapon without a world model in the hands" : "is NOT guarded (no hook page)");
			// at 0x1ac46e: mov rax,[rsp+0x8088] (the held weapon's definition); mov eax,[rax+0x60]; test eax,eax; jz 0x1ac494 (15 bytes; [rsp+0x8080] = the client)
			static const uint8_t hint_bytes[15] = {0x48, 0x8b, 0x84, 0x24, 0x88, 0x80, 0x00, 0x00, 0x8b, 0x40, 0x60, 0x85, 0xc0, 0x74, 0x17};
			uint8_t *hint = base + XR(0x1ac46e);
			if (memcmp(hint, hint_bytes, sizeof(hint_bytes))) {
				log_printf("guards: the swap hint at 0x1ac46e is not as expected, not changed");
			} else {
				uint8_t code[80] = {0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,      // 0: push rcx, rdx, r8, r9, r10, r11 (48 bytes: rsp stays aligned)
						    0x48, 0x8b, 0x8c, 0x24, 0xb0, 0x80, 0x00, 0x00,              // 10: mov rcx,[rsp+0x80b0] (the client)
						    0x48, 0x8b, 0x94, 0x24, 0xb8, 0x80, 0x00, 0x00,              // 18: mov rdx,[rsp+0x80b8] (the held weapon's definition)
						    0x48, 0x83, 0xec, 0x20,                                      // 26: sub rsp,0x20
						    0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xd0,              // 30: mov rax, held_inventory (at 32); call rax
						    0x48, 0x83, 0xc4, 0x20,                                      // 42: add rsp,0x20
						    0x41, 0x5b, 0x41, 0x5a, 0x41, 0x59, 0x41, 0x58, 0x5a, 0x59,  // 46: pop r11, r10, r9, r8, rdx, rcx
						    0x85, 0xc0, 0x75, 0x0e,                                      // 56: test eax,eax; jnz other (+14)
						    0xff, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,              // 60: jmp [rip]: 0x1ac494 (at 66)
						    0xff, 0x25, 0, 0, 0, 0};                                     // 74 other: jmp [rip]: 0x1ac47d (the 8 bytes follow at 80)
				uint8_t full[88];
				uint64_t fn = (uint64_t)(uintptr_t)held_inventory, hinted = (uint64_t)(uintptr_t)(base + XR(0x1ac494)), other = (uint64_t)(uintptr_t)(hint + 15);
				memcpy(code + 32, &fn, 8);
				memcpy(code + 66, &hinted, 8);
				memcpy(full, code, 80);
				memcpy(full + 80, &other, 8);
				uint8_t *cave = hook_code(full, sizeof(full));
				if (cave) {
					hook_jump(hint, sizeof(hint_bytes), cave, 0x90);
					log_printf("guards: the swap hint at 0x1ac46e counts a weapon without a world model as an item (no swap hint)");
				} else
					log_printf("guards: the swap hint at 0x1ac46e NOT changed (no hook page)");
			}
		}
	}
	if (!settings_hotguards())
		return;
	{
		// at 0xb0715: mov dl,1; mov rcx,rax; mov r14,rax; call 0x299ee0; movss xmm0,[rdi-8] (18 bytes), rax = the DObj just fetched
		static const uint8_t removal_bytes[18] = {0xb2, 0x01, 0x48, 0x8b, 0xc8, 0x4c, 0x8b, 0xf0, 0xe8, 0xbe, 0x97, 0x1e, 0x00, 0xf3, 0x0f, 0x10, 0x47, 0xf8};
		if (memcmp(base + XR(0xb0715), removal_bytes, sizeof(removal_bytes))) {
			log_printf("guards: the removed entity loop at 0xb0715 is not as expected, not guarded");
		} else {
			uint8_t code[58] = {0x48, 0x85, 0xc0, 0x75, 0x0e,                           // 0: test rax, rax; jnz run
					    0xff, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,         // 5: jmp [rip+0], the address at 11: the loop's next entity (0xb07f6)
					    0xb2, 0x01, 0x48, 0x89, 0xc1, 0x49, 0x89, 0xc6,         // 19 run: mov dl,1; mov rcx,rax; mov r14,rax
					    0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xd0,         // 27: mov rax, <0x299ee0 at 29>; call rax
					    0xf3, 0x0f, 0x10, 0x47, 0xf8,                           // 39: movss xmm0, [rdi-8]
					    0xff, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};        // 44: jmp [rip+0], the address at 50: 0xb0727
			uint64_t skip = (uint64_t)(base + XR(0xb07f6)), flag = (uint64_t)(base + XR(0x299ee0)), back = (uint64_t)(base + XR(0xb0727));
			memcpy(code + 11, &skip, 8);
			memcpy(code + 29, &flag, 8);
			memcpy(code + 50, &back, 8);
			uint8_t *cave = hook_code(code, sizeof(code));
			if (cave) {
				hook_jump(base + XR(0xb0715), sizeof(removal_bytes), cave, 0x90);
				log_printf("guards: the removed entity loop at 0xb0715 is guarded (an entity without a DObj is skipped)");
			} else
				log_printf("guards: the removed entity loop at 0xb0715 NOT guarded (no hook page)");
		}
		static const uint8_t flag_bytes[15] = {0x44, 0x0f, 0xb6, 0x41, 0x0f, 0x41, 0x0f, 0xb6, 0xc0, 0x41, 0x80, 0xc8, 0x01, 0x24, 0xfe}; // movzx r8d,[rcx+0xf]; movzx eax,r8b; or r8b,1; and al,0xfe
		log_printf("guards: the DObj flag setter at 0x299ee0 %s", hook_function(base + XR(0x299ee0), flag_bytes, sizeof(flag_bytes), (void *)dobj_flag_guarded, (void **)&dobj_flag_original) ? "ignores a null DObj" : "is not as expected, not guarded");
	}
	uint8_t *site = base + XR(0x9eb1c); // call 0x140085850 (the table lookup)
	if (site[0] != 0xe8 || site + 5 + *(int32_t *)(site + 1) != base + XR(0x85850)) {
		log_printf("guards: weapon definition lookup not guarded (bytes differ)");
		return;
	}
	log_printf("guards: weapon definition lookup %s", hook_call(site, (void *)wdef_hook, (void **)&wdef_original) ? "guarded" : "NOT guarded (no hook page)");
	{
		static const uint8_t sv[18] = {0x48, 0x8b, 0xc4, 0x89, 0x48, 0x08, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
		log_printf("guards: the view sway of the second client %s", hook_function(base + XR(0x27f9e0), sv, sizeof(sv), (void *)sway_view_hook, (void **)&sway_view_original) ? "is guarded" : "is NOT guarded (bytes differ)");
	}
	uint8_t *sway = base + XR(0x27fa7e); // call 0x1402805b0 (the weapon definition of the view sway)
	if (sway[0] != 0xe8 || sway + 5 + *(int32_t *)(sway + 1) != base + XR(0x2805b0))
		log_printf("guards: the view sway's weapon definition lookup is not as expected, not guarded");
	else
		log_printf("guards: the view sway's weapon definition lookup %s", hook_call(sway, (void *)sway_wdef_hook, (void **)&sway_wdef_original) ? "is guarded" : "is NOT guarded (no hook page)");
#endif
#ifndef _WIN64
	{
		static const uint8_t rv[6] = {0x55, 0x8b, 0xec, 0x83, 0xe4, 0xc0}; // push ebp; mov ebp,esp; and esp,-0x40
		log_printf("guards: the rider view of the second client %s", hook_function((uint8_t *)GetModuleHandleA(NULL) + XR(0xcbb00), rv, sizeof(rv), (void *)ride_view32_hook, (void **)&ride_view32_original) ? "is guarded" : "is NOT guarded (bytes differ)");
	}
	if (!game_is_iw4x()) {
		static const uint8_t lookup_head[11] = {0x8b, 0x44, 0x24, 0x04, 0x8b, 0x0c, 0x85}; // mov eax,[esp+4]; mov ecx,[eax*4 + table] (the 4 bytes of the table address follow)
		uint8_t *b32 = (uint8_t *)GetModuleHandleA(NULL);
		uint8_t want[11];
		memcpy(want, lookup_head, 7);
		memcpy(want + 7, b32 + XR(0xfb410) + 7, 4); // (the table's address is relocated when the exe is not at its preferred address: take what is there)
		void *dummy = NULL;
		if (b32[XR(0xfb410) + 0xb] != 0x8b || memcmp(b32 + XR(0xfb410), lookup_head, 7)) {
			log_printf("guards: the name table lookup at rva 0xfb410 is not as expected, not guarded");
		} else {
			name_table = *(const void *const *const *)(b32 + XR(0xfb410) + 7);
			log_printf("guards: the name table lookup at rva 0xfb410 %s", hook_function(b32 + XR(0xfb410), want, sizeof(want), (void *)name_lookup_guarded, &dummy) ? "is guarded" : "NOT guarded (hook failed)");
		}
	}
#endif
#ifndef _WIN64
	{ // 32-bit: the cgame's draw of a thrown grenade or a missile with a model (rva 0x169ba0; ESI = the entity) fetches the entity's DObj (0x4f3c70) and sets its flag (0x38110)
	  // without a test. Split screen: player 2's draw runs as local client 0 on the shared DObj table, and the DObj of a grenade player 1 had just thrown was not there: the
	  // flag write faulted at rva 0x3811b (write of 0xb). Reproduced: Cliffhanger, the ice climb, a pad's LB (special grenade) the moment the climb starts (Nexus report on
	  // 1.0.1, QA climblb, 32-bit only; the 64-bit build has the null test in its flag setter, 0x299ee0, and did not crash). Without a DObj the entity is skipped in that draw.
		static const uint8_t site_bytes[5] = {0x8b, 0xf8, 0x6a, 0x01, 0x57}; // mov edi,eax; push 1; push edi; then call 0x438110
		uint8_t *b32 = (uint8_t *)GetModuleHandleA(NULL);
		// (the iw4x-sp client: the same function at rva 0x16a550, its flag setter at 0xde840, from its crash at 0xde84b called from 0x16a577; src/addr159.c maps both since 2026-11-17)
		const uint32_t rsite = XR(0x169bbd), rflag = XR(0x38110);
		static const uint8_t exit_bytes[5] = {0x5f, 0x83, 0xc4, 0x2c, 0xc3}; // pop edi; add esp,0x2c; ret
		uint8_t *site = b32 + rsite;
		uint8_t *flag = b32 + rflag, *back = site + 10, *out = site + 0xc0;
		if (!rsite || !rflag || memcmp(site, site_bytes, sizeof(site_bytes)) || site[5] != 0xe8 || site + 10 + *(int32_t *)(site + 6) != flag || memcmp(out, exit_bytes, sizeof(exit_bytes))) {
			log_printf("guards: the grenade/missile draw at rva 0x169bbd is not as expected, not guarded");
		} else {
			uint8_t code[31] = {0x85, 0xc0, 0x74, 0x12,       // 0: test eax,eax; jz skip (22)
					    0x8b, 0xf8, 0x6a, 0x01, 0x57,     // 4: mov edi,eax; push 1; push edi
					    0xb9, 0, 0, 0, 0, 0xff, 0xd1,     // 9: mov ecx, <flag setter>; call ecx
					    0x68, 0, 0, 0, 0, 0xc3,           // 16: push <back>; ret
					    0x83, 0xc4, 0x08,                 // 22 skip: add esp,8 (the DObj fetch's two arguments)
					    0x68, 0, 0, 0, 0, 0xc3};          // 25: push <the function's exit: pop edi; add esp,0x2c; ret>; ret
			uint32_t a = (uint32_t)(uintptr_t)flag, b = (uint32_t)(uintptr_t)back, c = (uint32_t)(uintptr_t)out;
			memcpy(code + 10, &a, 4);
			memcpy(code + 17, &b, 4);
			memcpy(code + 26, &c, 4);
			uint8_t *cave = hook_code(code, sizeof(code));
			if (cave) {
				hook_jump(site, 10, cave, 0x90);
				log_printf("guards: the grenade/missile draw at rva 0x169bbd is guarded (an entity without a DObj is skipped)");
			} else
				log_printf("guards: the grenade/missile draw at rva 0x169bbd NOT guarded (no hook page)");
		}
	}
#endif
#ifndef _WIN64
	if (game_is_iw4x() && settings_unlinkguard()) {
		static const uint8_t unlink_bytes[7] = {0x51, 0x53, 0x55, 0x8b, 0x6c, 0x24, 0x10}; // push ecx; push ebx; push ebp; mov ebp, [esp+0x10]
		uint8_t *b32 = (uint8_t *)GetModuleHandleA(NULL);
		log_printf("guards: the list unlink at rva 0xb2700 %s", hook_function(b32 + 0xb2700, unlink_bytes, sizeof(unlink_bytes), (void *)unlink_guarded, (void **)&unlink_original) ? "is guarded" : "is not as expected, not guarded");
	}
#endif
}
