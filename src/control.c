// Remote control for QA: lines appended to <game dir>\mw2coop\commands.txt are run in order.
//   plain line        -> Cbuf_AddText(0, line)
//   !cmds             -> log every registered console command
//   !dvars a b c ...  -> log the current values of those dvars ("@rva:size" reads memory)
//   !watch a b c ...  -> log those dvars whenever one of them changes (checked every 250 ms)
//   !sleep <ms>       -> pause the queue
//   !xuid_add <n>     -> QA only: shift this copy's XUID (two copies on one Steam account)
//   !loc <NAME>       -> log a localized string's text and bytes
//   !asset <type> <name>, !mem <address> <size> -> annotated memory dumps (memdump.c)
//   !party            -> QA: log the party slots and timers
//   !netlog <n>       -> QA: log the next n co-op packets
//   !trace <rva>      -> QA: log calls of the builtin method whose table entry is at rva, with GSC stacks
//   mw2coop_bind +activate (a plain line) -> QA: press a button as its key would (see bind_f)
//   !menuaction <menu> <item> -> QA: log what a menu item runs
//   !menus            -> QA: log the names of the menus the UI has loaded
//   !menuitems <menu> -> QA: log a menu's open/close scripts and its items
//   !shot <name>      -> QA: save this machine's next frame as mw2coop\shots\<name>.bmp (shot.c)
//   # comment
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "discord.h"
#include "control.h"
#include "game.h"
#include "log.h"
#include "transplant.h"
#include "memdump.h"
#include "menus.h"
#include "native.h"
#include "net.h"
#include "party.h"
#include "progress.h"
#include "rejoin.h"
#include "saves.h"
#include "scrdebug.h"
#include "settings.h"
#include "netwatch.h"
#include "markers.h"
#include "deadquote.h"
#include "enhopts.h"
#include "shot.h"

#define MAX_WATCH 24
#define CONTROL_CONSOLE_QUEUE 16
#define CONTROL_CONSOLE_LINE 256

static CRITICAL_SECTION control_console_lock;
static volatile LONG control_console_ready;
static HANDLE control_console_event; // wakes the control thread as soon as the console queues a command
static char control_console_lines[CONTROL_CONSOLE_QUEUE][CONTROL_CONSOLE_LINE];
static unsigned control_console_read, control_console_write, control_console_count;
static __thread int control_console_output;

static BOOL CALLBACK qa_find_window(HWND h, LPARAM data)
{
	DWORD pid;
	char cls[32];
	GetWindowThreadProcessId(h, &pid);
	if (pid == GetCurrentProcessId() && GetClassNameA(h, cls, sizeof(cls)) && lstrcmpA(cls, "IW4") == 0) {
		*(*(HWND **)data) = h;
		return FALSE;
	}
	return TRUE;
}

static char watch_names[MAX_WATCH][64];
static char watch_last[MAX_WATCH][256];
static int watch_count;

static void watch_set(char *args)
{
	watch_count = 0;
	for (char *tok = strtok(args, " \t"); tok && watch_count < MAX_WATCH; tok = strtok(NULL, " \t")) {
		lstrcpynA(watch_names[watch_count], tok, sizeof(watch_names[0]));
		watch_last[watch_count][0] = 0;
		watch_count++;
	}
}

// "@<rva hex>:<1|2|4|8>" reads game memory instead of a dvar;
// "*<rva hex>+<off hex>:<size>" reads the pointer at rva, then <size> bytes at pointer+off
static const char *watch_value(const char *name, char *buf, int size)
{
	if (name[0] == '*') {
		char *end;
		unsigned long long rva = strtoull(name + 1, &end, 16);
		unsigned long long off = *end == '+' ? strtoull(end + 1, &end, 16) : 0;
		int width = *end == ':' ? atoi(end + 1) : 4;
		snprintf(buf, size, "0x%llx", game_peek_ptr(rva, off, width));
		return buf;
	}
	if (name[0] != '@')
		return game_dvar_string(name, buf, size);
	char *end;
	unsigned long long rva = strtoull(name + 1, &end, 16);
	int width = *end == ':' ? atoi(end + 1) : 4;
	unsigned long long v = game_peek(rva, width);
	snprintf(buf, size, "0x%llx", v);
	return buf;
}

// Script channel (content/scripts/maps/_mw2coop.gsc): the level scripts run on both machines
// and set these dvars identically. mw2coop_state and mw2coop_qa_log are logged on both;
// requests in mw2coop_cmd ("<what> @<time>") are carried out by the host only. In a split screen session the one process is the server: the lobby's party
// is let go when the session starts, so its host flag is 0, and restarts, checkpoints and progress were dropped (a friendly killed: the mission never restarted).
static char last_state[256], last_qa[256], last_cmd[256], last_shot[96], last_dbg[256];

static void script_request(const char *cmd)
{
	int host = (int)game_peek(RVA_PARTY_IS_HOST, 1) || native_split_active();
	log_printf("script: request '%s' (%s)", cmd, host ? "host, acting" : "client, host acts");
	if (strncmp(cmd, "nextmap ", 8) == 0) {
		char map[64] = "";
		sscanf(cmd + 8, "%63s", map);
		if (map[0] == '@') // last mission: no next one
			map[0] = 0;
		if (host)
			progress_save(map, "", "");
		// Both machines start the next mission themselves (see mw2coop_launch_map in party.c).
		// ChangeLevel() cannot: its exit handler (rva 0x170e60) skips gameMode "so", which a
		// co-op session uses.
		if (map[0]) {
			char launch[128];
			snprintf(launch, sizeof(launch), "set coop_mapName %s\nmw2coop_launch_map\n", map);
			game_cbuf_addtext(launch);
		} else {
			// the last mission is over (after the credits, maps\_mw2coop::mission_complete): no next one to launch, both PCs leave the session for
			// the main menu, as single player does there; each PC does it itself, so neither sees the other drop (audit 2026-11-18, GSC F3)
			log_printf("control: the last mission is over: back to the main menu");
			rejoin_end("the last mission is over"); // (a planned end: nothing to go on with)
			game_cbuf_addtext("disconnect\n");
		}
		return;
	}
	if (!host)
		return;
	if (strncmp(cmd, "restart", 7) == 0) {
		const char *at = strchr(cmd, '@');
		if (at)
			saves_note_restart_request(atoi(at + 1));
		if (deadquote_hold_restart()) // a failed mission: after the game's own reload time, g_deathDelay (deadquote.c runs the fast_restart then)
			return;
		game_cbuf_addtext("fast_restart\n"); // SV_MapRestart sends coopRestart to the client; after a failed mission both load the last checkpoint (saves.c)
	} else if (strncmp(cmd, "checkpoint ", 11) == 0) {
		char map[64] = "", start[64] = "", spot[64] = "";
		int n = sscanf(cmd + 11, "%63s %63s %63s", map, start, spot);
		if (n >= 2 && start[0] != '@')
			progress_save(map, start, n == 3 && spot[0] != '@' ? spot : "");
	}
}

