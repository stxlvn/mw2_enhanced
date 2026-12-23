// Who may join a campaign lobby, and how a player gets into a locked one.
//
// Host: the lobby's "Access" row (a copy of Invite Friend on the free line under it) cycles
//   open -> Steam friends only -> password -> open. In password mode a "Password" row under
//   Friendly fire opens the text popup that sets it (owner, 2026-10-23: switching to password
//   mode must not ask for it at once; a separate button, and no start until it is set). Until a
//   password is set the lobby is locked for everyone but Steam friends and Start asks for it.
// - A Steam friend of the host always gets in: friends join through Steam invites. The XUID in a
//   coopConnect is the SteamID; ISteamFriends013::GetFriendRelationship (vtable slot 5) == 3.
// - open: anyone who finds the lobby on the network or knows the address.
// - password: others must send "mw2coop_auth <password>" from the address they connect from
//   first; the host keeps that address for 60 s.
// - Steam friends only: the lobby does not answer network queries and others are refused.
// A refused coopConnect never reaches the game; the host answers "coopReject <reason>".
// Whatever the access, the host also lets a connect through only from a PC that runs the same mod (modver.c: its version and content, sent before each
// connect; [network] version_check=0 lets every version in).
//
// Host: the "Friendly fire" row under it (owner, 2026-10-22) toggles whether the players can hurt
//   each other; on by default (the game's own co-op lets them). The setting is the dvar
//   mw2coop_ff ("1"/"0"), sent to the client with coopLaunch (src/progress.c) and applied by
//   maps\_mw2coop::friendly_fire_setting() on both machines.
//
// Host: the "If not revived" row under that one: a downed player whose time runs out fails the mission ("0", as the game has it; the default) or gets up beside
//   his partner ("1"). Both down fails it either way. The dvar mw2coop_bledout, sent like mw2coop_ff; maps\_mw2coop::bled_out_returns().
//
// Host, with the looks add-on only (src/looks.c): the "Change of looks" row under that one (owner, 2026-12-15) cycles off ("0": the players wear the
//   mission's own models, no fitting room) -> once a session ("1": the room at the session's first mission, the choice kept after it) -> before each mission
//   ("2", the default). The host's pick is kept for its next games (looks_mode_set). The dvar mw2coop_looks_mode, sent like mw2coop_ff; set to it again
//   while the lobby is open, which also ends a "once" session's "3" (the room was open: maps\_mw2coop_looks::room).
//
// Client: a locked lobby from the list, or an address typed in, opens a text popup
// ("mw2coop_edit", a copy of the create-profile popup with its edit field bound to the dvar
// mw2coop_edit). The same popup sets the host's password.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "access.h"
#include "game.h"
#include "localize.h"
#include "log.h"
#include "looks.h"
#include "settings.h"
#include "steamnet.h"
#include "menus.h"
#include "menus_ui.h"
#include "modver.h"
#include "net.h"
#include "nick.h"
#include "upnp.h"

enum { ACCESS_OPEN, ACCESS_PASSWORD, ACCESS_STEAM };
enum { EDIT_NONE, EDIT_HOST_PASSWORD, EDIT_JOIN_PASSWORD, EDIT_ADDRESS, EDIT_NICK };

static uint8_t *base;
static volatile LONG access_mode = ACCESS_OPEN;
static char password[33];
static volatile LONG hosting; // this PC holds a campaign lobby (set by the menu tick)
static volatile LONG friendly_fire = 1;
static volatile LONG bledout_back; // a downed player nobody revived gets up beside his partner

static volatile uint64_t rejoin_partner_xuid; // rejoin.c: the partner of a session that broke off, let in whatever the access (0: none)

void access_rejoin_partner(uint64_t xuid)
{
	rejoin_partner_xuid = xuid;
}

static int edit_mode;
static uint8_t edit_ip[4];
static uint16_t edit_port;

#define MAX_AUTH 8
typedef struct {
	uint8_t ip[4];
	uint16_t port;
	DWORD at;
} Auth;
static Auth auths[MAX_AUTH];
static CRITICAL_SECTION auth_lock;

// ---------------------------------------------------------------- Steam

// steam_friend(): steamnet.c (night audit 2026-11-17, NET-2: this file had its own copy that looked for steam_api64.dll only and called the method without the 32-bit
// thiscall convention, so in the 32-bit build "Steam friends only" refused every friend)

// ---------------------------------------------------------------- the text popup

static uint8_t *edit_field; // the popup's edit field (its maxChars: 32, and 60 for an address, which may be a name)
static void open_edit(int mode, const char *title, const char *label)
{
	edit_mode = mode;
	if (edit_field)
		*(int *)(edit_field + 0x10) = mode == EDIT_ADDRESS ? 60 : 32;
	localize_select("MW2COOP_EDIT_TITLE", title);
	localize_select("MW2COOP_EDIT_LABEL", label);
	game_cbuf_addtext("set mw2coop_edit \"\"\nopenmenu mw2coop_edit\n");
}

static void add_edit_menu(void)
{
	if (ui_find_menu("mw2coop_edit"))
		return;
	uint8_t *src = ui_find_menu("profile_create_popmenu");
	if (!src || ui_item_index(src, "createprofile") < 0 || ui_item_index(src, "ok") < 0)
		return;
	uint8_t *menu = ui_clone_menu(src, "mw2coop_edit");
	*(void **)(menu + MENU_ON_OPEN) = ui_script_set("\"setfocus\" \"createprofile\" ; ");
	*(void **)(menu + MENU_ON_CLOSE) = NULL;
	int count = *(int *)(menu + MENU_ITEM_COUNT);
	uint8_t **items = *(uint8_t ***)(menu + MENU_ITEMS);
	static const char ok[] = "\"play\" \"mouse_click\" ; \"close\" \"self\" ; \"exec\" \"mw2coop_edit_ok\" ; ";
	for (int i = 0; i < count; i++) {
		uint8_t *it = items[i];
		const char *name = *(const char **)it;
		const char *text = *(const char **)(it + ITEM_TEXT);
		if (text && strcmp(text, "@MENU_CREATE_PLAYER_PROFILE") == 0)
			*(const char **)(it + ITEM_TEXT) = "@MW2COOP_EDIT_TITLE";
		if (!name)
			continue;
		if (strcmp(name, "createprofile") == 0) {
			// a plain edit field (the profile name field is a file-name field, 16, which drops
			// '.' and ':') holding up to 32 characters, 22 shown at a time (editFieldDef +0x10 maxChars,
			// +0x18 maxPaintChars: the field scrolls with the cursor)
			*(int *)(it + ITEM_TYPE) = ITEM_TYPE_EDITFIELD;
			*(int *)(it + ITEM_DATA_TYPE) = ITEM_TYPE_EDITFIELD;
			uint8_t *field = *(uint8_t **)(it + ITEM_TYPE_DATA);
			if (field) {
				uint8_t *copy = HeapAlloc(GetProcessHeap(), 0, 0x20);
				memcpy(copy, field, 0x20);
				*(int *)(copy + 0x10) = 32; // maxChars
				*(int *)(copy + 0x18) = 22; // maxPaintChars: what fits in the box; longer text scrolls
				*(uint8_t **)(it + ITEM_TYPE_DATA) = copy;
				edit_field = copy;
			}
			*(const char **)(it + ITEM_DVAR) = "mw2coop_edit";
			*(const char **)(it + ITEM_TEXT) = "@MW2COOP_EDIT_LABEL";
			*(void **)(it + ITEM_ACCEPT) = ui_script_set(ok); // Enter in the field
		} else if (strcmp(name, "ok") == 0) {
			*(void **)(it + ITEM_ACTION) = ui_script_set(ok);
		} else if (strcmp(name, "cancel") == 0) {
			*(void **)(it + ITEM_ACTION) = ui_script_set(UI_S_CLICK_CLOSE);
		}
	}
	if (ui_register_menu(menu))
		log_printf("access: text popup added");
}

