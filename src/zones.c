// The Spec Ops add-on zone of a campaign level, loaded with the level in a co-op session. Players
// have a third-person body only in Spec Ops: the coop_body_* / coop_head_* models, the only ones
// the player animations fit (an AI soldier body set on a player stays in its bind pose), live in
// the so_* zones. Each so_* zone sits on top of a campaign level's zone (so_killspree_trainer on
// trainer) and holds little else (its map entities, its scripts, the Spec Ops table).
//
// The level zone loader (rva 0xf09b0, (map name, flag)) loads a Spec Ops map's own zone and then
// its base level, which it reads from the name (so_<op>_<base>). In a co-op campaign session the
// loader is given the Spec Ops name of the level instead, so both zones load exactly as for that
// Spec Ops map. A level without its own Spec Ops zone gets another level's zone with the same
// uniform after its own (DB_LoadXAssets, rva 0xf0ae0); its few references to that other level's
// assets fall back to defaults. The game's own files only: nothing is shipped.
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "hook.h"
#include "d3dcap.h"
#include "log.h"
#include "missions.h"
#include "zones.h"
#include "guards.h"
#include "scrdebug.h"
#include "native.h"
#include "looks.h"
#ifdef _WIN64
#include "game.h"
#include "transplant.h"

#define RVA_LOAD_LEVEL_ZONES XR(0x0f09b0)
#define RVA_DB_LOAD_XASSETS  XR(0x0f0ae0)
#else
// The 32-bit official build (docs/32bit-plan.md): the level zone loader (map, flag) at 0x4d0450 and DB_LoadXAssets at
// 0x49edb0, both cdecl; the model transplant and the pool extension are not ported yet.
#include "game.h"
#include "transplant.h"

#define RVA_LOAD_LEVEL_ZONES XRA(0x0d0450)
#define RVA_DB_LOAD_XASSETS  XRA(0x09edb0)
#endif

typedef struct {
	const char *name;
	uint32_t alloc_flags;
	uint32_t free_flags;
} XZoneInfo;

typedef void (*load_level_zones_t)(const char *map, int flag);
typedef void (*db_load_xassets_t)(XZoneInfo *zones, uint32_t count, int sync);

static load_level_zones_t original;

// The level -> Spec Ops zone table is content/release/missions.csv (src/missions.c).

// Asset pools. An extra zone on top of a level also needs room in the pools: Just Like Old Times
// (af_caves) with any Spec Ops zone stopped at load with "Exceeded limit of 1350 'loaded_sound'
// assets" (QA 2026-10-21; so_killspree_favela, so_defuse_favela_escape, so_intel_boneyard alike).
// Each pool is { free list head; entries[size] }, a free entry's first 8 bytes point to the next
// free one (the pool alloc at rva 0xeee20: mov rax,[rcx]; mov rdx,[rax]; mov [rcx],rdx), and
// DB_Init (rva 0xeff10) builds the lists from the size table. The asset alloc (rva 0xeee30) fails
// with that message when the list is empty. More entries are linked in front of the list; the
// ones in use stay where they are. The size table is only read for that message and DB_Init.
#ifdef _WIN64
#define RVA_POOL_SIZES XR(0x3bf930) // int[43]
#define RVA_POOLS      XR(0x3bfe00) // void *[43]
#else
// 32-bit: the per-type tables the asset alloc (0x57ea60) reads: sizes at 0x730510, pool pointers at 0x7307f8
#define RVA_POOL_SIZES XRA(0x330510)
#define RVA_POOLS      XRA(0x3307f8)
#endif
#define ASSET_TYPE_LOADED_SOUND 13

static int pool_added[43]; // entries pool_extend() added to each type's size table entry (undone by zones_pools_reset)
static int pools_extended;
static int pool_once[43]; // the pools zones_pool_extend_once() extended since the last DB_Init

static void pool_extend(int type, int extra, size_t entry_size)
{
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	void **head = ((void ***)(base + RVA_POOLS))[type];
	int *sizes = (int *)(base + RVA_POOL_SIZES);
	if (head && !entry_size && *head) {
		// the entry size is not stored: a fresh free list runs through the entries in order
		uint8_t *e1 = (uint8_t *)*head, *e2 = *(uint8_t **)e1;
		size_t d = e2 > e1 ? (size_t)(e2 - e1) : (size_t)(e1 - e2);
		entry_size = d >= 16 && d <= 4096 ? d : 0;
	}
	uint8_t *more = entry_size ? VirtualAlloc(NULL, (size_t)extra * entry_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) : NULL;
	if (!head || !more) {
		log_printf("zones: pool %d not extended", type);
		return;
	}
	for (int i = 0; i < extra; i++)
		*(void **)(more + (size_t)i * entry_size) = i + 1 < extra ? more + (size_t)(i + 1) * entry_size : *head;
	*head = more;
	log_printf("zones: pool %d: %d entries more (%d -> %d)", type, extra, sizes[type], sizes[type] + extra);
	sizes[type] += extra;
	pool_added[type] += extra;
}