// In a co-op session GSC getdvar only returns the value of dvars whose flags contain one of
// 0x20c4 (SV_GetDvarCoop @0x230fc0); for all others it returns the default ("") so both
// lockstep machines see the same thing. Dvars made with "set" or script setdvar only carry
// 0x100 (external). These are the ones mw2coop needs scripts to read: give them 0x80 as soon
// as they exist (they keep 0x100, so script setdvar still works). The harness creates them
// before the level starts, so both machines flag them before any script reads them.
static const char *const synced_dvars[] = {"start", "mw2coop_god", "mw2coop_skill", "mw2coop_ff", "mw2coop_bledout", "mw2coop_cp_start", "mw2coop_cp_pos",
					   "mw2coop_qa", "mw2coop_qa_phase", "mw2coop_dbg_req", "mw2coop_museum", "mw2coop_skill_p1", "mw2coop_skill_p2", "mw2coop_qa_wait",
					   "mw2coop_qa_who", "mw2coop_qa_breachside", "mw2coop_qa_alone", // (the scenarios' options)
					   "mw2coop_saves", "mw2coop_looks_n", "mw2coop_looks_saved", "mw2coop_looks_hold", "mw2coop_looks_p1",
					   "mw2coop_looks_p2", "mw2coop_looks_room", "mw2coop_looks_opened", "mw2coop_looks_net", "mw2coop_looks_mode", "mw2coop_looks_w",
					   "mw2coop_looks_hands", "mw2coop_look_v0", "mw2coop_look_v1", // (the first-person hands' copies: maps\_mw2coop_looks::hands_for)
					   "vision_set_current", // (the vision maps\_utility::set_vision_set set: the looks add-on's room shows the level's own while open)
					   "mw2coop_lang", // (the game's language for the scripts, set below in script_channel_poll)
					   "bc_client"}; // (the Briefing mod's client, 2026-12-21: it registers bc_client "1" with no flags, and Briefing's scripts\sp\bc_main.gsc opens its
							 // "the mod's client is missing" popup when GetDvar does not give "1": in a network game that paused the host's level and the partner was
							 // dropped after 10 s. "1" on both PCs: the same in the lockstep state hash)

static void sync_dvar_flags(void)
{
	static int done[sizeof(synced_dvars) / sizeof(synced_dvars[0])];
	for (size_t i = 0; i < sizeof(synced_dvars) / sizeof(synced_dvars[0]); i++) {
		dvar_t *d = game_find_dvar(synced_dvars[i]);
		if (!d || (d->flags & 0x20c4))
			continue;
		d->flags |= 0x80;
		if (!done[i]++)
			log_printf("control: dvar %s made readable by co-op scripts (flags now 0x%x)", synced_dvars[i], d->flags);
	}
}

// A film-like scene hides the partner's name over his head (maps\_mw2coop_knife: the knife
// fight). The level hides friendly names with g_friendlyNameDist 0, but a co-op player's name is
// drawn at coopNameFontSize, which scripts may not set (not a saved dvar). While a script holds
// mw2coop_hide_names "1" the size is 0 here; drawing only, both lockstep machines stay the same.
static void partner_name_poll(void)
{
	static float saved = -1;
	char v[16];
	int hide = game_dvar_raw("mw2coop_hide_names", v, sizeof(v)) && strcmp(v, "1") == 0;
	dvar_t *d = game_find_dvar("coopNameFontSize");
	if (!d || d->type != DVAR_TYPE_FLOAT)
		return;
	if (hide && saved < 0) {
		saved = d->current.value;
		d->current.value = 0;
		log_printf("control: partner name hidden (coopNameFontSize %.2f -> 0)", saved);
	} else if (!hide && saved >= 0) {
		d->current.value = saved;
		log_printf("control: partner name shown again (coopNameFontSize %.2f)", saved);
		saved = -1;
	}
}

// QA input: a bot presses a button the way a key bound to it does. For a key the game looks the
// binding's name up in its bind table (rva 0x3be770, the index is the name's place: +attack 1,
// -attack 2, ..., +activate 0x31, -activate 0x32) and runs that index for the local client
// (rva 0xce450): odd indices hold a kbutton down, even ones let it go, and the usercmd built from
// the kbuttons carries the button to the server like any input. "+activate" in the console is
// no command in this build (only +moveup, +speed, +throw and a few more are), so
//   mw2coop_bind +activate | -activate | +forward | ...
// runs the binding itself, on the main thread like any console command. The key number is one
// no keyboard sends, so letting a real key go cannot end the press.
#define QA_KEY           0x1ff

static void bind_f(void)
{
#ifdef _WIN64
#define RVA_BIND_INDEX   XR(0x0d1810) // int (const char *name): the name's place in the bind table, 0 if none
#define RVA_EXEC_BINDING XR(0x0ce450) // void (int localClient, int index, int key)
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	const char *name = game_cmd_argv(1);
	int index = ((int (*)(const char *))(base + RVA_BIND_INDEX))(name);
	if (!index) {
		log_printf("control: no binding '%s'", name);
		return;
	}
	((void (*)(int, int, int))(base + RVA_EXEC_BINDING))(0, index, QA_KEY);
	log_printf("control: binding %s (%d)", name, index);
#else
	// The 32-bit game has the buttons as console commands ("+activate <key> [time]" / "-activate <key>", the kbutton
	// handlers 0x578340 / 0x5783e0 read the key number from the first argument): the same press with the QA key. The second argument, the time, is
	// there as in a key's own press: a script's NotifyOnPlayerCommand hears the command without its last two arguments (native.c, pad_binding).
	char cmd[64];
	const char *name = game_cmd_argv(1);
	if (name[0] != '+' && name[0] != '-') {
		log_printf("control: no binding '%s'", name);
		return;
	}
	snprintf(cmd, sizeof(cmd), "%s %d %lu\n", name, QA_KEY, (unsigned long)GetTickCount());
	game_cbuf_addtext(cmd);
	log_printf("control: binding %s", name);
#endif
}