static int parse_address(const char *text, uint8_t ip[4], uint16_t *port)
{
	unsigned a, b, c, d, p = settings_port();
	char tail;
	int n = sscanf(text, " %u.%u.%u.%u:%u %c", &a, &b, &c, &d, &p, &tail);
	if ((n != 4 && n != 5) || a > 255 || b > 255 || c > 255 || d > 255 || p == 0 || p > 65535)
		return 0;
	ip[0] = (uint8_t)a, ip[1] = (uint8_t)b, ip[2] = (uint8_t)c, ip[3] = (uint8_t)d;
	*port = (uint16_t)p;
	return 1;
}

// A name in the address's place (2026-12-22, as in CoD4 Enhanced: a host whose address changes gives his friend a name, a dynamic DNS one for example).
// "<name>[:port]": letters, digits, '-' and '.', with a letter in it (numbers and dots alone are an address, and a wrong one stays refused). The name is looked
// up on a thread of its own, IPv4 only: a lookup can take seconds, and the game's frame does not wait for it. The answer comes back to the main thread as the
// command mw2coop_join_resolved.
static volatile LONG resolving;
static char resolve_name[64];
static unsigned resolve_port;

static int parse_name(const char *text, char *name, int size, unsigned *port)
{
	while (*text == ' ')
		text++;
	int n = 0, letter = 0;
	for (; text[n] && text[n] != ':' && text[n] != ' '; n++) {
		const char c = text[n];
		const int alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
		if (!alpha && !(c >= '0' && c <= '9') && c != '-' && c != '.')
			return 0;
		letter |= alpha;
	}
	if (!letter || n < 1 || n >= size || text[0] == '.' || text[0] == '-')
		return 0;
	memcpy(name, text, n);
	name[n] = 0;
	*port = settings_port();
	if (text[n] == ':') {
		char tail;
		if (sscanf(text + n + 1, "%u %c", port, &tail) != 1 || *port == 0 || *port > 65535)
			return 0;
	} else
		for (const char *p = text + n; *p; p++)
			if (*p != ' ')
				return 0;
	return 1;
}

static DWORD WINAPI resolve_thread(LPVOID unused)
{
	(void)unused;
	struct addrinfo hints, *res = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_DGRAM;
	char cmd[96];
	const DWORD began = GetTickCount();
	if (getaddrinfo(resolve_name, NULL, &hints, &res) == 0 && res && res->ai_addr && res->ai_addr->sa_family == AF_INET) {
		const uint8_t *ip = (const uint8_t *)&((const struct sockaddr_in *)res->ai_addr)->sin_addr;
		log_printf("access: the name '%s' is %u.%u.%u.%u (looked up in %lu ms)", resolve_name, ip[0], ip[1], ip[2], ip[3], (unsigned long)(GetTickCount() - began));
		snprintf(cmd, sizeof(cmd), "mw2coop_join_resolved %u.%u.%u.%u %u\n", ip[0], ip[1], ip[2], ip[3], resolve_port);
	} else {
		log_printf("access: the name '%s' was not found (%lu ms)", resolve_name, (unsigned long)(GetTickCount() - began));
		snprintf(cmd, sizeof(cmd), "mw2coop_join_resolved - 0\n");
	}
	if (res)
		freeaddrinfo(res);
	game_cbuf_addtext(cmd);
	InterlockedExchange(&resolving, 0);
	return 0;
}

// mw2coop_join_resolved <a.b.c.d|-> <port>: the lookup's answer (main thread)
static void join_resolved_f(void)
{
	unsigned a, b, c, d;
	const unsigned p = game_cmd_argc() > 2 ? (unsigned)atoi(game_cmd_argv(2)) : 0;
	if (game_cmd_argc() < 3 || sscanf(game_cmd_argv(1), "%u.%u.%u.%u", &a, &b, &c, &d) != 4 || a > 255 || b > 255 || c > 255 || d > 255 || !p || p > 65535) {
		menus_join_text("MW2COOP_JOIN_NONAME"); // "NAME NOT FOUND", for a moment
		return;
	}
	const uint8_t ip[4] = {(uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d};
	menus_find_at(ip, (uint16_t)p); // learns whether it is locked, then access_join
}

static void join_now(const uint8_t ip[4], uint16_t port)
{
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "mw2coop_join %u.%u.%u.%u %u\n", ip[0], ip[1], ip[2], ip[3], port);
	log_printf("access: joining %u.%u.%u.%u:%u", ip[0], ip[1], ip[2], ip[3], port);
	localize_select("MW2COOP_JOIN", "MW2COOP_JOIN_CONNECTING");
	game_cbuf_addtext(cmd);
}

// mw2coop_edit_ok: the popup's OK (or Enter)
static void edit_ok_f(void)
{
	char text[64] = "";
	game_dvar_raw("mw2coop_edit", text, sizeof(text));
	int mode = edit_mode;
	edit_mode = EDIT_NONE;
	game_cbuf_addtext("set mw2coop_edit \"\"\n"); // a password does not stay in a dvar
	if (mode == EDIT_HOST_PASSWORD) {
		if (!text[0])
			return; // no password given: the last one stays
		lstrcpynA(password, text, sizeof(password));
		log_printf("access: lobby password set");
	} else if (mode == EDIT_JOIN_PASSWORD) {
		char auth[64];
		snprintf(auth, sizeof(auth), "mw2coop_auth %s", text);
		net_send_mod_to(edit_ip, edit_port, auth); // before the join's coopConnect (next frame)
		join_now(edit_ip, edit_port);
	} else if (mode == EDIT_NICK) {
		nick_set(text); // ("" goes back to the default name)
	} else if (mode == EDIT_ADDRESS) {
		uint8_t ip[4];
		uint16_t port;
		if (!parse_address(text, ip, &port)) {
			unsigned name_port = 0;
			if (!resolving && parse_name(text, resolve_name, sizeof(resolve_name), &name_port) && !InterlockedExchange(&resolving, 1)) {
				resolve_port = name_port;
				log_printf("access: '%s' is a name: looking it up", resolve_name);
				localize_select("MW2COOP_JOIN", "MW2COOP_JOIN_SEARCHING");
				HANDLE t = CreateThread(NULL, 0, resolve_thread, NULL, 0, NULL);
				if (t)
					CloseHandle(t);
				else
					InterlockedExchange(&resolving, 0);
				return;
			}
			log_printf("access: '%s' is not an address", text);
			return;
		}
		menus_find_at(ip, port); // learns whether it is locked, then access_join
	}
}

