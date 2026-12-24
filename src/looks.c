// The character looks add-on: other levels' models in the running level (owner, 2026-12-14: a head, a body and a starting weapon from every character of the
// game, as in Cheato's video, as a separate add-on like DLSS; "the code in the mod, the add-on only data"). This file is its base.
//
// Without the add-on (no mw2coop\looks\catalog.txt) nothing here does anything. With it (both games; not in the iw4x-sp client):
// - catalog.txt lists every head and body of the game (331 models) with the zone each is built from (16 zones, "ending" the museum of the last mission
//   with most of them). The first level that loads with the add-on builds each model's own zone (looks_zone.c, looks_assets.c): it loads the source zones
//   one at a time after the level's own zones, writes their models into mw2coop\looks\cache\looks_<model>.ff and unloads them (build_catalog); an index
//   there keeps what could not be built and the game build the zones were made with. Later levels load only the own zones they need: a few hundred KB each.
// - A zone of the add-on (a source zone or an own zone) has its registration filtered (filter_add): a source zone's world stays out (a level has one world: a
//   second one ended the game with "Could not load default asset '' for asset type 'fx_map'"), an asset the level already has under that name stays the
//   level's (the add-on never changes the level itself), its scripts (rawfile) stay out; the rest is added.
// - The game's memory for zones, its table of assets and 13 of its asset pools are made larger before the game starts (looks_early); loaded_sound is extended
//   beside its pool at the first level (extend_pools), as zones.c does for co-op levels.
//   The museum over Trainer (QA 2026-12-15, local report 2026-12-14-character-looks.md section 6): 254 MB more zone memory than the game's 300 MB, about 12,600
//   more entries where Trainer leaves 11,100 of the 36,999, 17,263 registrations of which 9,500 new.
// - Each level's load waits for the add-on's zones before the level starts, so both lockstep PCs begin it with the same assets.
// - A network game: both PCs need the add-on working, or their level scripts would differ: the join check's
//   fingerprint has its files and "-looks" when it works here (modver.c), and a pair with it on one PC only is refused with a text that says so (access.c).
// QA: MW2COOP_QA_EXTRAZONE="<zone> ..." loads those zones with every level (looks_<model> for own zones); MW2COOP_QA_LOOKUP="<xmodel>|<type>:<name> ..." logs
// where those models are found after the zones are in; MW2COOP_QA_VERIFY=1 loads every own zone again and checks the round trip; MW2COOP_QA_BUILD below.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "game.h"
#include "hook.h"
#include "localize.h"
#include "log.h"
#include "looks.h"
#include "looks_zone.h"
#include "native.h"
#include "netwatch.h"
#include "settings.h"
#include "transplant.h"
#include "zones.h"

#define MAX_ZONES 8 // (DB_LoadXAssets takes at most 8 zones a call: LOAD_MAX below)
static char zones[MAX_ZONES][64];
static int zone_count;
static int active; // the add-on is there and every patch went in

int looks_active(void)
{
	return active;
}

static int is_name(const char *s)
{
	if (!*s)
		return 0;
	for (; *s; s++)
		if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_'))
			return 0;
	return 1;
}

// The catalog (mw2coop\looks\catalog.txt beside settings.ini, made by tools/make_looks_catalog.py): every head, body and first-person hands of the game, a
// line each: kind (head / body / hands), the model, the zone it is built from, its English and Russian names, tab-separated. Each model becomes an own zone, looks_<model>.ff in
// mw2coop\looks\cache, the first time a level loads with the add-on (build_catalog).
#define MAX_MODELS 512
static struct {
	char model[64], zone[32];
	char en[96], ru[192]; // the names in the fitting room's menu (UTF-8)
} catalog[MAX_MODELS];
static int catalog_count;
static short head_list[MAX_MODELS], body_list[MAX_MODELS], hands_list[MAX_MODELS]; // the fitting room's lists: catalog lines in their order (index 0 of each is the mission's own)
static int head_count, body_count, hands_count;

static void read_list(void)
{
	char qa[400] = "";
	if (GetEnvironmentVariableA("MW2COOP_QA_EXTRAZONE", qa, sizeof(qa)) && qa[0]) { // QA: zones loaded with every level, one or several, space-separated
		log_printf("looks: QA: zones loaded with every level: %s (MW2COOP_QA_EXTRAZONE)", qa);
		for (char *tok = strtok(qa, " "); tok && zone_count < MAX_ZONES; tok = strtok(NULL, " "))
			if (is_name(tok) && strlen(tok) < sizeof(zones[0]))
				lstrcpynA(zones[zone_count++], tok, sizeof(zones[0]));
	}
	char path[MAX_PATH];
	lstrcpynA(path, settings_ini_path(), sizeof(path));
	char *slash = strrchr(path, '\\');
	if (!slash || (size_t)(slash - path) + 24 >= sizeof(path))
		return;
	strcpy(slash + 1, "looks\\catalog.txt");
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	char line[512];
	while (catalog_count < MAX_MODELS && fgets(line, sizeof(line), f)) {
		if (!strchr(line, '\n') && !feof(f)) { // a line longer than the buffer: the rest of it is not read as another line
			int c;
			while ((c = fgetc(f)) != EOF && c != '\n')
				;
		}
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
			continue;
		char *kind = strtok(line, "\t\r\n"), *model = strtok(NULL, "\t\r\n"), *zone = strtok(NULL, "\t\r\n"), *en = strtok(NULL, "\t\r\n"),
		     *ru = strtok(NULL, "\t\r\n");
		if (!kind || !model || !zone || (strcmp(kind, "head") && strcmp(kind, "body") && strcmp(kind, "hands")) || !is_name(model) || !is_name(zone) || strlen(model) >= sizeof(catalog[0].model) ||
		    strlen(zone) >= sizeof(catalog[0].zone)) {
			log_printf("looks: catalog.txt: a line left out (%.40s %.60s)", kind ? kind : "", model ? model : "");
			continue;
		}
		lstrcpynA(catalog[catalog_count].model, model, sizeof(catalog[0].model));
		lstrcpynA(catalog[catalog_count].zone, zone, sizeof(catalog[0].zone));
		lstrcpynA(catalog[catalog_count].en, en ? en : model, sizeof(catalog[0].en));
		lstrcpynA(catalog[catalog_count].ru, ru ? ru : catalog[catalog_count].en, sizeof(catalog[0].ru));
		if (kind[0] == 'b')
			body_list[body_count++] = (short)catalog_count;
		else if (kind[1] == 'a')
			hands_list[hands_count++] = (short)catalog_count;
		else
			head_list[head_count++] = (short)catalog_count;
		catalog_count++;
	}
	fclose(f);
	log_printf("looks: the add-on is there (mw2coop\\looks\\catalog.txt: %d bodies, %d heads, %d first-person hands)", body_count, head_count, hands_count);
}

#ifdef _WIN64
// 64-bit addresses (the retail build; XR() resolves them on a build whose addresses moved, looks_early's checked bytes refuse one that differs)
#define RVA_DB_ADD_XASSET    XR(0xf0570) // XAssetEntry *DB_AddXAsset(int type, XAssetHeader *header); 36 callers, one wrapper per type, read the entry's header (+8)
#define RVA_DB_LOAD_XASSETS  XR(0xf0ae0) // DB_LoadXAssets(XZoneInfo *, count, sync)
// DB_SyncXAssets (rva 0xf1740) in parts, so that the wait answers Windows (see wait_for_zones):
#define RVA_DB_READY         XR(0x203950) // int Sys_IsDatabaseReady(): an event (rva 0x1429c08) is set (does not wait)
#define RVA_REMOTE_BEGIN     XR(0x00e950) // R_BeginRemoteScreenUpdate(): the render thread draws the loading screen by itself
#define RVA_DB_DONE_EVENT    XR(0x1429c00) // HANDLE: what Sys_SyncDatabase (rva 0x203f30) waits for, WaitForSingleObject(it, INFINITE): the database thread's queue done
#define RVA_REMOTE_END       XR(0x00e9c0) // R_EndRemoteScreenUpdate()
#define RVA_DB_POST_LOAD     XR(0x0f1040) // DB_PostLoadXZone()
#define RVA_DB_ASSET_NAME    XR(0xdb6d0) // const char *DB_GetXAssetName(const XAsset *) ({type, header}, which is also how an entry begins)
#define RVA_DB_TYPE_SIZE     XR(0xdb6f0) // int DB_GetXAssetTypeSize(int type)
#define RVA_NAME_CMP         XR(0x272610) // the database's name comparison: 0 when equal
#define RVA_HASH_TABLE       XR(0xa78720) // uint16_t[37000]: the first entry index of each bucket
#define RVA_ENTRY_BASE_LEA   XR(0xf05fb) // lea rdx, [entries]: DB_AddXAsset's own reference to the entry pool (moved by looks_early)
#define RVA_ENTRY_FREE       XR(0xa8e858) // XAssetEntry *: the free list of the entry pool
#define RVA_ZONE_INDEX       XR(0xb69434) // the index of the zone being loaded
#define RVA_ZONE_NAMES       XR(0xb67528) // the zones, 0xf0 bytes each, the name first
#define RVA_RELEASE_TABLE    XR(0x3c0220) // void (*[43])(XAssetHeader): a duplicate's resources given back (shaders, vertex declarations, images, loaded sounds)
#define RVA_SYS_ERROR        XR(0x2906b0) // Sys_Error(format, ...): the fatal error box, then the game ends
#define RVA_POOLS            XR(0x3bfe00) // void *[43]: each type's pool, its free list head first
// The asset list of the zone file being read (DB_LoadXFileInternal, rva 0xdb7b0: after the list it calls Load_XAsset, rva 0xe6810, for each entry in turn):
#define RVA_XASSET_LIST      XR(0x600e08) // XAssetList g_varXAssetList: assetCount +0x10, assets +0x18 (XAsset[]: 16 bytes each, the header +8)
#define RVA_VAR_XASSET       XR(0x682840) // XAsset *varXAsset: the entry being loaded
#define XL_COUNT 0x10
#define XL_ASSETS 0x18
#define XA_SIZE 16
#define XA_HEADER 8
// an entry of the asset table: {type, header, zone index, in use, the next in its bucket, the next override}
#define ENTRY_SIZE 24
#define E_HEADER 8
#define E_ZONE 0x10
#define E_INUSE 0x11
#define E_NEXT 0x12
#define ZONE_STRIDE 0xf0
#else
// The same of the official 32-bit build (all cdecl; looks_early refuses another exe by its bytes). The exe checks parts of its own code while it runs
// (0x400ffc-0x408000, 0x417ffc-0x428000, 0x42fffc-0x440000) and ends the game when they changed: nothing is patched there, only called.
#define RVA_DB_ADD_XASSET    XRA(0x17f2e0)
#define RVA_DB_LOAD_XASSETS  XRA(0x09edb0)
#define RVA_DB_LOAD_FIRST    XRA(0x03b4e0) // the function it calls first (no arguments)
#define RVA_DB_READY         XRA(0x0d3e70)
#define RVA_REMOTE_BEGIN     XRA(0x10f250)
#define RVA_DB_DONE_EVENT    XRA(0x1151b88)
#define RVA_REMOTE_END       XRA(0x10f280)
#define RVA_DB_POST_LOAD     XRA(0x180220)
#define RVA_DB_ASSET_NAME    XRA(0x00b6d0)
#define RVA_DB_TYPE_SIZE     XRA(0x048010)
#define RVA_NAME_CMP         XRA(0x0a72b0)
#define RVA_HASH_TABLE       XRA(0x61c5b8)
#define RVA_ENTRY_BASE_IMM   XRA(0x17f347) // add edi, entries: DB_AddXAsset's own reference to the entry pool (moved by looks_early)
#define RVA_ENTRY_FREE       XRA(0x5da55c)
#define RVA_ZONE_INDEX       XRA(0x63e19c)
#define RVA_ZONE_NAMES       XRA(0x89c28c) // (the zones, 0x9c bytes each, the name at +4)
#define RVA_RELEASE_TABLE    XRA(0x330a08)
#define RVA_POOLS            XRA(0x3307f8)
#define RVA_XASSET_LIST      XRA(0x557708) // (Load_XAssetListCustom 0x57e4e0 reads it, the loop of Load_XAssetArrayCustom 0x57e520 goes through its entries)
#define RVA_VAR_XASSET       XRA(0x5d7bd4)
#define XL_COUNT 8
#define XL_ASSETS 0xc
#define XA_SIZE 8
#define XA_HEADER 4
#define ENTRY_SIZE 16
#define E_HEADER 4
#define E_ZONE 8
#define E_INUSE 9
#define E_NEXT 0xc
#define ZONE_STRIDE 0x9c
#endif

typedef struct {
	const char *name;
	uint32_t alloc_flags;
	uint32_t free_flags;
} XZoneInfo_looks;
typedef void (*db_load_t)(XZoneInfo_looks *, uint32_t, int);
static db_load_t db_load_original;
static void db_load_hooked(XZoneInfo_looks *info, uint32_t count, int sync);

enum { T_RAWFILE = 36 };
static int is_world(int type)
{
	return (type >= 14 && type <= 21) || type == 42; // col_map_sp/mp, com_map, game_map_sp/mp, map_ents, fx_map, gfx_map, addon_map_ents
}

static const char *const type_names[43] = {"physpreset", "phys_collmap", "xanim", "xmodelsurfs", "xmodel", "material", "pixelshader", "vertexshader",
	"vertexdecl", "techset", "image", "sound", "sndcurve", "loaded_sound", "col_map_sp", "col_map_mp", "com_map", "game_map_sp", "game_map_mp", "map_ents",
	"fx_map", "gfx_map", "lightdef", "ui_map", "font", "menufile", "menu", "localize", "weapon", "snddriverglobals", "fx", "impactfx", "aitype", "mptype",
	"character", "xmodelalias", "rawfile", "stringtable", "leaderboarddef", "structureddatadef", "tracer", "vehicle", "addon_map_ents"};

static uint8_t *img(void)
{
	return (uint8_t *)GetModuleHandleA(NULL);
}

static int patch_u32(uint8_t *at, uint32_t v)
{
	DWORD old;
	if (!VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old))
		return 0;
	addr_note_own_patch(at, at, 4); // (the 32-bit build is known by its code's hash, taken after this)
	memcpy(at, &v, 4);
	VirtualProtect(at, 4, old, &old);
	FlushInstructionCache(GetCurrentProcess(), at, 4);
	return 1;
}

// --- Before the game starts (DllMain: the game has not reserved its zone memory nor linked its asset table yet; raw addresses, every byte checked) ---

// Zone memory: every zone is read into one block the game reserves at its start, PMem_Init (rva 0x271370: VirtualAlloc(0, 0x12c00000, MEM_RESERVE), the size
// stored beside the pointer at rva 0x2713c1). Without more the museum ended the game with the engine's out of memory box (physicalmemory.cpp). 1 GB is
// reserved instead: address space only, pages are committed as zones fill them.
#ifdef _WIN64
#define PMEM_MB 1024
static const uint32_t pmem_reserve = 0x271376, pmem_store = 0x2713c1; // raw-ok: DllMain, before the address table; the bytes are checked

static int pmem_ok(uint8_t *base)
{
	static const uint8_t want_reserve[5] = {0xba, 0x00, 0x00, 0xc0, 0x12}; // mov edx, 0x12c00000
	static const uint8_t want_store[2] = {0xc7, 0x05}, want_size[4] = {0x00, 0x00, 0xc0, 0x12}; // mov dword [rip+rel], 0x12c00000
	return !memcmp(base + pmem_reserve, want_reserve, 5) && !memcmp(base + pmem_store, want_store, 2) && !memcmp(base + pmem_store + 6, want_size, 4);
}

#else
// The 32-bit game (PMem_Init 0x4b66c0: push 0x12c00000; mov [0x19dcc50], 0x12c00000) has 4 GB of addresses in all, so it gets what the add-on needs and no
// more: the largest source zone takes 169 MB beside the level, which fits the game's own 300 with its Spec Ops zone.
#define PMEM_MB 512
static const uint32_t pmem_reserve = 0xb66c8, pmem_store = 0xb66f1; // raw-ok: DllMain, before the address table; the bytes are checked

static int pmem_ok_at(uint8_t *base, uint32_t reserve, uint32_t store)
{
	static const uint8_t want_reserve[5] = {0x68, 0x00, 0x00, 0xc0, 0x12};
	static const uint8_t want_store[2] = {0xc7, 0x05}, want_size[4] = {0x00, 0x00, 0xc0, 0x12};
	return !memcmp(base + reserve, want_reserve, 5) && !memcmp(base + store, want_store, 2) && !memcmp(base + store + 6, want_size, 4);
}

static int pmem_ok(uint8_t *base)
{
	return pmem_ok_at(base, pmem_reserve, pmem_store);
}
#endif

// The asset table: every asset a zone registers takes an entry of one pool of 36,999 (a 37,000 x 24-byte array at rva 0xa8e860, entry 0 unused; the museum
// over Trainer: "Could not allocate asset - increase XASSET_ENTRY_POOL_SIZE"). 13 lea instructions take its base (index <-> pointer: the index is
// (pointer - base) / 24), 17 more address it from the exe's base (lea rbx,[r14+0xa8e860]; movzx eax,byte [r15+rcx*8+0xa8e871]), and DB_Init (rva 0xeff10)
// links entries 1.. from two more lea and a count (mov edx, 0x9086). The hash chains link entries by 16-bit index, so at most 65,535; the hash table (37,000
// buckets) is sized apart and stays. A larger array is reserved within 2 GB above the exe's base and all 32 places are pointed at it.
#define ENTRIES 65000u
#ifdef _WIN64
static const uint32_t entry_base = 0xa8e860; // raw-ok: DllMain, before the address table; every site is checked
static const uint32_t base_lea[] = {0xef173, 0xef33e, 0xef384, 0xef3b5, 0xefb24, 0xf0179, 0xf02ea, 0xf038c, 0xf05fb, 0xf0645, 0xf0784, 0xf0895, 0xf13e0,
				    0xeff64 /* DB_Init: entry 1 */, 0xeff77 /* entry 2 */};
static const uint32_t lea_target[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x18, 0x30};
static const uint32_t rel_at[] = {0xef477, 0xef4d6, 0xef579, 0xef969, 0xef973, 0xef97c, 0xef9a7, 0xefa06, 0xefe97, 0xf0097, 0xf0d38, 0xf0dd6, 0xf0e42,
				  0xf162d, 0xf1b1c, 0xf1c60, 0xf1d5b};
static const uint32_t entry_count = 0xeff6b; // mov edx, 0x9086 (36,998 links)
#define N_LEA ((int)(sizeof(base_lea) / sizeof(base_lea[0])))
#define N_REL ((int)(sizeof(rel_at) / sizeof(rel_at[0])))

static int entries_ok(uint8_t *base)
{
	for (int i = 0; i < N_LEA; i++) {
		const uint8_t *p = base + base_lea[i];
		int32_t disp;
		memcpy(&disp, p + 3, 4);
		if ((p[0] != 0x48 && p[0] != 0x4c) || p[1] != 0x8d || (p[2] & 0xc7) != 5 || base_lea[i] + 7 + (uint32_t)disp != entry_base + lea_target[i])
			return 0;
	}
	for (int i = 0; i < N_REL; i++) {
		uint32_t was;
		memcpy(&was, base + rel_at[i], 4);
		if (was < entry_base || was >= entry_base + 24)
			return 0;
	}
	static const uint8_t want_count[5] = {0xba, 0x86, 0x90, 0x00, 0x00};
	return !memcmp(base + entry_count, want_count, 5);
}
#else
// 32 bits: the array (16 bytes an entry) at 0xb27de0, its address in the code as it is: 22 places in the database's functions, and DB_Init (0x57eaf0), which
// links entries 1.. (entry 1 as the free list's head and as the next of the one before, their end 0x90870 = 36,999 * 16, the last one's link).
static const uint32_t entry_va = 0xb27de0; // raw-ok: DllMain, before the address table; every site is checked
static const uint32_t abs_at[] = {0x11874, 0xbe8b4, 0xc3304, 0x17ed54, 0x17ed85, 0x17ee64, 0x17eec5, 0x17ef08, 0x17efdc, 0x17f114, 0x17f200, 0x17f347, 0x17f4d4,
				  0x17f61d, 0x17f6f6, 0x17f81d, 0x17f941, 0x17fa2b, 0x17fadc, 0x17fba4, 0x17fbe4, 0x17fc48, 0x17eb38 /* DB_Init from here */,
				  0x17eb21, 0x17eb32, 0x17eb48};
static const uint32_t abs_off[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10, 0x10, 0x90870};
static const uint32_t entry_end = 0x17eb3f; // cmp eax, 0x90870
#define N_ABS ((int)(sizeof(abs_at) / sizeof(abs_at[0])))

static int entries_ok(uint8_t *base)
{
	for (int i = 0; i < N_ABS; i++) {
		uint32_t was;
		memcpy(&was, base + abs_at[i], 4);
		if (was != entry_va + abs_off[i])
			return 0;
	}
	static const uint8_t want_end[5] = {0x3d, 0x70, 0x08, 0x09, 0x00};
	return !memcmp(base + entry_end, want_end, 5);
}
#endif

// The asset pools. A pool is {free list head; entries[n]}, entries of the type's own size (DB_GetXAssetTypeSize: 136 bytes an xanim, 2192 a weapon), reached
// only through the pool table (rva 0x3bfe00, void *[43]) with n in the size table (rva 0x3bf930): no instruction of the game addresses these arrays itself (no
// RIP-relative or base-relative reference into any of them, checked type by type on the retail exe), and DB_Init links each pool's free list from those two
// tables (rva 0xeff40). So a larger block given to both before DB_Init runs is the pool. Trainer with the museum left 14 of the 200 weapons, 58 of the 600
// effects, 102 of the 8200 strings (QA 2026-12-15); a larger level has fewer. Not the material pool: the renderer takes a material by its index from the
// pool's fixed address (rva 0xefc20, 0xefc40) and keeps the index in its draw sort keys (4096 materials); materials beside the pool crashed the render thread.
// Nor loaded_sound: zones.c extends it beside the pool for co-op levels.
static const struct { int type; uint32_t pool, n, more; } bigger[] = {
#ifdef _WIN64
	{0, 0x682b70, 64, 128},	    // physpreset
	{1, 0x683980, 1024, 2048},  // phys_collmap
	{2, 0x699990, 4096, 8192},  // xanim
	{3, 0x7219a0, 4096, 8192},  // xmodelsurfs
	{4, 0x7519b0, 1536, 3072},  // xmodel
	{6, 0x8629d0, 8096, 12288}, // pixelshader
	{7, 0x8a1de0, 2048, 3072},  // vertexshader
	{9, 0x8b3f00, 768, 1536},   // techset
	{10, 0x900710, 3584, 7168}, // image
	{11, 0x923720, 16000, 24000}, // sound
	{27, 0x9bd830, 8200, 12288},  // localize
	{28, 0x9dd8c0, 200, 600},     // weapon
	{30, 0xa48950, 600, 1200},    // fx
#else // (the same on the 32-bit exe: no instruction has an address inside these arrays, only the pool table)
	{0, 0x5d8c50, 64, 128},	      {1, 0x83e860, 1024, 2048},  {2, 0x63e1a0, 4096, 8192},	{3, 0x5f7c48, 4096, 8192},  {4, 0x6961a8, 1536, 3072},
	{6, 0x7081b0, 8096, 12288},   {7, 0x7b8660, 2048, 3072},  {9, 0x8fead0, 768, 1536},	{10, 0x7c27f0, 3584, 7168}, {11, 0x855370, 16000, 24000},
	{27, 0x8eedd0, 7000, 12288},  {28, 0x89d6a8, 200, 600},	  {30, 0x850868, 600, 1200},
#endif
};
#ifdef _WIN64
static const uint32_t pool_table = 0x3bfe00, size_table = 0x3bf930, type_size_fn = 0xdb6f0; // raw-ok: DllMain, before the address table; every pool is checked
#else
static const uint32_t pool_table = 0x3307f8, size_table = 0x330510, type_size_fn = 0x48010; // raw-ok: DllMain, before the address table; every pool is checked
#endif
#define N_BIGGER ((int)(sizeof(bigger) / sizeof(bigger[0])))

// (pt, st, fn: the pool table, the size table and DB_GetXAssetTypeSize; shift: how much further each pool lies than in the list above)
static int pools_ok(uint8_t *base, uint32_t pt, uint32_t st, uint32_t shift)
{
	for (int i = 0; i < N_BIGGER; i++)
		if (((uintptr_t *)(base + pt))[bigger[i].type] != (uintptr_t)(base + bigger[i].pool + shift) || ((uint32_t *)(base + st))[bigger[i].type] != bigger[i].n)
			return 0;
	return 1;
}