static cmd_function_t bind_cmd = {NULL, "mw2coop_bind", NULL, NULL, bind_f CMD_NODE_FLAG};

// The debug tools: dbg_ents [filter], dbg_players, dbg_flags [filter], dbg_ai [filter] ask the level's script (maps\_mw2coop_dbg) for a list, which comes back into the console.
// The request is "<counter> <command> <filter>" in mw2coop_dbg_req, so asking twice in a row is a new request.
static void dbg_request(const char *what)
{
	static int counter;
	char cmd[160], filter[96] = "";
	const char *arg = game_cmd_argv(1);
	for (const char *c = arg ? arg : ""; *c && strlen(filter) < sizeof(filter) - 1; c++)
		if (*c != '"' && *c != ';' && *c != '\n' && *c != ' ')
			filter[strlen(filter)] = *c;
	snprintf(cmd, sizeof(cmd), "set mw2coop_dbg_req \"%d %s %s\"\n", ++counter, what, filter);
	game_cbuf_addtext(cmd);
	log_printf("control: debug request %s", cmd);
}
static void dbg_ents_f(void) { dbg_request("ents"); }
static void dbg_players_f(void) { dbg_request("players"); }
static void dbg_flags_f(void) { dbg_request("flags"); }
static void dbg_ai_f(void) { dbg_request("ai"); }
static cmd_function_t dbg_ents_cmd = {NULL, "dbg_ents", NULL, NULL, dbg_ents_f CMD_NODE_FLAG};
static cmd_function_t dbg_players_cmd = {NULL, "dbg_players", NULL, NULL, dbg_players_f CMD_NODE_FLAG};
static cmd_function_t dbg_flags_cmd = {NULL, "dbg_flags", NULL, NULL, dbg_flags_f CMD_NODE_FLAG};
static cmd_function_t dbg_ai_cmd = {NULL, "dbg_ai", NULL, NULL, dbg_ai_f CMD_NODE_FLAG};

// A QA scenario asks for a press with mw2coop_qa_press "<player 1|2> <button> <ms> <n>" (button
// without the +, n counts the presses). Both machines run the scenario; the one whose own player
// it is (the host plays player 1) holds the button down for ms (checked every 250 ms).
// "<player 1|2> <button> <ms> <n> <gap> <count>": count presses of ms, gap ms between them (quicker than a script's 50 ms steps: QA knifemash).
#define MAX_HELD 8
static char press_last[96];
static char held_name[MAX_HELD][32];
static DWORD held_until[MAX_HELD];

// a QA click: "<button> <ms>" let go after ms
static DWORD WINAPI tap_thread(LPVOID arg)
{
	char name[32], cmd[64];
	int ms = 100;
	if (sscanf((const char *)arg, "%31s %d", name, &ms) != 2)
		return 0;
	Sleep((DWORD)ms);
	snprintf(cmd, sizeof(cmd), "mw2coop_bind -%s\n", name);
	game_cbuf_addtext(cmd);
	return 0;
}

// "<button> <ms> <gap> <count>"
static DWORD WINAPI mash_thread(LPVOID arg)
{
	static char text[64];
	char name[32], cmd[64];
	int ms, gap, count;
	lstrcpynA(text, (const char *)arg, sizeof(text));
	if (sscanf(text, "%31s %d %d %d", name, &ms, &gap, &count) != 4)
		return 0;
	for (int i = 0; i < count; i++) {
		snprintf(cmd, sizeof(cmd), "mw2coop_bind +%s\n", name);
		game_cbuf_addtext(cmd);
		Sleep((DWORD)ms);
		snprintf(cmd, sizeof(cmd), "mw2coop_bind -%s\n", name);
		game_cbuf_addtext(cmd);
		Sleep((DWORD)gap);
	}
	log_printf("control: mashed %s: %d presses of %d ms, %d ms between them", name, count, ms, gap);
	return 0;
}

static void press_poll(void)
{
	char v[96], cmd[64];
	for (int i = 0; i < MAX_HELD; i++) {
		if (held_name[i][0] && (int)(GetTickCount() - held_until[i]) >= 0) {
			snprintf(cmd, sizeof(cmd), "mw2coop_bind -%s\n", held_name[i]);
			game_cbuf_addtext(cmd);
			held_name[i][0] = 0;
		}
	}
	if (!game_dvar_raw("mw2coop_qa_press", v, sizeof(v)) || !v[0] || strcmp(v, press_last) == 0)
		return;
	lstrcpynA(press_last, v, sizeof(press_last));
	int player, ms;
	char name[32];
	if (sscanf(v, "%d %31s %d", &player, name, &ms) != 3)
		return;
	// (split screen: both players are here and the party is reset; player 1's presses are the keyboard's, player 2's go through his pad's QA file)
	if (native_split_active() ? player != 1 : player != (game_peek(RVA_PARTY_IS_HOST, 1) ? 1 : 2))
		return;
	int gap, count;
	if (sscanf(v, "%*d %*s %*d %*d %d %d", &gap, &count) == 2) {
		static char mash[64];
		snprintf(mash, sizeof(mash), "%s %d %d %d", name, ms, gap, count);
		CloseHandle(CreateThread(NULL, 0, mash_thread, mash, 0, NULL));
		return;
	}
	if (ms > 0 && ms < 250) { // a click shorter than this poll's step (a mouse click is about 100 ms): its own thread lets it go
		static char tap_name[4][32];
		static int tap_next;
		char *keep = tap_name[tap_next];
		tap_next = (tap_next + 1) % 4;
		snprintf(keep, 32, "%s %d", name, ms);
		snprintf(cmd, sizeof(cmd), "mw2coop_bind +%s\n", name);
		game_cbuf_addtext(cmd);
		CloseHandle(CreateThread(NULL, 0, tap_thread, keep, 0, NULL));
		log_printf("control: qa click %s for %d ms", name, ms);
		return;
	}
	int slot = 0;
	while (slot < MAX_HELD - 1 && held_name[slot][0] && strcmp(held_name[slot], name) != 0)
		slot++;
	lstrcpynA(held_name[slot], name, sizeof(held_name[slot]));
	held_until[slot] = GetTickCount() + ms;
	log_printf("control: qa press %s for %d ms", name, ms);
	snprintf(cmd, sizeof(cmd), "mw2coop_bind +%s\n", name);
	game_cbuf_addtext(cmd);
}