// mw2coop_nick_edit: the lobby's Nickname row (host and client, campaign and Spec Ops lobbies): the popup opens with the current nickname in its field
static void nick_edit_f(void)
{
	char now[40], cmd[96];
	nick_clean(nick_current(), now, sizeof(now));
	edit_mode = EDIT_NICK;
	localize_select("MW2COOP_EDIT_TITLE", "MW2COOP_EDIT_NICK");
	localize_select("MW2COOP_EDIT_LABEL", "MW2COOP_LABEL_NICK");
	snprintf(cmd, sizeof(cmd), "set mw2coop_edit \"%s\"\nopenmenu mw2coop_edit\n", now);
	game_cbuf_addtext(cmd);
}

// mw2coop_join_address: the list's last row
static void join_address_f(void)
{
	open_edit(EDIT_ADDRESS, "MW2COOP_EDIT_ADDRESS", "MW2COOP_LABEL_ADDRESS");
}

void access_join(const uint8_t ip[4], uint16_t port, int locked)
{
	if (!locked) {
		join_now(ip, port);
		return;
	}
	memcpy(edit_ip, ip, 4);
	edit_port = port;
	open_edit(EDIT_JOIN_PASSWORD, "MW2COOP_EDIT_PASSWORD", "MW2COOP_LABEL_PASSWORD");
}

// ---------------------------------------------------------------- the host's lobby

// mw2coop_access: the lobby's Access row
static void access_f(void)
{
	if (!base[RVA_PARTY_IS_HOST])
		return;
	switch (access_mode) {
	case ACCESS_OPEN:
		InterlockedExchange(&access_mode, ACCESS_STEAM);
		log_printf("access: lobby for Steam friends only");
		break;
	case ACCESS_STEAM:
		InterlockedExchange(&access_mode, ACCESS_PASSWORD);
		log_printf("access: lobby by password (%s)", password[0] ? "set" : "not set yet");
		break;
	default:
		InterlockedExchange(&access_mode, ACCESS_OPEN);
		password[0] = 0;
		log_printf("access: lobby open");
		break;
	}
}

// mw2coop_password: the lobby's Password row (shown in password mode only)
static void password_f(void)
{
	if (!base[RVA_PARTY_IS_HOST] || access_mode != ACCESS_PASSWORD)
		return;
	open_edit(EDIT_HOST_PASSWORD, "MW2COOP_EDIT_PASSWORD", "MW2COOP_LABEL_PASSWORD");
}

// Start in the host's lobby: not in password mode without a password (the popup opens instead).
int access_can_start(void)
{
	if (access_mode != ACCESS_PASSWORD || password[0])
		return 1;
	log_printf("access: Start: set the password first");
	password_f();
	return 0;
}

// mw2coop_ff: the lobby's Friendly fire row
static void ff_f(void)
{
	if (!base[RVA_PARTY_IS_HOST])
		return;
	InterlockedExchange(&friendly_fire, !friendly_fire);
	game_cbuf_addtext(friendly_fire ? "set mw2coop_ff 1\n" : "set mw2coop_ff 0\n");
	log_printf("access: friendly fire between players %s", friendly_fire ? "on" : "off");
}

// mw2coop_bledout_row: the lobby's If not revived row
static void bledout_f(void)
{
	if (!base[RVA_PARTY_IS_HOST])
		return;
	InterlockedExchange(&bledout_back, !bledout_back);
	game_cbuf_addtext(bledout_back ? "set mw2coop_bledout 1\n" : "set mw2coop_bledout 0\n");
	log_printf("access: a player not revived in time: %s", bledout_back ? "gets up beside his partner" : "the mission fails");
}

// mw2coop_looks_row: the lobby's Change of looks row (the looks add-on)
static void looks_row_f(void)
{
	if (!base[RVA_PARTY_IS_HOST] || !looks_active())
		return;
	const int m = (looks_mode() + 1) % 3;
	looks_mode_set(m);
	char cmd[40];
	snprintf(cmd, sizeof(cmd), "set mw2coop_looks_mode %d\n", m);
	game_cbuf_addtext(cmd);
	static const char *const what[3] = {"off", "once a session", "before each mission"};
	log_printf("access: change of looks: %s", what[m]);
}

static uint8_t *lobby_row(uint8_t *from, uint8_t *menu, const char *name, const char *text, const char *action, float y)
{
	uint8_t *row = ui_clone_item(from, menu);
	*(const char **)row = name;
	*(const char **)(row + ITEM_TEXT) = text;
	*(void **)(row + ITEM_ACTION) = ui_script_set(action);
	*(void **)(row + ITEM_ON_FOCUS) =
		ui_script_set(UI_S_HOVER);
	*(void **)(row + ITEM_LEAVE_FOCUS) = ui_script_set(UI_S_LEAVE);
	*(float *)(row + ITEM_RECT_Y) = y;
	*(float *)(row + ITEM_RECT_CLIENT_Y) = y;
	return row;
}

// The Nickname, Access and Friendly fire rows: inserted into coop_lobby's items. The Nickname row (nick.c; owner, 2026-11-20) is in both of its lobbies, the campaign's
// and Spec Ops', for the host and the client alike, on the free line under Invite a friend; in the campaign lobby the host's rows follow it.
// lobby_rows: nickname, access, friendly fire, if not revived, the looks add-on's change of looks (only with it), password, and the split screen lobby's two
// difficulty rows (shown by menus.c). shift_rows: the lines the rows below move down (the rows before the difficulty rows, which only exist in the split
// screen lobby, which lays them out itself).
static int lobby_rows = 7, shift_rows = 5;
static uint8_t *lobby_menu, **native_items, **campaign_items, **specops_items, **spec_split_items, *password_row;

// The campaign lobby's texts beside the operation panel: right of the operation's name row (x 0..216) and of its picture, from the name's line down,
// left-aligned in a column of their own (aligned to the bottom like the panel). The player list on the right begins 280 units from the right edge.
#define SIDE_X 224.0f
#define SIDE_W 200.0f
static void side_panel(uint8_t *it, float y, float h, int wrap)
{
	float *rect = (float *)(it + ITEM_RECT), *client = (float *)(it + ITEM_RECT_CLIENT_Y - 4), *text_rect = (float *)(it + ITEM_TEXT_RECT);
	rect[0] = client[0] = SIDE_X;
	rect[1] = client[1] = y;
	rect[2] = client[2] = SIDE_W;
	rect[3] = client[3] = h;
	*(int *)(it + ITEM_TEXT_ALIGN) &= ~3; // left (the vertical part of the mode stays)
	*(float *)(it + ITEM_TEXT_ALIGN_X) = 0.0f;
	if (wrap)
		*(uint32_t *)(it + ITEM_STATIC_FLAGS) |= WINDOW_AUTOWRAPPED;
	text_rect[0] = text_rect[1] = text_rect[2] = text_rect[3] = 0.0f; // (the cached layout of the place it came from)
}

