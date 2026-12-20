// Level scripts equip level.player only. Weapons reach player 2 through the scripts' weapon sync
// (maps\_mw2coop::sync_weapons); the rest of a loadout is set with player methods that scripts
// cannot read back, so it is mirrored here: when a script calls one of these methods on player 1
// in a co-op campaign session, the same call (same arguments, still on the script stack) runs
// on player 2 right after. Owner (2026-10-21): "look at what every mission gives the player and
// give the partner the same". maps\_loadout and the levels use them for:
//   setactionslot             night vision, claymore, C4, Predator and Cobra on the D-pad
//   setoffhandsecondaryclass  flash or smoke as the second grenade
//   givemaxammo, givestartammo  ammo refills (they skip a weapon the player does not have)
//   setthreatbiasgroup        the group enemies' threat biases are set against ("player" in 12
//                             levels): the partner is in the same group
//   enableweapons, disableweapons  a level turns the weapons off and on for "the player" (the Gulag fly-in: off for the
//                             ride, on for the sniper run from the helicopter); the partner's go with them (owner, 2026-11-16:
//                             player 2 had empty hands, and when he was handed the weapon he got it before player 1); not what one
//                             player does himself (own_hands)
// Mirrored one way, player 1 to player 2, as the weapon sync. Both lockstep machines run the
// same scripts, so both mirror the same calls.
//
// A method builtin is {const char *name; void (*func)(scr_entref_t); int developer} (0x18
// bytes, table in .rdata). scr_entref_t comes in ecx: entity number in the low 16 bits, class
// in the high 16 (0 = entity). g_entities: rva 0xd9e070, 0x2a0 bytes each, gclient_t * at +0x108.
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "game.h"
#include "log.h"
#include "mirror.h"
#include "scrdebug_stack.h"

#ifdef _WIN64
#define RVA_G_ENTITIES XR(0xd9e070)
#define GENTITY_SIZE 0x2a0
#define GENTITY_ACTOR 0x110
#define GENTITY_SENTIENT 0x118
#define SENTIENT_SIZE 0x88
#define KNOWN_SIZE 0x30 // what an actor knows of one sentient
#else
// 32-bit: g_entities at 0xea76b8, 0x270 bytes each; the entity reference is the method's one stack argument
#define RVA_G_ENTITIES XRA(0xaa76b8) // (0xaaac38 in the iw4x-sp client's exe)
#define GENTITY_SIZE 0x270
#define GENTITY_ACTOR 0x10c
#define GENTITY_SENTIENT 0x110
#define SENTIENT_SIZE 0x70
#define KNOWN_SIZE 0x2c
#endif
#define GENTITY_CLIENT 0x108

typedef void (*method_t)(uint32_t entref);

static uint8_t *base;

static const struct {
	uint32_t rva; // the table entry
	const char *name;
} mirrored[] = {
#ifdef _WIN64
	{0x339668, "setactionslot"},
	{0x339308, "setoffhandsecondaryclass"},
	{0x339110, "givemaxammo"},
	{0x3390f8, "givestartammo"},
	{0x348c50, "setthreatbiasgroup"}, // in the AI (sentient) method table
	{0, "enableweapons"}, // (found by name)
	{0, "disableweapons"},
#else
	{0x2e8ec4, "setactionslot"},
	{0x2e8d14, "setoffhandsecondaryclass"},
	{0x2e8c18, "givemaxammo"},
	{0x2e8c0c, "givestartammo"},
	{0x2eb140, "setthreatbiasgroup"}, // in the AI (sentient) method table
	{0, "enableweapons"},
	{0, "disableweapons"},
#endif
};
#define MIRRORED (sizeof(mirrored) / sizeof(mirrored[0]))

static method_t originals[MIRRORED];

static int is_client(int entnum)
{
	return *(void **)(base + RVA_G_ENTITIES + (size_t)entnum * GENTITY_SIZE + GENTITY_CLIENT) != NULL;
}

static int campaign_coop(void)
{
	char coop[8], map[64];
	if (!game_dvar_raw("coop", coop, sizeof(coop)) || strcmp(coop, "1") != 0)
		return 0;
	return game_dvar_raw("mapname", map, sizeof(map)) && _strnicmp(map, "so_", 3) != 0;
}