// settings.ini [gameplay]: the options the player wrote there become the session dvars once the dvar table exists (a value of the console, typed earlier, is kept)
static void gameplay_apply_once(void)
{
	static int done;
	char cmd[96], cur[32];
	if (done || !game_find_dvar("sv_cheats"))
		return;
	done = 1;
	int fall = settings_gameplay_fall_damage(), jump = settings_gameplay_jump_height(), grav = settings_gameplay_gravity();
	if (fall >= 0 && !(game_dvar_raw("mw2coop_fall_damage", cur, sizeof(cur)) && cur[0])) {
		snprintf(cmd, sizeof(cmd), "set mw2coop_fall_damage %d\n", fall);
		game_cbuf_addtext(cmd);
	}
	if (jump > 0 && !(game_dvar_raw("mw2coop_jump_height", cur, sizeof(cur)) && cur[0])) {
		snprintf(cmd, sizeof(cmd), "set mw2coop_jump_height %d\n", jump);
		game_cbuf_addtext(cmd);
	}
	if (grav > 0 && !(game_dvar_raw("mw2coop_gravity", cur, sizeof(cur)) && cur[0])) {
		snprintf(cmd, sizeof(cmd), "set mw2coop_gravity %d\n", grav);
		game_cbuf_addtext(cmd);
	}
	if (fall >= 0 || jump > 0 || grav > 0)
		log_printf("control: settings.ini [gameplay] fall_damage %d jump_height %d gravity %d", fall, jump, grav);
}

// The session's gameplay options (the dvars mw2coop_fall_damage / mw2coop_jump_height / mw2coop_gravity, the host's values reach the client with the launch): written into the engine's own dvars,
// because a script may not set these in a co-op session (SetDvar / SetSavedDvar fail). An empty option leaves the game's value; a cleared one puts it back. The idea comes from H2-Mod's gameplay dvars.
typedef struct {
	const char *engine;  // the game's dvar
	const char *option;  // the session dvar
	int kind;            // 0: the option is "0" (off) -> value; 1: the option is a number -> that number
	double value;
	int have_orig;
	double orig;
} gameplay_target_t;

static gameplay_target_t gameplay_targets[] = {
	{"bg_fallDamageMinHeight", "mw2coop_fall_damage", 0, 9998, 0, 0},
	{"bg_fallDamageMaxHeight", "mw2coop_fall_damage", 0, 9999, 0, 0},
	{"jump_height", "mw2coop_jump_height", 1, 0, 0, 0},
	{"g_gravity", "mw2coop_gravity", 1, 0, 0, 0},
};

static double dvar_number(const dvar_t *d)
{
	return d->type == DVAR_TYPE_INT ? (double)d->current.integer : (double)d->current.value;
}

static void dvar_set_number(dvar_t *d, double v)
{
	if (d->type == DVAR_TYPE_INT)
		d->current.integer = d->latched.integer = (int32_t)v;
	else
		d->current.value = d->latched.value = (float)v;
}

static void gameplay_poll(void)
{
	for (size_t i = 0; i < sizeof(gameplay_targets) / sizeof(gameplay_targets[0]); i++) {
		gameplay_target_t *t = &gameplay_targets[i];
		dvar_t *d = game_find_dvar(t->engine);
		char opt[32] = "";
		double want = -1;
		if (!d || (d->type != DVAR_TYPE_FLOAT && d->type != DVAR_TYPE_INT))
			continue;
		game_dvar_raw(t->option, opt, sizeof(opt));
		if (t->kind == 0 && opt[0] == '0' && !opt[1])
			want = t->value;
		else if (t->kind == 1 && opt[0] >= '1' && opt[0] <= '9')
			want = atoi(opt);
		if (want >= 0) {
			if (!t->have_orig) {
				t->orig = dvar_number(d);
				t->have_orig = 1;
			}
			if (dvar_number(d) != want) {
				dvar_set_number(d, want);
				log_printf("control: gameplay option %s=%s: %s %g -> %g", t->option, opt, t->engine, t->orig, want);
			}
		} else if (t->have_orig) {
			dvar_set_number(d, t->orig);
			t->have_orig = 0;
			log_printf("control: gameplay option %s cleared: %s back to %g", t->option, t->engine, t->orig);
		}
	}
}

// A script wants player 2 to press his weapon key (maps\_mw2coop::sync_weapons: his hands are empty while player 1 holds a weapon; the client keeps its own weapon choice and undoes a script's
// SwitchToWeapon). In a split screen session native.c presses the second pad's key. In a network session both machines run the script in lockstep and set the dvar, and player 2 plays on the
// client: that machine's "weapnext" goes into its own command buffer, as if he pressed the key (issue 13: "the client loses his weapon without a cause"). The host never does.
static void weapnext_poll(void)
{
	static char last[24];
	char v[24];
	if (!game_dvar_raw("mw2coop_p2_weapnext", v, sizeof(v)) || !v[0] || strcmp(v, last) == 0)
		return;
	lstrcpynA(last, v, sizeof(last));
	if (game_peek(RVA_PARTY_IS_HOST, 1) || native_split_active())
		return;
#ifdef _WIN64
	game_cbuf_addtext("mw2coop_bind weapnext\n"); // the binding itself, as native.c's pad_action does: the plain console command "weapnext" does not reach the usercmd in this build
#else
	game_cbuf_addtext("weapnext\n"); // (32 bits: the key's command)
#endif
	log_printf("control: player 2's hands are empty: weapnext sent for him (%s)", v);
}