static int native_count;

// The host's rows in the partner's lobby (2026-12-22, as in CoD4 Enhanced). The rows were blank on the partner's PC ("the host's settings are not ours to show"),
// and he learnt the session's rules only in the mission. The host's ready packet now names them (menus.c: " ff= bled= looks="), and the partner's lobby shows
// them dimmed: his to read, the host's to set (the rows' commands do nothing on a PC that is not the host).
static volatile LONG host_row_ff = -1, host_row_bled = -1, host_row_looks = -1;
static volatile DWORD host_rows_at;
static uint8_t *row_ff, *row_bledout, *row_looks;
static float row_alpha[3];

void access_host_rows(int ff, int bled, int looks)
{
	if (InterlockedExchange(&host_row_ff, ff) != ff || InterlockedExchange(&host_row_bled, bled) != bled || InterlockedExchange(&host_row_looks, looks) != looks) {
		InterlockedExchange(&host_row_bled, bled);
		InterlockedExchange(&host_row_looks, looks);
		static const char *const what[4] = {"not told", "off", "once a session", "before each mission"};
		log_printf("access: the host's lobby rows: friendly fire %s, a player not revived in time %s, change of looks %s", ff < 0 ? "not told" : ff ? "on" : "off",
			   bled < 0 ? "not told" : bled ? "gets up beside his partner" : "fails the mission", what[looks < 0 || looks > 2 ? 0 : looks + 1]);
	}
	host_rows_at = GetTickCount();
}

// menus.c, the host's ready packet: its rows of the campaign lobby ("" in another lobby)
void access_rows_text(char *out, int size)
{
	out[0] = 0;
	if (!hosting)
		return;
	if (looks_active())
		snprintf(out, size, " ff=%d bled=%d looks=%d", friendly_fire != 0, bledout_back != 0, looks_mode());
	else
		snprintf(out, size, " ff=%d bled=%d", friendly_fire != 0, bledout_back != 0);
}

static void rows_dim(int dim)
{
	uint8_t *const rows[3] = {row_ff, row_bledout, row_looks};
	for (int i = 0; i < 3; i++) {
		if (!rows[i])
			continue;
		float *color = (float *)(rows[i] + ITEM_DYNAMIC_FLAGS + 8); // windowDef_t: dynamicFlags, nextTime, foreColor[4] (as enhopts.c dims a row)
		const float want = dim ? row_alpha[i] * 0.45f : row_alpha[i];
		if (color[3] != want)
			color[3] = want;
	}
}