// A call made for player 1 himself, not for "the player" of a level: the co-op system's down and revive (maps\_coop: a downed player's weapons are put away,
// then his pistol comes out; a downed player hit again puts them away) and a dog's attack on him (animscripts/dog). Mirrored, a down of player 1 took the
// partner's weapons too, while he was trying to save him (a player's report and log, 2026-11-26: "the weapon goes when player 1 is wounded", each down of
// player 1 a "disableweapons also on player 2").
static const char *own_call(char *name, int size)
{
	uint32_t at[1];
	name[0] = 0;
	if (scrdebug_stack_offsets(at, 1) < 1)
		return NULL;
	scrdebug_stack_name(at[0], name, size);
	return !_strnicmp(name, "maps/_coop::", 12) || !_strnicmp(name, "animscripts/dog/", 16) || !_strnicmp(name, "maps/_mw2coop::downed_", 22) ||
			       !_strnicmp(name, "maps/_mw2coop_looks::", 21) // (the fitting room's: each player's own weapons, ammo, and hands put away in it)
		       ? name
		       : NULL;
}

// Weapons put away and taken out for one player by what he does himself (a player's report, 2026-12-20: "player 1's weapon state is doubled, when he slides down
// a hill or with the Predator's remote", "breaching the same door he shoots and I see the charge planted"): the slide, the Predator's laptop, an ammo box, a sentry
// gun he carries, the breach (its script turns each player's weapons off and on by itself: mirrored, player 2's weapon came up in the middle of his own breach,
// where raising a weapon IS planting the charge), and the ropes, seats and scenes the mod gives each player (its own scripts name the player they mean, and
// call both when they mean both). Only enableweapons and disableweapons: these scripts' action slots and ammo still reach player 2.
static int own_hands(const char *name)
{
	static const char *const callers[] = {
		"maps/_slowmo_breach::",
		"maps/_remotemissile::",
		"maps/_utility::beginsliding",
		"maps/_utility::endsliding",
		"maps/_load::ammo_cache_think_global",
		"common_scripts/utility::_disableweapon",
		"common_scripts/utility::_enableweapon",
		"maps/_mw2coop", // (every script of the mod's)
		"maps/af_caves_code::af_caves_rappel_behavior",
		"maps/gulag_code::player_rappels",
		"maps/roadkill_code::player_ride_vehicle",
	};
	for (size_t i = 0; i < sizeof(callers) / sizeof(callers[0]); i++)
		if (!_strnicmp(name, callers[i], strlen(callers[i])))
			return 1;
	return 0;
}

static int is_hands(int i)
{
	return !strcmp(mirrored[i].name, "enableweapons") || !strcmp(mirrored[i].name, "disableweapons");
}

static void call(int i, uint32_t entref)
{
	originals[i](entref);
	if (entref != 0 || !is_client(1) || !campaign_coop())
		return;
	char caller[96];
	if (own_call(caller, sizeof(caller)) || (is_hands(i) && caller[0] && own_hands(caller))) {
		log_printf("mirror: %s on player 1 only (%s: his own)", mirrored[i].name, caller);
		return;
	}
	originals[i](1);
	log_printf("mirror: %s also on player 2 (%s)", mirrored[i].name, caller[0] ? caller : "?");
}

#define WRAP(i) \
	static void wrap##i(uint32_t entref) { call(i, entref); }
WRAP(0)
WRAP(1)
WRAP(2)
WRAP(3)
WRAP(4)
WRAP(5)
WRAP(6)
static const method_t wrappers[MIRRORED] = {wrap0, wrap1, wrap2, wrap3, wrap4, wrap5, wrap6};

// clearenemy: a guard forgets where his enemy is. The game's function forgets the sentient he is after at the moment, one: in single player that is the player.
// The stealth scripts call it when a guard is born, because the spawners of some guards tell him at birth where every enemy is (the spawn flag PERFECTENEMYINFO),
// and when a group calms down. With two players he forgot one and went for the other at once, wherever he was: Just Like Old Times, the chess players at the
// cave's entrance, a third of a kilometre under the player still at the top of the cliff (a player's report, 2026-12-20: "stealth breaks at once at the entrance
// to the cave"; QA cavestealth). In a co-op campaign he forgets both, but for the two calls of the stealth logic that mean the enemy just lost out of sight.
static method_t clear_enemy;
static int32_t *sentients_at;	     // the game's pointer to its sentients (the operand in clearenemy's own code)
static uint32_t known_time;	     // in an actor: when he last knew where sentient 0 was
static int forgotten;