static void script_channel_poll(void)
{
	char v[256];
	sync_dvar_flags();
	partner_name_poll();
	transplant_poll();
	progress_poll();
	press_poll();
	weapnext_poll();
	enhopts_level_tick(); // the options page's field of view is held while a level runs (the menus' tick does not run then)
	netwatch_poll(); // the partner's silence and the games going apart (network co-op)
	saves_poll();	 // the client's checkpoint tag again until the host has it (network co-op)
	markers_poll();  // QA: the scenarios' questions about the drawn markers (markers.c)
	deadquote_poll(); // a failed co-op mission's death quote on this PC's screen (deadquote.c)
	// the game's language for the scripts: in a co-op session a script's GetDvar gives "" for loc_language (its flags: see synced_dvars), so its value goes into
	// mw2coop_lang (6: Russian), which is in synced_dvars. Read by the Endgame fix maps\_mw2fix_af_chase::gloat_subtitle_b (a subtitle timed by the voice). Each
	// PC's own: left out of the lockstep's state hash (netwatch.c, nw_private_dvar). Set again whenever it is not the language (a "set" sent while the game starts
	// is lost)
	{
		static DWORD lang_tick;
		static int lang_logged = -2;
		dvar_t *lang = game_find_dvar("loc_language");
		const int value = lang && (lang->type == DVAR_TYPE_INT || lang->type == DVAR_TYPE_ENUM) ? lang->current.integer : -1;
		char want[16], have[32];
		snprintf(want, sizeof(want), "%d", value);
		const DWORD now = GetTickCount();
		if (value >= 0 && (!game_dvar_raw("mw2coop_lang", have, sizeof(have)) || strcmp(have, want) != 0) && now - lang_tick >= 2000) {
			lang_tick = now;
			snprintf(v, sizeof(v), "set mw2coop_lang %d\n", value);
			game_cbuf_addtext(v);
			if (value != lang_logged) {
				lang_logged = value;
				log_printf("control: the game's language for the scripts: mw2coop_lang %d", value);
			}
		}
	}
	// a scenario asks both machines for a frame (mw2coop_qa_shot "<name>"): each saves its own. In the native split screen the frame is taken at Present (the composed
	// picture of both halves: EndScene runs several times per frame there), as weaponfov.c does
	if (game_dvar_raw("mw2coop_qa_shot", v, sizeof(v)) && v[0] && strcmp(v, last_shot) != 0) {
		lstrcpynA(last_shot, v, sizeof(last_shot));
		native_split_active() ? shot_request_present(v) : shot_request(v);
	}
	if (game_dvar_raw("mw2coop_state", v, sizeof(v)) && strcmp(v, last_state) != 0) {
		log_printf("script: %s", v);
		lstrcpynA(last_state, v, sizeof(last_state));
	}
	if (game_dvar_raw("mw2coop_qa_log", v, sizeof(v)) && strcmp(v, last_qa) != 0) {
		log_printf("qa: %s", v);
		lstrcpynA(last_qa, v, sizeof(last_qa));
	}
	// the debug tools (maps\_mw2coop_dbg): a script answers a dbg_* command with numbered lines "<n>|<text>" in mw2coop_dbg_out
	if (game_dvar_raw("mw2coop_dbg_out", v, sizeof(v)) && v[0] && strcmp(v, last_dbg) != 0) {
		lstrcpynA(last_dbg, v, sizeof(last_dbg));
		const char *bar = strchr(v, '|');
		const char *text = bar ? bar + 1 : v;
		log_printf("dbg: %s", text);
		console_print(text);
	}
	gameplay_apply_once();
	gameplay_poll();
	discord_poll();
	if (game_dvar_raw("mw2coop_cmd", v, sizeof(v)) && v[0] && strcmp(v, last_cmd) != 0) {
		lstrcpynA(last_cmd, v, sizeof(last_cmd));
		script_request(v);
	}
}

static void watch_poll(void)
{
	char now[256];
	script_channel_poll();
	for (int i = 0; i < watch_count; i++) {
		watch_value(watch_names[i], now, sizeof(now));
		if (strcmp(now, watch_last[i]) != 0) {
			log_printf("watch: %s = %s", watch_names[i], now);
			lstrcpynA(watch_last[i], now, sizeof(watch_last[i]));
		}
	}
}

// QA: "!watchw <rva> [size 1|2|4|8]": a hardware watchpoint on writes to the game memory at rva, set for every thread; each hit logs the writer (rva of the instruction and of
// the return addresses on its stack) and the thread goes on. Finds what changes a variable (the UI state, 2026-10-29).
#include <tlhelp32.h>
static volatile uintptr_t watchw_addrs[4];
static volatile int watchw_count;
static volatile int watchw_exec; // "!watchx": the slots are execute breakpoints (the hit logs the caller and the first arguments)
static volatile uintptr_t watchx_peek; // "!watchx ... @<rva>": the int at this rva goes into each hit's line too
static int (*watchw_probe)(void); // set by native.c: a number the hit lines carry (the live client context)
void control_set_probe(int (*fn)(void))
{
	watchw_probe = fn;
}
static LONG CALLBACK watchw_veh(EXCEPTION_POINTERS *ep)
{
	if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(ep->ContextRecord->Dr6 & 0xf))
		return EXCEPTION_CONTINUE_SEARCH;
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
#ifdef _WIN64
	const uintptr_t ip = ep->ContextRecord->Rip, sp = ep->ContextRecord->Rsp;
#else
	const uintptr_t ip = ep->ContextRecord->Eip, sp = ep->ContextRecord->Esp;
#endif
	for (int w = 0; w < 4; w++) {
		if (!(ep->ContextRecord->Dr6 & (1u << w)))
			continue;
		if (watchw_exec) { // an execute breakpoint at a function's entry: its return address and its first arguments (64 bits: rcx rdx r8; 32 bits: the stack, cdecl / stdcall)
			const uintptr_t *st = (const uintptr_t *)sp;
#ifdef _WIN64
			const unsigned long long a1 = ep->ContextRecord->Rcx, a2 = ep->ContextRecord->Rdx, a3 = ep->ContextRecord->R8;
#else
			const unsigned long long a1 = st[1], a2 = st[2], a3 = st[3];
#endif
			char peek[48] = "";
			if (watchx_peek)
				snprintf(peek, sizeof(peek), ", [0x%x] = %d", (unsigned)watchx_peek, *(const volatile int *)(base + watchx_peek));
			log_printf("watchx: rva 0x%x executed (thread %lu, ctx %d), called from rva 0x%x, args %llx %llx %llx%s", (unsigned)(ip - (uintptr_t)base), GetCurrentThreadId(),
				   watchw_probe ? watchw_probe() : -1, (unsigned)(st[0] - (uintptr_t)base), a1, a2, a3, peek);
			continue;
		}
		char line[1500];
		const uintptr_t a = watchw_addrs[w];
		int n = snprintf(line, sizeof(line), "watchw: written at %p by rva 0x%x (thread %lu), slot %d value %.2f ctx %d, stack rvas:", (void *)a, (unsigned)(ip - (uintptr_t)base), GetCurrentThreadId(), w,
				 a ? (double)*(const float *)a : 0.0, watchw_probe ? watchw_probe() : -1);
		const uintptr_t *st = (const uintptr_t *)sp;
		for (int i = 0; i < 400 && n < 1400; i++) {
			uintptr_t v = st[i];
			if (v > (uintptr_t)base + 0x1000 && v < (uintptr_t)base + 0x2a00000 && !IsBadReadPtr((void *)(v - 5), 5) && (((uint8_t *)v)[-5] == 0xe8 || ((uint8_t *)v)[-2] == 0xff || ((uint8_t *)v)[-6] == 0xff)) // raw-ok: the exe's code range as a plausibility test of a return address, not a game address
				n += snprintf(line + n, sizeof(line) - n, " %x", (unsigned)(v - (uintptr_t)base));
		}
		log_printf("%s", line);
	}
	ep->ContextRecord->Dr6 = 0;
	if (watchw_exec)
		ep->ContextRecord->EFlags |= 0x10000; // RF: the instruction runs once without hitting the breakpoint again
	return EXCEPTION_CONTINUE_EXECUTION;
}