static void patch_lobby_row(int campaign, int spec_split)
{
	uint8_t *menu = ui_find_menu("coop_lobby");
	if (!menu)
		return;
	uint8_t **items = *(uint8_t ***)(menu + MENU_ITEMS);
	if (menu != lobby_menu || (items != native_items && items != campaign_items && items != specops_items && items != spec_split_items)) {
		// first look, or the UI zone was reloaded
		int at = ui_item_index(menu, "invitefriend");
		if (at < 0)
			return;
		lobby_menu = menu;
		native_items = items;
		native_count = *(int *)(menu + MENU_ITEM_COUNT);
		float y = *(float *)(items[at] + ITEM_RECT_Y) + BUTTON_HEIGHT;
		uint8_t *nick = lobby_row(items[at], menu, "mw2coop_nick", "@MW2COOP_NICK",
					  "\"play\" \"mouse_click\" ; \"exec\" \"mw2coop_nick_edit\" ; ", y);
		*(void **)(nick + ITEM_FLOAT_EXPS) = NULL; // (a copy of the invite row, which is greyed out offline: this one is always on)
		*(void **)(nick + ITEM_DISABLED_EXP) = NULL;
		uint8_t *access = lobby_row(items[at], menu, "mw2coop_access", "@MW2COOP_ACCESS",
					    "\"play\" \"mouse_click\" ; \"exec\" \"mw2coop_access\" ; ", y + BUTTON_HEIGHT);
		uint8_t *ff = lobby_row(items[at], menu, "mw2coop_ff", "@MW2COOP_FF",
					"\"play\" \"mouse_click\" ; \"exec\" \"mw2coop_ff\" ; ", y + 2 * BUTTON_HEIGHT);
		uint8_t *bledout = lobby_row(items[at], menu, "mw2coop_bledout", "@MW2COOP_BLEDOUT",
					     "\"play\" \"mouse_click\" ; \"exec\" \"mw2coop_bledout_row\" ; ", y + 3 * BUTTON_HEIGHT);
		const int lk = looks_active() ? 1 : 0; // (the add-on is known from the game's start: looks_early)
		lobby_rows = 7 + lk;
		shift_rows = 5 + lk;
		uint8_t *looks = lk ? lobby_row(items[at], menu, "mw2coop_looks", "@MW2COOP_LOOKS_MODE",
						"\"play\" \"mouse_click\" ; \"exec\" \"mw2coop_looks_row\" ; ", y + 4 * BUTTON_HEIGHT)
				    : NULL;
		row_ff = ff, row_bledout = bledout, row_looks = looks;
		for (int i = 0; i < 3; i++) {
			uint8_t *const r = i == 0 ? ff : i == 1 ? bledout : looks;
			row_alpha[i] = r ? ((const float *)(r + ITEM_DYNAMIC_FLAGS + 8))[3] : 1.0f;
		}
		password_row = lobby_row(items[at], menu, "mw2coop_password", "@MW2COOP_PW",
					 "\"play\" \"mouse_click\" ; \"exec\" \"mw2coop_password\" ; ", y + (4 + lk) * BUTTON_HEIGHT);
		uint8_t *skill1 = lobby_row(items[at], menu, "mw2coop_skill1", "@MW2COOP_SKILL1",
					    "\"play\" \"mouse_click\" ; \"open\" \"mw2coop_skill_p1\" ; ", y + (5 + lk) * BUTTON_HEIGHT);
		uint8_t *skill2 = lobby_row(items[at], menu, "mw2coop_skill2", "@MW2COOP_SKILL2",
					    "\"play\" \"mouse_click\" ; \"open\" \"mw2coop_skill_p2\" ; ", y + (6 + lk) * BUTTON_HEIGHT);
		campaign_items = HeapAlloc(GetProcessHeap(), 0, (native_count + lobby_rows) * sizeof(*campaign_items));
		memcpy(campaign_items, native_items, (at + 1) * sizeof(*campaign_items));
		int k = at + 1;
		campaign_items[k++] = nick;
		campaign_items[k++] = access;
		campaign_items[k++] = ff;
		campaign_items[k++] = bledout;
		if (looks)
			campaign_items[k++] = looks;
		campaign_items[k++] = password_row;
		campaign_items[k++] = skill1;
		campaign_items[k++] = skill2;
		memcpy(campaign_items + k, native_items + at + 1, (native_count - at - 1) * sizeof(*campaign_items));
		// Spec Ops: the game's items with the Nickname row on the free line, nothing moves
		specops_items = HeapAlloc(GetProcessHeap(), 0, (native_count + 1) * sizeof(*specops_items));
		memcpy(specops_items, native_items, (at + 1) * sizeof(*specops_items));
		specops_items[at + 1] = nick;
		memcpy(specops_items + at + 2, native_items + at + 1, (native_count - at - 1) * sizeof(*specops_items));
		// a split screen Spec Ops lobby: also each player's difficulty row, after the game's difficulty rows in the list (menus.c puts them in that row's place and hides it)
		int diff_at = -1;
		for (int i = 0; i < native_count; i++) {
			const char *name = *(const char **)native_items[i];
			if (name && (!strcmp(name, "selectdiff") || !strcmp(name, "dont_selectdiff")))
				diff_at = i;
		}
		// (after the unnamed items that follow that row: the greyed "Select difficulty" text of dont_selectdiff's line, which menus.c's "dont_selectdiff+1" and its
		// hiding in this lobby find right after the row)
		int skill_at = diff_at >= 0 ? diff_at : at;
		while (diff_at >= 0 && skill_at + 1 < at) {
			const char *next = *(const char **)native_items[skill_at + 1];
			if (next && next[0])
				break;
			skill_at++;
		}
		spec_split_items = HeapAlloc(GetProcessHeap(), 0, (native_count + 3) * sizeof(*spec_split_items));
		for (int i = 0, k = 0; i < native_count; i++) {
			spec_split_items[k++] = native_items[i];
			if (i == skill_at) {
				spec_split_items[k++] = skill1;
				spec_split_items[k++] = skill2;
			}
			if (i == at)
				spec_split_items[k++] = nick;
		}
		// Spec Ops: the invite row's second hint ("description2", "the host should be the player with the most powerful PC") beside the operation's name, as in the
		// campaign lobby. The game puts it on the line under the focused row's hint ("description"), made for a hint of one line: a tester's Russian game has a
		// two-line hint for the invite row, and the two ran into each other (2026-12-06).
		for (int i = 0; i < native_count; i++) {
			const char *name = *(const char **)native_items[i];
			if (!name || strcmp(name, "description2"))
				continue;
			uint8_t *hint2 = ui_clone_item(native_items[i], menu);
			side_panel(hint2, -202.0f, 44.0f, 1); // (from the operation name's line down, right of the panel)
			for (int k = 0; k < native_count + 3; k++) {
				if (k < native_count + 1 && specops_items[k] == native_items[i])
					specops_items[k] = hint2;
				if (spec_split_items[k] == native_items[i])
					spec_split_items[k] = hint2;
			}
			break;
		}
		// the Access, Friendly fire, If not revived and Password rows take the line of the lobby's NAT type text
		// ("nattype", y 126) and the next three: the left column's items from that line down (aligned
		// top-left like the buttons) move four lines lower. The texts the lobby writes over the operation panel's top (aligned to the bottom: the focused
		// button's hint lines "description" -262 and "description2" -242, Start's status lines at -262) do not fit there any more:
		// moved down with the rows they lay on the operation's name and picture, and the mission's description (menus.c) on the Friendly fire and NAT type
		// rows (a player's report and the QA frames, 2026-11-26, 1920 x 1080). They go beside the operation panel, right of its name and picture (side_panel).
		// Copies, so the Spec Ops lobby keeps its layout.
		for (int i = at + lobby_rows + 1; i < native_count + lobby_rows; i++) {
			uint8_t *it = campaign_items[i];
			float iy = *(float *)(it + ITEM_RECT_Y);
			const char *name = *(const char **)it;
			int below = it[ITEM_RECT_ALIGN_V] == 1 && iy >= y + BUTTON_HEIGHT / 2 && iy <= 400;
			int hint = it[ITEM_RECT_ALIGN_V] == 3 && iy < -230;
			// the start's status lines ("needs one more player", "start the operation", "waiting for the host"): unnamed, at the hint's line with a text
			// of their own, shown while Start is focused in the description's place
			int status = hint && !name && *(void **)(it + ITEM_TEXT_EXP);
			if (it[ITEM_RECT_ALIGN_H] != 1 || !(below || hint))
				continue;
			uint8_t *moved = ui_clone_item(campaign_items[i], menu);
			if (below && name && !strcmp(name, "nattype")) {
				// four rows took its line and the three under it: the next one is the operation's name. Beside that name, on its line
				moved[ITEM_RECT_ALIGN_V] = moved[ITEM_RECT_ALIGN_V + 0x14] = 3; // (the rect's and the laid out rect's: from the bottom, as the panel)
				side_panel(moved, -204.0f, 20.0f, 0);
			} else if (status || (hint && name && !strcmp(name, "description")))
				side_panel(moved, -182.0f, 92.0f, 1);
			else if (hint && name && !strcmp(name, "description2"))
				side_panel(moved, -86.0f, 44.0f, 1);
			else {
				*(float *)(moved + ITEM_RECT_Y) += (shift_rows - 1) * BUTTON_HEIGHT;
				*(float *)(moved + ITEM_RECT_CLIENT_Y) += (shift_rows - 1) * BUTTON_HEIGHT;
			}
			campaign_items[i] = moved;
		}
	}
	uint8_t **want = campaign ? campaign_items : spec_split ? spec_split_items : specops_items;
	const int want_count = campaign ? native_count + lobby_rows : spec_split ? native_count + 3 : native_count + 1;
	if (items != want) {
		ui_menu_set_items(menu, want, want_count); // (the count shrinks before the array goes back, grows after the new one is in)
	}
}