static void clear_enemy_both(uint32_t entref)
{
	clear_enemy(entref);
	if ((entref >> 16) || !is_client(1) || !campaign_coop())
		return;
	uint32_t at[1];
	char caller[96] = "";
	if (scrdebug_stack_offsets(at, 1) >= 1)
		scrdebug_stack_name(at[0], caller, sizeof(caller));
	if (!_strnicmp(caller, "maps/_stealth_visibility_enemy::enemy_threat_logic", 50) || !_strnicmp(caller, "maps/_stealth_visibility_enemy::enemy_alert_level_logic", 55))
		return;
	uint8_t *ents = base + RVA_G_ENTITIES;
	uint8_t *actor = *(uint8_t **)(ents + (size_t)(entref & 0xffff) * GENTITY_SIZE + GENTITY_ACTOR);
	uint8_t *sentients = *(uint8_t **)sentients_at;
	if (!actor || !sentients)
		return;
	for (int n = 0; n < 2; n++) {
		uint8_t *sentient = *(uint8_t **)(ents + (size_t)n * GENTITY_SIZE + GENTITY_SENTIENT);
		if (!sentient || sentient < sentients || (size_t)(sentient - sentients) >= 64 * SENTIENT_SIZE)
			continue;
		int32_t *when = (int32_t *)(actor + known_time + (size_t)(sentient - sentients) / SENTIENT_SIZE * KNOWN_SIZE);
		if (!*when)
			continue;
		if (forgotten++ < 40)
			log_printf("mirror: clearenemy: guard %u forgets player %d too, known since %d (%s)", entref & 0xffff, n + 1, *when, caller[0] ? caller : "?");
		*when = 0;
	}
}

// The two numbers come out of the function itself (its address differs between the builds): "sub reg, [the sentients]", then "mov dword [actor + reg + n], 0".
static void clear_enemy_install(void)
{
	uint8_t *entry = game_builtin_entry(0, "clearenemy");
	method_t *func = entry ? (method_t *)(entry + sizeof(char *)) : NULL;
	const uint8_t *code = func ? (const uint8_t *)*func : NULL;
	for (int i = 0; code && i < 0xa0; i++) {
#ifdef _WIN64
		if (!sentients_at && code[i] == 0x48 && code[i + 1] == 0x2b && (code[i + 2] & 0xc7) == 0x05)
			sentients_at = (int32_t *)(code + i + 7 + *(const int32_t *)(code + i + 3));
#else
		if (!sentients_at && code[i] == 0x2b && (code[i + 1] & 0xc7) == 0x05)
			sentients_at = *(int32_t *const *)(code + i + 2);
#endif
		// c7 /0 with a SIB byte and a 32-bit displacement, the value 0
		if (sentients_at && code[i] == 0xc7 && code[i + 1] == 0x84 && *(const uint32_t *)(code + i + 3) < 0x1000 && !*(const uint32_t *)(code + i + 7)) {
			known_time = *(const uint32_t *)(code + i + 3);
			break;
		}
	}
	if (!known_time) {
		log_printf("mirror: clearenemy is %s: in stealth a guard can go on knowing about the second player", code ? "not the function this mod knows" : "not found");
		return;
	}
	DWORD old;
	clear_enemy = *func;
	VirtualProtect(func, sizeof(*func), PAGE_READWRITE, &old);
	*func = clear_enemy_both;
	VirtualProtect(func, sizeof(*func), old, &old);
	log_printf("mirror: clearenemy makes a guard forget both players (the sentients at rva 0x%x, +0x%x in an actor)", (uint32_t)((uint8_t *)sentients_at - base), known_time);
}

void mirror_install(void)
{
	base = (uint8_t *)GetModuleHandleA(NULL);
	if (game_qa_flag("nomirror")) {
		log_printf("mirror: nomirror file found, nothing is wrapped");
		return;
	}
	clear_enemy_install();
	int done = 0;
	for (size_t i = 0; i < MIRRORED; i++) {
		uint8_t *entry = game_builtin_entry(XR(mirrored[i].rva), mirrored[i].name);
		if (!entry) {
			log_printf("mirror: no %s at rva 0x%x or anywhere else, player 2 does not get it", mirrored[i].name, mirrored[i].rva);
			continue;
		}
		method_t *func = (method_t *)(entry + sizeof(char *)); // {name, function, developer}
		originals[i] = *func;
		DWORD old;
		VirtualProtect(func, sizeof(*func), PAGE_READWRITE, &old);
		*func = wrappers[i];
		VirtualProtect(func, sizeof(*func), old, &old);
		done++;
	}
	log_printf("mirror: %d player methods also equip player 2 in co-op", done);
}