// Up to four 4-byte write watchpoints (rva list), in every thread but the caller's.
static void watchw_set_multi(const uintptr_t *rvas, int count)
{
	static int installed;
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	if (!installed) {
		AddVectoredExceptionHandler(1, watchw_veh);
		installed = 1;
	}
	if (count > 4)
		count = 4;
	for (int i = 0; i < count; i++)
		watchw_addrs[i] = (uintptr_t)base + rvas[i];
	watchw_count = count;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	THREADENTRY32 te;
	te.dwSize = sizeof(te);
	int threads = 0;
	for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
		if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId())
			continue;
		HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
		if (!th)
			continue;
		if (SuspendThread(th) != (DWORD)-1) {
			CONTEXT ctx;
			memset(&ctx, 0, sizeof(ctx));
			ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
			if (GetThreadContext(th, &ctx)) {
				ctx.Dr0 = count > 0 ? (DWORD_PTR)watchw_addrs[0] : 0;
				ctx.Dr1 = count > 1 ? (DWORD_PTR)watchw_addrs[1] : 0;
				ctx.Dr2 = count > 2 ? (DWORD_PTR)watchw_addrs[2] : 0;
				ctx.Dr3 = count > 3 ? (DWORD_PTR)watchw_addrs[3] : 0;
				DWORD_PTR dr7 = 0;
				for (int i = 0; i < count; i++)
					dr7 |= watchw_exec ? (DWORD_PTR)(1u << (2 * i)) // slot enabled, execute (RW 00, LEN 00)
							   : (DWORD_PTR)(1u << (2 * i)) | ((DWORD_PTR)1 << (16 + 4 * i)) | ((DWORD_PTR)3 << (18 + 4 * i)); // slot enabled, write, 4 bytes
				ctx.Dr7 = dr7;
				SetThreadContext(th, &ctx);
				threads++;
			}
			ResumeThread(th);
		}
		CloseHandle(th);
	}
	CloseHandle(snap);
	log_printf("watchw: %d write watchpoints set in %d threads (first rva 0x%x)", count, threads, (unsigned)rvas[0]);
}

static void watchw_set(uintptr_t rva, int size)
{
	(void)size;
	watchw_set_multi(&rva, 1);
}

// For native.c: the same watchpoints, set from a helper thread so that the game's main thread is watched too.
static uintptr_t watchw_job[4];
static int watchw_job_n;
static DWORD WINAPI watchw_thread(LPVOID arg)
{
	(void)arg;
	watchw_set_multi(watchw_job, watchw_job_n);
	return 0;
}
void control_watch_multi(const uintptr_t *rvas, int count)
{
	if (count > 4)
		count = 4;
	for (int i = 0; i < count; i++)
		watchw_job[i] = rvas[i];
	watchw_job_n = count;
	HANDLE h = CreateThread(NULL, 0, watchw_thread, NULL, 0, NULL);
	if (h)
		CloseHandle(h);
}
void control_watch_write(uintptr_t rva, int size)
{
	(void)size;
	control_watch_multi(&rva, 1);
}