void access_tick(int campaign_lobby, int host, int spec_split)
{
	if (!base)
		return;
	add_edit_menu();
	patch_lobby_row(campaign_lobby, spec_split);
	nick_tick();
	{ // the Nickname row: "Nickname: <the name this PC gives>"
		const char *fmt = localize_text("MW2COOP_NICK_FMT");
		char row[96];
		snprintf(row, sizeof(row), fmt ? fmt : "Nickname: %s", nick_current());
		localize_set_text("MW2COOP_NICK", row);
	}
	InterlockedExchange(&hosting, campaign_lobby && host);
	if (!campaign_lobby) {
		// a new lobby starts open; the password is not kept
		if (access_mode != ACCESS_OPEN && !host) {
			InterlockedExchange(&access_mode, ACCESS_OPEN);
			password[0] = 0;
		}
		return;
	}
	// the Password row: shown to the host in password mode (dynamicFlags 4 = visible, 2 = focus)
	int show_password = host && access_mode == ACCESS_PASSWORD;
	if (password_row) {
		uint32_t *flags = (uint32_t *)(password_row + ITEM_DYNAMIC_FLAGS);
		*flags = show_password ? (*flags | 4) : (*flags & ~6u);
	}
	if (!host) {
		localize_set_text("MW2COOP_ACCESS", ""); // the host's own: who may join, and the password
		localize_set_text("MW2COOP_PW", "");
		// the session's rules, as the host's ready packet names them (every second while he is in the lobby): dimmed, the host's to set
		const DWORD at = host_rows_at;
		const int told = at && GetTickCount() - at < 4000;
		const LONG ff = host_row_ff, bled = host_row_bled, lk = host_row_looks;
		static const char *const looks_texts[3] = {"MW2COOP_LOOKS_MODE_OFF", "MW2COOP_LOOKS_MODE_ONCE", "MW2COOP_LOOKS_MODE_EVERY"};
		if (told && ff >= 0)
			localize_select("MW2COOP_FF", ff ? "MW2COOP_FF_ON" : "MW2COOP_FF_OFF");
		else
			localize_set_text("MW2COOP_FF", "");
		if (told && bled >= 0)
			localize_select("MW2COOP_BLEDOUT", bled ? "MW2COOP_BLEDOUT_BACK" : "MW2COOP_BLEDOUT_FAIL");
		else
			localize_set_text("MW2COOP_BLEDOUT", "");
		if (told && lk >= 0 && lk <= 2 && looks_active())
			localize_select("MW2COOP_LOOKS_MODE", looks_texts[lk]);
		else
			localize_set_text("MW2COOP_LOOKS_MODE", "");
		rows_dim(1);
		return;
	}
	rows_dim(0);
	localize_select("MW2COOP_PW", password[0] ? "MW2COOP_PW_SET" : "MW2COOP_PW_UNSET");
	localize_select("MW2COOP_FF", friendly_fire ? "MW2COOP_FF_ON" : "MW2COOP_FF_OFF");
	char cur[8] = "";
	if (!game_dvar_raw("mw2coop_ff", cur, sizeof(cur)) || cur[0] != (friendly_fire ? '1' : '0'))
		game_cbuf_addtext(friendly_fire ? "set mw2coop_ff 1\n" : "set mw2coop_ff 0\n");
	localize_select("MW2COOP_BLEDOUT", bledout_back ? "MW2COOP_BLEDOUT_BACK" : "MW2COOP_BLEDOUT_FAIL");
	if (!game_dvar_raw("mw2coop_bledout", cur, sizeof(cur)) || cur[0] != (bledout_back ? '1' : '0'))
		game_cbuf_addtext(bledout_back ? "set mw2coop_bledout 1\n" : "set mw2coop_bledout 0\n");
	if (looks_active()) {
		static const char *const looks_texts[3] = {"MW2COOP_LOOKS_MODE_OFF", "MW2COOP_LOOKS_MODE_ONCE", "MW2COOP_LOOKS_MODE_EVERY"};
		const int m = looks_mode();
		localize_select("MW2COOP_LOOKS_MODE", looks_texts[m]);
		if (!game_dvar_raw("mw2coop_looks_mode", cur, sizeof(cur)) || cur[0] != '0' + m || cur[1]) { // (also a "once" session's "3": the next session's room opens)
			char cmd[40];
			snprintf(cmd, sizeof(cmd), "set mw2coop_looks_mode %d\n", m);
			game_cbuf_addtext(cmd);
		}
	}
	static const char *const texts[] = {"MW2COOP_ACCESS_OPEN", "MW2COOP_ACCESS_PASSWORD", "MW2COOP_ACCESS_STEAM"};
	localize_select("MW2COOP_ACCESS", texts[access_mode]);
}

char access_lobby_flag(void)
{
	if (access_mode == ACCESS_STEAM)
		return 0;
	return access_mode == ACCESS_PASSWORD ? 'p' : '-';
}

// ---------------------------------------------------------------- packets (game's network thread)

static int authorized(const uint8_t ip[4], uint16_t port)
{
	int ok = 0;
	EnterCriticalSection(&auth_lock);
	for (int i = 0; i < MAX_AUTH; i++)
		if (auths[i].port && GetTickCount() - auths[i].at < 60000 && memcmp(auths[i].ip, ip, 4) == 0 &&
		    auths[i].port == port)
			ok = 1;
	LeaveCriticalSection(&auth_lock);
	return ok;
}

static void authorize(const uint8_t ip[4], uint16_t port)
{
	EnterCriticalSection(&auth_lock);
	// a free slot, else the oldest
	int slot = 0;
	for (int i = 0; i < MAX_AUTH; i++) {
		if (!auths[i].port) {
			slot = i;
			break;
		}
		if (GetTickCount() - auths[i].at > GetTickCount() - auths[slot].at)
			slot = i;
	}
	memcpy(auths[slot].ip, ip, 4);
	auths[slot].port = port;
	auths[slot].at = GetTickCount();
	LeaveCriticalSection(&auth_lock);
}

// ---------------------------------------------------------------- the mod's version (modver.c)

// Host: what each joining address said of its mod ("mw2coop_modver"), and since when it has sent connects without saying it.
#define MAX_VERS 8
typedef struct {
	uint8_t ip[4];
	uint16_t port;
	DWORD used, noted, asked, told; // last use; its note; its first connect without a note (0: none); the log about it
	char version[48], content[40];
} Ver;
static Ver vers[MAX_VERS];
static CRITICAL_SECTION ver_lock;

// a tick that is never 0 (0 = none); never ahead of a later GetTickCount (a stamp of now | 1 was, and a note made in the same millisecond read as 49 days old)
static DWORD ver_tick(void)
{
	const DWORD t = GetTickCount();
	return t ? t : 1;
}

// a word of the partner's, kept to [A-Za-z0-9._-] (the versions and fingerprints have nothing else)
static void ver_word(char *dst, int size, const char **src, const char *end)
{
	const char *s = *src;
	while (s < end && *s == ' ')
		s++;
	int n = 0;
	for (; s < end && *s && *s != ' '; s++)
		if (n < size - 1 && ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '.' || *s == '_' || *s == '-'))
			dst[n++] = *s;
	dst[n] = 0;
	*src = s;
}

// (under ver_lock) the address's slot, else a free or the least recently used one, made its
static Ver *ver_slot(const uint8_t ip[4], uint16_t port)
{
	const DWORD now = GetTickCount();
	int slot = 0;
	for (int i = 0; i < MAX_VERS; i++)
		if (vers[i].port == port && memcmp(vers[i].ip, ip, 4) == 0)
			return &vers[i];
	for (int i = 0; i < MAX_VERS; i++) {
		if (!vers[i].port) {
			slot = i;
			break;
		}
		if (now - vers[i].used > now - vers[slot].used)
			slot = i;
	}
	Ver *v = &vers[slot];
	memset(v, 0, sizeof(*v));
	memcpy(v->ip, ip, 4);
	v->port = port;
	v->used = now;
	return v;
}

// Host: "mw2coop_modver <protocol> <version> <content>" from a PC about to connect (net.c sends it before each of its connects)
static void ver_note(const char *s, const char *end, const uint8_t ip[4], uint16_t port)
{
	char proto[8], v[48], c[40];
	ver_word(proto, sizeof(proto), &s, end);
	ver_word(v, sizeof(v), &s, end);
	ver_word(c, sizeof(c), &s, end);
	if (atoi(proto) < 1 || !v[0] || !c[0])
		return;
	EnterCriticalSection(&ver_lock);
	Ver *e = ver_slot(ip, port);
	e->noted = e->used = ver_tick();
	lstrcpynA(e->version, v, sizeof(e->version));
	lstrcpynA(e->content, c, sizeof(e->content));
	LeaveCriticalSection(&ver_lock);
}