static void pools_grow(uint8_t *base, uint32_t pt, uint32_t st, uint32_t fn)
{
	int (*type_size)(int) = (int (*)(int))(base + fn); // (a jump table of "mov eax, size; ret")
	DWORD old;
	VirtualProtect(base + st, pt - st + 43 * sizeof(void *), PAGE_READWRITE, &old); // (both tables, .data)
	for (int i = 0; i < N_BIGGER; i++) {
		const int size = type_size(bigger[i].type);
		uint8_t *block = size >= 8 && size <= 4096 ? VirtualAlloc(NULL, sizeof(void *) + (size_t)bigger[i].more * (size_t)size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : NULL;
		if (!block)
			continue; // that pool stays as it is
		((void **)(base + pt))[bigger[i].type] = block;
		((uint32_t *)(base + st))[bigger[i].type] = bigger[i].more;
	}
}

#ifdef _WIN64
static int entries_move(uint8_t *base)
{
	const size_t bytes = (size_t)(ENTRIES + 1) * 24;
	IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
	uint8_t *arr = NULL;
	for (uintptr_t at = ((uintptr_t)base + nt->OptionalHeader.SizeOfImage + 0xfffff) & ~(uintptr_t)0xfffff; !arr && at < (uintptr_t)base + 0x70000000; at += 0x100000) // raw-ok: a window of the address space after the exe, no address of the game
		arr = VirtualAlloc((void *)at, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
	if (!arr || (uintptr_t)(arr - base) + bytes > 0x7fffffff) {
		if (arr)
			VirtualFree(arr, 0, MEM_RELEASE);
		return 0;
	}
	for (int i = 0; i < N_REL; i++) {
		uint32_t was;
		memcpy(&was, base + rel_at[i], 4);
		patch_u32(base + rel_at[i], (uint32_t)(arr - base) + (was - entry_base));
	}
	for (int i = 0; i < N_LEA; i++)
		patch_u32(base + base_lea[i] + 3, (uint32_t)(int32_t)((arr + lea_target[i]) - (base + base_lea[i] + 7)));
	patch_u32(base + entry_count + 1, ENTRIES - 1);
	return 1;
}
#else
static int entries_move(uint8_t *base)
{
	uint8_t *arr = VirtualAlloc(NULL, (size_t)(ENTRIES + 1) * ENTRY_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
	if (!arr)
		return 0;
	for (int i = 0; i < N_ABS; i++)
		patch_u32(base + abs_at[i], (uint32_t)(uintptr_t)arr + (abs_off[i] > 0x10 ? ENTRIES * ENTRY_SIZE : abs_off[i]));
	patch_u32(base + entry_end + 1, ENTRIES * ENTRY_SIZE);
	return 1;
}

// The iw4x-sp client (src/x86/main32.c): the 1.0.159 exe, which the client maps and patches after DllMain, before the game runs. The same functions elsewhere:
// PMem_Init 0x485c40 (push 0x12c00000 at rva 0x85c48, the size stored at rva 0x85c71), the pool and size tables 0x3000 further than the official exe's, the
// 13 pools 0x3580 further, DB_GetXAssetTypeSize at rva 0xf720. The asset table is the client's own: after DllMain it points the code at an array of 789,312
// entries (its asset_restrict.cpp), but it writes that count where DB_Init (0x5816f0) compares the byte offset of its linking loop (rva 0x18173f, cmp eax,
// 0x90870), so 49,332 entries are linked; the room over a large level can take more (QA: 38,000 in all over Trainer). DB_Init's one call (rva 0xaec77) is
// hooked: before each run the loop ends at 65,000 entries of the client's array, and the last one's link (which DB_Init writes into the exe's own array, an
// address the client leaves) is cleared, as DB_Init clears it in the game's own table.
static const uint32_t pmem_reserve159 = 0x85c48, pmem_store159 = 0x85c71;					 // raw-ok: DllMain, before the address table; the bytes are checked
static const uint32_t pool_table159 = 0x3337f8, size_table159 = 0x333510, type_size_fn159 = 0xf720, pool_shift159 = 0x3580; // raw-ok: likewise, every pool is checked
static const uint32_t db_init_call159 = 0xaec77, db_init159 = 0x1816f0, entry_end159 = 0x18173f, entry_head159 = 0x18171b;  // raw-ok: likewise
#define EXE_ENTRIES159 0xb2b360u     // raw-ok: the exe's own array (VA); the client points the code elsewhere
#define CLIENT_ENTRIES 789312u // what the client writes into the loop's end

static int iw4x_entries_ok(uint8_t *base)
{
	static const uint8_t want_end[5] = {0x3d, 0x70, 0x08, 0x09, 0x00};				  // cmp eax, 0x90870
	static const uint8_t want_head[10] = {0xc7, 0x05, 0xdc, 0xda, 0x9d, 0x00, 0x70, 0xb3, 0xb2, 0x00}; // mov [the free list], entry 1 // raw-ok: bytes
	int32_t rel;
	memcpy(&rel, base + db_init_call159 + 1, 4);
	return !memcmp(base + entry_end159, want_end, 5) && !memcmp(base + entry_head159, want_head, 10) && base[db_init_call159] == 0xe8 &&
	       base + db_init_call159 + 5 + rel == base + db_init159;
}

static void (*db_init_original)(void);
static void db_init_iw4x(void)
{
	uint8_t *b = img();
	uint32_t end, first;
	memcpy(&end, b + entry_end159 + 1, 4);
	memcpy(&first, b + entry_head159 + 6, 4);
	const int moved = first && first != EXE_ENTRIES159 + ENTRY_SIZE; // the client's array (entry 1 of it)
	static int logged;
	if (moved && end == CLIENT_ENTRIES) {
		patch_u32(b + entry_end159 + 1, ENTRIES * ENTRY_SIZE);
		end = ENTRIES * ENTRY_SIZE;
		if (!logged++)
			log_printf("looks: the iw4x-sp client's asset table: %u entries linked instead of %u (its array has %u)", ENTRIES, CLIENT_ENTRIES / ENTRY_SIZE, CLIENT_ENTRIES);
	}
	if (moved && end == ENTRIES * ENTRY_SIZE)
		*(uint32_t *)(uintptr_t)(first - ENTRY_SIZE + end) = 0;
	else if (!(moved && end > ENTRIES * ENTRY_SIZE) && !logged++) { // (a table of more than 65,000 linked entries the client's own way: kept as it is)
		active = 0;  // the museum over a level would end the game with "increase XASSET_ENTRY_POOL_SIZE"
		log_printf("looks: the iw4x-sp client's asset table is not the known one (DB_Init's loop ends at %u, entry 1 at 0x%x): the add-on is off", end, first);
	}
	db_init_original();
}

static int looks_early_iw4x(uint8_t *base)
{
	MEMORY_BASIC_INFORMATION mbi;
	const uint32_t at[] = {pmem_reserve159 + 5, pmem_store159 + 10, entry_head159 + 10, entry_end159 + 5, db_init_call159 + 5, size_table159 + 43 * 4, pool_table159 + 43 * 4};
	for (size_t i = 0; i < sizeof(at) / sizeof(at[0]); i++)
		if (!VirtualQuery(base + at[i] - 1, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
			return 0;
	if (!pmem_ok_at(base, pmem_reserve159, pmem_store159) || !iw4x_entries_ok(base) || !pools_ok(base, pool_table159, size_table159, pool_shift159))
		return 0;
	if (!hook_call(base + db_init_call159, (void *)db_init_iw4x, (void **)&db_init_original))
		return 0;
	pools_grow(base, pool_table159, size_table159, type_size_fn159);
	patch_u32(base + pmem_reserve159 + 1, PMEM_MB << 20);
	patch_u32(base + pmem_store159 + 6, PMEM_MB << 20);
	return 1;
}
#endif

void looks_early(void)
{
	read_list();
	if (!zone_count && !catalog_count)
		return;
	uint8_t *base = (uint8_t *)GetModuleHandleW(NULL);
#ifndef _WIN64
	if (game_is_iw4x()) { // the client's 1.0.159 exe: the same in other places, and an asset table of the client's
		if (!looks_early_iw4x(base)) {
			log_printf("looks: the iw4x-sp client's game is not the 1.0.159 exe the add-on knows (the zone memory, the asset table or the pools are elsewhere): the add-on is off");
			return;
		}
		active = 1;
		log_printf("looks: iw4x-sp client: zone memory %d MB instead of 300, the client's asset table %u entries, 13 asset pools larger (xmodel 3072, image 7168, weapon 600, fx 1200, ...)",
			   PMEM_MB, ENTRIES);
		return;
	}
#endif
	MEMORY_BASIC_INFORMATION mbi;
#ifdef _WIN64
	uint8_t *first = base + 0xf13e0, *last = base + pmem_store + 10; // raw-ok: DllMain, before the address table; only looked at
#else
	uint8_t *first = base + abs_at[0], *last = base + 0x17fc4c; // raw-ok: DllMain, before the address table; only looked at
#endif
	if (!VirtualQuery(first, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || last > (uint8_t *)mbi.BaseAddress + mbi.RegionSize ||
	    !pmem_ok(base) || !entries_ok(base) || !pools_ok(base, pool_table, size_table, 0)) { // (.text holds both: one region)
		log_printf("looks: this game build is not the one the add-on knows (the zone memory or the asset table is elsewhere): the add-on is off");
		return;
	}
	if (!entries_move(base)) {
		log_printf("looks: no room for a larger asset table near the game: the add-on is off");
		return;
	}
	pools_grow(base, pool_table, size_table, type_size_fn);
	patch_u32(base + pmem_reserve + 1, PMEM_MB << 20);
	patch_u32(base + pmem_store + 6, PMEM_MB << 20);
	active = 1;
	log_printf("looks: zone memory %d MB instead of 300, asset table %u entries instead of 36999, 13 asset pools larger (xmodel 3072, image 7168, weapon 600, fx 1200, ...)",
		   PMEM_MB, ENTRIES);
}

// --- While the game runs ---

typedef void *(*db_add_xasset_t)(int type, void **header);
static db_add_xasset_t add_original;
#define T_XMODEL_SURFS 3 // XAssetType: an XModel's surfaces of one LOD (XModelSurfs)
static volatile LONG added[43], kept[43], left_out[43], over_stub[43];
static uint8_t fake[64][16];
static volatile LONG fake_next;
static volatile LONG filtering; // set while looks_level_zones has its zones loading
static int model_done(const char *model);

// ---- Where a model is built from, and the first-person hands built later (owner, 2026-12-22: a level's load with the fitting room took very long on a
// Celeron N4020). A source zone is read up to the last model the build wants from it (want_models below), so what a model costs is how deep it lies in its
// zone's file, and more than half of that reading is the game's inflate (QA 2026-12-22, the 64-bit game's first build: the database thread busy 95% of the
// time, 53% of it in the exe's inflate, rva 0x2b0800-0x2b4000).
// These lie far less deep in another zone than the one the catalog names (the catalog itself is part of the join check and stays as it is; the MB are
// into the compressed file, the Russian 64-bit game's): Cliffhanger's 13 soldiers 142 -> 17, Shepherd without his gun 137 -> 12, and two first-person
// hands that begin a Spec Ops zone, 137 and 107 -> 0.5. The last two are hands built later, from a zone where they lie less deep (145 -> 63, 134 -> 105).
// A zone that is not in this game's zone folder, or has not the model, leaves the model its catalog zone (sources_apply, build_from).
// Each of them gives the own zone its catalog zone gives, byte for byte, but for one number of viewhands_sas_woodland (the XModel's memory use as its
// zone's linker counted it, 3 bytes; QA 2026-12-22, all three games). Not every model does: the divers' hands from Oil Rig instead of the Gulag come
// with that level's own variant of their materials' shaders (a file 31 KB larger), so they stay with the catalog's zone.
static const struct {
	const char *model, *zone;
} source_moved[] = {
	{"body_sp_opforce_b", "contingency"}, {"body_sp_opforce_c", "contingency"}, {"body_sp_opforce_d", "contingency"}, {"body_sp_opforce_e", "contingency"},
	{"body_sp_opforce_f", "contingency"}, {"head_sp_opforce_3hole_ski_mask_body_b", "contingency"}, {"head_sp_opforce_david_beanie_body_c", "contingency"},
	{"head_sp_opforce_geoff_headset_body_c", "contingency"}, {"head_sp_opforce_collins_headset_body_d", "contingency"},
	{"head_sp_opforce_fullwrap_body_d", "contingency"}, {"head_sp_opforce_justin_beanie_body_e", "contingency"},
	{"head_sp_opforce_derik_body_f", "contingency"}, {"head_sp_opforce_gas_mask_body_f", "contingency"}, {"body_vil_shepherd_no_gun", "roadkill"},
	{"viewhands_tf141", "so_killspree_favela"}, {"viewhands_sas_woodland", "so_ac130_co_hunted"},
	{"viewhands_arctic", "contingency"}, {"viewhands_us_army_dmg", "dcemp"}};
// Seven of the eleven first-person hands lie 63 to 143 MB into every zone that has them: with the moves above they would be 600 of the first build's
// 860 MB. They are no part of the first build (owner, 2026-12-22: "do the hands"). Each is built
//   - with the load of a level that has it, from the level itself (nothing more is read), and
//   - with the first level load after a player chose it (the kept choice names it: hands_asked), from its zone.
// Until then the hands row still lists it (the lists and a choice's numbers are the same on both PCs of a network game whatever each has built), a
// player who chose it keeps the mission's own hands (room_step_f: its model is not in), and his menu says from when (looks_menu.c).
// MW2COOP_QA_HANDSNOW=1: none is left for later (QA: every own zone in one build).
static const char *const hands_later[] = {"viewhands_airport", "viewhands_udt", "viewhands_arctic", "viewhands_tf141_favela", "viewhands_usmc",
					  "viewhands_us_army", "viewhands_us_army_dmg"};
static char catalog_zone[MAX_MODELS][32]; // a moved model's zone in the catalog ("": not moved)
static uint8_t later[MAX_MODELS];	  // hands built later
static uint8_t asked[MAX_MODELS];	  // of them, the ones a kept choice names: built with this level's load
static signed char hands_ready[MAX_MODELS]; // (the menu) 1 the hands can be worn in this level, 0 from the next level load, -1 not looked at since the level began

// a model this level load's build makes
static int build_now(int i)
{
	return !model_done(catalog[i].model) && (!later[i] || asked[i]);
}
static char build_zone[64];      // the catalog's source zone loading now (build_catalog)

static const char *asset_name(const void *xasset)
{
	return ((const char *(*)(const void *))(img() + RVA_DB_ASSET_NAME))(xasset);
}

static uint8_t *entry_pool(void) // wherever looks_early put it
{
#ifdef _WIN64
	uint8_t *lea = img() + RVA_ENTRY_BASE_LEA;
	int32_t disp;
	memcpy(&disp, lea + 3, 4);
	return lea + 7 + disp;
#else
	uint8_t *at;
	memcpy(&at, img() + RVA_ENTRY_BASE_IMM, 4);
	return at;
#endif
}

// The database's own lookup, as DB_AddXAsset does it: per character tolower, '\' as '/', h = h * 31 + c from h = type; 37,000 buckets of 16-bit entry
// indices, chained by the entry's E_NEXT.
static uint8_t *find_entry(int type, const char *name)
{
	uint8_t *base = entry_pool();
	uint32_t h = (uint32_t)type;
	for (const char *p = name; *p; p++) {
		int c = (unsigned char)*p;
		if (c >= 'A' && c <= 'Z')
			c += 32;
		h = h * 31 + (uint32_t)(c == '\\' ? '/' : c);
	}
	int (*same)(const char *, const char *) = (int (*)(const char *, const char *))(img() + RVA_NAME_CMP);
	uint16_t idx = *(uint16_t *)(img() + RVA_HASH_TABLE + (size_t)(h % 37000) * 2);
	for (int n = 0; idx && n < 65536; n++) {
		uint8_t *e = base + (size_t)idx * ENTRY_SIZE;
		if (*(int *)e == type && same(asset_name(e), name) == 0)
			return e;
		idx = *(uint16_t *)(e + E_NEXT);
	}
	return NULL;
}

const uint8_t *looks_find_header(int type, const char *name)
{
	uint8_t *e = find_entry(type, name);
	return e ? *(uint8_t **)(e + E_HEADER) : NULL;
}

static const char *zone_name(unsigned index)
{
	return index < 64 ? (const char *)(img() + RVA_ZONE_NAMES + (size_t)index * ZONE_STRIDE) : "?";
}

// The zones whose registration is filtered: the catalog's source zone loading now, the add-on's own zones, the QA's zones.
static int is_source_zone(const char *name)
{
	if ((build_zone[0] && _stricmp(name, build_zone) == 0) || _strnicmp(name, LOOKS_ZONE_PREFIX, sizeof(LOOKS_ZONE_PREFIX) - 1) == 0)
		return 1;
	for (int i = 0; i < zone_count; i++)
		if (_stricmp(name, zones[i]) == 0)
			return 1;
	return 0;
}

// DB_AddXAsset, while one of the add-on's zones loads (the zone being loaded is named at RVA_ZONE_INDEX). The 36 callers store the returned entry's header
// (+8) where the zone keeps that asset's pointer; two (menu, xmodel) pass it on once more.
static void *filter_add_one(int type, void **header)
{
	if (!filtering || (unsigned)type >= 43 || !header || !*header || !is_source_zone(zone_name(*(uint32_t *)(img() + RVA_ZONE_INDEX))))
		return add_original(type, header);
	struct { int type; void *header; } asset = {type, *header};
	const char *name = asset_name(&asset);
	if (!name || name[0] == ',') // a reference to an asset of another zone: the database's own way
		return add_original(type, header);
	if (is_world(type) || type == T_RAWFILE) {
		// left out: the zone keeps it in its memory, nothing finds it by name. The world's release functions (rva table 0x3c0220) are not called: they
		// clear the running level's world (gfx_map frees the global world buffers, col_map clears the global collision state).
		InterlockedIncrement(&left_out[type]);
		uint8_t *f = fake[InterlockedIncrement(&fake_next) & 63];
		memset(f, 0, 16);
		*(int *)f = type;
		*(void **)(f + E_HEADER) = *header;
		return f;
	}
	uint8_t *e = find_entry(type, name);
	if (e && e[E_ZONE]) { // the level's own (zone 0 is a default asset standing in for a missing one: that one the new asset fills, the database's own way)
		InterlockedIncrement(&kept[type]);
		void (*release)(void *) = ((void (**)(void *))(img() + RVA_RELEASE_TABLE))[type];
		if (release)
			release(*header); // what DB_AddXAsset does with a duplicate of the same zone priority
		*header = *(void **)(e + E_HEADER);
		return e;
	}
	if (e && type == T_XMODEL_SURFS) { // zone 0: the stub an unload leaves (a copy of the type's default under the asset's name: DB_UnloadXZone with
		// createDefault). The database fills it with this asset only in DB_PostLoadXZone (DB_DelayedCloneXAsset) and answers the stub now. Other
		// assets keep a pointer to the stub, which is filled before the room wears anything (room_step_f calls DB_PostLoadXZone); but an XModel
		// copies its LODs' surfaces from its XModelSurfs as it loads, and an own zone loaded again after the room started over gave its model the
		// default's surfaces (QA 2026-12-15). So the zone gets this XModelSurfs as its own, in memory of the add-on: the asset as loaded is in the
		// zone's TEMP block, which the next asset takes (handed back as it was, every LOD of the model had the last LOD's surfaces: QA 2026-12-15).
		const int size = ((int (*)(int))(img() + RVA_DB_TYPE_SIZE))(type);
		uint8_t *mine = size > 0 && size <= 0x100 ? (uint8_t *)malloc((size_t)size) : NULL;
		if (mine) {
			memcpy(mine, *header, (size_t)size);
			add_original(type, header);
			InterlockedIncrement(&over_stub[type]);
			uint8_t *f = fake[InterlockedIncrement(&fake_next) & 63];
			memset(f, 0, 16);
			*(int *)f = type;
			*(void **)(f + E_HEADER) = mine;
			return f;
		}
	}
	if (e)
		InterlockedIncrement(&over_stub[type]);
	InterlockedIncrement(&added[type]);
	return add_original(type, header);
}

// ---- A source zone's load ends at the last model the build wants from it. A zone file is one compressed stream, its assets in the order of its asset list
// (DB_LoadXFileInternal: the list is read first, then each entry's asset in turn; an entry whose pointer is NULL has no data and reads nothing), and an asset
// comes after everything it needs. The characters lie near the start of a level's file (1 to 17 percent into the stream; the level's world, sounds and
// effects follow), so reading on to the end was most of the first build: 2.3 GB of files for 322 models (owner, 2026-12-22: a level's load with the fitting
// room took very long on a Celeron N4020). When the last wanted model registers, the entries after the one being loaded get a NULL pointer: the loader's
// loop goes through them reading nothing and ends the file its own way (it waits for the read in flight, as at the end of any file).
#define T_XMODEL 4
static int want[MAX_MODELS];    // the catalog lines the build wants from build_zone
static uint8_t want_seen[MAX_MODELS];
static int want_count;
static volatile LONG want_left; // (0: nothing is cut)
static volatile LONG cut_at, cut_of; // the entry the load stopped after, of how many (cut_at 0: read to the end, -1: the list was not where it is known)
static int readable(const void *p, size_t n);

static void want_models(const char *zone)
{
	want_count = 0;
	for (int i = 0; i < catalog_count; i++)
		if (!_stricmp(catalog[i].zone, zone) && build_now(i)) {
			want_seen[want_count] = 0;
			want[want_count++] = i;
		}
	InterlockedExchange(&cut_at, 0);
	InterlockedExchange(&cut_of, 0);
	char qa[8];
	const int whole = GetEnvironmentVariableA("MW2COOP_QA_FULLREAD", qa, sizeof(qa)) && qa[0] == '1'; // (QA: every source zone read to its end, as before)
	InterlockedExchange(&want_left, whole ? 0 : want_count);
}

static void cut_rest(void)
{
	uint8_t *list = img() + RVA_XASSET_LIST;
	const int count = *(const int *)(list + XL_COUNT);
	uint8_t *assets = *(uint8_t **)(list + XL_ASSETS), *cur = *(uint8_t **)(img() + RVA_VAR_XASSET);
	if (count <= 0 || count > 4000000 || !readable(assets, (size_t)count * XA_SIZE) || cur < assets || cur >= assets + (size_t)count * XA_SIZE ||
	    (size_t)(cur - assets) % XA_SIZE) {
		InterlockedExchange(&cut_at, -1);
		return;
	}
	for (uint8_t *p = cur + XA_SIZE; p < assets + (size_t)count * XA_SIZE; p += XA_SIZE)
		*(void **)(p + XA_HEADER) = NULL;
	InterlockedExchange(&cut_of, count);
	InterlockedExchange(&cut_at, (LONG)((size_t)(cur - assets) / XA_SIZE) + 1);
}

static void *filter_add(int type, void **header)
{
	int line = -1;
	if (type == T_XMODEL && want_left > 0 && header && *header && build_zone[0] && !_stricmp(zone_name(*(uint32_t *)(img() + RVA_ZONE_INDEX)), build_zone)) {
		struct { int type; void *header; } asset = {type, *header};
		const char *name = asset_name(&asset);
		for (int i = 0; name && i < want_count && line < 0; i++)
			if (!want_seen[i] && !_stricmp(catalog[want[i]].model, name))
				line = i;
	}
	void *e = filter_add_one(type, header);
	if (line >= 0) { // registered now, with everything it needs: the last one ends the load
		want_seen[line] = 1;
		if (InterlockedDecrement(&want_left) == 0)
			cut_rest();
	}
	return e;
}

#ifdef _WIN64
// The fatal error box's text goes into the log too (64 bits: the 32-bit function lies in the code the exe checks) (a full pool or table ends the game through it, not through Com_Error, and the log had only "process exit").
static void (*sys_error_original)(const char *, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
static void sys_error_logged(const char *fmt, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f)
{
	char text[400];
	if (fmt && !IsBadStringPtrA(fmt, 8)) {
		wsprintfA(text, fmt, a, b, c, d);
		log_printf("looks: fatal error: %.300s", text);
	}
	sys_error_original(fmt, a, b, c, d, e, f);
}
#endif

// Whether <game>\zone\<any language>\<zone>.ff is there, or for the add-on's own zones <game>\mw2coop\looks\cache\<zone>.ff (a zone the game cannot
// find would end the level's load).
static int zone_file_exists(const char *zone)
{
	char dir[MAX_PATH], path[MAX_PATH];
	const DWORD got = GetModuleFileNameA(NULL, dir, sizeof(dir));
	char *slash = got && got < sizeof(dir) ? strrchr(dir, '\\') : NULL;
	if (!slash)
		return 0;
	*slash = 0;
	if (_strnicmp(zone, LOOKS_ZONE_PREFIX, sizeof(LOOKS_ZONE_PREFIX) - 1) == 0) {
		snprintf(path, sizeof(path), "%s\\mw2coop\\looks\\cache\\%s.ff", dir, zone);
		return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
	}
	snprintf(path, sizeof(path), "%s\\zone\\*", dir);
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(path, &fd);
	int found = 0;
	if (h == INVALID_HANDLE_VALUE)
		return 0;
	do {
		if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.') {
			snprintf(path, sizeof(path), "%s\\zone\\%s\\%s.ff", dir, fd.cFileName, zone);
			found = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
		}
	} while (!found && FindNextFileA(h, &fd));
	FindClose(h);
	return found;
}

// DB_SyncXAssets, with the waiting part answering Windows: the game's own Sys_SyncDatabase blocks the main thread, and the museum's seconds made Windows mark
// the game's window "not responding" (owner, 2026-12-15). The same event is waited for in 10 ms steps, the main thread looking at its message queue between
// them (PM_NOREMOVE: nothing is taken from the game); one wait that succeeds, as the game's own (whatever kind of event it is). The render thread draws the
// loading screen meanwhile, as in the game's own wait. (The ready event of Sys_IsDatabaseReady is another one and is not set by then: a wait on it never ended.)
static void wait_for_zones(void)
{
	uint8_t *b = img();
	if (((int (*)(void))(b + RVA_DB_READY))())
		return; // (DB_SyncXAssets does nothing either then)
	((void (*)(void))(b + RVA_REMOTE_BEGIN))();
	HANDLE done = *(HANDLE *)(b + RVA_DB_DONE_EVENT);
	for (;;) {
		const DWORD r = WaitForSingleObject(done, 10);
		if (r != WAIT_TIMEOUT)
			break;
		MSG msg;
		PeekMessageA(&msg, NULL, 0, 0, PM_NOREMOVE);
	}
	((void (*)(void))(b + RVA_REMOTE_END))();
	((void (*)(void))(b + RVA_DB_POST_LOAD))();
}

static int free_entries(void)
{
	void **p = *(void ***)(img() + RVA_ENTRY_FREE);
	int n = 0;
	while (p && n < 70000) {
		p = (void **)*p;
		n++;
	}
	return n;
}

static void room_step_f(void); // the fitting room (below)
static void hold_install(void);
static DWORD WINAPI room_watch(LPVOID unused);
static cmd_function_t room_commands[] = {
	{NULL, "mw2coop_looks_step", NULL, NULL, room_step_f CMD_NODE_FLAG},
};

// DB_LoadXAssets hooked: db_load_hooked first, the game's own through db_load_original.
static int load_hook(void)
{
#ifdef _WIN64
	static const uint8_t load_head[] = {0x48, 0x8b, 0xc4, 0x44, 0x89, 0x40, 0x18}; // mov rax, rsp; mov [rax+18h], r8d
	return hook_function_near(img() + RVA_DB_LOAD_XASSETS, load_head, sizeof(load_head), (void *)db_load_hooked, (void **)&db_load_original);
#else
	// sub esp, 10h; call 0x43b4e0: the call is relative to its place, so the way back is written here: sub esp, 10h; mov eax, 0x43b4e0; call eax; push the
	// next instruction's address; ret
	uint8_t *at = img() + RVA_DB_LOAD_XASSETS;
	static const uint8_t head[] = {0x83, 0xec, 0x10, 0xe8};
	int32_t rel;
	memcpy(&rel, at + 4, 4);
	if (memcmp(at, head, sizeof(head)) || at + 8 + rel != img() + RVA_DB_LOAD_FIRST)
		return 0;
	uint8_t back[] = {0x83, 0xec, 0x10, 0xb8, 0, 0, 0, 0, 0xff, 0xd0, 0x68, 0, 0, 0, 0, 0xc3};
	const uint32_t first = (uint32_t)(uintptr_t)(img() + RVA_DB_LOAD_FIRST), next = (uint32_t)(uintptr_t)(at + 8);
	memcpy(back + 4, &first, 4);
	memcpy(back + 11, &next, 4);
	uint8_t *page = hook_code(back, sizeof(back));
	if (!page)
		return 0;
	*(void **)&db_load_original = page;
	hook_jump(at, 8, (void *)db_load_hooked, 0x90);
	return 1;
#endif
}

void looks_install(void)
{
	if (!active)
		return;
#ifdef _WIN64
	static const uint8_t add_head[] = {0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x55, 0x56, 0x57, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
#else
	static const uint8_t add_head[] = {0x83, 0xec, 0x14, 0x8b, 0x44, 0x24, 0x1c}; // sub esp, 14h; mov eax, [esp+1ch]
#endif
	int add_hooked;
#ifndef _WIN64
	uint8_t *add_at = img() + RVA_DB_ADD_XASSET;
	if (game_is_iw4x() && add_at[0] == 0xe9) // the iw4x-sp client's own hook (its assets component: jmp to a function of its own, which sees each asset and goes on at
		// +7): the filter comes first and calls the client's function as the original, entered as the game's would be
		add_hooked = hook_call(add_at, (void *)filter_add, (void **)&add_original);
	else
#endif
		add_hooked = hook_function(img() + RVA_DB_ADD_XASSET, add_head, sizeof(add_head), (void *)filter_add, (void **)&add_original);
	if (!add_hooked) {
		active = 0; // a second level's world in the database ends the game: no source zone is loaded without the filter
		log_printf("looks: the asset registration could not be hooked: the add-on is off");
		return;
	}
#ifdef _WIN64
	static const uint8_t err_head[] = {0x48, 0x89, 0x4c, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x4c, 0x89, 0x44, 0x24, 0x18};
	hook_function(img() + RVA_SYS_ERROR, err_head, sizeof(err_head), (void *)sys_error_logged, (void **)&sys_error_original);
#endif
	log_printf("looks: the source zones' registration is filtered (their world and scripts left out, the level's assets kept)");
	looks_zone_install();
	if (!load_hook())
		log_printf("looks: the zone loader could not be hooked: the room's zones go only at the next level's start");
	for (size_t i = 0; i < sizeof(room_commands) / sizeof(room_commands[0]); i++)
		game_add_command(&room_commands[i]);
	if (catalog_count) {
		hold_install();
		CloseHandle(CreateThread(NULL, 0, room_watch, NULL, 0, NULL));
	}
}

// loaded_sound is extended beside its pool (as zones.c does for a co-op level: its 650 more, and 512 here); the larger pools are made in looks_early. No other
// pool may be extended beside its array: the renderer sorts materials by their index in the material pool (the comparison at rva 0x49540 takes each material
// by index, rva 0xefc20), and materials beside the pool crashed the render thread (QA 2026-12-15). What the source zones leave of each pool is logged.
static int pool_free(int type)
{
	void **head = ((void ***)(img() + RVA_POOLS))[type];
	void **p = head ? (void **)*head : NULL;
	int n = 0;
	while (p && n < 100000) {
		p = (void **)*p;
		n++;
	}
	return n;
}

static void extend_pools(void)
{
	zones_pool_extend_once(13, 512); // loaded_sound (1350, + 650 in a co-op level): the museum alone adds 207
}

// Whether the level is that zone, or a Spec Ops map on it (so_<op>_<zone>): then its assets are loaded already.
static int level_is(const char *map, const char *zone)
{
	const size_t zl = strlen(zone), ml = strlen(map);
	return _stricmp(map, zone) == 0 || (ml > zl + 1 && map[ml - zl - 1] == '_' && _stricmp(map + ml - zl, zone) == 0);
}


// ---- The catalog's own zones, built once. A model is done when its zone is there (cache\looks_<model>.ff) or the index (cache\index.txt) says why it
// could not be built. The index's first line is the stamp: the writer's version and the game exe's size and time; with another stamp (a new writer, another
// game build) the old zones are deleted and everything is built again.
#define LOOKS_WRITER_VERSION 1
// The source zones load with a zone flag of their own, 0x20: the game's zones have 1 (code), 2 (menu), 4 (level), and unloads by 6 (a new level) or 0x1e; the
// unload by 0x20 (DB_LoadXAssets with free flags 0x20, the game's own way) takes out only them, and their memory with them (rva 0xf19e0, per flag bit).
#define BUILD_FLAG 0x20
#define MAX_FAILED 512
static struct {
	char model[64], why[120];
} failed[MAX_FAILED];
static int failed_count;

static int cache_file(char *out, size_t n, const char *file)
{
	char dir[MAX_PATH];
	const DWORD got = GetModuleFileNameA(NULL, dir, sizeof(dir));
	char *slash = got && got < sizeof(dir) ? strrchr(dir, '\\') : NULL;
	if (!slash)
		return 0;
	*slash = 0;
	return snprintf(out, n, "%s\\mw2coop\\looks\\cache\\%s", dir, file) < (int)n;
}

static void stamp(char *out, size_t n)
{
	char exe[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA fa;
	const DWORD got = GetModuleFileNameA(NULL, exe, sizeof(exe));
	if (!got || got >= sizeof(exe) || !GetFileAttributesExA(exe, GetFileExInfoStandard, &fa))
		memset(&fa, 0, sizeof(fa));
	snprintf(out, n, "stamp %d %lu %lu %lu", LOOKS_WRITER_VERSION, (unsigned long)fa.nFileSizeLow, (unsigned long)fa.ftLastWriteTime.dwHighDateTime,
		 (unsigned long)fa.ftLastWriteTime.dwLowDateTime);
}

static void delete_zones(const char *pattern)
{
	char path[MAX_PATH], one[MAX_PATH];
	WIN32_FIND_DATAA fd;
	if (!cache_file(path, sizeof(path), pattern))
		return;
	HANDLE h = FindFirstFileA(path, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
		if (cache_file(one, sizeof(one), fd.cFileName))
			DeleteFileA(one);
	while (FindNextFileA(h, &fd));
	FindClose(h);
}

static void index_read(void)
{
	char path[MAX_PATH], line[256], want[96];
	failed_count = 0;
	stamp(want, sizeof(want));
	FILE *f = cache_file(path, sizeof(path), "index.txt") ? fopen(path, "r") : NULL;
	int same = f && fgets(line, sizeof(line), f) && strncmp(line, want, strlen(want)) == 0 && (line[strlen(want)] == '\n' || !line[strlen(want)]);
	if (same)
		while (failed_count < MAX_FAILED && fgets(line, sizeof(line), f)) {
			char *kind = strtok(line, " \r\n"), *model = strtok(NULL, " \r\n"), *why = strtok(NULL, "\r\n");
			if (kind && model && !strcmp(kind, "failed") && strlen(model) < sizeof(failed[0].model)) {
				lstrcpynA(failed[failed_count].model, model, sizeof(failed[0].model));
				lstrcpynA(failed[failed_count].why, why ? why : "", sizeof(failed[0].why));
				failed_count++;
			}
		}
	if (f)
		fclose(f);
	if (!same) { // another writer or game build (or none yet): what is there is not used
		delete_zones(LOOKS_ZONE_PREFIX "*.ff");
		delete_zones("rt_*.ff");
	}
}

static void index_write(void)
{
	char path[MAX_PATH], line[96];
	if (cache_file(path, sizeof(path), "")) { // (the folder is not there before the first own zone is written)
		path[strlen(path) - 1] = 0;
		CreateDirectoryA(path, NULL);
	}
	if (!cache_file(path, sizeof(path), "index.txt"))
		return;
	FILE *f = fopen(path, "w");
	if (!f)
		return;
	stamp(line, sizeof(line));
	fprintf(f, "%s\n", line);
	for (int i = 0; i < failed_count; i++)
		fprintf(f, "failed %s %s\n", failed[i].model, failed[i].why);
	fclose(f);
}

static int zone_built(const char *model)
{
	char file[96], path[MAX_PATH];
	snprintf(file, sizeof(file), LOOKS_ZONE_PREFIX "%s.ff", model);
	return cache_file(path, sizeof(path), file) && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

static int model_done(const char *model)
{
	for (int i = 0; i < failed_count; i++)
		if (!_stricmp(failed[i].model, model))
			return 1;
	return zone_built(model);
}

static void model_failed(const char *model, const char *why)
{
	if (failed_count < MAX_FAILED) {
		lstrcpynA(failed[failed_count].model, model, sizeof(failed[0].model));
		lstrcpynA(failed[failed_count].why, why, sizeof(failed[0].why));
		for (char *c = failed[failed_count].why; *c; c++)
			if (*c == '\n' || *c == '\r')
				*c = ' ';
		failed_count++;
	}
}

static void answer_windows(void)
{
	MSG msg;
	PeekMessageA(&msg, NULL, 0, 0, PM_NOREMOVE);
}

// The entries a source zone's load adds, and their in-use marks. Some of a source zone's assets are marked in use while it is loaded (models, their surfaces,
// materials, shaders and images: 33 to 1,416 a zone; the entry's byte +0x11, set by the database's lookups). Its unload (DB_UnloadXZone with createDefault,
// KisakCOD db_registry.cpp) leaves each such entry a copy of the default under its own name, and the free pass after it (DB_FreeUnusedResources) keeps an
// entry in use and the script string of its name: about 4,300 entries and 4,700 strings after the whole build, until the next level clears the marks
// (Com_Restart: DB_ReleaseXAssets). Wolverines! (invasion) loads its scripts right after the build and needs nearly the whole script string table: a fresh
// install's first level there ran out of it, "exceeded maximum number of script strings", both games of a network pair down (the release check of 1.8.0,
// 2026-12-18). The build runs while the level is held, before its scripts: nothing of the level holds an entry that came after the source zone's load,
// so before the unload those entries lose their marks, and the free pass takes them with their names (after the build 6,816 strings, 6,929 before it).
static uint8_t entries_before[65536 / 8];
static void mark_entries(void)
{
	uint8_t *base = entry_pool();
	memset(entries_before, 0, sizeof(entries_before));
	for (int bucket = 0; bucket < 37000; bucket++) {
		uint16_t idx = *(uint16_t *)(img() + RVA_HASH_TABLE + (size_t)bucket * 2);
		for (int k = 0; idx && k < 65536; k++) {
			entries_before[idx >> 3] |= (uint8_t)(1 << (idx & 7));
			idx = *(uint16_t *)(base + (size_t)idx * ENTRY_SIZE + E_NEXT);
		}
	}
}
static int release_new_entries(void)
{
	uint8_t *base = entry_pool();
	int n = 0;
	for (int bucket = 0; bucket < 37000; bucket++) {
		uint16_t idx = *(uint16_t *)(img() + RVA_HASH_TABLE + (size_t)bucket * 2);
		for (int k = 0; idx && k < 65536; k++) {
			uint8_t *e = base + (size_t)idx * ENTRY_SIZE;
			if (!(entries_before[idx >> 3] & (1 << (idx & 7))) && e[E_INUSE]) {
				e[E_INUSE] = 0;
				n++;
			}
			idx = *(uint16_t *)(e + E_NEXT);
		}
	}
	return n;
}

#ifndef _WIN64
// The 32-bit game has 4 GB of addresses for everything, the driver's and Steam's included: what is left, and the largest piece, for the log.
static void log_addresses(const char *when)
{
	MEMORY_BASIC_INFORMATION mi;
	size_t all = 0, largest = 0;
	for (uint8_t *at = NULL; VirtualQuery(at, &mi, sizeof(mi)); ) {
		if (mi.State == MEM_FREE) {
			all += mi.RegionSize;
			if (mi.RegionSize > largest)
				largest = mi.RegionSize;
		}
		uint8_t *next = (uint8_t *)mi.BaseAddress + mi.RegionSize;
		if (next <= at)
			break;
		at = next;
	}
	log_printf("looks: free addresses %s: %u MB, the largest piece %u MB", when, (unsigned)(all >> 20), (unsigned)(largest >> 20));
}
#else
#define log_addresses(when) ((void)0)
#endif

static int model_in(const char *name);
static int moved_back; // moved models whose zone had them not: built from their catalog zone in another round

// Once: the moved models get their cheaper zone, the hands built later their mark.
static void sources_apply(void)
{
	static int done;
	if (done)
		return;
	done = 1;
	char qa[8] = "";
	const int all_now = GetEnvironmentVariableA("MW2COOP_QA_HANDSNOW", qa, sizeof(qa)) && qa[0] == '1';
	int moved = 0, late = 0;
	for (int i = 0; i < catalog_count; i++) {
		for (size_t j = 0; j < sizeof(source_moved) / sizeof(source_moved[0]); j++)
			if (!_stricmp(catalog[i].model, source_moved[j].model) && _stricmp(catalog[i].zone, source_moved[j].zone) && zone_file_exists(source_moved[j].zone)) {
				lstrcpynA(catalog_zone[i], catalog[i].zone, sizeof(catalog_zone[0]));
				lstrcpynA(catalog[i].zone, source_moved[j].zone, sizeof(catalog[0].zone));
				moved++;
			}
		for (size_t j = 0; !all_now && j < sizeof(hands_later) / sizeof(hands_later[0]); j++)
			if (!_stricmp(catalog[i].model, hands_later[j]))
				later[i] = 1, late++;
	}
	log_printf("looks: %d models are built from a cheaper zone than the catalog's, %d first-person hands are built later%s", moved, late,
		   all_now ? " (QA: none, MW2COOP_QA_HANDSNOW)" : "");
}

// The hands built later that a kept choice names: the dvars the level script takes the players' choice from at the level's start (the split screen's
// last one, a network game's: maps\_mw2coop_looks). Both players' on both PCs of a network game, as everything else they wear is on both.
static void hands_asked(void)
{
	static const char *const dvars[2] = {"mw2coop_looks_saved", "mw2coop_looks_net"};
	memset(asked, 0, sizeof(asked));
	char mode[8] = "";
	if (game_dvar_raw("mw2coop_looks_mode", mode, sizeof(mode)) && mode[0] == '0' && !mode[1])
		return; // (the lobby's Change of looks is off: the mission's own)
	for (int d = 0; d < 2; d++) {
		char v[96] = "";
		int s[6] = {0, 0, 0, 0, 0, 0};
		if (!game_dvar_raw(dvars[d], v, sizeof(v)))
			continue;
		for (char *c = v; *c; c++)
			if (*c == '_')
				*c = ' ';
		if (sscanf(v, "%d %d %d %d %d %d", &s[0], &s[1], &s[2], &s[3], &s[4], &s[5]) < 6)
			continue;
		for (int n = 0; n < 2; n++)
			if (s[4 + n] > 0 && s[4 + n] <= hands_count && later[hands_list[s[4 + n] - 1]])
				asked[hands_list[s[4 + n] - 1]] = 1;
	}
}

// The hands built later that the level itself has: written from it (its images were kept while it loaded: looks_level_begin). One that cannot be written
// stays for its own zone.
static int build_level_hands(void)
{
	int k = 0;
	for (int i = 0; i < catalog_count; i++) {
		char msg[400];
		if (!later[i] || model_done(catalog[i].model) || !model_in(catalog[i].model))
			continue;
		if (looks_zone_build(4, catalog[i].model, LOOKS_ZONE_PREFIX, msg, sizeof(msg))) {
			k++;
			log_printf("looks: %s: built from the level itself", catalog[i].model);
		} else
			log_printf("looks: %s is in the level but could not be built from it: %s", catalog[i].model, msg);
		answer_windows();
	}
	return k;
}

// The models of one source zone that are not done yet, written from it (it is loaded: the level itself, or loaded here with BUILD_FLAG and unloaded after).
static void build_from(const char *zone, int here, int *ok, int *bad)
{
	const DWORD t0 = GetTickCount();
	int n = 0, k = 0, more = 0;
	for (int i = 0; i < catalog_count; i++)
		n += !_stricmp(catalog[i].zone, zone) && build_now(i);
	if (!n)
		return;
	if (!here) {
		if (!zone_file_exists(zone)) {
			for (int i = 0; i < catalog_count; i++)
				if (!_stricmp(catalog[i].zone, zone) && build_now(i))
					model_failed(catalog[i].model, "its zone is not in this game's zone folder");
			*bad += n;
			log_printf("looks: zone %s is not in this game's zone folder: its %d models are not built", zone, n);
			return;
		}
		wait_for_zones();
		mark_entries();
		looks_zone_capture_reset();
		looks_zone_capture(1);
		lstrcpynA(build_zone, zone, sizeof(build_zone));
		XZoneInfo_looks load = {build_zone, BUILD_FLAG, 0};
		looks_zone_textures(0);
		want_models(zone);
		InterlockedExchange(&filtering, 1);
		((db_load_t)(img() + RVA_DB_LOAD_XASSETS))(&load, 1, 0);
		wait_for_zones();
		InterlockedExchange(&filtering, 0);
		InterlockedExchange(&want_left, 0);
		looks_zone_textures(1);
	}
	log_addresses("with that zone in");
	const DWORD t1 = GetTickCount();
	for (int i = 0; i < catalog_count; i++) {
		if (_stricmp(catalog[i].zone, zone) || model_done(catalog[i].model))
			continue;
		char msg[400];
		if (!build_now(i)) { // hands for later that this load brought in on its way to the ones asked for: written too
			if (model_in(catalog[i].model) && looks_zone_build(4, catalog[i].model, LOOKS_ZONE_PREFIX, msg, sizeof(msg)))
				more++;
			continue;
		}
		if (catalog_zone[i][0] && !model_in(catalog[i].model)) { // this game's file of the zone has not the model: its catalog zone, in the next round
			log_printf("looks: %s is not in %s here: built from %s, the catalog's zone", catalog[i].model, zone, catalog_zone[i]);
			lstrcpynA(catalog[i].zone, catalog_zone[i], sizeof(catalog[0].zone));
			catalog_zone[i][0] = 0;
			moved_back++;
			n--;
			continue;
		}
		int bones = 0, verts = 0, tris = 0;
		if (transplant_measure(catalog[i].model, &bones, &verts, &tris))
			log_printf("looks: measure %s %s: %d bones, LOD0 %d vertices, %d triangles", catalog[i].model, zone, bones, verts, tris);
		if (looks_zone_build(4, catalog[i].model, LOOKS_ZONE_PREFIX, msg, sizeof(msg))) {
			k++;
		} else {
			model_failed(catalog[i].model, msg);
			log_printf("looks: %s from %s: not built: %s", catalog[i].model, zone, msg);
		}
		answer_windows();
	}
	const DWORD t2 = GetTickCount();
	int released = 0;
	if (!here) {
		released = release_new_entries();
		XZoneInfo_looks unload = {NULL, 0, BUILD_FLAG};
		((db_load_t)(img() + RVA_DB_LOAD_XASSETS))(&unload, 1, 0);
		build_zone[0] = 0;
	}
	*ok += k + more;
	*bad += n - k;
	char read[96] = "";
	if (!here && cut_at > 0)
		snprintf(read, sizeof(read), ", read up to asset %ld of %ld", (long)cut_at, (long)cut_of);
	else if (!here)
		snprintf(read, sizeof(read), cut_at < 0 ? ", read whole: the asset list was not found" : ", read whole");
	char also[64] = "";
	if (more)
		snprintf(also, sizeof(also), " and %d hands for later", more);
	log_printf("looks: %s: %d of %d models built%s (%s %lu ms%s, written in %lu ms, unloaded in %lu ms, %d of its entries let go)", zone, k, n, also,
		   here ? "the level itself," : "loaded in", (unsigned long)(t1 - t0), read, (unsigned long)(t2 - t1), (unsigned long)(GetTickCount() - t2), released);
}

// The own zones of models the catalog no longer has (a model taken out of it, as the far crowds' low-poly characters on 2026-12-15) are deleted.
static void drop_old_zones(void)
{
	char path[MAX_PATH], one[MAX_PATH];
	WIN32_FIND_DATAA fd;
	if (!cache_file(path, sizeof(path), LOOKS_ZONE_PREFIX "*.ff"))
		return;
	HANDLE h = FindFirstFileA(path, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	int dropped = 0;
	do {
		const size_t pre = sizeof(LOOKS_ZONE_PREFIX) - 1, len = strlen(fd.cFileName);
		if (len <= pre + 3)
			continue;
		char model[96];
		lstrcpynA(model, fd.cFileName + pre, (int)(len - pre - 3 + 1) < (int)sizeof(model) ? (int)(len - pre - 3 + 1) : (int)sizeof(model));
		int listed = 0;
		for (int i = 0; i < catalog_count && !listed; i++)
			listed = !_stricmp(catalog[i].model, model);
		if (!listed && cache_file(one, sizeof(one), fd.cFileName) && DeleteFileA(one))
			dropped++;
	} while (FindNextFileA(h, &fd));
	FindClose(h);
	if (dropped)
		log_printf("looks: %d own zones of models the catalog no longer has: deleted", dropped);
}

// The script string table's use, for the log: SL_GetStringOfSize (rva 0x21af60) keeps a hash table at rva 0x1568280, 65536 entries {status_next, prev},
// a used one with a status bit of 0x30000.
#ifdef _WIN64
#define RVA_SL_HASH XR(0x1568280)
#else
#define RVA_SL_HASH XRA(0x128be00)
#endif
static int strings_used(void)
{
	const uint32_t *t = (const uint32_t *)(img() + RVA_SL_HASH);
	int used = 0;
	for (int h = 1; h < 65536; h++)
		used += (t[h * 2] & 0x30000) != 0;
	return used;
}

static void build_catalog(const char *map)
{
	if (!catalog_count)
		return;
	sources_apply();
	index_read();
	drop_old_zones();
	hands_asked();
	int missing = 0, waiting = 0, level_has = 0;
	for (int i = 0; i < catalog_count; i++) {
		missing += build_now(i);
		waiting += later[i] && !model_done(catalog[i].model);
	}
	if (waiting) { // (the level's own zones in: which of them it has. The level waits for its zones a moment later anyway: looks_level_zones)
		wait_for_zones();
		for (int i = 0; i < catalog_count; i++)
			level_has += later[i] && !model_done(catalog[i].model) && model_in(catalog[i].model);
	}
	if (!missing && !level_has) {
		if (waiting)
			log_printf("looks: %d first-person hands are not built yet: each with a level that has it, or when a player has chosen it", waiting);
		return;
	}
	log_printf("looks: building the own zones of %d of the catalog's %d models (once); of the %d first-person hands left for later the level has %d", missing,
		   catalog_count, waiting, level_has);
	// The index, with its stamp, is there from the build's start and after each source zone: without it index_read deletes every own zone, so a first
	// build that was cut short (a slow PC's player closing a game that seemed stuck) began again from nothing at each start.
	index_write();
	wait_for_zones(); // the level's own zones first (a source zone that is the level itself is built from them)
	const int strings_before = strings_used();
	const DWORD t0 = GetTickCount();
	int ok = 0, bad = 0;
	char qa[8];
	const int stop_after = GetEnvironmentVariableA("MW2COOP_QA_BUILD_STOP", qa, sizeof(qa)) ? atoi(qa) : 0; // (QA: the game ends after that many source zones)
	int zones_done = 0;
	if (level_has)
		ok += build_level_hands();
	moved_back = 0;
	for (int round = 0; round < 2 && (!round || moved_back); round++) { // (the second round: moved models their zone had not, from their catalog zone)
		moved_back = 0;
		for (int pass = 0; pass < 2; pass++) // the level's own zone first: its images were kept while it loaded (looks_level_begin)
			for (int i = 0; i < catalog_count; i++) {
				int first = 1;
				for (int j = 0; j < i && first; j++)
					first = _stricmp(catalog[j].zone, catalog[i].zone) != 0;
				if (first && level_is(map, catalog[i].zone) == !pass) {
					const int failed_before = failed_count;
					build_from(catalog[i].zone, !pass, &ok, &bad);
					if (failed_count != failed_before)
						index_write();
					if (stop_after && ++zones_done == stop_after) { // as a player closing the game during the build: nothing is finished or cleaned up
						log_printf("looks: QA: the game ends after %d source zones (MW2COOP_QA_BUILD_STOP)", zones_done);
						TerminateProcess(GetCurrentProcess(), 0);
					}
				}
			}
	}
	looks_zone_capture(0);
	index_write();
	MEMORYSTATUSEX ms = {sizeof(ms), 0, 0, 0, 0, 0, 0, 0, 0};
	GlobalMemoryStatusEx(&ms);
	log_printf("looks: own zones built: %d, not built: %d, in %lu ms; asset table %d free, script strings %d used (%d before the build), free RAM %llu MB", ok, bad,
		   (unsigned long)(GetTickCount() - t0), free_entries(), strings_used(), strings_before, (unsigned long long)(ms.ullAvailPhys >> 20));
}

// DB_LoadXAssets takes at most 8 zones a call: its queue (rva 0xb69450, 0x44 bytes a zone) ends where the table of each type's after-registration function
// begins (rva 0xb69670), and a 9th zone's name was called as a function (QA 2026-12-15: the crash at rva 0xf0763 with "lum_civ_" in rax).
#define LOAD_MAX 8

// QA (MW2COOP_QA_VERIFY=1): every own zone loaded again, 8 at a time with BUILD_FLAG, each model written again from what loaded (rt_<model>.ff) and
// compared with its zone file (the round trip), then unloaded.
static void qa_verify(void)
{
	char v[8] = "";
	if (!GetEnvironmentVariableA("MW2COOP_QA_VERIFY", v, sizeof(v)) || v[0] != '1')
		return;
	static char names[LOAD_MAX][96];
	int pass = 0, fail = 0, absent = 0, i = 0;
	const DWORD t0 = GetTickCount();
	while (i < catalog_count) {
		XZoneInfo_looks load[LOAD_MAX];
		int idx[LOAD_MAX], n = 0;
		for (; i < catalog_count && n < LOAD_MAX; i++)
			if (zone_built(catalog[i].model)) {
				snprintf(names[n], sizeof(names[0]), LOOKS_ZONE_PREFIX "%s", catalog[i].model);
				load[n].name = names[n];
				load[n].alloc_flags = BUILD_FLAG;
				load[n].free_flags = 0;
				idx[n++] = i;
			}
		if (!n)
			break;
		wait_for_zones();
		looks_zone_capture_reset();
		looks_zone_capture(1);
		InterlockedExchange(&filtering, 1);
		((db_load_t)(img() + RVA_DB_LOAD_XASSETS))(load, (uint32_t)n, 0);
		wait_for_zones();
		InterlockedExchange(&filtering, 0);
		for (int k = 0; k < n; k++) {
			const char *model = catalog[idx[k]].model;
			uint8_t *e = find_entry(4, model);
			char msg[400], file[96], path[MAX_PATH];
			if (!e) {
				absent++;
				log_printf("looks: QA: verify %s: not loaded", model);
				continue;
			}
			const long long size = looks_zone_build(4, model, "rt_", msg, sizeof(msg));
			const int same = size && looks_zone_same(LOOKS_ZONE_PREFIX, "rt_", model, msg, sizeof(msg));
			if (same)
				pass++;
			else {
				fail++;
				log_printf("looks: QA: verify %s (in zone %s): FAIL: %s", model, zone_name(e[E_ZONE]), msg);
			}
			snprintf(file, sizeof(file), "rt_%s.ff", model);
			if (cache_file(path, sizeof(path), file))
				DeleteFileA(path);
			answer_windows();
		}
		XZoneInfo_looks unload = {NULL, 0, BUILD_FLAG};
		((db_load_t)(img() + RVA_DB_LOAD_XASSETS))(&unload, 1, 0);
	}
	looks_zone_capture(0);
	log_printf("looks: QA: verify: %d own zones loaded and written again the same, %d different, %d not loaded, in %lu ms", pass, fail, absent,
		   (unsigned long)(GetTickCount() - t0));
}

// ---- The fitting room (maps\_mw2coop_looks.gsc): the players try models on in the running level. What they wear is "<target> <donor> ..." pairs (a target:
// a player's own copy of his co-op body or head, mw2coop_look_b0 ... (src/transplant.c); a donor: a catalog model), made from the level script's choice
// (mw2coop_looks_p1 / p2), or for QA from the dvar mw2coop_looks_wear. A thread of this file (room_watch, every 40 ms) compares it with what is worn and
// starts the main thread's steps, each a few frames after the last (the console's "wait"):
//   1. the own zones of the donors not in yet are loaded (ROOM_FLAG, filtered as all the add-on's zones), beside the ones the room loaded before;
//   2. once their models are in, each target wears its donor (transplant_wear), and a target no longer asked for gets its own back (transplant_undo).
// Zones are only added while a choice moves (a zone unloaded and loaded again gave the models that stayed the default model for a frame: QA 2026-12-15).
// When ROOM_ZONES are in and more are asked for, the room starts over: every target gets its own back, two frames later (the render thread is done with
// a frame before what it drew goes away) all the room's zones are unloaded, and the ones asked for loaded.
// The same thread writes the menu's rows (the strings the level script's hud elements show) and keeps the split screen's choice (cache\choice.txt).
#define ROOM_FLAG BUILD_FLAG
#define ROOM_PAIRS 6 // each player's head, body and first-person hands
static char room_target[400];		    // what the players should wear (room_watch writes it, the steps read it)
static SRWLOCK room_lock = SRWLOCK_INIT;
static char room_want[400], room_have[400]; // (main thread)
static volatile LONG room_queued;
static volatile DWORD room_step_at;
static int room_stage;
static DWORD room_t0;
#define ROOM_ZONES 10 // own zones the room keeps in at once (the game takes 32 zones in all; a level has about ten)
static char room_zone[ROOM_ZONES][96]; // their names (looks_<model>), as DB_LoadXAssets keeps the pointers
static int room_zones;
static int room_reload[ROOM_PAIRS], room_reloads; // (the start over) the donors whose zones are loaded once the room's are out
static DWORD room_t1;

static int room_pairs(const char *list, char target[ROOM_PAIRS][64], char donor[ROOM_PAIRS][64])
{
	char copy[400];
	lstrcpynA(copy, list, sizeof(copy));
	int n = 0;
	char *ctx = NULL;
	for (char *t = strtok_s(copy, " ", &ctx), *d = t ? strtok_s(NULL, " ", &ctx) : NULL; t && d && n < ROOM_PAIRS;
	     t = strtok_s(NULL, " ", &ctx), d = t ? strtok_s(NULL, " ", &ctx) : NULL)
		if (is_name(t) && is_name(d) && strlen(t) < 64 && strlen(d) < 64) {
			lstrcpynA(target[n], t, 64);
			lstrcpynA(donor[n], d, 64);
			n++;
		}
	return n;
}

// a model that is in: its entry holds it under its own name, from a zone. An entry may hold the default model: a lookup of a name that is not in,
// or one whose zone went. The unload leaves the entry a copy of the default under the model's own name, with zone 0 (DB_UnloadXZone with
// createDefault: KisakCOD db_registry.cpp; the entry's zoneIndex is its byte +0x10). Read as in, the body was worn from it after the room started
// over (QA 2026-12-15: 4 surfaces, 1 a LOD, unseen).
// A copy of the default (from the unload, or one a zone has not filled yet: DB_DelayedCloneXAsset) has the default model's surfaces: its first LOD's
// surface pointer (XModel lodInfo[0] +0x60, its surfaces +0x28) is the one of "void", the default model.
#ifdef _WIN64
#define M_LOD0 0x60
#define M_LOD_SURFS 0x28
#else
#define M_LOD0 0x40
#define M_LOD_SURFS 0x24
#endif
static int default_copy(const uint8_t *header)
{
	const uint8_t *e = find_entry(4, "void");
	const uint8_t *def = e ? *(const uint8_t *const *)(e + E_HEADER) : NULL;
	return def && header != def && *(void *const *)(header + M_LOD0 + M_LOD_SURFS) == *(void *const *)(def + M_LOD0 + M_LOD_SURFS);
}

static int model_in(const char *name)
{
	const uint8_t *e = find_entry(4, name);
	const uint8_t *header = e ? *(const uint8_t *const *)(e + E_HEADER) : NULL;
	const char *own = header ? *(const char *const *)header : NULL;
	return own && !_stricmp(own, name) && e[E_ZONE] != 0 && !default_copy(header);
}

// (log) a model's entry: its zone, and whether it holds the default's surfaces
static void entry_state(const char *name, char *out, size_t n)
{
	const uint8_t *e = find_entry(4, name);
	const uint8_t *header = e ? *(const uint8_t *const *)(e + E_HEADER) : NULL;
	if (!header)
		snprintf(out, n, "%s none", name);
	else
		snprintf(out, n, "%s zone %d%s, %d surfaces in LOD0", name, e[E_ZONE], default_copy(header) ? " the default's" : "", *(const uint16_t *)(header + M_LOD0 + 4));
}

static int room_has(const char *donor)
{
	char zone[96];
	snprintf(zone, sizeof(zone), LOOKS_ZONE_PREFIX "%s", donor);
	for (int i = 0; i < room_zones; i++)
		if (!_stricmp(room_zone[i], zone))
			return 1;
	return 0;
}

// the donors of the list whose own zones must come in (not the level's, not in already, built)
static int room_new(char donor[ROOM_PAIRS][64], int n, int *pick)
{
	int k = 0;
	for (int i = 0; i < n; i++) {
		int dup = 0;
		for (int j = 0; j < i; j++)
			dup |= !_stricmp(donor[j], donor[i]);
		if (!dup && !model_in(donor[i]) && !room_has(donor[i]) && zone_built(donor[i]))
			pick[k++] = i;
	}
	return k;
}

static void room_load(char donor[ROOM_PAIRS][64], const int *pick, int k)
{
	if (!k)
		return;
	XZoneInfo_looks load[ROOM_PAIRS];
	for (int i = 0; i < k; i++) {
		snprintf(room_zone[room_zones], sizeof(room_zone[0]), LOOKS_ZONE_PREFIX "%s", donor[pick[i]]);
		load[i].name = room_zone[room_zones++];
		load[i].alloc_flags = ROOM_FLAG; // (unloaded before the level's own: db_load_hooked)
		load[i].free_flags = 0;
	}
	InterlockedExchange(&filtering, 1);
	((db_load_t)(img() + RVA_DB_LOAD_XASSETS))(load, (uint32_t)k, 0);
}

// memory the game has committed and may be read (a field read at an offset this build may not have: nothing read where nothing is)
static int readable(const void *p, size_t n)
{
	MEMORY_BASIC_INFORMATION mi;
	if (!p || !VirtualQuery(p, &mi, sizeof(mi)) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
	    !(mi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
		return 0;
	return (const uint8_t *)p + n <= (const uint8_t *)mi.BaseAddress + mi.RegionSize;
}

// (QA, MW2COOP_QA_NAMESCAN=1) the asset table's entries whose names cannot be read: a lookup in their bucket compares names and reads them
static void name_scan(const char *when)
{
	char qa[4] = "";
	if (!GetEnvironmentVariableA("MW2COOP_QA_NAMESCAN", qa, sizeof(qa)))
		return;
	uint8_t *base = entry_pool();
	int all = 0, bad = 0, shown = 0;
	char line[600] = "";
	int len = 0;
	for (int bucket = 0; bucket < 37000; bucket++) {
		uint16_t idx = *(uint16_t *)(img() + RVA_HASH_TABLE + (size_t)bucket * 2);
		for (int k = 0; idx && k < 65536; k++) {
			uint8_t *e = base + (size_t)idx * ENTRY_SIZE;
			const uint16_t at = idx;
			idx = *(uint16_t *)(e + E_NEXT);
			all++;
			struct {
				int type;
				void *header;
			} xa = {*(int *)e, *(void **)(e + E_HEADER)};
			const char *name = readable(xa.header, 16) ? asset_name(&xa) : NULL;
			if (name && readable(name, 1))
				continue;
			bad++;
			if (shown++ < 8 && len < (int)sizeof(line) - 80)
				len += snprintf(line + len, sizeof(line) - (size_t)len, " [entry %u type %d zone %d header %p name %p]", at, xa.type, e[E_ZONE], xa.header, (const void *)name);
		}
	}
	log_printf("looks: QA: name scan %s: %d entries, %d with a name that cannot be read%s", when, all, bad, line);
}

static void room_unload(void)
{
	if (!room_zones)
		return;
	name_scan("before the room's zones go");
	XZoneInfo_looks unload = {NULL, 0, ROOM_FLAG};
	((db_load_t)(img() + RVA_DB_LOAD_XASSETS))(&unload, 1, 0);
	room_zones = 0;
	name_scan("after the room's zones went");
}

// The room's zones go before the level's own (DB_LoadXAssets with the level's free flag 4: the next mission, the menu). Zone memory is a stack: the level's
// unload frees it down to the level's first zone, the room's zones on top of it with it, and they stayed in the asset table with their names in freed
// memory: the next mission's load crashed (QA 2026-12-16, Trainer to Team Player in the split screen, rva 0xefe36; 54 entries of the room's zones 8-12
// whose names could not be read, MW2COOP_QA_NAMESCAN). Loaded with the level's flag as well, the room's start-over (an unload by ROOM_FLAG alone, its
// memory then the level's) crashed at once (rva 0xef520).
static void db_load_hooked(XZoneInfo_looks *info, uint32_t count, int sync)
{
	int level = 0;
	for (uint32_t i = 0; info && i < count; i++)
		level |= info[i].free_flags & 4;
	if (level && room_zones) {
		log_printf("looks: room: the level's zones go: the room's %d go first", room_zones);
		room_unload();
	}
	db_load_original(info, count, sync);
}

// the next step a few frames on (the console's wait counts frames)
static void room_next(int frames)
{
	char cmd[48];
	snprintf(cmd, sizeof(cmd), "wait %d\nmw2coop_looks_step\n", frames);
	game_cbuf_addtext(cmd);
}

static void room_step_f(void)
{
	room_step_at = GetTickCount();
	char target[ROOM_PAIRS][64], donor[ROOM_PAIRS][64];
	int pick[ROOM_PAIRS];
	if (room_stage == 0) {
		AcquireSRWLockShared(&room_lock);
		lstrcpynA(room_want, room_target, sizeof(room_want));
		ReleaseSRWLockShared(&room_lock);
		if (!strcmp(room_want, room_have)) {
			InterlockedExchange(&room_queued, 0);
			return;
		}
		room_t0 = GetTickCount();
		const int n = room_pairs(room_want, target, donor), k = room_new(donor, n, pick);
		if (room_zones + k > ROOM_ZONES) { // full: everyone his own, then the room starts over
			const int h = room_pairs(room_have, target, donor);
			for (int i = 0; i < h; i++)
				transplant_undo(target[i]);
			room_have[0] = 0;
			log_printf("looks: room: %d own zones in, %d more asked for: the room starts over (script strings %d used)", room_zones, k, strings_used());
			room_stage = 1;
			room_next(2);
			return;
		}
		room_load(donor, pick, k);
		room_stage = 2;
		room_next(1);
	} else if (room_stage == 1) {
		// every donor that needs its own zone: the room's (in now, and going out with the room's zones) and the ones not in (not the level's own). Asked
		// after the unload, a model of a zone just unloaded still read as in, and its zone was not loaded again (QA 2026-12-15: the body worn from the
		// default model)
		// They are loaded once the unloaded ones are out (stage 3): a zone unloaded and loaded again in one step left its model read as in while
		// its memory went, and the body worn from it had 4 of its 29 surfaces, unseen (QA 2026-12-15)
		const int n = room_pairs(room_want, target, donor);
		room_reloads = 0;
		for (int i = 0; i < n; i++) {
			int dup = 0;
			for (int j = 0; j < i; j++)
				dup |= !_stricmp(donor[j], donor[i]);
			if (!dup && zone_built(donor[i]) && (room_has(donor[i]) || !model_in(donor[i])))
				room_reload[room_reloads++] = i;
		}
		room_unload();
		room_t1 = GetTickCount();
		room_stage = 3;
		room_next(1);
	} else if (room_stage == 3) {
		const int n = room_pairs(room_want, target, donor);
		int still = 0;
		for (int i = 0; i < room_reloads; i++)
			still += room_reload[i] < n && model_in(donor[room_reload[i]]);
		if (still && GetTickCount() - room_t1 < 3000) {
			room_next(1); // the unload is not done
			return;
		}
		log_printf("looks: room: the room's zones %s in %lu ms; %d loaded again", still ? "still read as in (models of them still found)" : "are out",
			   (unsigned long)(GetTickCount() - room_t1), room_reloads);
		room_load(donor, room_reload, room_reloads);
		room_stage = 2;
		room_next(1);
	} else {
		uint8_t *b = img();
		const int n = room_pairs(room_want, target, donor);
		int missing = 0; // (the database may call itself ready before it has started on the new zones)
		for (int i = 0; i < n; i++)
			missing += !model_in(donor[i]) && zone_built(donor[i]);
		if (missing && GetTickCount() - room_t0 < 5000) {
			room_next(1); // still loading
			return;
		}
		if (WaitForSingleObject(*(HANDLE *)(b + RVA_DB_DONE_EVENT), 0) != WAIT_OBJECT_0) { // (the database's queue; DB_READY may read ready before)
			room_next(1); // still loading
			return;
		}
		// also when the database reads ready: a model whose entry held a default (its zone unloaded when the room started over) is copied into that
		// entry only by DB_PostLoadXZone (DB_LinkXAssetEntry, DB_DelayedCloneXAsset: KisakCOD db_registry.cpp), and before it the body was worn from
		// the default (QA 2026-12-15). Nothing waiting, it does nothing.
		((void (*)(void))(b + RVA_DB_POST_LOAD))();
		InterlockedExchange(&filtering, 0);
		if (room_reloads) { // (the start over: what the zones loaded again gave)
			char line[400] = "", one[120];
			for (int i = 0; i < room_reloads; i++) {
				entry_state(donor[room_reload[i]], one, sizeof(one));
				snprintf(line + strlen(line), sizeof(line) - strlen(line), "%s%s", i ? "; " : "", one);
			}
			int stubs = 0;
			for (int t = 0; t < 43; t++)
				stubs += (int)over_stub[t];
			log_printf("looks: room: loaded again: %s (assets over an unload's stub so far: %d)", line, stubs);
			room_reloads = 0;
		}
		// a target no longer asked for: its own back
		char old_target[ROOM_PAIRS][64], old_donor[ROOM_PAIRS][64];
		const int h = room_pairs(room_have, old_target, old_donor);
		for (int j = 0; j < h; j++) {
			int kept = 0;
			for (int i = 0; i < n; i++)
				kept |= !strcmp(old_target[j], target[i]);
			if (!kept)
				transplant_undo(old_target[j]);
		}
		int worn_ok = 0;
		for (int i = 0; i < n; i++) {
			const int r = model_in(donor[i]) ? transplant_wear(target[i], donor[i]) : 0; // (a model that is not in: the game's lookup would answer the default)
			worn_ok += r == 1;
			if (r != 1) {
				transplant_undo(target[i]);
				log_printf("looks: room: %s could not wear %s (%s)", target[i], donor[i],
					   r ? "failed" : zone_built(donor[i]) ? "the model is not in" : "its own zone is not built yet: with the next level's load");
			}
		}
		lstrcpynA(room_have, room_want, sizeof(room_have)); // (a pair that failed is not tried again until the choice changes)
		room_stage = 0;
		log_printf("looks: room: %d of %d worn in %lu ms, %d own zones in (%s)", worn_ok, n, (unsigned long)(GetTickCount() - room_t0), room_zones,
			   room_want[0] ? room_want : "their own");
		InterlockedExchange(&room_queued, 0);
	}
}

// ---- The room's weapon rows (owner, 2026-12-15: "the weapons", as the video's Primary Weapon / Secondary Weapon)
// The level's own player weapons: every weapon of the loaded zones whose inventory is a primary one (not an offhand, an item or an alternate mode) of a
// player's class (rifle, sniper, machine gun, SMG, shotgun, pistol, launcher), with a view model and a name to show. Other levels' weapons are not in the
// level (the add-on's own zones hold heads and bodies only). Sorted by the weapon's name, the same on both PCs of a network game (the same zones: the
// join check), and published before the level's scripts start in mw2coop_looks_w, "<weapon> <weapon> ...": maps\_mw2coop_looks precaches them (a weapon
// is registered only while the level starts) and gives the chosen ones when the room closes.
// The game has room for 200 registered weapons (bg_weaponDefs[200] at rva 0x3edce0, the next array at 0x3ee320); a registered weapon is one of the zones'
// weapons, so the list is cut when the zones hold more than 191 of them, by as many (the level's own registrations always fit).
// WeaponCompleteDef: +0 the name, +8 the WeaponDef, +0x10 the display name's localize reference. WeaponDef: +0x08 the view models (XModel *[16]), +0x10 the
// hands, +0x54 weapType, +0x58 weapClass, +0x60 inventoryType (the builtins weapontype / weaponclass / weaponinventorytype, rva 0x18b260 / 0x18b2c0 /
// 0x18b310, read them there).
#ifndef _WIN64
#define RVA_DVAR_SET_FROM_SOURCE XRA(0x3e8a0)
#else
#define RVA_DVAR_SET_FROM_SOURCE XR(0x26dee0) // void Dvar_SetFromStringByNameFromSource(const char *name, const char *value, int source) (the setdvar builtin's, source 2)
#endif
#define T_WEAPON 28
#ifdef _WIN64
#define WEAPON_DEF 8	    // the weapon (WeaponCompleteDef): its WeaponDef,
#define WEAPON_DISPLAY 0x10 // its display name,
#define WEAPON_HIDE_TAGS 0x18 // uint16_t *hideTags, 32 script strings, 0 ends them (GetWeaponHideTags, rva 0x185a20)
#define WEAPONDEF_VIEWS 8   // WeaponDef
#define WEAPONDEF_TYPE 0x54
#define WEAPONDEF_CLASS 0x58 // (5 a pistol, 7 a launcher)
#define WEAPONDEF_INV 0x60
#define WEAPONDEF_WORLD_MODELS 0x2e0 // XModel *worldModel[] (GetWeaponModel, rva 0x185960)
#else
#define WEAPON_DEF 4
#define WEAPON_DISPLAY 8
#define WEAPON_HIDE_TAGS 0xc
#define WEAPONDEF_VIEWS 4
#define WEAPONDEF_TYPE 0x2c
#define WEAPONDEF_CLASS 0x30
#define WEAPONDEF_INV 0x38
#define WEAPONDEF_WORLD_MODELS 0x1d8
#endif
#define MAX_ROOM_WEAPONS 72
static char weapon_name[MAX_ROOM_WEAPONS][48];
static char weapon_shown[MAX_ROOM_WEAPONS][96]; // (the game's code page)
static int weapon_count;
// the open room's weapon rows: the level's weapons, or none in a "once a session" game (owner, 2026-12-16: the room is only at its first mission and the
// missions after have their own weapons). Read from the mode as the room opens, in the game frame, as maps\_mw2coop_looks::player_models reads it
static int room_weapons;

// a dvar set now, in this game frame (the console's buffer runs at the next frame, one PC a frame later than the other in a network game), readable by
// co-op scripts (control.c)
static void dvar_set_now(const char *name, const char *value)
{
	((void (*)(const char *, const char *, int))(img() + RVA_DVAR_SET_FROM_SOURCE))(name, value, 2);
	dvar_t *d = game_find_dvar(name);
	if (d && !(d->flags & 0x20c4))
		d->flags |= 0x80;
}

typedef struct {
	char name[48];
	const char *display; // (its localize reference: "WEAPON_RPG")
	const void *view;    // (its first view model)
} weapon_found_t;

static int weapon_order(const void *a, const void *b)
{
	return strcmp(((const weapon_found_t *)a)->name, ((const weapon_found_t *)b)->name);
}

// a weapon only the level's scripts use, with a player's class and slot: Invasion's cameras (camera_30fov, an MP5's models), its Predator missile
// (remote_missile*), the helicopters' rockets (zippy_rockets), a fast Stinger for a scene, the magic bullet (QA 2026-12-15, MW2COOP_QA_WEAPONS=1)
static int script_weapon(const char *name)
{
	static const char *const parts[] = {"camera_", "remote_missile", "zippy", "speedy", "magicbullet", "nosound", "not_player", "dummy", "fake", "turret", "minigun"};
	for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
		if (strstr(name, parts[i]))
			return 1;
	return 0;
}

// a weapon's camouflage from its name (ak47_desert_reflex: desert), as the menu shows it; NULL: none
static const char *camo_of(const char *name)
{
	static const char *const camos[][2] = {{"_desert", "MW2COOP_LOOKS_CAMO_DESERT"}, {"_woodland", "MW2COOP_LOOKS_CAMO_WOODLAND"},
					       {"_arctic", "MW2COOP_LOOKS_CAMO_ARCTIC"}, {"_digital", "MW2COOP_LOOKS_CAMO_DIGITAL"},
					       {"_urban", "MW2COOP_LOOKS_CAMO_URBAN"},   {"_winter", "MW2COOP_LOOKS_CAMO_WINTER"},
					       {"_snow", "MW2COOP_LOOKS_CAMO_WINTER"},    {"_red_tiger", "MW2COOP_LOOKS_CAMO_RED_TIGER"},
					       {"_blue_tiger", "MW2COOP_LOOKS_CAMO_BLUE_TIGER"}, {"_fall", "MW2COOP_LOOKS_CAMO_FALL"}};
	for (size_t i = 0; i < sizeof(camos) / sizeof(camos[0]); i++) {
		const char *at = strstr(name, camos[i][0]);
		const size_t n = strlen(camos[i][0]);
		if (at && (at[n] == 0 || at[n] == '_')) {
			const char *t = localize_mod_text(camos[i][1]);
			return t && t[0] ? t : camos[i][0] + 1;
		}
	}
	return NULL;
}

static void weapons_publish(void)
{
	static weapon_found_t found[200];
	char qa[4] = "";
	const int qa_log = GetEnvironmentVariableA("MW2COOP_QA_WEAPONS", qa, sizeof(qa)) != 0;
	int n = 0, all = 0, other = 0;
	uint8_t *base = entry_pool();
	for (int bucket = 0; bucket < 37000; bucket++) {
		uint16_t idx = *(uint16_t *)(img() + RVA_HASH_TABLE + (size_t)bucket * 2);
		for (int k = 0; idx && k < 65536; k++) {
			uint8_t *e = base + (size_t)idx * ENTRY_SIZE;
			idx = *(uint16_t *)(e + E_NEXT);
			if (*(int *)e != T_WEAPON)
				continue;
			all++;
			const uint8_t *h = *(uint8_t *const *)(e + E_HEADER);
			const char *name = readable(h, 0x18) ? *(const char *const *)h : NULL;
			const uint8_t *def = name ? *(const uint8_t *const *)(h + WEAPON_DEF) : NULL;
			const char *display = name ? *(const char *const *)(h + WEAPON_DISPLAY) : NULL;
			if (!readable(name, 1) || !readable(def, 0x68) || !readable(display, 8) || strnlen(name, sizeof(found[0].name)) >= sizeof(found[0].name) || !display[0]) {
				other++;
				continue;
			}
			const int type = *(const int *)(def + WEAPONDEF_TYPE), cls = *(const int *)(def + WEAPONDEF_CLASS), inv = *(const int *)(def + WEAPONDEF_INV);
			const uint8_t *const *views = *(const uint8_t *const *const *)(def + WEAPONDEF_VIEWS);
			const void *view = readable(views, sizeof(void *)) ? views[0] : NULL;
			const int player = inv == 0 && (type == 0 || type == 2) && cls >= 0 && cls <= 7 && cls != 6 && view && _stricmp(name, "none") && _stricmp(name, "defaultweapon") &&
					   !script_weapon(name);
			if (qa_log)
				log_printf("looks: QA: weapon %s: type %d class %d inventory %d view %p display \"%.40s\" -> %s", name, type, cls, inv, view, display, player ? "in" : "out");
			if (!player || n >= (int)(sizeof(found) / sizeof(found[0]))) {
				other++;
				continue;
			}
			lstrcpynA(found[n].name, name, sizeof(found[0].name));
			found[n].display = display, found[n].view = view;
			n++;
		}
	}
	qsort(found, (size_t)n, sizeof(found[0]), weapon_order);
	// a name once; of two that are the same weapon (the same display name and view model: rpg and rpg_player), the player's
	int unique = 0;
	for (int i = 0; i < n; i++) {
		int same = -1;
		for (int j = 0; j < unique && same < 0; j++)
			if (!strcmp(found[j].name, found[i].name) || (found[j].view == found[i].view && !strcmp(found[j].display, found[i].display)))
				same = j;
		if (same < 0)
			found[unique++] = found[i];
		else if (strstr(found[i].name, "_player") && !strstr(found[same].name, "_player"))
			found[same] = found[i];
	}
	n = unique;
	int keep = n < MAX_ROOM_WEAPONS ? n : MAX_ROOM_WEAPONS;
	if (all > 191 && keep > 191 - (all - n))
		keep = 191 - (all - n) > 0 ? 191 - (all - n) : 0;
	char list[1024] = "";
	int len = 0;
	weapon_count = 0;
	for (int i = 0; i < keep && len + (int)strlen(found[i].name) + 2 < (int)sizeof(list); i++) { // (a script string: under 1024)
		const char *text = localize_text(found[i].display);
		lstrcpynA(weapon_name[weapon_count], found[i].name, sizeof(weapon_name[0]));
		lstrcpynA(weapon_shown[weapon_count], text && text[0] ? text : found[i].name, sizeof(weapon_shown[0]));
		len += snprintf(list + len, sizeof(list) - (size_t)len, "%s%s", len ? " " : "", found[i].name);
		weapon_count++;
	}
	// two that show the same name (the camouflaged AK-47 and the plain one): the camouflaged one with its camouflage after it ("AK-47, desert camo"), the
	// plain one as it is; two that differ in something else, each with its own name after it
	static char same_as[MAX_ROOM_WEAPONS][96];
	for (int i = 0; i < weapon_count; i++)
		lstrcpynA(same_as[i], weapon_shown[i], sizeof(same_as[0]));
	for (int i = 0; i < weapon_count; i++) {
		int twins = 0, twins_camo = 0;
		for (int j = 0; j < weapon_count; j++)
			if (i != j && !strcmp(same_as[i], same_as[j]))
				twins++, twins_camo += camo_of(weapon_name[j]) != NULL;
		if (!twins)
			continue;
		const char *camo = camo_of(weapon_name[i]);
		char both[96];
		if (camo)
			snprintf(both, sizeof(both), "%s, %s", same_as[i], camo);
		else if (twins_camo == twins)
			continue; // (the plain one of camouflaged twins)
		else
			snprintf(both, sizeof(both), "%s (%s)", same_as[i], weapon_name[i]);
		lstrcpynA(weapon_shown[i], both, sizeof(weapon_shown[0]));
	}
	dvar_set_now("mw2coop_looks_w", list);
	log_printf("looks: the room's weapons here: %d of the zones' %d weapons (%d others)%s: %s", weapon_count, all, other, weapon_count < n ? " (cut)" : "", list);
}

// ---- The menu's rows and the kept choice
// each player's seat as the level script published it: "<head> <body> <row> <state> <primary> <secondary> <hands>" (state 0 playing, 1 choosing, 2 ready;
// the weapons are 1 + an index in mw2coop_looks_w, 0 the mission's own; the hands 1 + an index in the catalog's hands, 0 the mission's own)
// The rows, in the menu's order: the head, the body, the first-person hands (owner, 2026-12-16: "the hands seen in first person"; only where the level
// script made the players' copies of the level's hands: maps\_mw2coop_looks::hands_copies), the two weapons (only with weapons in the room).
enum { ROW_HEAD, ROW_BODY, ROW_HANDS, ROW_PRIM, ROW_SEC, ROWS_ALL };
typedef struct {
	int head, body, row, state, ok, prim, sec, hands;
} seat_t;

// the rows the room has (the same on both PCs of a network game: the catalog is part of the join check, the copies and the mode are the level script's)
static int room_hands;
static int rows_of(int weapons, int hands, int *rows)
{
	int n = 0;
	rows[n++] = ROW_HEAD;
	rows[n++] = ROW_BODY;
	if (hands)
		rows[n++] = ROW_HANDS;
	if (weapons) {
		rows[n++] = ROW_PRIM;
		rows[n++] = ROW_SEC;
	}
	return n;
}

static seat_t seat_read(int n)
{
	char name[24], v[64] = "";
	seat_t s = {0, 0, 0, 0, 0, 0, 0, 0};
	snprintf(name, sizeof(name), "mw2coop_looks_p%d", n + 1);
	if (game_dvar_raw(name, v, sizeof(v)) && sscanf(v, "%d %d %d %d %d %d %d", &s.head, &s.body, &s.row, &s.state, &s.prim, &s.sec, &s.hands) >= 4)
		s.ok = 1;
	if (s.head < 0 || s.head > head_count)
		s.head = 0;
	if (s.body < 0 || s.body > body_count)
		s.body = 0;
	if (s.prim < 0 || s.prim > room_weapons)
		s.prim = 0;
	if (s.sec < 0 || s.sec > room_weapons)
		s.sec = 0;
	if (s.hands < 0 || s.hands > hands_count)
		s.hands = 0;
	if (s.row < 0 || s.row >= ROWS_ALL)
		s.row = 0;
	return s;
}

static int hands_here(void)
{
	char v[8] = "";
	return hands_count && game_dvar_raw("mw2coop_looks_hands", v, sizeof(v)) && v[0] == '1';
}

// a catalog name in the game's code page (the Russian game's fonts are Windows-1251, the others' 1252)
static void game_name(int line, char *out, int size)
{
	const int ru = localize_is_russian();
	WCHAR wide[200];
	if (!MultiByteToWideChar(CP_UTF8, 0, ru ? catalog[line].ru : catalog[line].en, -1, wide, 200) ||
	    !WideCharToMultiByte(ru ? 1251 : 1252, 0, wide, -1, out, size, "?", NULL))
		lstrcpynA(out, catalog[line].model, size);
}

// a row's value ("Price (Gulag)", or the mission's own), its place in its list and the list's length
static void row_value(const seat_t *s, int row, int weapons, char *out, int size, int *index, int *count)
{
	const int idx = row == ROW_HEAD ? s->head : row == ROW_BODY ? s->body : row == ROW_HANDS ? s->hands : row == ROW_PRIM ? s->prim : s->sec;
	*count = row == ROW_HEAD ? head_count : row == ROW_BODY ? body_count : row == ROW_HANDS ? hands_count : weapons;
	*index = idx > *count ? 0 : idx;
	if (*index <= 0) {
		const char *own = localize_mod_text("MW2COOP_LOOKS_OWN");
		lstrcpynA(out, own ? own : "the mission's own", size);
	} else if (row >= ROW_PRIM)
		lstrcpynA(out, weapon_shown[idx - 1], size);
	else
		game_name(row == ROW_HEAD ? head_list[idx - 1] : row == ROW_BODY ? body_list[idx - 1] : hands_list[idx - 1], out, size);
}

// Hands that cannot be worn in this level: built later (hands_later), their own zone is not there yet and the level has them not. Looked at once a level
// (the own zones are built only while a level loads). This PC's alone, as its menu: nothing of the game's state.
static int hands_wait(int line)
{
	if (hands_ready[line] < 0)
		hands_ready[line] = zone_built(catalog[line].model) || model_in(catalog[line].model);
	return !hands_ready[line];
}

// (looks_menu.c) a player's menu while his room is open: the rows as the level script and the DLL published them (mw2coop_looks_p1 / p2: set in the game
// frame, the same on both PCs of a network game), the weapon rows as the room has them (none in a "once a session" game)
int looks_menu_get(int seat, looks_menu_t *m)
{
	if (!active || seat < 0 || seat > 1)
		return 0;
	const seat_t s = seat_read(seat);
	if (!s.ok || (s.state != 1 && s.state != 2))
		return 0;
	char mode[8] = "";
	game_dvar_raw("mw2coop_looks_mode", mode, sizeof(mode));
	const int weapons = mode[0] == '1' && !mode[1] ? 0 : weapon_count;
	int rows[ROWS_ALL];
	m->rows = rows_of(weapons, hands_here(), rows);
	m->row = 0;
	m->state = s.state;
	for (int r = 0; r < LOOKS_MENU_ROWS; r++) {
		m->value[r][0] = 0, m->index[r] = m->count[r] = 0, m->kind[r] = 0, m->later[r] = 0;
		if (r < m->rows) {
			m->kind[r] = rows[r];
			if (rows[r] == s.row)
				m->row = r;
			row_value(&s, rows[r], weapons, m->value[r], sizeof(m->value[r]), &m->index[r], &m->count[r]);
			if (rows[r] == ROW_HANDS && m->index[r] > 0)
				m->later[r] = hands_wait(hands_list[m->index[r] - 1]);
		}
	}
	const seat_t o = seat_read(1 - seat);
	m->partner = o.ok && (o.state == 1 || o.state == 2) ? o.state : 0;
	return 1;
}

// The kept choice, a line a player: "<head model or -> <body model or -> <hands model or ->" (beside the own zones: no part of the mod's version; a line
// of two words, from before the hands, keeps the mission's own hands). The dvars: "<head 1> <body 1> <head 2> <body 2> <hands 1> <hands 2>" (indexes). cache\choice.txt: the split
// screen's last one, for its next missions (mw2coop_looks_saved). cache\choice_net.txt: the last network game's this PC hosted (player 1 its own player,
// player 2 the client's), which the start of its next session gives the client (mw2coop_looks_net, a session dvar of src/progress.c): the client's own
// file would part the two games. Within a session both PCs keep the room's choice in the dvar for the next mission (the same frames give both the same).
static int model_index(const short *list, int count, const char *model)
{
	for (int i = 0; i < count; i++)
		if (!strcmp(catalog[list[i]].model, model))
			return i + 1;
	return 0;
}

#define CHOICE_SPLIT "choice.txt"
#define CHOICE_NET   "choice_net.txt"
#define CHOICE_N 6
static void choice_dvar(const int saved[CHOICE_N], int net)
{
	char cmd[128];
	if (net) // (a session dvar: one word, src/progress.c)
		snprintf(cmd, sizeof(cmd), "set mw2coop_looks_net \"%d_%d_%d_%d_%d_%d\"\n", saved[0], saved[1], saved[2], saved[3], saved[4], saved[5]);
	else
		snprintf(cmd, sizeof(cmd), "set mw2coop_looks_saved \"%d %d %d %d %d %d\"\n", saved[0], saved[1], saved[2], saved[3], saved[4], saved[5]);
	game_cbuf_addtext(cmd);
}

static void choice_load(int saved[CHOICE_N], const char *file)
{
	char path[MAX_PATH], line[260];
	for (int i = 0; i < CHOICE_N; i++)
		saved[i] = 0;
	FILE *f = cache_file(path, sizeof(path), file) ? fopen(path, "r") : NULL;
	for (int n = 0; f && n < 2 && fgets(line, sizeof(line), f); n++) {
		char head[64] = "", body[64] = "", hands[64] = "";
		const int k = sscanf(line, "%63s %63s %63s", head, body, hands);
		if (k >= 2) {
			saved[n * 2] = model_index(head_list, head_count, head);
			saved[n * 2 + 1] = model_index(body_list, body_count, body);
		}
		if (k == 3)
			saved[4 + n] = model_index(hands_list, hands_count, hands);
	}
	if (f)
		fclose(f);
}

// net: a network game's (the dvar on both PCs; the file only where this PC hosts)
static void choice_save(const seat_t seats[2], int net)
{
	int saved[CHOICE_N];
	for (int n = 0; n < 2; n++) {
		saved[n * 2] = seats[n].head;
		saved[n * 2 + 1] = seats[n].body;
		saved[4 + n] = seats[n].hands;
	}
	choice_dvar(saved, net);
	char path[MAX_PATH];
	FILE *f = (!net || netwatch_this_pc_hosts()) && cache_file(path, sizeof(path), net ? CHOICE_NET : CHOICE_SPLIT) ? fopen(path, "w") : NULL;
	if (f) {
		for (int n = 0; n < 2; n++)
			fprintf(f, "%s %s %s\n", seats[n].head ? catalog[head_list[seats[n].head - 1]].model : "-",
				seats[n].body ? catalog[body_list[seats[n].body - 1]].model : "-", seats[n].hands ? catalog[hands_list[seats[n].hands - 1]].model : "-");
		fclose(f);
	}
	log_printf("looks: room: the %s choice is kept for the next missions (%d %d %d, %d %d %d)%s", net ? "network game's" : "split screen's", saved[0], saved[1],
		   saved[4], saved[2], saved[3], saved[5], net && !f ? " (the host keeps it for its next session)" : "");
}


// ---- The level held while the room is open
// The mission waits for the fitting room (owner, 2026-12-15: "in that mod the scripts do not start until the fitting room is over"). The level script
// (maps\_mw2coop_looks::room) puts the players in the room and sets mw2coop_looks_hold to 1; from the next game frame the level is held until both are
// ready:
//   - the script time stands: Scr_IncTime (the end of the game frame: the threads of this script time, the freed entities, the time + 1) runs the
//     threads of the time it stands at and frees the entities, but does not step on, so no thread that waits (wait, a timeout) goes on, the room's
//     own included; a thread woken by a notify of this frame still runs;
//   - nothing but the players thinks (G_RunFrameForEntity) or moves its animations on (G_DObjUpdateServerTime: no notetrack wakes a thread): the AI,
//     vehicles, movers, the room's own characters stand. The game frame and the level time go on (the players, their weapons, the snapshots).
// The room itself is run here, in the game frame (room_tick): each player's sticks and keys from the last command the server got from him (a held
// player's would be zero for the game), the choice published in mw2coop_looks_p1 / p2 for the menu and the wear (room_watch). When all are ready the
// choice is published with the state 0, mw2coop_looks_hold set to 0, and the level goes on; the script then takes the players out of the room.
// A network game: both PCs hold and choose the same, frame by frame. The hold begins at the end of the frame whose script set mw2coop_looks_hold (both
// PCs run it), the choice is made here from the commands of the lockstep frame (the same on both PCs), and the script does not wait for a dvar set
// through the console's buffer (run at the next frame on one PC and two frames on on the other after a frame of catching up): its wait from the frame it
// asked for the hold ends in the first frame after it.
#ifdef _WIN64
#define RVA_SCR_INC_TIME XR(0x223600)	  // void Scr_IncTime(void)
#define RVA_SCR_RUN_THREADS XR(0x223ac0)  // void Scr_RunCurrentThreads(void): the threads of the script time
#define RVA_SCR_FREE_ENTITIES XR(0x220ee0) // void Scr_FreeEntityList(void)
#define RVA_SCR_TIME XR(0x15a038c)	  // scrVarPub.time (24 bits)
#define RVA_RUN_ENTITY XR(0x174920)	  // void G_RunFrameForEntity(gentity *)
#define RVA_ANIM_TIME_CALL_A XR(0x174421) // G_RunFrame's (rva 0x173e90) two calls of int G_DObjUpdateServerTime(gentity *, int notify) (rva 0x19efd0)
#define RVA_ANIM_TIME_CALL_B XR(0x1744e7)
#define RVA_GENTITIES XR(0xd9e070)	  // gentity[], 0x2a0 bytes each; +0x108: the gclient of a player (UseButtonPressed, rva 0x160ed0)
#define GENTITY_SIZE 0x2a0
#define RVA_SV_CLIENTS_ROOM XR(0x19ada98) // client_t[] (native.c RVA_SV_CLIENTS), +0x1630 the last command: +0x1a forward, +0x1b right (signed bytes)
#define SV_CLIENT_SIZE_ROOM 0x1678
#else
#define RVA_SCR_INC_TIME_CALL XRA(0x10224a) // G_RunFrame's (0x501e40) call of Scr_IncTime (0x425d10, in the code the exe checks: its call is hooked)
#define RVA_SCR_RUN_THREADS XRA(0x0c75a0)
#define RVA_SCR_FREE_ENTITIES XRA(0x09e5f0)
#define RVA_SCR_TIME XRA(0x14e3f98)
#define RVA_RUN_ENTITY XRA(0x1bfdb0)
#define RVA_ANIM_TIME_CALL_A XRA(0x10213b) // (G_DObjUpdateServerTime 0x47b140)
#define RVA_ANIM_TIME_CALL_B XRA(0x1021d5)
#define RVA_GENTITIES XRA(0xaa76b8)
#define GENTITY_SIZE 0x270
#define RVA_SV_CLIENTS_ROOM XRA(0x1723988)
#define SV_CLIENT_SIZE_ROOM 0x1674
#endif
#define GENTITY_CLIENT 0x108
#define GCLIENT_BUTTONS 0xad64		 // the buttons held; +0xad58 the buttons pressed since the last frame (0x28: Use, as UseButtonPressed reads them)
#define GCLIENT_BUTTONS_NEW 0xad58

static volatile LONG hold_on; // the level is held (the main thread sets it; read by the hooks on it and by the QA thread)
static int hold_ended;	      // (main thread) the hold ended, and mw2coop_looks_hold may still read 1 until the console has set it
static int hold_frames;
static unsigned hold_time, hold_end_time; // the script time as the hold began, and as it ended (QA)
typedef struct {
	int head, body, row, ready, prim, sec, hands;
	int fwd_was, dir_was, use_was, repeat;
	int shown_head, shown_body, shown_row, shown_state, shown_prim, shown_sec, shown_hands;
} chooser_t;
static chooser_t chooser[2];

// The mannequin's gun: the weapon of the row being chosen (the secondary while on its row, else the primary, else the secondary), the mission's own gun
// with no weapon chosen. The script makes the player's character three times in one place, holding a rifle, a pistol and a launcher (one seen at a time),
// and tells which entities they are and what the seen one holds ("mw2coop_looks_g1": "<rifle's> <pistol's> <launcher's> <seen 0-2> <model> <weapon>").
// The hold changes the gun in the game frame, from the players' commands (both PCs of a network game the same frame), with the game's own Attach and
// Detach; it shows the character whose hands fit the weapon's class (as the script's Hide / Show: the entity flags 0x30) and hides the parts of the
// weapon's model its variant has not (a weapon's model carries every scope and grip it can have; its hideTags say which go: as GetWeaponHideTags and
// HidePart do). An Attach makes the entity's model anew, which shows every part again: the parts are hidden after each.
#ifdef _WIN64
#define RVA_G_ENT_ATTACH XR(0x19f0c0) // int G_EntAttach(gentity *, const char *model, unsigned tag (a script string), int ignoreCollision)
#define RVA_G_ENT_DETACH XR(0x19f290) // int G_EntDetach(gentity *, const char *model, unsigned tag)
#define RVA_SL_FIND_STRING XR(0x21a3d0) // unsigned SL_FindLowercaseString(const char *): 0 if the string is not there
#define RVA_ENT_DOBJ XR(0x1fede0)	 // DObj *Com_GetServerDObj(gentity *): NULL with no model (HidePart, rva 0x187a20)
#define RVA_DOBJ_MODEL_BONE XR(0x296720) // uint8_t DObjGetModelBoneIndex(DObj *, const char *model, unsigned tag): 0xff when the model has no such part
#define RVA_DOBJ_HIDDEN_GET XR(0x2997a0) // void DObjGetHidePartBits(DObj *, uint32_t bits[6]) (DObj +0x8c, 192 parts, the highest bit the first part)
#define RVA_DOBJ_HIDDEN_SET XR(0x296bd0) // void DObjSetHidePartBits(DObj *, const uint32_t bits[6])
#else
#define RVA_G_ENT_ATTACH XRA(0x0e1950)
#define RVA_G_ENT_DETACH XRA(0x03a660)
#define RVA_SL_FIND_STRING XRA(0x0e28a0)
#define RVA_ENT_DOBJ XRA(0x01dbc0)
#define RVA_DOBJ_MODEL_BONE XRA(0x008c50)
#define RVA_DOBJ_HIDDEN_GET XRA(0x0d7590) // (DObj +0x80)
#define RVA_DOBJ_HIDDEN_SET XRA(0x0a9130)
#endif
#define ENT_FLAGS 0xc			 // gentity: the flags the script's Hide sets (0x30) and Show clears (rva 0x192860, 0x192830)
static int gun_ent[2][3] = {{-1, -1, -1}, {-1, -1, -1}};
static int gun_pose[2];
static char gun_first[2][64], gun_first_weapon[2][64], gun_now[2][64], gun_weapon_now[2][64];
static int gun_tags[2], gun_hidden[2]; // (QA) the hide tags of the gun held and how many of its parts were hidden

// the game's code where the reference build has it (a build whose addresses moved gives other bytes: no gun is changed there)
static int gun_calls_ok(void)
{
	static int ok = -1;
	if (ok >= 0)
		return ok;
	static const struct {
		unsigned rva;
		uint8_t n, head[5];
	} gun_code[] = {
#ifdef _WIN64
		    {0x19f0c0, 5, {0x48, 0x89, 0x5c, 0x24, 0x08}}, {0x19f290, 5, {0x48, 0x89, 0x5c, 0x24, 0x08}}, {0x21a3d0, 5, {0x40, 0x56, 0x57, 0xb8, 0x28}},
		    {0x1fede0, 3, {0x48, 0x8d, 0x05}}, {0x296720, 5, {0x48, 0x89, 0x5c, 0x24, 0x10}}, {0x2997a0, 5, {0x0f, 0x10, 0x81, 0x8c, 0x00}},
		    {0x296bd0, 5, {0x0f, 0x10, 0x02, 0x0f, 0x11}}
#else
		    {0x0e1950, 5, {0x83, 0xec, 0x18, 0x56, 0x57}}, {0x03a660, 5, {0x8b, 0x44, 0x24, 0x08, 0x83}}, {0x0e28a0, 5, {0xb8, 0x00, 0x20, 0x00, 0x00}},
		    {0x01dbc0, 5, {0x8b, 0x4c, 0x24, 0x04, 0x81}}, {0x008c50, 5, {0x8b, 0x44, 0x24, 0x04, 0x53}}, {0x0d7590, 5, {0x8b, 0x44, 0x24, 0x04, 0x8b}},
		    {0x0a9130, 5, {0x8b, 0x4c, 0x24, 0x08, 0x8b}}
#endif
	};
	ok = 1;
	for (size_t i = 0; i < sizeof(gun_code) / sizeof(gun_code[0]) && ok; i++) {
		const uint8_t *at = img() + XR(gun_code[i].rva);
		if (!readable(at, gun_code[i].n) || memcmp(at, gun_code[i].head, gun_code[i].n)) {
			log_printf("looks: room: the game's code at rva 0x%x is not the expected: the mannequin keeps the mission's gun", gun_code[i].rva);
			ok = 0;
		}
	}
	return ok;
}

static const uint8_t *weapon_full(const char *weapon)
{
	const uint8_t *e = weapon && *weapon ? find_entry(T_WEAPON, weapon) : NULL;
	const uint8_t *full = e ? *(const uint8_t *const *)(e + E_HEADER) : NULL;
	return full && readable(full, 0x20) ? full : NULL;
}

static const uint8_t *weapon_def(const char *weapon)
{
	const uint8_t *full = weapon_full(weapon);
	const uint8_t *def = full ? *(const uint8_t *const *)(full + WEAPON_DEF) : NULL;
	return def && readable(def, WEAPONDEF_WORLD_MODELS + sizeof(void *)) ? def : NULL;
}

static const char *weapon_world_model(const char *weapon)
{
	const uint8_t *def = weapon_def(weapon);
	const uint8_t *const *models = def ? *(const uint8_t *const *const *)(def + WEAPONDEF_WORLD_MODELS) : NULL;
	const uint8_t *model = models && readable(models, sizeof(void *)) ? models[0] : NULL;
	const char *name = model && readable(model, sizeof(void *)) ? *(const char *const *)model : NULL;
	return name && readable(name, 1) && *name ? name : NULL;
}

// which of the three characters holds it: 1 a pistol, 2 a launcher, 0 the rest (as the script's WeaponClass "pistol", "rocketlauncher")
static int weapon_pose(const char *weapon)
{
	const uint8_t *def = weapon_def(weapon);
	const int cls = def ? *(const int *)(def + WEAPONDEF_CLASS) : 0;
	return cls == 5 ? 1 : cls == 7 ? 2 : 0;
}

// the parts hidden (the weapon's hide tags it has: a tag its model has not is left)
static int gun_hide_parts(uint8_t *ent, const char *model, const char *weapon, int *tag_count)
{
	const uint8_t *full = weapon_full(weapon);
	const uint16_t *tags = full ? *(const uint16_t *const *)(full + WEAPON_HIDE_TAGS) : NULL;
	*tag_count = 0;
	if (!tags || !readable(tags, 64))
		return 0;
	uint8_t *dobj = ((uint8_t * (*)(uint8_t *))(img() + RVA_ENT_DOBJ))(ent);
	if (!dobj)
		return 0;
	uint32_t bits[8] = {0};
	((void (*)(uint8_t *, uint32_t *))(img() + RVA_DOBJ_HIDDEN_GET))(dobj, bits);
	int hidden = 0;
	for (int i = 0; i < 32 && tags[i]; i++) {
		++*tag_count;
		const unsigned bone = ((uint8_t(*)(uint8_t *, const char *, unsigned))(img() + RVA_DOBJ_MODEL_BONE))(dobj, model, tags[i]);
		if (bone < 192)
			bits[bone >> 5] |= 0x80000000u >> (bone & 31), hidden++;
	}
	if (hidden)
		((void (*)(uint8_t *, const uint32_t *))(img() + RVA_DOBJ_HIDDEN_SET))(dobj, bits);
	return hidden;
}

static void gun_read(int n)
{
	char name[24], v[200] = "";
	snprintf(name, sizeof(name), "mw2coop_looks_g%d", n + 1);
	for (int p = 0; p < 3; p++)
		gun_ent[n][p] = -1;
	gun_pose[n] = 0;
	gun_first[n][0] = gun_first_weapon[n][0] = gun_now[n][0] = gun_weapon_now[n][0] = 0;
	int e[3] = {-1, -1, -1}, seen = 0;
	if (!game_dvar_raw(name, v, sizeof(v)) || sscanf(v, "%d %d %d %d %63s %63s", &e[0], &e[1], &e[2], &seen, gun_first[n], gun_first_weapon[n]) < 4)
		return;
	for (int p = 0; p < 3; p++)
		if (e[p] <= 0 || e[p] >= 2048)
			return;
	for (int p = 0; p < 3; p++)
		gun_ent[n][p] = e[p];
	gun_pose[n] = seen >= 0 && seen < 3 ? seen : 0;
	lstrcpynA(gun_now[n], gun_first[n], sizeof(gun_now[n])); // (the script's Attach; gun_weapon_now stays empty: the first step hides its parts)
}

static void gun_show(int n)
{
	const chooser_t *c = &chooser[n];
	if (gun_ent[n][0] < 0 || !gun_calls_ok())
		return;
	const int w = c->row == ROW_SEC && c->sec ? c->sec : c->prim ? c->prim : c->sec;
	const char *weapon = w > 0 && w <= room_weapons ? weapon_name[w - 1] : gun_first_weapon[n];
	const char *want = weapon[0] ? weapon_world_model(weapon) : NULL;
	if (!want) // (a weapon whose model is not there: the mission's gun)
		weapon = gun_first_weapon[n], want = gun_first[n];
	if (!_stricmp(weapon, gun_weapon_now[n]) && !_stricmp(want, gun_now[n]))
		return;
	const int pose = weapon[0] ? weapon_pose(weapon) : gun_pose[n];
	const unsigned tag = ((unsigned (*)(const char *))(img() + RVA_SL_FIND_STRING))("tag_weapon_right");
	if (!tag)
		return;
	uint8_t *was = img() + RVA_GENTITIES + (size_t)gun_ent[n][gun_pose[n]] * GENTITY_SIZE;
	uint8_t *ent = img() + RVA_GENTITIES + (size_t)gun_ent[n][pose] * GENTITY_SIZE;
	if (gun_now[n][0])
		((int (*)(uint8_t *, const char *, unsigned))(img() + RVA_G_ENT_DETACH))(was, gun_now[n], tag);
	gun_now[n][0] = 0;
	if (pose != gun_pose[n]) {
		*(uint32_t *)(was + ENT_FLAGS) |= 0x30;
		*(uint32_t *)(ent + ENT_FLAGS) &= ~0x30u;
		gun_pose[n] = pose;
	}
	gun_tags[n] = gun_hidden[n] = 0;
	if (*want && ((int (*)(uint8_t *, const char *, unsigned, int))(img() + RVA_G_ENT_ATTACH))(ent, want, tag, 0)) {
		lstrcpynA(gun_now[n], want, sizeof(gun_now[n]));
		gun_hidden[n] = gun_hide_parts(ent, want, weapon, &gun_tags[n]);
	}
	lstrcpynA(gun_weapon_now[n], weapon, sizeof(gun_weapon_now[n]));
	static const char *const poses[3] = {"a rifle's", "a pistol's", "a launcher's"};
	log_printf("looks: room: player %d's mannequin holds %s (%s) in %s hands, %d of its %d hide tags hidden", n + 1, gun_now[n][0] ? gun_now[n] : "nothing",
		   weapon[0] ? weapon : "no weapon", poses[pose], gun_hidden[n], gun_tags[n]);
}

// ---- The first-person hands in the room (owner, 2026-12-16: "the hands seen in first person"), and its camera
// On the hands row the player sees the hands as he will in the mission: his weapon comes up while that row is chosen (the room's DisableWeapons flag,
// gclient +0x2bc 0x80, off) and goes down on the other rows and once he is ready. While the room is open he cannot fire, melee, aim down the sights, throw
// or switch weapons: the flags of AllowFire / AllowMelee (gclient +0xc bits 28 / 27, the builtins at rva 0x164200 / 0x164190), AllowAds,
// DisableOffhandWeapons and DisableWeaponSwitch (+0x2bc 0x20 / 0x1000 / 0x800: rva 0x1629f0, 0x1619b0, 0x161a70); his flags as they were come back as
// the room closes. Set in the game frame from the commands both PCs of a network game have: the same game state on both.
#define GCLIENT_FLAGS 0xc
#define GCLIENT_WEAP_FLAGS 0x2bc
#define ROOM_FLAGS (0x10000000u | 0x08000000u)
#define ROOM_WEAP_FLAGS (0x20u | 0x1000u | 0x800u)
#define WEAP_DISABLED 0x80u
static uint32_t flags_was[2], weap_flags_was[2];
static int flags_kept[2];

// the game's code where the reference build has it (else the weapon stays down on every row)
static int flag_code_ok(void)
{
	static int ok = -1;
	if (ok >= 0)
		return ok;
	static const struct {
		unsigned rva;
		uint8_t n, bytes[10];
	} flag_code[] = {
#ifdef _WIN64
		    {0x161933, 10, {0x81, 0x88, 0xbc, 0x02, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00}}, // DisableWeapons: or dword [rax+0x2bc], 0x80
		    {0x164251, 7, {0x0f, 0xba, 0xf1, 0x1c, 0x89, 0x4a, 0x0c}},			   // AllowFire: btr ecx, 28; mov [rdx+0xc], ecx
		    {0x1641e1, 7, {0x0f, 0xba, 0xf1, 0x1b, 0x89, 0x4a, 0x0c}},			   // AllowMelee: btr ecx, 27; mov [rdx+0xc], ecx
		    {0x162a4e, 6, {0x8b, 0x8a, 0xbc, 0x02, 0x00, 0x00}},				   // AllowAds: mov ecx, [rdx+0x2bc] ...
		    {0x162a58, 3, {0x83, 0xe1, 0xdf}},							   // ... and ecx, ~0x20
		    {0x1619f3, 10, {0x81, 0x88, 0xbc, 0x02, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00}}, // DisableOffhandWeapons: or [rax+0x2bc], 0x1000
		    {0x161ab3, 10, {0x81, 0x88, 0xbc, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00}}  // DisableWeaponSwitch: or [rax+0x2bc], 0x800
#else // (the same flags at the same offsets)
		    {0x1b63e0, 10, {0x81, 0x8e, 0xbc, 0x02, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00}}, // DisableWeapons: or dword [esi+0x2bc], 0x80
		    {0x06b7cf, 7, {0x81, 0x66, 0x0c, 0xff, 0xff, 0xff, 0xef}},			   // AllowFire: and dword [esi+0xc], ~0x10000000
		    {0x0880ff, 7, {0x81, 0x66, 0x0c, 0xff, 0xff, 0xff, 0xf7}},			   // AllowMelee: and dword [esi+0xc], ~0x08000000
		    {0x1b7577, 7, {0x83, 0xa6, 0xbc, 0x02, 0x00, 0x00, 0xdf}},			   // AllowAds: and dword [esi+0x2bc], ~0x20
		    {0x1b64c0, 10, {0x81, 0x8e, 0xbc, 0x02, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00}}, // DisableOffhandWeapons: or [esi+0x2bc], 0x1000
		    {0x1b65a0, 10, {0x81, 0x8e, 0xbc, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00}}  // DisableWeaponSwitch: or [esi+0x2bc], 0x800
#endif
	};
	ok = 1;
	for (size_t i = 0; i < sizeof(flag_code) / sizeof(flag_code[0]) && ok; i++) {
		const uint8_t *at = img() + XR(flag_code[i].rva);
		if (!readable(at, flag_code[i].n) || memcmp(at, flag_code[i].bytes, flag_code[i].n)) {
			log_printf("looks: room: the game's code at rva 0x%x is not the expected: the weapon stays down on the hands row", flag_code[i].rva);
			ok = 0;
		}
	}
	return ok;
}

static uint8_t *gclient_of(int n)
{
	uint8_t *cl = *(uint8_t **)(img() + RVA_GENTITIES + (size_t)n * GENTITY_SIZE + GENTITY_CLIENT);
	return cl && readable(cl + GCLIENT_WEAP_FLAGS, 4) ? cl : NULL;
}

static void flags_room(int n, int on)
{
	uint8_t *cl = gclient_of(n);
	if (!cl || !flag_code_ok())
		return;
	uint32_t *f = (uint32_t *)(cl + GCLIENT_FLAGS), *w = (uint32_t *)(cl + GCLIENT_WEAP_FLAGS);
	if (on) {
		flags_was[n] = *f, weap_flags_was[n] = *w, flags_kept[n] = 1;
		*f |= ROOM_FLAGS;
		*w |= ROOM_WEAP_FLAGS | WEAP_DISABLED;
	} else if (flags_kept[n]) {
		*f = (*f & ~ROOM_FLAGS) | (flags_was[n] & ROOM_FLAGS);
		*w = (*w & ~(ROOM_WEAP_FLAGS | WEAP_DISABLED)) | (weap_flags_was[n] & (ROOM_WEAP_FLAGS | WEAP_DISABLED));
		flags_kept[n] = 0;
	}
}

static void weapon_up(int n, int up)
{
	uint8_t *cl = flags_kept[n] ? gclient_of(n) : NULL;
	if (!cl)
		return;
	uint32_t *w = (uint32_t *)(cl + GCLIENT_WEAP_FLAGS);
	const uint32_t want = up ? (*w & ~WEAP_DISABLED) : (*w | WEAP_DISABLED);
	if (want != *w) {
		*w = want;
		log_printf("looks: room: player %d's weapon %s (the hands row %s)", n + 1, up ? "comes up" : "goes down", up ? "chosen" : "left");
	}
}

// The weapon held in the view hides most of the hands (QA 2026-12-16: the gun's top filled the view, the hands below its edge): while this PC's player
// (or in the split screen either player) has the hands row, the weapon is drawn with a wider field of view of its own (the mod's cg_weaponFov,
// src/weaponfov.c: smaller) and a little higher (the game's cg_gun_z; cg_gun_x and _y: forward, sideways), so that the arms and hands show (the gun
// itself is hidden there, view_gun_hide: QA 2026-12-17, both forearms whole in a split screen's half); their own values back after. Drawing only, this PC's (lockstep-safe). The QA's mw2coop_looks_qa_gun "<field of view> <x> <y> <z>" tries others.
static const char *const gun_dvars[4] = {"cg_weaponFov", "cg_gun_x", "cg_gun_y", "cg_gun_z"};
static float gun_was[4];
static int gun_lifted;
static void gun_lift(int on)
{
	if (on == gun_lifted)
		return;
	gun_lifted = on;
	float want[4] = {100.0f, 0.0f, 0.0f, 1.0f}; // (the field of view is set, the place moved by; QA 2026-12-16 on Invasion's SCAR: higher showed its stock big)
	if (on) {
		char v[64] = "";
		if (game_dvar_raw("mw2coop_looks_qa_gun", v, sizeof(v)) && v[0])
			sscanf(v, "%f %f %f %f", &want[0], &want[1], &want[2], &want[3]);
	}
	for (int i = 0; i < 4; i++) {
		dvar_t *d = game_find_dvar(gun_dvars[i]);
		if (!d || d->type != 1) { // (a float; cg_weaponFov is registered by weaponfov.c where the build has the weapon's projection)
			if (on)
				log_printf("looks: room: no float dvar %s: the view's weapon keeps that", gun_dvars[i]);
			continue;
		}
		if (on) {
			gun_was[i] = d->current.value;
			d->current.value = i ? gun_was[i] + want[i] : want[i];
		} else
			d->current.value = gun_was[i];
	}
	if (on)
		log_printf("looks: room: the view's weapon drawn with a field of view of %.0f, moved %.1f %.1f %.1f (the hands row)", want[0], want[1], want[2], want[3]);
}

// The hands row shows the hands with no weapon in them (owner, 2026-12-17: "remove the weapon from the hands"). The weapon in the view is one DObj: the
// player's hands (its first model), the gun bolted to their tag_weapon and what else the weapon bolts on (the view model's setup, rva 0xc6480; its DObj
// under the handle 0x800 + 2 x local client + hand: a split screen's player 2 has 0x802 / 0x803, native.c viewmodel_setup_hook). While the hands row is
// chosen, every part of the models after the hands is hidden as HidePart hides one (the DObj's hidden parts; the game sets them only when it makes the view
// model, rva 0xc5970, for the weapon's hide tags), checked each frame (a view model made anew is hidden again), and the parts this hid are shown again
// after. Drawing only, this PC's view (lockstep-safe). The parts of a DObj go model after model: the models after the first take the last parts (as
// DObjGetModelBoneIndex counts them, rva 0x296720).
#ifdef _WIN64
#define RVA_CLIENT_DOBJ XR(0x1fece0) // DObj *(int handle): the client's DObjs (the view models' from 0x800)
#define DOBJ_NUM_MODELS 0xd
#define DOBJ_NUM_PARTS 0xe
#define DOBJ_MODELS 0xa8	   // XModel **
#define XMODEL_NUM_PARTS 8	   // XModel: numBones
#else
#define RVA_CLIENT_DOBJ XRA(0x0f3c70)
#define DOBJ_NUM_MODELS 9
#define DOBJ_NUM_PARTS 0xa
#define DOBJ_MODELS 0x98
#define XMODEL_NUM_PARTS 4
#endif
#define VIEW_HANDLE 0x800
static uint8_t *view_dobj[4];	   // per handle 0x800 + n: the DObj whose parts this hid
static uint32_t view_hid[4][6];	   // the parts this hid in it
static int view_parts_hidden[4];   // (QA) how many
static int view_hands_parts[4];	   // (QA) the hands' parts left shown

static int view_code_ok(void)
{
	static int ok = -1;
#ifdef _WIN64
	static const uint8_t head[] = {0x48, 0x63, 0xc1, 0x48, 0x8d, 0x0d}; // movsxd rax, ecx; lea rcx, [the handles' table]
#else
	static const uint8_t head[] = {0x8b, 0x44, 0x24, 0x04, 0x0f, 0xb7, 0x04, 0x45}; // mov eax, [esp+4]; movzx eax, word [eax*2+the handles' table]
#endif
	if (ok < 0) {
		const uint8_t *at = img() + RVA_CLIENT_DOBJ;
		ok = readable(at, sizeof(head)) && !memcmp(at, head, sizeof(head)) && gun_calls_ok();
		if (!ok)
			log_printf("looks: room: the game's code of the client's models is not the expected: the view keeps the weapon on the hands row");
	}
	return ok;
}

static void view_gun_hide(int h, int on)
{
	uint8_t *d = view_code_ok() ? ((uint8_t * (*)(int))(img() + RVA_CLIENT_DOBJ))(VIEW_HANDLE + h) : NULL;
	uint32_t bits[8] = {0};
	if (!on || !d || d != view_dobj[h]) { // (shown again: only in the DObj it hid them in; a view model made anew has the game's own)
		int any = 0;
		for (int i = 0; i < 6; i++)
			any |= view_hid[h][i] != 0;
		if (any && d && d == view_dobj[h]) {
			((void (*)(uint8_t *, uint32_t *))(img() + RVA_DOBJ_HIDDEN_GET))(d, bits);
			for (int i = 0; i < 6; i++)
				bits[i] &= ~view_hid[h][i];
			((void (*)(uint8_t *, const uint32_t *))(img() + RVA_DOBJ_HIDDEN_SET))(d, bits);
			log_printf("looks: room: the view's weapon shown again (%d parts)", view_parts_hidden[h]);
		}
		memset(view_hid[h], 0, sizeof(view_hid[h]));
		view_dobj[h] = NULL;
		view_parts_hidden[h] = view_hands_parts[h] = 0;
		if (!on || !d)
			return;
	}
	const int models = d[DOBJ_NUM_MODELS], parts = d[DOBJ_NUM_PARTS];
	uint8_t *const *list = *(uint8_t *const *const *)(d + DOBJ_MODELS);
	if (models < 2 || !list || !readable(list, (size_t)models * sizeof(void *)))
		return;
	int first = parts; // the first part of the models after the hands
	for (int m = models - 1; m >= 1; m--) {
		if (!list[m] || !readable(list[m], XMODEL_NUM_PARTS + 1))
			return;
		first -= list[m][XMODEL_NUM_PARTS];
	}
	if (first <= 0 || !list[0] || !readable(list[0], XMODEL_NUM_PARTS + 1) || first != list[0][XMODEL_NUM_PARTS])
		return; // (not the view model's make-up: the hands' parts first)
	((void (*)(uint8_t *, uint32_t *))(img() + RVA_DOBJ_HIDDEN_GET))(d, bits);
	uint32_t add[6] = {0};
	int added = 0;
	for (int p = first; p < parts && p < 192; p++) {
		const uint32_t bit = 0x80000000u >> (p & 31);
		if (!(bits[p >> 5] & bit))
			add[p >> 5] |= bit, added++;
	}
	if (!added)
		return;
	int now = 0;
	for (int i = 0; i < 6; i++) {
		bits[i] |= add[i], view_hid[h][i] |= add[i];
		for (uint32_t v = view_hid[h][i]; v; v &= v - 1)
			now++;
	}
	((void (*)(uint8_t *, const uint32_t *))(img() + RVA_DOBJ_HIDDEN_SET))(d, bits);
	if (!view_dobj[h]) {
		const char *hands = *(const char *const *)list[0], *gun = *(const char *const *)list[1];
		log_printf("looks: room: the view's weapon hidden on the hands row: %d parts of %d models after the hands (%s, the gun %s)", added, models - 1,
			   hands && readable(hands, 1) ? hands : "?", gun && readable(gun, 1) ? gun : "?");
	}
	view_dobj[h] = d;
	view_parts_hidden[h] = now;
	view_hands_parts[h] = first;
}


// The camera (owner, 2026-12-16: "a head chosen: the focus on it, and the camera glides close to it"): while the head row is chosen each player's view
// glides close to his character's head, a little left of it (the menu is at the left), and back on the other rows and once he is ready. His view is the
// room's anchor (maps\_mw2coop_looks::enter links him to it with no room to turn), so the anchor moves: in the game frame, an eased step of a glide of
// CAM_FRAMES frames, the same on both PCs of a network game; the client draws the anchor between its snapshots. The script tells where the anchor and the
// head are (mw2coop_looks_c1 / _c2: "<anchor> <x y z of the anchor> <pitch> <yaw> <the eye over the anchor> <x y z of the head>"); the anchor's place is
// written where the game keeps an entity's (its state's trajectory bases: the place +0x1c, the angles +0x40; the server's current origin +0xe8 and angles
// +0xf4; QA 2026-12-16: +0x18 read 0 and the place's x and y, +0x3c 0 and the pitch), each checked against the script's first (else the camera stays).
#define ENT_TR_ORIGIN 0x1c
#define ENT_TR_ANGLES 0x40
#define ENT_CUR_ORIGIN 0xe8
#define ENT_CUR_ANGLES 0xf4
#define CAM_FRAMES 12	   // 0.6 s
#define CAM_DIST 36.0f	   // from the eyes (the helmet and the shoulders in a split screen's half too)
#define CAM_SIDE 9.0f	   // the head right of the middle by this (the menu takes the left of the view)
#define CAM_EYE_DOWN 3.0f  // the face's middle under the eyes (the script tells the eyes' place: the head's tag_eye)
typedef struct {
	int ent, ok;
	float o[3], pitch, yaw, eye, head[3];
	int step; // 0 .. CAM_FRAMES
} cam_t;
static cam_t cam[2];

static int near3(const float *a, const float *b, float tol)
{
	return fabsf(a[0] - b[0]) < tol && fabsf(a[1] - b[1]) < tol && fabsf(a[2] - b[2]) < tol;
}

static int angle_near(float a, float b)
{
	const float d = fmodf(fabsf(a - b), 360.0f);
	return d < 0.5f || d > 359.5f;
}

static void cam_read(int n)
{
	char name[24], v[200] = "";
	cam_t *c = &cam[n];
	memset(c, 0, sizeof(*c));
	snprintf(name, sizeof(name), "mw2coop_looks_c%d", n + 1);
	if (!game_dvar_raw(name, v, sizeof(v)) || sscanf(v, "%d %f %f %f %f %f %f %f %f %f", &c->ent, &c->o[0], &c->o[1], &c->o[2], &c->pitch, &c->yaw, &c->eye,
							  &c->head[0], &c->head[1], &c->head[2]) != 10 || c->ent < 2 || c->ent >= 2048) {
		log_printf("looks: room: player %d's camera stays (no anchor told: \"%.80s\")", n + 1, v);
		return;
	}
	const uint8_t *e = img() + RVA_GENTITIES + (size_t)c->ent * GENTITY_SIZE;
	const float *tr = (const float *)(e + ENT_TR_ORIGIN), *cur = (const float *)(e + ENT_CUR_ORIGIN), *tra = (const float *)(e + ENT_TR_ANGLES),
		    *cura = (const float *)(e + ENT_CUR_ANGLES);
	// (the script's numbers are printed with 6 digits or so: within a unit; the angles as the game keeps them, a turn more or less)
	const int angles_ok = angle_near(tra[0], c->pitch) && angle_near(tra[1], c->yaw) && angle_near(cura[0], c->pitch) && angle_near(cura[1], c->yaw);
	if (!readable(e, GENTITY_SIZE) || !near3(tr, c->o, 1.0f) || !near3(cur, c->o, 1.0f) || !angles_ok) {
		log_printf("looks: room: player %d's camera stays: the anchor %d is not where the game keeps it (%.1f %.1f %.1f / %.1f %.1f %.1f, angles %.1f %.1f / %.1f %.1f; told %.1f %.1f %.1f, %.1f %.1f)",
			   n + 1, c->ent, tr[0], tr[1], tr[2], cur[0], cur[1], cur[2], tra[0], tra[1], cura[0], cura[1], c->o[0], c->o[1], c->o[2], c->pitch, c->yaw);
		return;
	}
	memcpy(c->o, tr, sizeof(c->o)); // (the game's own numbers: the glide's start is exactly where the anchor stands)
	c->pitch = tra[0], c->yaw = tra[1];
	c->ok = 1;
	log_printf("looks: room: player %d's camera: the anchor %d at %.1f %.1f %.1f (pitch %.1f, yaw %.1f), the eye %.1f over it, the head at %.1f %.1f %.1f", n + 1, c->ent,
		   c->o[0], c->o[1], c->o[2], c->pitch, c->yaw, c->eye, c->head[0], c->head[1], c->head[2]);
}

// the anchor where the glide has it (step 0: as the script placed it)
static void cam_put(int n)
{
	const cam_t *c = &cam[n];
	if (!c->ok)
		return;
	const float t = (float)c->step / CAM_FRAMES, e = t * t * (3.0f - 2.0f * t);
	const float yaw = c->yaw * 3.14159265f / 180.0f;
	const float fwd[2] = {cosf(yaw), sinf(yaw)}, right[2] = {sinf(yaw), -cosf(yaw)};
	const float eye[3] = {c->head[0] - fwd[0] * CAM_DIST - right[0] * CAM_SIDE, c->head[1] - fwd[1] * CAM_DIST - right[1] * CAM_SIDE, c->head[2] - CAM_EYE_DOWN};
	const float close[3] = {eye[0], eye[1], eye[2] - c->eye};
	float o[3], a[3] = {c->pitch * (1.0f - e), c->yaw, 0.0f};
	for (int i = 0; i < 3; i++)
		o[i] = c->o[i] + (close[i] - c->o[i]) * e;
	uint8_t *ent = img() + RVA_GENTITIES + (size_t)c->ent * GENTITY_SIZE;
	memcpy(ent + ENT_TR_ORIGIN, o, sizeof(o));
	memcpy(ent + ENT_CUR_ORIGIN, o, sizeof(o));
	memcpy(ent + ENT_TR_ANGLES, a, sizeof(a));
	memcpy(ent + ENT_CUR_ANGLES, a, sizeof(a));
}

static void cam_step(int n, int close)
{
	cam_t *c = &cam[n];
	if (!c->ok)
		return;
	const int was = c->step;
	if (close && c->step < CAM_FRAMES)
		c->step++;
	else if (!close && c->step > 0)
		c->step--;
	if (c->step != was) {
		cam_put(n);
		if (c->step == CAM_FRAMES || c->step == 0)
			log_printf("looks: room: player %d's camera %s", n + 1, c->step ? "is at the head" : "is back");
	}
}
static int choosers;

// each local client's view model (both hands: an akimbo weapon has two) of the player who has it: a split screen's player n is local client n, a network
// game's this PC's player local client 0 (the other player's view is not drawn here)
static void view_guns(int split, int mine, int off)
{
	for (int lc = 0; lc < 2; lc++) {
		const int n = split ? lc : lc ? -1 : mine;
		const int on = !off && n >= 0 && n < choosers && !chooser[n].ready && chooser[n].row == ROW_HANDS;
		view_gun_hide(lc * 2, on);
		view_gun_hide(lc * 2 + 1, on);
	}
}

static void (*inc_time_original)(void);
static void (*run_entity_original)(uint8_t *);
static int (*anim_time_original_a)(uint8_t *, int);
static int (*anim_time_original_b)(uint8_t *, int);

static unsigned script_time(void)
{
	return *(const uint32_t *)(img() + RVA_SCR_TIME) & 0xffffff;
}

static int player_entity(const uint8_t *ent)
{
	return *(void *const *)(ent + GENTITY_CLIENT) != NULL;
}

static void run_entity_held(uint8_t *ent)
{
	if (hold_on && !player_entity(ent))
		return;
	run_entity_original(ent);
}

static int anim_time_held_a(uint8_t *ent, int notify)
{
	return hold_on && !player_entity(ent) ? 0 : anim_time_original_a(ent, notify);
}

static int anim_time_held_b(uint8_t *ent, int notify)
{
	return hold_on && !player_entity(ent) ? 0 : anim_time_original_b(ent, notify);
}

// (main thread, in the game frame) set now, not through the console's buffer: the script reads the final choice (the weapons it gives) in the frames
// after the hold, and both PCs of a network game must read the same there
static void chooser_publish(int n, int state)
{
	chooser_t *c = &chooser[n];
	if (c->shown_head == c->head && c->shown_body == c->body && c->shown_row == c->row && c->shown_state == state && c->shown_prim == c->prim &&
	    c->shown_sec == c->sec && c->shown_hands == c->hands)
		return;
	c->shown_head = c->head, c->shown_body = c->body, c->shown_row = c->row, c->shown_state = state, c->shown_prim = c->prim, c->shown_sec = c->sec,
	c->shown_hands = c->hands;
	char name[24], value[64];
	snprintf(name, sizeof(name), "mw2coop_looks_p%d", n + 1);
	snprintf(value, sizeof(value), "%d %d %d %d %d %d %d", c->head, c->body, c->row, state, c->prim, c->sec, c->hands);
	dvar_set_now(name, value);
}

static DWORD WINAPI qa_menu(LPVOID unused);

// (main thread, the end of a game frame that was not held) the script asks for the hold
// A level's own narrow view is the player's view in the room too: No Russian's elevator sets cg_fovscale 0.3 (0.2 at its cough) and the gas mask's dark
// edges (hud_gasMaskOverlay), and the characters filled the picture between the elevator's doors (QA 2026-12-15). While the level is held a view narrower
// than the usual one gets the usual one (1, or the split screen's 0.75 of the console: maps\_load, src/native.c) and the edges go; after it the level's
// come back (its script time stood, so it set neither meanwhile). This PC's drawing alone: no game state, lockstep-safe.
static float view_fovscale;
static int view_fov_kept, view_mask_kept, view_2d_kept;
// The game's own 2D (the compass, the ammo, the hud elements, the subtitles) is not drawn while the room is open (owner, 2026-12-16: the menu alone over
// the picture): cg_draw2D off, on again after it, or at the next level when this one ended while held. Not when the player's config keeps the dvar
// (archived: a game closed in the room would keep it off).
static void view_2d(int on)
{
	dvar_t *d = game_find_dvar("cg_draw2D");
	if (!d || d->type != DVAR_TYPE_BOOL) {
		static int logged;
		if (on && !logged++)
			log_printf("looks: room: no cg_draw2D here: the game's own 2D stays while the room is open");
		return;
	}
	if (on) {
		if (d->current.enabled && !(d->flags & 1)) {
			d->current.enabled = 0;
			view_2d_kept = 1;
		}
		return;
	}
	if (view_2d_kept)
		d->current.enabled = 1;
	view_2d_kept = 0;
}

static void view_plain(int on)
{
	dvar_t *f = game_find_dvar("cg_fovscale"), *m = game_find_dvar("hud_gasMaskOverlay");
	view_2d(on);
	if (on) {
		const float usual = native_split_active() ? 0.75f : 1.0f;
		view_fov_kept = f && f->type == DVAR_TYPE_FLOAT && f->current.value < usual - 0.05f;
		if (view_fov_kept) {
			view_fovscale = f->current.value;
			f->current.value = usual;
		}
		view_mask_kept = m && m->type == DVAR_TYPE_BOOL && m->current.enabled;
		if (view_mask_kept)
			m->current.enabled = 0;
		if (view_fov_kept || view_mask_kept)
			log_printf("looks: room: the level's own view set aside while it is open (field of view scale %.2f, gas mask edges %s)", view_fov_kept ? view_fovscale : 1.0,
				   view_mask_kept ? "on" : "off");
		return;
	}
	if (view_fov_kept && f && f->type == DVAR_TYPE_FLOAT)
		f->current.value = view_fovscale;
	if (view_mask_kept && m && m->type == DVAR_TYPE_BOOL)
		m->current.enabled = 1;
	view_fov_kept = view_mask_kept = 0;
}

static void hold_check(void)
{
	char v[8] = "";
	game_dvar_raw("mw2coop_looks_hold", v, sizeof(v));
	if (v[0] != '1') {
		hold_ended = 0;
		return;
	}
	if (hold_ended)
		return;
	char mode[8] = "";
	game_dvar_raw("mw2coop_looks_mode", mode, sizeof(mode));
	room_weapons = mode[0] == '1' && !mode[1] ? 0 : weapon_count;
	if (!room_weapons && weapon_count)
		log_printf("looks: room: no weapon rows: the lobby's change of looks is once a session (each mission after has its own weapons)");
	room_hands = hands_here();
	if (hands_count && !room_hands)
		log_printf("looks: room: no hands row: the level gave the players no copies of its first-person hands");
	choosers = 0;
	for (int n = 0; n < 2; n++) {
		const seat_t s = seat_read(n);
		memset(&chooser[n], 0, sizeof(chooser[n]));
		chooser[n].shown_state = -1;
		if (!s.ok || s.state != 1)
			continue;
		chooser[n].head = s.head, chooser[n].body = s.body, chooser[n].row = s.row, chooser[n].prim = s.prim, chooser[n].sec = s.sec, chooser[n].hands = s.hands;
		chooser[n].use_was = 1; // (a Use held from before the room gives nothing)
		choosers = n + 1;
		gun_read(n);
		flags_room(n, 1); // (no firing and the weapon down while the room is open: the hands row raises it)
		cam_read(n);
	}
	if (!choosers) {
		log_printf("looks: room: a hold was asked for with nobody choosing: not held");
		game_cbuf_addtext("set mw2coop_looks_hold 0\n");
		hold_ended = 1;
		return;
	}
	game_cbuf_addtext("set mw2coop_looks_qa_ready \"\"\n");
	hold_time = hold_end_time = script_time();
	hold_frames = 0;
	InterlockedExchange(&hold_on, 1);
	view_plain(1);
	log_printf("looks: room: the level is held at script time %u (%d player%s choosing)", hold_time, choosers, choosers == 1 ? "" : "s");
	char qa[16] = "";
	if (game_dvar_raw("mw2coop_looks_qa", qa, sizeof(qa)) && !strcmp(qa, "menu"))
		CloseHandle(CreateThread(NULL, 0, qa_menu, NULL, 0, NULL));
}

static void step_choice(chooser_t *c, int d)
{
	const int count = (c->row == ROW_HEAD ? head_count : c->row == ROW_BODY ? body_count : c->row == ROW_HANDS ? hands_count : room_weapons) + 1;
	int *v = c->row == ROW_HEAD ? &c->head : c->row == ROW_BODY ? &c->body : c->row == ROW_HANDS ? &c->hands : c->row == ROW_PRIM ? &c->prim : &c->sec;
	*v = (*v + d + count) % count;
}

// the row above (v 1) or below (-1) among the room's rows
static int next_row(int row, int v)
{
	int rows[ROWS_ALL], at = 0;
	const int n = rows_of(room_weapons, room_hands, rows);
	while (at < n && rows[at] != row)
		at++;
	return rows[((at < n ? at : 0) - v + n) % n];
}

#define CAM_DELAY 10 // (frames of 50 ms: as the room opens the whole character is seen first, then the camera goes to the head)

// (main thread, the end of each held game frame) the players' choice from their last commands
static void room_tick(void)
{
	uint8_t *b = img();
	hold_frames++;
	char qa[16] = "";
	game_dvar_raw("mw2coop_looks_qa_ready", qa, sizeof(qa)); // (QA: "<player 1> <player 2>", 1 ready)
	int all = 1;
	for (int n = 0; n < choosers; n++) {
		chooser_t *c = &chooser[n];
		const uint8_t *cmd = b + RVA_SV_CLIENTS_ROOM + (size_t)n * SV_CLIENT_SIZE_ROOM + 0x1630;
		const uint8_t *cl = *(uint8_t *const *)(b + RVA_GENTITIES + (size_t)n * GENTITY_SIZE + GENTITY_CLIENT);
		const int forward = (int8_t)cmd[0x1a], right = (int8_t)cmd[0x1b];
		const int use = cl && ((*(const uint32_t *)(cl + GCLIENT_BUTTONS) | *(const uint32_t *)(cl + GCLIENT_BUTTONS_NEW)) & 0x28);
		if (!c->ready) {
			const int v = forward > 40 ? 1 : forward < -40 ? -1 : 0; // forward / back: the row above / below (the hands and weapon rows only where they are)
			if (v && v != c->fwd_was)
				c->row = next_row(c->row, v);
			c->fwd_was = v;
			const int d = right > 40 ? 1 : right < -40 ? -1 : 0; // right / left: the next or the last; held, on after 0.4 s every 0.1 s (frames of 50 ms)
			if (!d)
				c->repeat = 0;
			else if (d != c->dir_was) {
				step_choice(c, d);
				c->repeat = 8;
			} else if (--c->repeat <= 0) {
				step_choice(c, d);
				c->repeat = 2;
			}
			c->dir_was = d;
			if ((use && !c->use_was) || (strlen(qa) > (size_t)n * 2 && qa[n * 2] == '1')) {
				c->ready = 1;
				log_printf("looks: room: player %d is ready (head %d, body %d, hands %d, weapons %d %d) after %d frames", n + 1, c->head, c->body, c->hands, c->prim,
					   c->sec, hold_frames);
			}
			c->use_was = use;
		}
		all &= c->ready;
		gun_show(n);
		weapon_up(n, !c->ready && c->row == ROW_HANDS);
		cam_step(n, !c->ready && c->row == ROW_HEAD && hold_frames > CAM_DELAY);
		chooser_publish(n, c->ready ? 2 : 1);
	}
	{
		const int split = native_split_active(), mine = netwatch_this_pc_hosts() ? 0 : 1;
		int lift = 0;
		for (int n = 0; n < choosers; n++)
			lift |= (split || n == mine) && !chooser[n].ready && chooser[n].row == ROW_HANDS;
		gun_lift(lift);
		view_guns(split, mine, all);
	}
	if (all) {
		for (int n = 0; n < choosers; n++) {
			chooser_publish(n, 0);
			flags_room(n, 0);
			cam[n].ok = 0;
		}
		gun_lift(0);
		game_cbuf_addtext("set mw2coop_looks_hold 0\n");
		hold_ended = 1;
		InterlockedExchange(&hold_on, 0);
		view_plain(0);
		hold_end_time = script_time();
		log_printf("looks: room: all ready: the level goes on after %d held frames (script time %u, held at %u)", hold_frames, hold_end_time, hold_time);
	}
}

static void inc_time_held(void)
{
	if (!hold_on) {
		inc_time_original();
		hold_check();
		return;
	}
	((void (*)(void))(img() + RVA_SCR_RUN_THREADS))(); // the threads a notify of this frame woke
	((void (*)(void))(img() + RVA_SCR_FREE_ENTITIES))();
	room_tick();
}

static void hold_install(void)
{
#ifdef _WIN64
	static const uint8_t inc_head[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
	static const uint8_t run_head[] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x60};
#define RUN_HOOK hook_function_near
#else
	uint8_t run_head[] = {0xa1, 0, 0, 0, 0, 0x83, 0xec, 0x18}; // mov eax, [0x10a3c40]; sub esp, 18h (the iw4x-sp client's exe: the variable elsewhere)
	const uint32_t run_var = XV(0x10a3c40);
	memcpy(run_head + 1, &run_var, 4);
#define RUN_HOOK hook_function
#endif
	uint8_t *b = img();
	const int anim_a = b[RVA_ANIM_TIME_CALL_A] == 0xe8 && hook_call(b + RVA_ANIM_TIME_CALL_A, (void *)anim_time_held_a, (void **)&anim_time_original_a);
	const int anim_b = b[RVA_ANIM_TIME_CALL_B] == 0xe8 && hook_call(b + RVA_ANIM_TIME_CALL_B, (void *)anim_time_held_b, (void **)&anim_time_original_b);
	const int run = RUN_HOOK(b + RVA_RUN_ENTITY, run_head, sizeof(run_head), (void *)run_entity_held, (void **)&run_entity_original);
	// the time's hook last: without the others the level is not held
#ifdef _WIN64
	const int inc = anim_a && anim_b && run && hook_function(b + RVA_SCR_INC_TIME, inc_head, sizeof(inc_head), (void *)inc_time_held, (void **)&inc_time_original);
#else
	const int inc = anim_a && anim_b && run && b[RVA_SCR_INC_TIME_CALL] == 0xe8 && hook_call(b + RVA_SCR_INC_TIME_CALL, (void *)inc_time_held, (void **)&inc_time_original);
#endif
	log_printf("looks: room: the level's hold %s (script time %d, entities %d, animations %d %d)", inc ? "is ready" : "could not be hooked: the room opens with the level going on",
		   inc, run, anim_a, anim_b);
}

// QA (mw2coop_looks_qa "menu", set before the level; the scenario looksmenu checks what comes after): player 1's keys pressed as a player would
// (mw2coop_qa_press: control.c), frames lm-<step>. In the split screen player 2's choice and readiness are set here; in a network pair both PCs run this
// and each presses its own player's keys (control.c presses only the local player's), so player 2 chooses with his own keys and both PCs check the same.
#define QA_UNTIL(cond, ms) for (int qa_t = 0; qa_t < (ms) / 50 && !(cond); qa_t++) Sleep(50) // (a pair: the partner's presses come a little later)
static int qa_count;
static void qa_check(int ok, const char *what, int value)
{
	log_printf("qa: looks %d: %s looksmenu: %s %d", ++qa_count, ok ? "PASS" : "FAIL", what, value);
}

static void qa_press_as(int player, const char *button, int ms)
{
	static int seq = 7000;
	char cmd[96];
	snprintf(cmd, sizeof(cmd), "set mw2coop_qa_press \"%d %s %d %d\"\n", player, button, ms, ++seq);
	game_cbuf_addtext(cmd);
	Sleep(ms < 250 ? 450 : (DWORD)ms + 350);
}

static void qa_press(const char *button, int ms)
{
	qa_press_as(1, button, ms);
}

static void qa_frame(const char *name)
{
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "set mw2coop_qa_shot %s\n", name);
	game_cbuf_addtext(cmd);
	Sleep(700);
}

// (QA) a player's chosen hands: whether this PC has them (their own zone is built, or the level has the model), and that his menu's note says so
static void qa_hands_state(int n, int hands)
{
	if (hands <= 0 || hands > hands_count)
		return;
	const char *model = catalog[hands_list[hands - 1]].model;
	const int built = zone_built(model), in = model_in(model);
	looks_menu_t m;
	int note = -1;
	// (the menu shows the rows as the game frame published them, a frame after the chooser took the key: read right after the key, the note was still
	// the one of the hands before, release QA 2026-12-22, an iw4x-sp pair's host)
	for (int t = 0, shown = -1; t < 100 && shown != hands; t++) {
		if (looks_menu_get(n, &m))
			for (int r = 0; r < m.rows; r++)
				if (m.kind[r] == ROW_HANDS)
					shown = m.index[r], note = m.later[r];
		if (shown != hands)
			Sleep(20);
	}
	log_printf("qa: looksmenu: player %d's hands %s: %s", n + 1, model,
		   built ? "their own zone is built" : in ? "the level has them" : "not built on this PC yet: from the next level load");
	qa_check(note == (!built && !in), "the menu's note says whether the chosen hands can be worn here: note", note);
}

static DWORD WINAPI qa_menu(LPVOID unused)
{
	(void)unused;
	{ // the camera's glide to the head (from CAM_DELAY frames into the room, CAM_FRAMES long) as this PC's view shows it: the cgame's view origin (rva
	  // 0x42d310) sampled every 4 ms; smooth when it moves in every drawn frame by a little, not once a game frame by a lot (in the split screen the two
	  // players' views take turns there: only a pair's numbers mean anything)
#ifdef _WIN64
		const float *view = (const float *)(img() + XR(0x42d310));
#else
		const float *view = (const float *)(img() + XRA(0x37fae8));
#endif
		float last[3] = {0, 0, 0}, first[3] = {0, 0, 0}, biggest = 0.0f;
		int changes = 0, moving_ms = 0;
		const DWORD t0 = GetTickCount();
		DWORD moved_at = 0, first_move = 0;
		while (GetTickCount() - t0 < 1500) {
			if (readable(view, 12) && (view[0] != last[0] || view[1] != last[1] || view[2] != last[2])) {
				const DWORD now = GetTickCount();
				if (changes) {
					const float d = sqrtf((view[0] - last[0]) * (view[0] - last[0]) + (view[1] - last[1]) * (view[1] - last[1]) + (view[2] - last[2]) * (view[2] - last[2]));
					if (d > biggest)
						biggest = d;
					if (!first_move)
						first_move = now;
					moved_at = now;
				} else
					memcpy(first, view, sizeof(first));
				memcpy(last, view, sizeof(last));
				changes++;
			}
			Sleep(4);
		}
		moving_ms = first_move ? (int)(moved_at - first_move) : 0;
		const float total = sqrtf((last[0] - first[0]) * (last[0] - first[0]) + (last[1] - first[1]) * (last[1] - first[1]) + (last[2] - first[2]) * (last[2] - first[2]));
		log_printf("qa: looksmenu: the view as the room opened: %d changes in 1500 ms, moving for %d ms, %.1f units in all, the largest step %.2f units", changes,
			   moving_ms, total, biggest);
	}
	qa_frame("lm-open");
	log_printf("qa: looksmenu: open: player 1 %d %d %d (hands %d), player 2 %d %d %d (hands %d) (%d choosing)", chooser[0].head, chooser[0].body, chooser[0].row,
		   chooser[0].hands, chooser[1].head, chooser[1].body, chooser[1].row, chooser[1].hands, choosers);
	const int pair = !native_split_active();
	log_printf("qa: looksmenu: %s", pair ? "a network pair: each PC presses its own player's keys" : "the split screen");
	// the steps from where the room opened: the choice kept from a mission before (the split screen's, or the network game's at a mission after the first)
	const int heads = head_count + 1, bodies = body_count + 1, h0 = chooser[0].head, b0 = chooser[0].body, h1 = chooser[1].head, b1 = chooser[1].body;
	const int v0 = chooser[0].hands, v1 = chooser[1].hands; // (the hands kept as well: steps from them)
	const int head3 = (h0 + 3) % heads, body4 = (b0 + 4) % bodies, head2_p2 = (h1 + 2) % heads, body_p2 = (b1 + bodies - 1) % bodies;
	for (int i = 0; i < 3; i++)
		qa_press("moveright", 150);
	Sleep(400);
	QA_UNTIL(chooser[0].head == head3, 3000);
	qa_check(chooser[0].head == head3 && chooser[0].row == ROW_HEAD, "three steps right: head", chooser[0].head);
	// the camera (owner, 2026-12-16): at the head while its row is chosen, back on the body row
	QA_UNTIL(cam[0].step == CAM_FRAMES, 3000);
	qa_check(cam[0].ok && cam[0].step == CAM_FRAMES, "the camera is at the head on the head row: step", cam[0].step);
	qa_frame("lm-head3");
	qa_press("back", 150);
	for (int i = 0; i < 5; i++)
		qa_press("moveright", 150);
	qa_press("moveleft", 150);
	Sleep(400);
	QA_UNTIL(chooser[0].row == ROW_BODY && chooser[0].body == body4, 3000);
	qa_check(chooser[0].row == ROW_BODY && chooser[0].body == body4, "down, five right, one left: row 1, body", chooser[0].body);
	QA_UNTIL(cam[0].step == 0, 3000);
	qa_check(cam[0].ok && cam[0].step == 0, "the camera is back on the body row: step", cam[0].step);
	qa_frame("lm-body4");
	qa_press("moveright", 2000);
	QA_UNTIL((chooser[0].body - body4 + bodies) % bodies > 6, 3000);
	qa_check((chooser[0].body - body4 + bodies) % bodies > 6, "a held key steps on: body", chooser[0].body);
	if (room_hands) { // the first-person hands: down, two on; the weapon comes up and the copy wears the chosen hands
		const int hands2 = (v0 + 2) % (hands_count + 1);
		qa_press("back", 150);
		qa_press("moveright", 150);
		qa_press("moveright", 150);
		Sleep(400);
		QA_UNTIL(chooser[0].row == ROW_HANDS && chooser[0].hands == hands2, 3000);
		qa_check(chooser[0].row == ROW_HANDS && chooser[0].hands == hands2, "the hands row: two on: hands", chooser[0].hands);
		const uint8_t *cl = gclient_of(0);
		QA_UNTIL(cl && !(*(const uint32_t *)(cl + GCLIENT_WEAP_FLAGS) & WEAP_DISABLED), 2000);
		qa_check(cl && !(*(const uint32_t *)(cl + GCLIENT_WEAP_FLAGS) & WEAP_DISABLED), "the weapon is up on the hands row: weapon flags",
			 cl ? (int)*(const uint32_t *)(cl + GCLIENT_WEAP_FLAGS) : -1);
		char pair[120];
		snprintf(pair, sizeof(pair), "mw2coop_look_v0 %s", hands2 ? catalog[hands_list[hands2 - 1]].model : "-");
		QA_UNTIL(strstr(room_have, pair) != NULL, 8000);
		qa_check(strstr(room_have, pair) != NULL, "player 1's hands wear the chosen ones (worn pairs)", (int)strlen(room_have));
		qa_hands_state(0, hands2);
		Sleep(1200); // (the weapon's raise)
		const int mine = native_split_active() || netwatch_this_pc_hosts(); // (a pair's client: his own player 2 is not on the hands row)
		QA_UNTIL(mine ? view_parts_hidden[0] > 0 : view_parts_hidden[0] == 0, 2000);
		qa_frame("lm-hands");
		qa_check(mine ? view_parts_hidden[0] > 0 && view_hands_parts[0] > 0 : view_parts_hidden[0] == 0,
			 mine ? "the hands hold no weapon on the hands row: the view's gun parts hidden" : "the view keeps its weapon: this PC's player is not on the hands row: parts hidden",
			 view_parts_hidden[0]);
		qa_check(gun_lifted == mine, mine ? "the view's weapon is drawn smaller on the hands row" : "the view's weapon stays: this PC's player is not on the hands row",
			 gun_lifted);
		char try_v[64] = "";
		game_dvar_raw("mw2coop_looks_qa_guns", try_v, sizeof(try_v)); // (QA: "<fov>,<x>,<y>,<z> ...": frames lm-hands-<n> with each)
		int tries = 0;
		for (char *ctx = NULL, *t = strtok_s(try_v, " ", &ctx); t && tries < 4; t = strtok_s(NULL, " ", &ctx), tries++) {
			char cmd[96], name[24];
			for (char *c = t; *c; c++)
				if (*c == ',')
					*c = ' ';
			snprintf(cmd, sizeof(cmd), "set mw2coop_looks_qa_gun \"%s\"\n", t);
			game_cbuf_addtext(cmd);
			Sleep(250); // (set; then put back, and the next held frame lifts it by the new values)
			gun_lift(0);
			Sleep(300);
			snprintf(name, sizeof(name), "lm-hands-%d", tries + 1);
			qa_frame(name);
		}
	} else
		log_printf("qa: looksmenu: no hands row here (%d hands in the catalog)", hands_count);
	if (room_weapons >= 2) { // the weapon rows: down to the primary, two on; down to the secondary, one on
		if (!room_hands)
			qa_press("back", 150);
		qa_press("back", 150);
		qa_press("moveright", 150);
		qa_press("moveright", 150);
		qa_press("back", 150);
		qa_press("moveright", 150);
		Sleep(400);
		QA_UNTIL(chooser[0].row == ROW_SEC && chooser[0].prim == 2 && chooser[0].sec == 1, 3000);
		qa_check(chooser[0].row == ROW_SEC && chooser[0].prim == 2 && chooser[0].sec == 1, "the weapon rows: primary 2, secondary 1, row", chooser[0].row);
		{
			const uint8_t *cl = gclient_of(0);
			QA_UNTIL(cl && (*(const uint32_t *)(cl + GCLIENT_WEAP_FLAGS) & WEAP_DISABLED), 2000);
			qa_check(cl && (*(const uint32_t *)(cl + GCLIENT_WEAP_FLAGS) & WEAP_DISABLED), "the weapon is down again off the hands row: weapon flags",
				 cl ? (int)*(const uint32_t *)(cl + GCLIENT_WEAP_FLAGS) : -1);
			qa_check(!view_parts_hidden[0] && !view_dobj[0], "the view's weapon is whole again off the hands row: parts still hidden", view_parts_hidden[0]);
		}
		qa_frame("lm-weapons");
		QA_UNTIL(!_stricmp(gun_weapon_now[0], weapon_name[0]), 3000);
		qa_check(!_stricmp(gun_weapon_now[0], weapon_name[0]) && (gun_hidden[0] > 0 || !gun_tags[0]), "the mannequin holds the secondary, the parts its variant has not hidden",
			 gun_hidden[0]);
		// the hands (owner, 2026-12-16: a pistol held as a rifle): a pistol in the pistol's character's, a launcher in the launcher's; the secondary's choice
		// set here, then back to the first
		for (int pose = 1; pose <= 2; pose++) {
			int pick = 0;
			for (int i = 0; i < room_weapons && !pick; i++)
				if (weapon_pose(weapon_name[i]) == pose)
					pick = i + 1;
			if (!pick) {
				log_printf("qa: looksmenu: no %s in the weapon rows here", pose == 1 ? "pistol" : "launcher");
				continue;
			}
			chooser[0].sec = pick;
			QA_UNTIL(gun_pose[0] == pose && !_stricmp(gun_weapon_now[0], weapon_name[pick - 1]), 3000);
			qa_check(gun_pose[0] == pose && !_stricmp(gun_weapon_now[0], weapon_name[pick - 1]),
				 pose == 1 ? "a pistol in the hands of the pistol's character: pose" : "a launcher in the hands of the launcher's character: pose", gun_pose[0]);
			Sleep(500);
			qa_frame(pose == 1 ? "lm-pistol" : "lm-launcher");
		}
		chooser[0].sec = 1;
		QA_UNTIL(!_stricmp(gun_weapon_now[0], weapon_name[0]), 3000);
		for (int i = 0; i < 4 && chooser[0].row != ROW_BODY; i++) // (up, back to the body row: the next steps' rows as before)
			qa_press("forward", 150);
		QA_UNTIL(chooser[0].row == ROW_BODY, 3000);
	} else if (room_hands) {
		qa_press("forward", 150);
		QA_UNTIL(chooser[0].row == ROW_BODY, 3000);
	}
	if (room_weapons < 2)
		log_printf("qa: looksmenu: %d weapon rows here: the weapon rows are not tried", room_weapons);
	if (choosers > 1 && pair) { // player 2 with his own keys on his own PC: two heads on, then the body row and one body back
		// (on the host his steps come from the partner's PC, a few frames at once at times: a step may pass between two of its looks. The values stay
		// as his row moves on, so there the step's values on a row further on, or ready, are that step seen late: QA 2026-12-18, the host's checks 17
		// and 18 failed in one run of four while the client's passed and both PCs ended with the same choice)
		const int p2_partner = netwatch_this_pc_hosts(); // (player 2 is the partner's)
#define P2_AT(r) (chooser[1].row == (r) || (p2_partner && (chooser[1].row > (r) || chooser[1].ready)))
		qa_press_as(2, "moveright", 150);
		qa_press_as(2, "moveright", 150);
		qa_press_as(2, "back", 150);
		qa_press_as(2, "moveleft", 150);
		Sleep(400);
		QA_UNTIL(chooser[1].head == head2_p2 && P2_AT(ROW_BODY) && chooser[1].body == body_p2, 6000);
		qa_check(chooser[1].head == head2_p2 && P2_AT(ROW_BODY) && chooser[1].body == body_p2, "player 2's own keys: two heads on, row 1, one body back", chooser[1].body);
		if (room_hands) { // his hands: down, three on
			const int hands3 = (v1 + 3) % (hands_count + 1);
			qa_press_as(2, "back", 150);
			for (int i = 0; i < 3; i++)
				qa_press_as(2, "moveright", 150);
			Sleep(400);
			QA_UNTIL(P2_AT(ROW_HANDS) && chooser[1].hands == hands3, 6000);
			qa_check(P2_AT(ROW_HANDS) && chooser[1].hands == hands3, "player 2's own keys: hands", chooser[1].hands);
			qa_hands_state(1, hands3);
			const int own = !netwatch_this_pc_hosts(); // (the client's view is his own player 2's: local client 0; the host's player 1 is off the hands row now)
			QA_UNTIL(own ? view_parts_hidden[0] > 0 : view_parts_hidden[0] == 0, 3000);
			qa_check(own ? view_parts_hidden[0] > 0 : view_parts_hidden[0] == 0,
				 own ? "player 2's hands hold no weapon on his hands row: parts hidden" : "player 1's view keeps its weapon while player 2 has the hands row: parts hidden",
				 view_parts_hidden[0]);
			if (own) {
				Sleep(800);
				qa_frame("lm-hands-p2");
			}
		}
		if (room_weapons >= 3) { // and his weapon rows: down, three on (the primary)
			qa_press_as(2, "back", 150);
			for (int i = 0; i < 3; i++)
				qa_press_as(2, "moveright", 150);
			Sleep(400);
			QA_UNTIL(P2_AT(ROW_PRIM) && chooser[1].prim == 3, 6000);
			qa_check(P2_AT(ROW_PRIM) && chooser[1].prim == 3, "player 2's own keys: primary weapon", chooser[1].prim);
		}
#undef P2_AT
	} else if (choosers > 1)
		chooser[1].head = 20, chooser[1].body = 40, chooser[1].hands = room_hands ? 3 % (hands_count + 1) : 0, chooser[1].sec = room_weapons >= 3 ? 3 : 0;
	Sleep(1500);
	qa_frame("lm-both");
	if (pair)
		qa_press_as(2, "activate", 150);
	else
		game_cbuf_addtext("set mw2coop_looks_qa_ready \"0 1\"\n");
	Sleep(800);
	QA_UNTIL(choosers < 2 || chooser[1].ready, 3000);
	qa_frame("lm-p2ready");
	// (as the hold ended, when it has: in a pair the partner's Use may end it before this PC's check, QA 2026-12-16)
	qa_check((hold_on ? script_time() : hold_end_time) == hold_time, "the script time stood while the room was open: held frames", hold_frames);
	qa_press("activate", 150);
	for (int i = 0; i < 50 && hold_on; i++)
		Sleep(100);
	qa_check(!hold_on, "both ready: the level goes on after held frames", hold_frames);
	return 0;
}

static DWORD WINAPI room_watch(LPVOID unused)
{
	(void)unused;
	{ // what the level script reads (maps\_mw2coop_looks: flagged for co-op scripts by control.c)
		int saved[CHOICE_N];
		char cmd[64];
		snprintf(cmd, sizeof(cmd), "set mw2coop_looks_n \"%d %d %d\"\n", head_count + 1, body_count + 1, hands_count + 1);
		game_cbuf_addtext(cmd);
		game_cbuf_addtext("set mw2coop_looks_hold 0\nset mw2coop_looks_p1 \"\"\nset mw2coop_looks_p2 \"\"\nset mw2coop_looks_opened \"\"\n");
		// (made now, before any level, so that both PCs of a network game flag them for the level scripts before one reads them: src/control.c)
		game_cbuf_addtext("set mw2coop_looks_hands 0\nset mw2coop_look_v0 \"\"\nset mw2coop_look_v1 \"\"\n");
		choice_load(saved, CHOICE_SPLIT);
		choice_dvar(saved, 0);
		log_printf("looks: room: %d heads, %d bodies and %d hands to choose from; the split screen's last choice %d %d %d, %d %d %d", head_count, body_count,
			   hands_count, saved[0], saved[1], saved[4], saved[2], saved[3], saved[5]);
		choice_load(saved, CHOICE_NET); // (a client gets the host's with the session's start, after this)
		choice_dvar(saved, 1);
		log_printf("looks: room: the last network game this PC hosted: %d %d %d, %d %d %d", saved[0], saved[1], saved[4], saved[2], saved[3], saved[5]);
	}
	seat_t last[2] = {{0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}};
	for (;;) {
		Sleep(40);
		char running[8] = "", qa[400] = "", want[400] = "";
		game_dvar_raw("sv_running", running, sizeof(running));
		if (running[0] != '1')
			continue;
		seat_t seats[2] = {seat_read(0), seat_read(1)}; // (the menu itself: looks_menu.c, over each player's view)
		if (seats[0].ok && last[0].state && !seats[0].state) // the room closed: the choice is kept for the next missions
			choice_save(seats, !native_split_active());
		last[0] = seats[0], last[1] = seats[1];
		game_dvar_raw("mw2coop_looks_wear", qa, sizeof(qa)); // (QA: pairs of its own)
		if (qa[0])
			lstrcpynA(want, qa, sizeof(want));
		else
			for (int n = 0; n < 2; n++) {
				char target[24];
				snprintf(target, sizeof(target), "mw2coop_look_h%d", n);
				if (seats[n].ok && seats[n].head && transplant_look_made(target))
					snprintf(want + strlen(want), sizeof(want) - strlen(want), "%s%s %s", want[0] ? " " : "", target, catalog[head_list[seats[n].head - 1]].model);
				snprintf(target, sizeof(target), "mw2coop_look_b%d", n);
				if (seats[n].ok && seats[n].body && transplant_look_made(target))
					snprintf(want + strlen(want), sizeof(want) - strlen(want), "%s%s %s", want[0] ? " " : "", target, catalog[body_list[seats[n].body - 1]].model);
				snprintf(target, sizeof(target), "mw2coop_look_v%d", n); // the first-person hands (made only where the level script asked: hands_copies)
				if (seats[n].ok && seats[n].hands && transplant_look_made(target))
					snprintf(want + strlen(want), sizeof(want) - strlen(want), "%s%s %s", want[0] ? " " : "", target, catalog[hands_list[seats[n].hands - 1]].model);
			}
		AcquireSRWLockExclusive(&room_lock);
		const int changed = strcmp(room_target, want) != 0;
		if (changed)
			lstrcpynA(room_target, want, sizeof(room_target));
		ReleaseSRWLockExclusive(&room_lock);
		if (room_queued && GetTickCount() - room_step_at > 5000) { // a step that never came (the console's buffer was cleared): start again
			log_printf("looks: room: no step for 5 s, starting again");
			InterlockedExchange(&room_queued, 0);
		}
		if (!room_queued && (changed || room_stage != 0 || strcmp(want, room_have))) {
			room_step_at = GetTickCount();
			InterlockedExchange(&room_queued, 1);
			game_cbuf_addtext("mw2coop_looks_step\n");
		}
	}
	return 0;
}

// Before a level's own zones: the fitting room's zones go (the level change unloads only the level's), and the images' loadDefs are kept while the level's
// zones load (a source zone that is the level itself is built from them).
int looks_room_held(void)
{
	return hold_on;
}

// The lobby's Change of looks row (access.c; owner, 2026-12-15): 0 off, 1 once a session, 2 before each mission (the default). The host's pick, kept in
// mw2coop\looks\cache\mode.txt for its next games; the level script gets it as mw2coop_looks_mode (maps\_mw2coop_looks::room).
static volatile LONG mode_value = -1;
int looks_mode(void)
{
	if (mode_value < 0) {
		char path[MAX_PATH], line[16] = "";
		int m = 2;
		FILE *f = cache_file(path, sizeof(path), "mode.txt") ? fopen(path, "r") : NULL;
		if (f) {
			if (fgets(line, sizeof(line), f) && line[0] >= '0' && line[0] <= '2')
				m = line[0] - '0';
			fclose(f);
		}
		InterlockedExchange(&mode_value, m);
	}
	return (int)mode_value;
}

void looks_mode_set(int mode)
{
	if (mode < 0 || mode > 2)
		return;
	InterlockedExchange(&mode_value, mode);
	char path[MAX_PATH];
	if (cache_file(path, sizeof(path), ""))
		CreateDirectoryA(path, NULL); // (made by the first level's zones otherwise)
	FILE *f = cache_file(path, sizeof(path), "mode.txt") ? fopen(path, "w") : NULL;
	if (f) {
		fprintf(f, "%d\n", mode);
		fclose(f);
	}
}

// A session continued from a checkpoint (src/saves.c, after the load of its snapshot): a new process, whose players' choice is not published
// (mw2coop_looks_p1 / p2 empty, or another session's), and their copies would wear their own models. They wear the kept choice: the split screen's, or
// the network game's that the session got from the host (the same on both PCs), which is what they chose at their last room. A load within a session
// keeps what they wear, and a checkpoint taken before the level's room comes back to the room itself, which opens again.
void looks_after_continue(void)
{
	if (!active || !catalog_count)
		return;
	const int net = !native_split_active();
	char v[96] = "";
	int c[6] = {0, 0, 0, 0, 0, 0};
	game_dvar_raw(net ? "mw2coop_looks_net" : "mw2coop_looks_saved", v, sizeof(v));
	for (char *t = v; *t; t++)
		if (*t == '_')
			*t = ' ';
	sscanf(v, "%d %d %d %d %d %d", &c[0], &c[1], &c[2], &c[3], &c[4], &c[5]);
	char cmd[200];
	snprintf(cmd, sizeof(cmd), "set mw2coop_looks_p1 \"%d %d 0 0 0 0 %d\"\nset mw2coop_looks_p2 \"%d %d 0 0 0 0 %d\"\n", c[0], c[1], c[4], c[2], c[3], c[5]);
	game_cbuf_addtext(cmd);
	log_printf("looks: a continued session: the players wear the %s kept choice (%d %d %d, %d %d %d)", net ? "network game's" : "split screen's", c[0], c[1], c[4], c[2],
		   c[3], c[5]);
}

void looks_level_begin(void)
{
	if (!active)
		return;
	view_fov_kept = view_mask_kept = 0; // (a level that ended while held: the next sets its own view)
	view_2d(0);
	room_unload();
	room_stage = 0;
	room_have[0] = 0;
	InterlockedExchange(&hold_on, 0);
	hold_ended = 0;
	flags_kept[0] = flags_kept[1] = 0; // (the level's players are made anew)
	cam[0].ok = cam[1].ok = 0;
	gun_lift(0);
	memset(view_dobj, 0, sizeof(view_dobj)); // (the level's view models are gone)
	memset(view_hid, 0, sizeof(view_hid));
	memset(view_parts_hidden, 0, sizeof(view_parts_hidden));
	// a level loaded anew (from the menu, the next mission): its room opens again. A restart of the level without a load (the mod's restart at the start
	// point after a checkpoint that led to the failure again: The Enemy of My Enemy, QA 2026-12-15) keeps the dvar, and the room stays shut (the choice stays)
	game_cbuf_addtext("set mw2coop_looks_opened \"\"\n");
	memset(hands_ready, -1, sizeof(hands_ready));
	AcquireSRWLockExclusive(&room_lock);
	room_target[0] = 0;
	ReleaseSRWLockExclusive(&room_lock);
	InterlockedExchange(&filtering, 0);
	looks_zone_capture_reset();
	looks_zone_capture(1);
}

void looks_level_zones(const char *map)
{
	if (!active || !map || !map[0])
		return;
	extend_pools();
	build_catalog(map);
	qa_verify();
	looks_zone_capture(0);
	XZoneInfo_looks info[MAX_ZONES];
	int n = 0;
	for (int i = 0; i < zone_count; i++) {
		if (level_is(map, zones[i]))
			continue; // the level is that zone, or a Spec Ops map on it: already loaded
		if (!zone_file_exists(zones[i])) {
			log_printf("looks: zone %s is not in this game's zone folder: left out", zones[i]);
			continue;
		}
		info[n].name = zones[i];
		info[n].alloc_flags = 4; // as a Spec Ops zone over a level: unloaded with the level
		info[n].free_flags = 0;
		n++;
	}
	if (!n) { // (the usual case: the add-on's own zones load in the room) the level's own zones in, as the level waits for them a moment later anyway
		char qa[4] = "";
		if (GetEnvironmentVariableA("MW2COOP_QA_NOWAIT", qa, sizeof(qa))) { // (QA: the level's load as before the weapon rows)
			log_printf("looks: QA: no wait for the level's zones, no weapon rows");
			return;
		}
		wait_for_zones();
		log_addresses("with the level in");
		weapons_publish();
		return;
	}
	memset((void *)added, 0, sizeof(added));
	memset((void *)kept, 0, sizeof(kept));
	memset((void *)left_out, 0, sizeof(left_out));
	const int free_before = free_entries();
	const DWORD t0 = GetTickCount();
	InterlockedExchange(&filtering, 1);
	looks_zone_capture(1);
	((void (*)(XZoneInfo_looks *, uint32_t, int))(img() + RVA_DB_LOAD_XASSETS))(info, (uint32_t)n, 0); // (first waits for the level's own zones)
	const DWORD t1 = GetTickCount();
	wait_for_zones(); // the level's load waits for them: both PCs start it with them in
	InterlockedExchange(&filtering, 0);
	looks_zone_capture(0);
	weapons_publish(); // (before the level's scripts: they precache them)
	char line[700];
	int len = 0;
	long all = 0;
	for (int t = 0; t < 43; t++)
		if (added[t] || kept[t] || left_out[t]) {
			all += added[t] + kept[t] + left_out[t];
			if (len < (int)sizeof(line) - 40)
				len += snprintf(line + len, sizeof(line) - (size_t)len, " %s %ld/%ld/%ld", type_names[t], added[t], kept[t], left_out[t]);
		}
	MEMORYSTATUSEX ms = {sizeof(ms), 0, 0, 0, 0, 0, 0, 0, 0};
	GlobalMemoryStatusEx(&ms);
	log_printf("looks: %d source zone%s in %lu ms over %s (the level's own zones before them %lu ms), %ld registrations (added/the level's kept/left out):%s; asset table %d -> %d free, free RAM %llu MB", n,
		   n == 1 ? "" : "s", (unsigned long)(GetTickCount() - t1), map, (unsigned long)(t1 - t0), all, line, free_before, free_entries(), (unsigned long long)(ms.ullAvailPhys >> 20));
	static const int watched[] = {4, 3, 2, 5, 9, 10, 6, 7, 11, 13, 28, 30, 27, 1};
	len = 0;
	for (size_t i = 0; i < sizeof(watched) / sizeof(watched[0]); i++)
		len += snprintf(line + len, sizeof(line) - (size_t)len, " %s %d", type_names[watched[i]], pool_free(watched[i]));
	log_printf("looks: left in the pools:%s", line);
	char names[512] = "";
	if (GetEnvironmentVariableA("MW2COOP_QA_LOOKUP", names, sizeof(names)))
		for (char *tok = strtok(names, " "); tok; tok = strtok(NULL, " ")) { // "<name>" (an xmodel) or "<type number>:<name>"
			int type = 4;
			char *colon = strchr(tok, ':');
			if (colon && colon[1]) {
				type = atoi(tok);
				tok = colon + 1;
			}
			uint8_t *e = type >= 0 && type < 43 ? find_entry(type, tok) : NULL;
			const char *text = ""; // a string's text, the start of a raw file
			if (e && (type == 27 || type == 36)) {
				uint8_t *h = *(uint8_t **)(e + E_HEADER);
				if (type == 27)
					text = *(const char **)h;
				else if (*(int *)(h + sizeof(void *)) == 0) // (not compressed)
					text = *(const char **)(h + sizeof(void *) + 8);
			}
			log_printf("looks: QA: %s %s %s%.40s%s%.60s%s", type_names[type < 0 || type >= 43 ? 0 : type], tok, e ? "found in zone " : "not found", e ? zone_name(e[E_ZONE]) : "",
				   *text ? ": \"" : "", text, *text ? "\"" : "");
		}
	// QA of the own zones (looks_zone.c): MW2COOP_QA_BUILD="<xmodel>|<type>:<name> ..." writes each (loaded now) with what it needs into
	// mw2coop\looks\cache\looks_<name>.ff; with MW2COOP_QA_ROUNDTRIP=1 into rt_<name>.ff instead, then compares it with looks_<name>.ff (the round trip:
	// the zone loaded, written again, must give the same file).
	char build[512] = "";
	if (GetEnvironmentVariableA("MW2COOP_QA_BUILD", build, sizeof(build))) {
		char rt[8] = "";
		const int roundtrip = GetEnvironmentVariableA("MW2COOP_QA_ROUNDTRIP", rt, sizeof(rt)) && rt[0] == '1';
		for (char *tok = strtok(build, " "); tok; tok = strtok(NULL, " ")) {
			int type = 4;
			char *colon = strchr(tok, ':');
			if (colon && colon[1]) {
				type = atoi(tok);
				tok = colon + 1;
			}
			char msg[400];
			if (type == 100) { // "100:<xmodel>": a zone for each of the model's materials (the writer's material part on its own)
				const uint8_t *model = looks_find_header(4, tok);
				for (int i = 0; model && i < model[sizeof(void *) == 8 ? 0xa : 6]; i++) {
					const uint8_t *m = (*(const uint8_t *const **)(model + (sizeof(void *) == 8 ? 0x58 : 0x3c)))[i];
					const char *mname = looks_asset_name(5, m);
					const long long size = mname ? looks_zone_build(5, mname, LOOKS_ZONE_PREFIX, msg, sizeof(msg)) : 0;
					log_printf("looks: QA: zone of %s's material %d %s: %s%lld bytes: %s", tok, i, mname ? mname : "?", size ? "" : "FAILED, ", size, size || mname ? msg : "");
				}
				continue;
			}
			const DWORD t = GetTickCount();
			const long long size = looks_zone_build(type, tok, roundtrip ? "rt_" : LOOKS_ZONE_PREFIX, msg, sizeof(msg));
			log_printf("looks: QA: zone of %s %s: %s%lld bytes in %lu ms: %s", type_names[type < 0 || type >= 43 ? 0 : type], tok, size ? "" : "FAILED, ", size,
				   (unsigned long)(GetTickCount() - t), msg);
			if (size && roundtrip) {
				const int same = looks_zone_same(LOOKS_ZONE_PREFIX, "rt_", tok, msg, sizeof(msg));
				log_printf("looks: QA: round trip of %s: %s (%s)", tok, same ? "PASS" : "FAIL", msg);
			}
		}
	}
}