static void run_line(char *line)
{
	size_t n = strlen(line);
	while (n && (line[n - 1] == '\r' || line[n - 1] == '\n' || line[n - 1] == ' '))
		line[--n] = 0;
	if (!n || line[0] == '#')
		return;
	if (strncmp(line, "!sleep ", 7) == 0) {
		int ms = atoi(line + 7);
		log_printf("control: sleep %d ms", ms);
		for (int t = 0; t < ms; t += 250) {
			Sleep(250);
			watch_poll();
			menus_poll();
		}
		return;
	}
	if (strncmp(line, "!xuid_add ", 10) == 0) {
		// QA only: two test copies on one Steam account share an XUID, and the host ignores a
		// coopConnect from its own XUID. Shift this copy's XUID so they can pair up.
		game_xuid_add(strtoll(line + 10, NULL, 10));
		return;
	}
#ifdef _WIN64
	if (strcmp(line, "!objdump") == 0) { // QA: the level's objectives as the server keeps them, configstrings 0x10 + n (objective_position etc. write "state", "org",
		// "entNumPlusOne" ...: rva 0x199450), read with SV_GetConfigstring (rva 0x232190). From this thread (QA only: the server may change one meanwhile).
		uint8_t *img = (uint8_t *)GetModuleHandleA(NULL);
		void (*get_cs)(int, char *, int) = (void (*)(int, char *, int))(img + XR(0x232190));
		static char cs[1024];
		int shown = 0;
		for (int i = 0; i < 32; i++) {
			cs[0] = 0;
			get_cs(0x10 + i, cs, sizeof(cs));
			if (cs[0]) {
				log_printf("objdump: objective %d: %.300s", i, cs);
				shown++;
			}
		}
		log_printf("objdump: %d objective(s)", shown);
		return;
	}
#endif
	if (strcmp(line, "!cmds") == 0) {
		game_log_commands();
		return;
	}
	if (strncmp(line, "!trace ", 7) == 0) {
		scrdebug_trace_method((uintptr_t)strtoull(line + 7, NULL, 16));
		return;
	}
	if (strncmp(line, "!watchx ", 8) == 0) { // QA: "!watchx <rva> [<rva> ..] [@<rva>]" (hex, up to 4): execute breakpoints in every thread; each hit logs the caller, the first
		// arguments, the client context and (with @) the int at that rva
		uintptr_t r[4];
		int n = 0;
		for (char *t = strtok(line + 8, " "); t; t = strtok(NULL, " ")) {
			if (t[0] == '@')
				watchx_peek = (uintptr_t)strtoul(t + 1, NULL, 16);
			else if (n < 4)
				r[n++] = (uintptr_t)strtoul(t, NULL, 16);
		}
		if (n) {
			watchw_exec = 1;
			control_watch_multi(r, n);
		}
		return;
	}
	if (strncmp(line, "!watchw ", 8) == 0) {
		unsigned rva = 0, size = 4;
		if (sscanf(line + 8, "%x %u", &rva, &size) >= 1)
			watchw_set(rva, (int)size);
		return;
	}
	if (strncmp(line, "!dvars ", 7) == 0) {
		char val[256];
		for (char *tok = strtok(line + 7, " \t"); tok; tok = strtok(NULL, " \t"))
			log_printf("dvar: %s = %s", tok, watch_value(tok, val, sizeof(val)));
		return;
	}
	if (strncmp(line, "!loc ", 5) == 0) {
		// a localized string's text and bytes (ASSET_TYPE_LOCALIZE_ENTRY 27: {value, name})
		typedef void *(*find_t)(int, const char *);
		const char **entry = ((find_t)((uint8_t *)GetModuleHandleA(NULL) + RVA_DB_FIND_HEADER))(27, line + 5);
		const char *v = entry ? entry[0] : NULL;
		char hex[512] = "";
		for (int i = 0; v && v[i] && i < 80; i++)
			snprintf(hex + strlen(hex), sizeof(hex) - strlen(hex), "%02x ", (unsigned char)v[i]);
		log_printf("loc: %s = '%s' [%s]", line + 5, v ? v : "(none)", hex);
		return;
	}
	if (strcmp(line, "!menus") == 0) {
		menus_log_names();
		return;
	}
	if (strncmp(line, "!menuinst ", 10) == 0) { // !menuinst <menu> <material>
		char nm[64], mt[64];
		if (sscanf(line + 10, "%63s %63s", nm, mt) == 2)
			menus_log_instances(nm, mt);
		return;
	}
	if (strncmp(line, "!menusearch ", 12) == 0) {
		menus_find_text(line + 12);
		return;
	}
	if (strncmp(line, "!menuitems ", 11) == 0) {
		menus_log_items(line + 11);
		return;
	}
	if (strncmp(line, "!menuaction ", 12) == 0) {
		char menu[64] = "", item[64] = "";
		if (sscanf(line + 12, "%63s %63s", menu, item) == 2)
			menus_log_action(menu, item);
		return;
	}
	if (strncmp(line, "!close", 6) == 0) { // QA: WM_CLOSE posted to the game window (what Alt+F4 or the window's X button do: PostQuitMessage, then the game's own quit)
		HWND game = NULL;
		struct find_data {
			HWND *out;
		} fd = {&game};
		EnumWindows(qa_find_window, (LPARAM)&fd);
		log_printf("control: !close %s", game ? "posts WM_CLOSE to the game window" : "found no game window");
		if (game)
			PostMessageA(game, WM_CLOSE, 0, 0);
		return;
	}
	if (strncmp(line, "!key ", 5) == 0) { // QA: a key press posted to the game window ("!key 1b" is Escape; virtual key code in hex; "!key 27 x": an extended key,
		unsigned vk = 0;                    // the arrows and the like: without the flag the game reads the number pad's key of that scan code)
		char ext = 0;
		if (sscanf(line + 5, "%x %c", &vk, &ext) >= 1) {
			HWND game = NULL;
			struct find_data {
				HWND *out;
			} fd = {&game};
			EnumWindows(qa_find_window, (LPARAM)&fd);
			if (game) {
				UINT scan = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
				const LPARAM x = ext == 'x' ? (1u << 24) : 0;
				PostMessageA(game, WM_KEYDOWN, vk, 1 | (scan << 16) | x);
				Sleep(80);
				PostMessageA(game, WM_KEYUP, vk, 1 | (scan << 16) | x | (3u << 30));
				log_printf("control: key %02x posted to the game window", vk);
			}
		}
		return;
	}
	if (strncmp(line, "!type ", 6) == 0) { // QA: characters posted to the game window as typed text (the developer console reads them)
		HWND game = NULL;
		struct find_data {
			HWND *out;
		} fd = {&game};
		EnumWindows(qa_find_window, (LPARAM)&fd);
		if (game) {
			for (const char *c = line + 6; *c; c++)
				PostMessageA(game, WM_CHAR, (WPARAM)(unsigned char)*c, 1);
			log_printf("control: typed '%s'", line + 6);
		}
		return;
	}
	if (strncmp(line, "!pshot ", 7) == 0) { // the frame as presented (native split screen QA)
		shot_request_present(line + 7);
		return;
	}
	if (strncmp(line, "!shot ", 6) == 0) {
		shot_request(line + 6);
		return;
	}
	if (strcmp(line, "!party") == 0) {
		party_log_state();
		return;
	}
	if (strncmp(line, "!netlog ", 8) == 0) {
		net_log_budget(atoi(line + 8));
		return;
	}
	if (memdump_command(line))
		return;
	if (strncmp(line, "!watch ", 7) == 0) {
		watch_set(line + 7);
		watch_poll();
		return;
	}
	char cmd[1024];
	snprintf(cmd, sizeof(cmd), "%s\n", line);
	log_printf("control: cbuf <- %s", line);
	game_cbuf_addtext(cmd);
}

int control_console_command(const char *line)
{
	const char *p = line;
	if (!p)
		return 0;
	while (*p == ' ' || *p == '\t')
		p++;
	if (*p != '!')
		return 0;
	if (InterlockedCompareExchange(&control_console_ready, 0, 0) != 1 || strlen(p) >= CONTROL_CONSOLE_LINE)
		return -1;
	EnterCriticalSection(&control_console_lock);
	if (control_console_count == CONTROL_CONSOLE_QUEUE) {
		LeaveCriticalSection(&control_console_lock);
		return -1;
	}
	lstrcpynA(control_console_lines[control_console_write], p, CONTROL_CONSOLE_LINE);
	control_console_write = (control_console_write + 1) % CONTROL_CONSOLE_QUEUE;
	control_console_count++;
	LeaveCriticalSection(&control_console_lock);
	if (control_console_event)
		SetEvent(control_console_event);
	return 1;
}