// Host: 1 when the connect from ip:port is held or refused for its mod (a refusal's reply is put into reply)
static int ver_refused(const uint8_t ip[4], uint16_t port, char *reply, int reply_size, int *reply_len)
{
	if (!settings_version_check())
		return 0;
	const DWORD now = ver_tick();
	char v[48] = "", c[40] = "";
	int noted = 0, log_it = 0;
	DWORD waited = 0;
	EnterCriticalSection(&ver_lock);
	Ver *e = ver_slot(ip, port);
	e->used = now;
	if (e->noted && now - e->noted < 60000) {
		noted = 1;
		lstrcpynA(v, e->version, sizeof(v));
		lstrcpynA(c, e->content, sizeof(c));
	} else {
		if (!e->asked || now - e->asked > 30000)
			e->asked = now;
		waited = now - e->asked;
	}
	if (!e->told || now - e->told > 2000) {
		e->told = now;
		log_it = 1;
	}
	LeaveCriticalSection(&ver_lock);
	if (noted && modver_same(v, c)) {
		if (log_it)
			log_printf("access: %u.%u.%u.%u:%u runs the same mod (%s, content %s)", ip[0], ip[1], ip[2], ip[3], port, v, c);
		return 0;
	}
	if (noted) {
		// the joining PC is told this mod's version first, so it can say which one the host has
		char info[128];
		snprintf(info, sizeof(info), "mw2coop_modhost %s %s", modver_version(), modver_content());
		net_send_mod_to(ip, port, info);
		*reply_len = snprintf(reply, reply_size, "\xff\xff\xff\xff" "coopReject MW2COOP_VER_REJECT");
		if (log_it)
			log_printf("access: refused %u.%u.%u.%u:%u: its mod is %s (content %s), this one %s (content %s)", ip[0], ip[1], ip[2], ip[3], port, v, c,
				   modver_version(), modver_content());
		return 1;
	}
	if (waited < 3000) { // no answer: the joining game sends its connect again every few hundred ms, with its note each time if it has one
		if (log_it)
			log_printf("access: a connect from %u.%u.%u.%u:%u without its mod's version: held for 3 s while it sends it", ip[0], ip[1], ip[2], ip[3], port);
		return 1;
	}
	// plain text, not a string's name: the mod that sends no note has no text of this check, and the game shows the reason as it comes when it is no
	// string's name (QA 2026-12-03: such a mod showed "MW2COOP_VER_OLD"); English, as the game draws Cyrillic only from its localized strings;
	// in quotes: the game takes the reason as one word of the command (unquoted it showed "MW2")
	*reply_len = snprintf(reply, reply_size, "\xff\xff\xff\xff" "coopReject \"MW2 Enhanced: the host runs a newer version of the mod, update yours\"");
	if (log_it)
		log_printf("access: refused %u.%u.%u.%u:%u: no version from its mod in 3 s (a mod from before 2026-12-03, or the game without it); this one is %s (content %s)",
			   ip[0], ip[1], ip[2], ip[3], port, modver_version(), modver_content());
	return 1;
}

// Joining PC: "mw2coop_modhost <version> <content>", the host's answer to a note that did not match its mod; the refusal's text says it
static void ver_host(const char *s, const char *end)
{
	char v[48], c[40], text[256];
	ver_word(v, sizeof(v), &s, end);
	ver_word(c, sizeof(c), &s, end);
	if (!v[0])
		return;
	const int same_version = strcmp(v, modver_version()) == 0;
	// the same mod but the looks add-on on one PC only (modver.c: "-looks<its own hash>" after the mod's digits): the text says which, not "install the
	// same version again"
	const char *mine = modver_content(), *host_mark = strstr(c, "-looks"), *my_mark = strstr(mine, "-looks");
	const int host_looks = host_mark != NULL, my_looks = my_mark != NULL;
	const size_t hb = host_looks ? (size_t)(host_mark - c) : strlen(c), mb = my_looks ? (size_t)(my_mark - mine) : strlen(mine);
	const char *looks_text = host_looks != my_looks && hb == mb && strncmp(c, mine, hb) == 0
					 ? localize_mod_text(host_looks ? "MW2COOP_VER_LOOKS_HOST" : "MW2COOP_VER_LOOKS_HERE")
					 : NULL;
	const char *fmt = localize_mod_text(same_version ? "MW2COOP_VER_FILES_FMT" : "MW2COOP_VER_FMT");
	if (looks_text && (same_version || !strcmp(v, "dev") || !strcmp(modver_version(), "dev")))
		localize_set_text("MW2COOP_VER_REJECT", looks_text);
	else if (fmt) {
		if (same_version)
			snprintf(text, sizeof(text), fmt, v);
		else
			snprintf(text, sizeof(text), fmt, v, modver_version());
		localize_set_text("MW2COOP_VER_REJECT", text);
	}
	static DWORD logged;
	if (GetTickCount() - logged > 2000) {
		logged = GetTickCount();
		log_printf("access: the host refuses this mod: the host runs %s (content %s), this PC %s (content %s)%s", v, c, modver_version(), modver_content(),
			   looks_text ? (host_looks ? "; only the looks add-on differs: the host has it (the player is told so)"
						    : "; only the looks add-on differs: this PC has it (the player is told so)")
				      : "");
	}
}