// vid_restart runs DB_Init again: it builds each pool's free list from the size table over the pool's original memory. With the table raised that is 2000 entries in a span
// made for 1350: the free list ran past the pool, and the level that was reloaded failed with "Trying to read corrupted file". Called before the restart: the sizes are the
// original ones again and the next co-op level extends the pools again (the fresh pools have none of the extra entries).
void zones_pools_reset(void)
{
	guards_invalidate_caches();
	int *sizes = (int *)((uint8_t *)GetModuleHandleA(NULL) + RVA_POOL_SIZES);
	for (int i = 0; i < 43; i++)
		if (pool_added[i]) {
			sizes[i] -= pool_added[i];
			log_printf("zones: pool %d back to %d entries (the database is initialised again)", i, sizes[i]);
			pool_added[i] = 0;
		}
	pools_extended = 0;
	memset(pool_once, 0, sizeof(pool_once));
}

// For the looks add-on's source zones (looks.c): a pool extended once per database; its entries the type's own size (DB_GetXAssetTypeSize, 64-bit rva 0xdb6f0,
// 32-bit 0x448010; the size DB_AddXAsset copies into a pool entry), rounded up to 16.
#ifdef _WIN64
#define RVA_TYPE_SIZE XR(0xdb6f0)
#else
#define RVA_TYPE_SIZE XRA(0x48010)
#endif
void zones_pool_extend_once(int type, int extra)
{
	if (type < 0 || type >= 43 || pool_once[type]++)
		return;
	const int size = ((int (*)(int))((uint8_t *)GetModuleHandleA(NULL) + RVA_TYPE_SIZE))(type);
	if (size > 0 && size <= 4096)
		pool_extend(type, extra, ((size_t)size + 15) & ~(size_t)15);
}


static void load_level_zones_game(const char *map, int flag);

// The level's zones, then the looks add-on's source zones (looks.c; nothing without the add-on).
static void load_level_zones(const char *map, int flag)
{
	looks_level_begin();
	load_level_zones_game(map, flag);
	looks_level_zones(map);
}

static void load_level_zones_game(const char *map, int flag)
{
	guards_invalidate_caches();
	native_level_load();
	transplant_new_level();
	char coop[8] = "";
	game_dvar_string("coop", coop, sizeof(coop)); // a bool: "0" / "1"
	// A split screen session counts as co-op whatever the dvar says at this moment: the dvar is the engine's 0 there, held at 1 by a thread of native.c every 20 ms, and the map
	// command puts it back to 0 just before the zones load, so it read 0 here (the Spec Ops zone did not load, the players' bodies were the engine's two-bone placeholder: on
	// Cliffhanger's snowmobiles the rider, made from it, stretched into a red band across both halves; owner 2026-11-21, "we fixed this once")
	char qa[4] = "";
	const int split = native_split_active() && !(GetEnvironmentVariableA("MW2COOP_SPLITZONES", qa, sizeof(qa)) && qa[0] == '0'); // (QA: =0 the old way)
	log_printf("zones: loading level zones for '%s' (coop '%s'%s, flag %d)", map ? map : "", coop, split ? ", split screen session" : "", flag);
	d3dcap_shader_cache_level(map);
	if ((coop[0] == '1' || split) && map) {
		// once, before the first co-op level's zones: the database thread is idle here
		if (!pools_extended++)
			pool_extend(ASSET_TYPE_LOADED_SOUND, 650, sizeof(void *) == 8 ? 64 : 0); // 64: the pool's span / 1350; 0: found


		const Mission *m = missions_find(map);
		if (m && m->zone[0]) {
			if (m->zone_own) {
				log_printf("zones: %s with its Spec Ops zone %s (co-op player bodies)", map, m->zone);
				original(m->zone, flag);
				return;
			}
			original(map, flag);
			XZoneInfo extra = {m->zone, 4, 0};
			((db_load_xassets_t)((uint8_t *)GetModuleHandleA(NULL) + RVA_DB_LOAD_XASSETS))(&extra, 1, 0);
			log_printf("zones: %s with %s (co-op player bodies)", map, m->zone);
			return;
		}
	}
	original(map, flag);
}

#ifdef _WIN64
// mov rax,rsp; mov [rax+8],rbx; mov [rax+10h],rbp; mov [rax+18h],rsi; push rdi
static const uint8_t expected[] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08, 0x48,
				   0x89, 0x68, 0x10, 0x48, 0x89, 0x70, 0x18, 0x57};
#else
// sub esp,10h; push ebx; push ebp; push esi; mov esi,[esp+20h]
static const uint8_t expected[] = {0x83, 0xec, 0x10, 0x53, 0x55, 0x56, 0x8b, 0x74, 0x24, 0x20};
#endif

void zones_install(void)
{
	uint8_t *target = (uint8_t *)GetModuleHandleA(NULL) + RVA_LOAD_LEVEL_ZONES;
	if (memcmp(target, expected, sizeof(expected)) != 0) {
		log_printf("zones: unexpected bytes at the level zone loader, not hooking");
		return;
	}
	if (!hook_function(target, expected, sizeof(expected), load_level_zones, (void **)&original))
		return;
	log_printf("zones: level zone loader hooked");
}