int control_console_output_active(void)
{
	return control_console_output;
}

static void control_console_run_pending(void)
{
	for (int i = 0; i < CONTROL_CONSOLE_QUEUE; i++) {
		char line[CONTROL_CONSOLE_LINE];
		EnterCriticalSection(&control_console_lock);
		if (!control_console_count) {
			LeaveCriticalSection(&control_console_lock);
			break;
		}
		lstrcpynA(line, control_console_lines[control_console_read], sizeof(line));
		control_console_read = (control_console_read + 1) % CONTROL_CONSOLE_QUEUE;
		control_console_count--;
		LeaveCriticalSection(&control_console_lock);
		control_console_output = 1;
		run_line(line);
		control_console_output = 0;
	}
}

// The command file (QA: tools/qa_pair.sh) runs console commands, so it is read only when the file is
// already there at start-up: a file that shows up in the game folder later is not run, and a normal
// session does not look for it four times a second.
static int commands_enabled;

static DWORD WINAPI control_thread(LPVOID path_arg)
{
	const char *path = (const char *)path_arg;
	LONGLONG offset = 0;
	char pending[4096];
	int plen = 0;
	for (;;) {
		if (control_console_event)
			WaitForSingleObject(control_console_event, 250);
		else
			Sleep(250);
		control_console_run_pending();
		watch_poll();
		menus_poll();
		if (!commands_enabled)
			continue;
		HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
				       OPEN_EXISTING, 0, NULL);
		if (f == INVALID_HANDLE_VALUE)
			continue;
		LARGE_INTEGER size;
		GetFileSizeEx(f, &size);
		if (size.QuadPart < offset)
			offset = 0; // file was replaced
		LARGE_INTEGER pos = {.QuadPart = offset};
		SetFilePointerEx(f, pos, NULL, FILE_BEGIN);
		char buf[1024];
		DWORD got;
		while (ReadFile(f, buf, sizeof(buf), &got, NULL) && got) {
			offset += got;
			for (DWORD i = 0; i < got; i++) {
				if (buf[i] == '\n' || plen == (int)sizeof(pending) - 1) {
					pending[plen] = 0;
					run_line(pending);
					plen = 0;
				} else {
					pending[plen++] = buf[i];
				}
			}
		}
		CloseHandle(f);
	}
	return 0;
}

// A dvar a level script sets itself (GSC setdvar) has the same value on both lockstep machines,
// so scripts may read it back. Without this, getdvar reads "" in co-op for any dvar the script
// made: roadkill.gsc sets newintro 1 and then reads 0, which turns the SP-only slam-zoom intro
// back on in co-op and unlinks player 1 from the opening scene. The builtin's table entry
// ({name, func, developer}, rva 0x3c1568) is pointed at a wrapper that adds 0x80 after the set.
static void (*setdvar_orig)(void);

static void setdvar_wrap(void)
{
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	char name[64] = "";
	const char *s = ((const char *(*)(unsigned int))(base + RVA_SCR_GET_STRING))(0);
	if (s)
		lstrcpynA(name, s, sizeof(name));
	// the session recorder (maps\_mw2coop_rec.gsc): each line straight into the log, no dvar
	if (strcmp(name, "mw2coop_rec") == 0) {
		const char *line = ((const char *(*)(unsigned int))(base + RVA_SCR_GET_STRING))(1);
		log_printf("rec: %s", line ? line : "");
		return;
	}
	setdvar_orig();
	dvar_t *d = game_find_dvar(name);
	if (d && !(d->flags & 0x20c4))
		d->flags |= 0x80;
}

static void hook_script_setdvar(void)
{
	{ // QA bisect: a file mw2coop\nosetdvar next to the exe leaves the builtin alone
		char probe[MAX_PATH];
		DWORD n = GetModuleFileNameA(NULL, probe, MAX_PATH);
		while (n > 0 && probe[n - 1] != '\\')
			n--;
		probe[n] = 0;
		lstrcatA(probe, "mw2coop\\nosetdvar");
		if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) {
			log_printf("control: nosetdvar file found, the setdvar builtin is not wrapped");
			return;
		}
	}
	uint8_t *entry = game_builtin_entry(RVA_FN_SETDVAR_ENTRY, "setdvar");
	if (!entry) {
		log_printf("control: no setdvar entry at rva 0x%x, script dvars stay unreadable in co-op", RVA_FN_SETDVAR_ENTRY);
		return;
	}
	void (**func)(void) = (void (**)(void))(entry + sizeof(char *));
	setdvar_orig = *func;
	DWORD old;
	VirtualProtect(func, sizeof(*func), PAGE_READWRITE, &old);
	*func = setdvar_wrap;
	VirtualProtect(func, sizeof(*func), old, &old);
	log_printf("control: dvars set by scripts are readable by co-op scripts");
}

void control_start(void)
{
	static char path[MAX_PATH];
	hook_script_setdvar();
	game_add_command(&bind_cmd);
	game_add_command(&dbg_ents_cmd);
	game_add_command(&dbg_players_cmd);
	game_add_command(&dbg_flags_cmd);
	game_add_command(&dbg_ai_cmd);
	deadquote_install(); // its console command: the main thread sets the dead screen's time (deadquote.c)
	DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
	while (n > 0 && path[n - 1] != '\\')
		n--;
	path[n] = 0;
	lstrcatA(path, "mw2coop\\commands.txt");
	InitializeCriticalSection(&control_console_lock);
	control_console_event = CreateEventA(NULL, FALSE, FALSE, NULL);
	InterlockedExchange(&control_console_ready, 1);
	commands_enabled = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
	if (commands_enabled)
		log_printf("control: reading %s (QA)", path);
	else
		log_printf("control: no %s at start-up, the command file is not read", path);
	HANDLE thread = CreateThread(NULL, 0, control_thread, path, 0, NULL);
	if (thread) {
		InterlockedExchange(&control_console_ready, 1);
		CloseHandle(thread);
	} else {
		log_printf("control: could not start the control thread; direct !-commands are unavailable");
	}
}