int access_on_packet(const char *buf, int len, const uint8_t ip[4], uint16_t port, char *reply, int reply_size,
		     int *reply_len)
{
	// (not "mw2coop_v...": net.c gives the partner's packets that start so to the voice, voice.c)
	static const char ver[] = "\xff\xff\xff\xffmw2coop_modver ", verinfo[] = "\xff\xff\xff\xffmw2coop_modhost ";
	if (len >= (int)sizeof(ver) - 1 && memcmp(buf, ver, sizeof(ver) - 1) == 0) {
		if (game_peek(RVA_PARTY_IS_HOST, 1))
			ver_note(buf + sizeof(ver) - 1, buf + len, ip, port);
		return 1;
	}
	if (len >= (int)sizeof(verinfo) - 1 && memcmp(buf, verinfo, sizeof(verinfo) - 1) == 0) {
		ver_host(buf + sizeof(verinfo) - 1, buf + len); // (a joining PC can still hold its own party's host flag)
		return 1;
	}
	static const char auth[] = "\xff\xff\xff\xffmw2coop_auth ";
	int al = (int)sizeof(auth) - 1;
	if (len >= al && memcmp(buf, auth, al) == 0) {
		if (hosting && access_mode == ACCESS_PASSWORD) {
			// Guesses are limited (audit 2026-11-18, ACC-2: any number of guesses a second, each written to the log on the thread that reads the game's packets):
			// after 5 wrong ones in a minute an address is not answered for a minute; the log says it once.
			static struct {
				uint8_t ip[4];
				DWORD since;
				int wrong;
			} tries[8];
			static int next_try;
			const DWORD now = GetTickCount();
			int t = -1;
			for (int i = 0; i < 8; i++)
				if (memcmp(tries[i].ip, ip, 4) == 0 && tries[i].since)
					t = i;
			if (t >= 0 && now - tries[t].since > 60000)
				tries[t].since = 0, tries[t].wrong = 0, t = -1;
			if (t >= 0 && tries[t].wrong >= 5)
				return 1; // locked out for the rest of the minute
			int n = len - al;
			int ok = password[0] && n == (int)strlen(password) && memcmp(buf + al, password, n) == 0;
			if (ok)
				authorize(ip, port);
			else {
				if (t < 0) {
					t = next_try;
					next_try = (next_try + 1) % 8;
					memcpy(tries[t].ip, ip, 4);
					tries[t].since = now ? now : 1;
					tries[t].wrong = 0;
				}
				tries[t].wrong++;
			}
			if (ok || tries[t].wrong <= 5)
				log_printf("access: %s password from %u.%u.%u.%u:%u%s", ok ? "right" : "wrong", ip[0], ip[1], ip[2], ip[3], port,
					   !ok && tries[t].wrong == 5 ? " (5 wrong in a minute: not answered for a minute)" : "");
		}
		return 1;
	}
	// "\xff\xff\xff\xff" "R" <2 bytes> "coopConnect\0" <protocol byte> <xuid, 8 bytes> ...
	static const char connect[] = "coopConnect";
	const char *at = NULL;
	if (game_peek(RVA_PARTY_IS_HOST, 1))
		for (int i = 4; i + (int)sizeof(connect) + 9 <= len && i < 16; i++)
			if (memcmp(buf + i, connect, sizeof(connect)) == 0)
				at = buf + i + sizeof(connect);
	if (!at)
		return 0;
	if (ver_refused(ip, port, reply, reply_size, reply_len)) // (every lobby: the campaign's and Special Ops')
		return 1;
	if (!hosting || access_mode == ACCESS_OPEN)
		return 0;
	uint64_t xuid;
	memcpy(&xuid, at + 1, 8);
	if (steam_friend(xuid) || (access_mode == ACCESS_PASSWORD && authorized(ip, port)))
		return 0;
	if (rejoin_partner_xuid && xuid == rejoin_partner_xuid) { // the partner of the session that broke off comes back (rejoin.c): he got in once already
		static DWORD logged;
		if (GetTickCount() - logged > 5000) {
			logged = GetTickCount();
			log_printf("access: %u.%u.%u.%u:%u is the partner of the broken session (xuid %016llx): let in", ip[0], ip[1], ip[2], ip[3], port,
				   (unsigned long long)xuid);
		}
		return 0;
	}
	*reply_len = snprintf(reply, reply_size, "\xff\xff\xff\xff" "coopReject %s",
			      access_mode == ACCESS_STEAM ? "MW2COOP_FRIENDS_ONLY" : "MW2COOP_BAD_PASSWORD");
	static DWORD last_log;
	if (GetTickCount() - last_log > 2000) {
		last_log = GetTickCount();
		log_printf("access: refused %u.%u.%u.%u:%u (xuid %016llx, %s)", ip[0], ip[1], ip[2], ip[3], port,
			   (unsigned long long)xuid, access_mode == ACCESS_STEAM ? "not a Steam friend" : "no password");
	}
	return 1;
}

// mw2coop_invite: the lobby's "Invite a friend". The game asks Steam's overlay for its 2009 dialog "LobbyInvite" (xshowfriendslist: ActivateGameOverlay,
// ISteamFriends013 slot 21 at rva 0x241240); today's Steam opens its friends list for it, where a click on a friend opens a chat with him and invites
// nobody (owner, 2026-11-26). Steam's invite dialog for a lobby (ActivateGameOverlayInviteDialog, slot 26 of the same interface: the five after slot 21
// are ...ToUser, ...ToWebPage, ...ToStore, SetPlayedWith and it) lists the friends with an Invite button each, and sends the game's own lobby invite.
// The older official 32-bit game's steam_api (2010) has ISteamFriends005, without the dialog: ISteamFriends013 is asked of the PC's Steam client by name (steamnet.c,
// 2026-12-02). Without a Steam lobby (a LAN or address session, Steam offline) or on the iw4x-sp client the game's own command runs as before.
static void invite_f(void)
{
	uint64_t lobby = 0;
#ifdef _WIN64
	HMODULE steam = GetModuleHandleA("steam_api64.dll");
	void *(*friends_fn)(void) = steam ? (void *(*)(void))GetProcAddress(steam, "SteamFriends") : NULL;
	void *friends = friends_fn ? friends_fn() : NULL;
#else
	void *friends = game_is_iw4x() ? NULL : steamnet_client_interface("SteamFriends013");
#endif
	if (friends && upnp_steam_lobby(&lobby)) {
#ifdef _WIN64
		((void (*)(void *, uint64_t))(*(void ***)friends)[26])(friends, lobby);
#else
		((void(__attribute__((thiscall)) *)(void *, uint64_t))(*(void ***)friends)[26])(friends, lobby);
#endif
		log_printf("access: Steam's invite dialog opened for the lobby %016llx", (unsigned long long)lobby);
		return;
	}
	log_printf("access: no Steam lobby here (%s): the game's own friends list", friends ? "the party has none" : "no Steam");
	game_cbuf_addtext("xshowfriendslist\n");
}

static cmd_function_t commands[] = {
	{NULL, "mw2coop_edit_ok", NULL, NULL, edit_ok_f CMD_NODE_FLAG},
	{NULL, "mw2coop_password", NULL, NULL, password_f CMD_NODE_FLAG},
	{NULL, "mw2coop_join_address", NULL, NULL, join_address_f CMD_NODE_FLAG},
	{NULL, "mw2coop_join_resolved", NULL, NULL, join_resolved_f CMD_NODE_FLAG},
	{NULL, "mw2coop_access", NULL, NULL, access_f CMD_NODE_FLAG},
	{NULL, "mw2coop_ff", NULL, NULL, ff_f CMD_NODE_FLAG},
	{NULL, "mw2coop_bledout_row", NULL, NULL, bledout_f CMD_NODE_FLAG},
	{NULL, "mw2coop_looks_row", NULL, NULL, looks_row_f CMD_NODE_FLAG},
	{NULL, "mw2coop_nick_edit", NULL, NULL, nick_edit_f CMD_NODE_FLAG},
	{NULL, "mw2coop_invite", NULL, NULL, invite_f CMD_NODE_FLAG},
};

void access_install(void)
{
	InitializeCriticalSection(&auth_lock);
	InitializeCriticalSection(&ver_lock);
	base = (uint8_t *)GetModuleHandleA(NULL);
	for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++)
		game_add_command(&commands[i]);
	game_cbuf_addtext("set mw2coop_edit \"\"\n");
}
