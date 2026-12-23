// Game traffic through Steam (settings.ini [network] steam_relay=1; off by default). Played by two
// real players on one mission (Cliffhanger, 2026-11): the connection went through Steam and it worked.
//
// A Steam invite makes the client join the host's Steam lobby and then "connect <host ip>
// <port>" (rva 0x28f1b0 -> 0x22dda0 -> PartyClient_Join 0xd7cb0): plain UDP, so a host behind
// the provider's NAT (CGNAT) or a strict firewall cannot be reached. The game itself only uses
// Steam P2P (ISteamNetworking, channel 0, rva 0x2413a0) to swap addresses for a NAT punch.
//
// With steam_relay on, each Steam peer gets a virtual address 240.10.0.<n> (class E, never on a
// real network). Packets the game sends there go through Steam P2P (channel 7), which crosses
// NATs and falls back to Valve's relays; packets from Steam come back to the game as if from
// that address. The client side: 0x22dda0 is replaced so the host info from the Steam lobby
// points at the host's virtual address. The host side: P2P sessions are accepted from the
// host's Steam friends only (P2PSessionRequest_t, callback 1202).
//
// The fallback (settings.ini [network] steam_fallback=1, the default; known issue "joining over the internet", 2026-12-02): with steam_relay=0 a
// Steam invite's join goes to the host's address as the game makes it, and only when nothing at all came back from that address FALLBACK_MS after
// the first packet to it (a host whose router or provider lets nothing in: NAT type Strict, CGNAT, DS-Lite) its packets go through Steam P2P from
// then on; the host's packets from Steam come back to the game as from that same address, so the game's session never sees the change. The host
// side is the same as steam_relay's (P2P sessions from Steam friends accepted, channel 7 read), on in both. A session that works directly is not
// changed, and a host with an older mod is joined as before.
//
// A Steam session takes time: the two Steam clients look for a way past both NATs first and fall back to Valve's relays after that. It used to begin with the
// game's first packet through Steam, 3 s into the join, and the game gives a join 23 s (coop_connectLobbyTimeout; it repeats its request for 20 s,
// reliableTimeoutTime) and a lobby 12 s without a sign of the host (coop_lobbyTimeout). A player behind his provider's NAT could not get to a host abroad, over a VPN he did (a report, 2026-12-20; no log of it). So the
// session is asked for at once, by a small packet the other side throws away (HELLO; an older mod gives it to the game, which ignores an unknown command), and
// a join through a Steam invite has more time. What Steam says about the session goes into the log (steamnet_tick, P2PSessionConnectFail_t).
//
// QA without a second Steam account (MW2COOP_FAKESTEAM=<port>,<port>): two copies on one PC swap their "Steam" packets over 127.0.0.1 instead, each
// with the other's made-up Steam ID, and mw2coop_join arms the fallback as a Steam invite does; MW2COOP_QA_UNREACHABLE=1 (net.c) drops every packet
// that comes from another address straight to the game's socket, as a router that lets nothing in.
//
// ISteamNetworking005 vtable: 0 SendP2PPacket(id, data, size, EP2PSend, channel),
// 1 IsP2PPacketAvailable(*size, channel), 2 ReadP2PPacket(buf, cap, *size, *id, channel),
// 3 AcceptP2PSessionWithUser(id), 7 AllowP2PPacketRelay(bool).
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "hook.h"
#include "log.h"
#include "menus.h"
#include "settings.h"
#include "steamnet.h"

// The Steam interfaces are C++ objects: in the 32-bit build their methods take `this` in ECX (thiscall) and a CSteamID as two stack dwords; the 64-bit build has one convention.
#ifdef _WIN64
#define THISCALL
#define STEAM_DLL "steam_api64.dll"
#else
#define THISCALL __attribute__((thiscall))
#define STEAM_DLL "steam_api.dll"
#endif

#define CHANNEL 7
#define MAX_PEERS 16
#define VIRTUAL_A 240
#define VIRTUAL_B 10
#define P2P_SEND_UNRELIABLE 0
#define P2P_SEND_RELIABLE 2
// k_EP2PSendUnreliable takes packets of 1200 bytes at most (Steamworks, EP2PSend); the game's co-op channel sends fragments up to its packet size and the mod
// lets a message be 0x4000 bytes (net.c): a longer packet goes as a reliable message (up to 1 MB, Steam splits it), so it is not refused (2026-12-02)
#define P2P_UNRELIABLE_MAX 1200
#define P2P_PACKET_MAX 0x4400 // the largest packet this file passes (the stand-in's and the receive buffers)
#define CALLBACK_P2P_SESSION_REQUEST 1202
#define CALLBACK_P2P_CONNECT_FAIL 1203
static const char HELLO[12] = {(char)0xff, (char)0xff, (char)0xff, (char)0xff, 'm', 'w', '2', 'h', 'e', 'l', 'l', 'o'};
#define JOIN_WAIT_S 45 // coop_connectLobbyTimeout and coop_lobbyTimeout for a join through a Steam invite, and the game's own values
#define JOIN_WAIT_DEFAULT_S 23
#define LOBBY_WAIT_S 30
#define LOBBY_WAIT_DEFAULT_S 12
#define LONG_WAIT_MS 60000 // the longer ones hold this long from the join on (or until it has failed)

static int enabled; // the Steam path is there (P2P sessions accepted, channel 7 read, virtual addresses sent through Steam): steam_relay=1 or the fallback
static int always;  // steam_relay=1: a Steam join goes through Steam from its first packet
static int fallback; // steam_fallback=1 (and not steam_relay): a Steam join goes through Steam only when the host's address never answers
static uint8_t *base;
static uint64_t peers[MAX_PEERS]; // peers[n - 1] has the address 240.10.0.<n>
static CRITICAL_SECTION peers_lock;

#define FALLBACK_MS 3000
// the Steam join being watched by the fallback (under peers_lock)
static struct {
	uint64_t id;              // the host's Steam ID (0: none)
	uint8_t ip[2][4];         // its internal and external IPv4 from the Steam lobby
	uint16_t port[2];         // and their ports (host order; 0: any)
	DWORD first_send;         // GetTickCount of the game's first packet to it since the join (0: none yet)
	volatile LONG heard;      // a packet came from it straight: the fallback is over for this join
	volatile LONG through;    // its packets go through Steam
	struct sockaddr_in alias; // the address the game sends to: the host's packets from Steam are given to the game as from it
	DWORD armed;              // GetTickCount of the join
	volatile LONG steam_heard; // a packet of the host's came through Steam (not the HELLO)
} fb;
static volatile LONG lobby_wait_set; // the longer waits are set (steamnet_tick puts the game's own back)

static void lobby_waits(int join_s, int lobby_s)
{
	char cmd[128]; // (the game stops repeating its request 3 s before it gives the join up: 20000 ms and 23 s)
	snprintf(cmd, sizeof(cmd), "set coop_connectLobbyTimeout %d\nset reliableTimeoutTime %d\nset coop_lobbyTimeout %d\n", join_s, (join_s - 3) * 1000, lobby_s);
	game_cbuf_addtext(cmd);
}

// QA (MW2COOP_FAKESTEAM=<port a>,<port b>): "Steam" is a UDP socket on 127.0.0.1; the copy that binds port a first is a, the other b; a copy's Steam ID
// is FAKE_ID | its port
#define FAKE_ID 0x0110000100000000ull
static SOCKET fake_sock = INVALID_SOCKET;
static uint16_t fake_me, fake_peer;

#define VT(obj, i) ((*(void ***)(obj))[i])

// the version of the ISteamClient a steam_api names ("SteamClient008": 8), 0 when it names none
static int steam_client_version(HMODULE steam)
{
	const uint8_t *image = (const uint8_t *)steam;
	const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
	const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
	static const char name[] = "SteamClient0"; // + two digits
	for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
		if (!(sec->Characteristics & IMAGE_SCN_MEM_READ) || (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE))
			continue;
		const uint8_t *q = image + sec->VirtualAddress;
		const size_t n = sec->Misc.VirtualSize;
		for (size_t k = 0; k + sizeof(name) + 2 < n; k++)
			if (q[k] == 'S' && memcmp(q + k, name, sizeof(name) - 1) == 0 && q[k + 12] >= '0' && q[k + 12] <= '9' && q[k + 13] >= '0' && q[k + 13] <= '9' &&
			    q[k + 14] == 0)
				return (q[k + 12] - '0') * 10 + (q[k + 13] - '0');
	}
	return 0;
}

// An interface of the PC's Steam client by its version name, through the game's own ISteamClient (2026-12-02, owner: "make Steam work on the 32-bit game"). The
// older official 32-bit game ships a steam_api.dll of 2010 (SteamClient008, ISteamNetworking003, ISteamFriends005); the Steam client it talks to (steamclient.dll,
// current) serves every version by name: GetISteamGenericInterface with the game's own user and pipe. Its slot: 13 up to SteamClient011, which still had
// GetISteamMasterServerUpdater at 11 (slot 12 was GetISteamMatchmakingServers there, and asking it for "SteamFriends013" gave nothing), 12 from 012 on.
// NULL before the game's SteamAPI_Init.
void *steamnet_client_interface(const char *version)
{
	HMODULE h = GetModuleHandleA(STEAM_DLL);
	if (!h)
		return NULL;
	static int slot;
	if (!slot) {
		const int v = steam_client_version(h);
		slot = v && v <= 11 ? 13 : 12;
		log_printf("steamnet: %s's ISteamClient is version %d: GetISteamGenericInterface is its slot %d", STEAM_DLL, v, slot);
	}
	void *(*client)(void) = (void *(*)(void))GetProcAddress(h, "SteamClient");
	int (*user)(void) = (int (*)(void))GetProcAddress(h, "SteamAPI_GetHSteamUser");
	int (*pipe)(void) = (int (*)(void))GetProcAddress(h, "SteamAPI_GetHSteamPipe");
	void *c = client ? client() : NULL;
	const int u = user ? user() : 0, p = pipe ? pipe() : 0;
	if (!c || !u || !p)
		return NULL;
	void *r = ((void *(THISCALL *)(void *, int, int, const char *))VT(c, slot))(c, u, p, version);
	static int told;
	if (!r && told++ < 3)
		log_printf("steamnet: the Steam client has no %s (client %p, user %d, pipe %d)", version, c, u, p);
	return r;
}

static int net_from_client; // the game's steam_api has no ISteamNetworking005: it is asked of the Steam client (the older 32-bit game)
static void *networking(void)
{
	if (net_from_client) {
		static void *volatile net;
		static volatile LONG next_try;
		if (!net && (LONG)GetTickCount() - next_try >= 0) {
			InterlockedExchange(&next_try, (LONG)GetTickCount() + 1000);
			void *n = steamnet_client_interface("SteamNetworking005");
			if (n && !InterlockedCompareExchangePointer((PVOID volatile *)&net, n, NULL)) {
				const char ok = ((char (THISCALL *)(void *, char))VT(n, 7))(n, 1); // AllowP2PPacketRelay
				log_printf("steamnet: ISteamNetworking005 from the Steam client (the game's own is older), relay allowed %d", (int)ok);
			}
		}
		return net;
	}
	static void *(*get)(void);
	if (!get) {
		HMODULE h = GetModuleHandleA(STEAM_DLL);
		get = h ? (void *(*)(void))GetProcAddress(h, "SteamNetworking") : NULL;
	}
	return get ? get() : NULL;
}

static int is_fake_id(uint64_t id)
{
	return fake_sock != INVALID_SOCKET && (id >> 16) == (FAKE_ID >> 16);
}

// The Steam calls of this file: ISteamNetworking's, or the QA stand-in's
static void p2p_send(uint64_t id, const void *data, uint32_t size)
{
	if (fake_sock != INVALID_SOCKET) {
		char pkt[P2P_PACKET_MAX + 8]; // (QA only)
		const uint64_t me = FAKE_ID | fake_me;
		if (size > P2P_PACKET_MAX)
			return;
		// MW2COOP_QA_STEAMDELAY=<ms>: the session takes that long from the joining copy's first packet, as a real one does; what it sends until then is lost
		static int begun;
		static DWORD first;
		static int delay = -1;
		if (delay < 0) {
			char v[16] = "";
			GetEnvironmentVariableA("MW2COOP_QA_STEAMDELAY", v, sizeof(v));
			delay = atoi(v);
		}
		if (!begun && fb.id) {
			begun = 1;
			first = GetTickCount();
		}
		if (fb.id && GetTickCount() - first < (DWORD)delay)
			return;
		memcpy(pkt, &me, 8);
		memcpy(pkt + 8, data, size);
		struct sockaddr_in to;
		memset(&to, 0, sizeof(to));
		to.sin_family = AF_INET;
		to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		to.sin_port = htons((u_short)(id & 0xffff));
		sendto(fake_sock, pkt, (int)size + 8, 0, (struct sockaddr *)&to, sizeof(to));
		return;
	}
	void *net = networking();
	if (net)
		((char (THISCALL *)(void *, uint64_t, const void *, uint32_t, int, int))VT(net, 0))(net, id, data, size,
										       size > P2P_UNRELIABLE_MAX ? P2P_SEND_RELIABLE : P2P_SEND_UNRELIABLE, CHANNEL);
}

// one packet of channel 7 into <buf> (cap bytes): 1 and its size and sender, or 0
static int p2p_read(void *buf, uint32_t cap, uint32_t *got, uint64_t *id)
{
	if (fake_sock != INVALID_SOCKET) {
		char pkt[P2P_PACKET_MAX + 8]; // (QA only)
		const int r = recv(fake_sock, pkt, sizeof(pkt), 0);
		if (r < 8 || (uint32_t)(r - 8) > cap)
			return 0;
		memcpy(id, pkt, 8);
		*got = (uint32_t)(r - 8);
		memcpy(buf, pkt + 8, *got);
		return 1;
	}
	void *net = networking();
	uint32_t size = 0;
	if (!net || !((char (THISCALL *)(void *, uint32_t *, int))VT(net, 1))(net, &size, CHANNEL) || !size)
		return 0;
	return ((char (THISCALL *)(void *, void *, uint32_t, uint32_t *, uint64_t *, int))VT(net, 2))(net, buf, cap, got, id, CHANNEL) != 0;
}

// The calls of this file are ISteamNetworking005's (a channel with every call, AllowP2PPacketRelay at 7; 006 keeps them). The official 32-bit game (2010) ships
// a steam_api.dll with ISteamNetworking003: no channels, so its SendP2PPacket, IsP2PPacketAvailable and ReadP2PPacket take one argument less and its slot 7
// is another function; these are thiscall, the callee takes its own arguments off the stack, and a call made the 005 way leaves the stack wrong (2026-12-02:
// the fallback, on by default, made that game crash at its start; steam_relay=1 did the same before). The Steam path is used only when the steam_api in the
// process names 005 or 006.
static int steam_has_networking_005(HMODULE steam)
{
	if (!steam)
		return 0;
	const uint8_t *image = (const uint8_t *)steam;
	const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
	const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
	static const char name[] = "SteamNetworking00"; // + '5' or '6'
	for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
		if (!(sec->Characteristics & IMAGE_SCN_MEM_READ) || (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE))
			continue;
		const uint8_t *p = image + sec->VirtualAddress;
		const size_t n = sec->Misc.VirtualSize;
		for (size_t k = 0; k + sizeof(name) < n; k++)
			if (p[k] == 'S' && memcmp(p + k, name, sizeof(name) - 1) == 0 && (p[k + sizeof(name) - 1] == '5' || p[k + sizeof(name) - 1] == '6'))
				return 1;
	}
	return 0;
}

static void fake_install(void)
{
	const char *v = getenv("MW2COOP_FAKESTEAM");
	unsigned a = 0, b = 0;
	if (!v || sscanf(v, "%u,%u", &a, &b) != 2 || !a || !b || a > 65535 || b > 65535 || a == b)
		return;
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		return;
	SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == INVALID_SOCKET)
		return;
	struct sockaddr_in at;
	memset(&at, 0, sizeof(at));
	at.sin_family = AF_INET;
	at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	at.sin_port = htons((u_short)a);
	if (bind(s, (struct sockaddr *)&at, sizeof(at)) == 0) {
		fake_me = (uint16_t)a, fake_peer = (uint16_t)b;
	} else {
		at.sin_port = htons((u_short)b);
		if (bind(s, (struct sockaddr *)&at, sizeof(at)) != 0) {
			closesocket(s);
			log_printf("steamnet: QA Steam stand-in: neither port %u nor %u is free", a, b);
			return;
		}
		fake_me = (uint16_t)b, fake_peer = (uint16_t)a;
	}
	u_long nonblocking = 1;
	ioctlsocket(s, FIONBIO, &nonblocking);
	fake_sock = s;
	log_printf("steamnet: QA Steam stand-in on 127.0.0.1:%u (this copy's Steam ID %016llx, the other's %016llx)", (unsigned)fake_me,
		   (unsigned long long)(FAKE_ID | fake_me), (unsigned long long)(FAKE_ID | fake_peer));
}

int steam_friend(uint64_t id) // (also access.c's "Steam friends only": one helper with the right DLL and calling convention for both builds)
{
	static void *(*get)(void);
	if (!get) {
		HMODULE h = GetModuleHandleA(STEAM_DLL);
		get = h ? (void *(*)(void))GetProcAddress(h, "SteamFriends") : NULL;
	}
	if (is_fake_id(id)) { // (QA: the stand-in's other copy)
		// MW2COOP_QA_STEAMSTRANGER=1 (as CoD4 Enhanced's stand-in, 2026-12-22): he is not a friend. The mutant that shows the friends-only rule decides anything:
		// without it no test could tell a rule that works from one that lets everybody in.
		static int stranger = -1;
		if (stranger < 0)
			stranger = GetEnvironmentVariableA("MW2COOP_QA_STEAMSTRANGER", NULL, 0) != 0;
		return !stranger;
	}
	void *friends = get ? get() : NULL;
	return friends && ((int (THISCALL *)(void *, uint64_t))VT(friends, 5))(friends, id) == 3;
}

// mw2coop_steam_status (party.c registers it; as CoD4 Enhanced's coop_steam_status, 2026-12-22): what Steam says about this PC's link, into the log on request,
// without names, Steam IDs or addresses, so that a player can attach it to a report. Until now the session's state was logged only while a Steam join waited.
void steamnet_status(void)
{
	HMODULE h = GetModuleHandleA(STEAM_DLL);
	log_printf("steamnet: status: %s; the mod's Steam path: %s%s", h ? STEAM_DLL " is loaded" : "no " STEAM_DLL " in this game",
		   !enabled ? "off" : always ? "every Steam join goes through Steam (steam_relay=1)" : "the fallback (steam_fallback=1)",
		   fake_sock != INVALID_SOCKET ? "; a QA stand-in is in Steam's place" : "");
	if (!h)
		return;
	void *(*get_friends)(void) = (void *(*)(void))GetProcAddress(h, "SteamFriends");
	void *friends = get_friends ? get_friends() : NULL;
	if (friends) { // ISteamFriends: GetPersonaState (2), GetFriendCount(k_EFriendFlagImmediate 4) (3); steam_friend above uses GetFriendRelationship (5)
		const int state = ((int (THISCALL *)(void *))VT(friends, 2))(friends);
		const int count = ((int (THISCALL *)(void *, int))VT(friends, 3))(friends, 4);
		log_printf("steamnet: status: Steam is running (this account's state %d: 0 offline, 1 online), %d friend(s)", state, count);
	} else
		log_printf("steamnet: status: Steam gave no friends interface (Steam is not running, or the game has not started it yet)");
	if (!enabled)
		return;
	void *net = fake_sock == INVALID_SOCKET ? networking() : NULL;
	log_printf("steamnet: status: ISteamNetworking005: %s", fake_sock != INVALID_SOCKET ? "the stand-in" : !net ? "none" : net_from_client ? "from the Steam client" : "the game's own");
	uint64_t ids[MAX_PEERS + 1];
	int n = 0;
	EnterCriticalSection(&peers_lock);
	const uint64_t host = fb.id;
	const LONG through = fb.through, heard = fb.heard, steam_heard = fb.steam_heard;
	const DWORD armed = fb.armed;
	if (host)
		ids[n++] = host;
	for (int i = 0; i < MAX_PEERS; i++)
		if (peers[i] && peers[i] != host)
			ids[n++] = peers[i];
	LeaveCriticalSection(&peers_lock);
	if (host)
		log_printf("steamnet: status: the join watched by the fallback began %lu s ago: the host answered straight %ld, through Steam %ld; this PC's packets go through Steam %ld",
			   (unsigned long)((GetTickCount() - armed) / 1000), (long)heard, (long)steam_heard, (long)through);
	if (!n)
		log_printf("steamnet: status: no Steam session with a partner");
	for (int i = 0; i < n && net; i++) {
		uint8_t st[32] = {0}; // P2PSessionState_t {uint8 active, connecting, error, using relay; int32 bytes, packets queued; uint32 ip; uint16 port}
		if (((char (THISCALL *)(void *, uint64_t, void *))VT(net, 6))(net, ids[i], st)) {
			int bytes, packets;
			memcpy(&bytes, st + 4, 4);
			memcpy(&packets, st + 8, 4);
			log_printf("steamnet: status: Steam session %d%s: active %u, connecting %u, error %u, through a relay %u, waiting to be sent %d bytes in %d packet(s)", i + 1,
				   ids[i] == host ? " (the host)" : "", (unsigned)st[0], (unsigned)st[1], (unsigned)st[2], (unsigned)st[3], bytes, packets);
		} else
			log_printf("steamnet: status: Steam session %d%s: Steam has none", i + 1, ids[i] == host ? " (the host)" : "");
	}
}

static int peer_index(uint64_t id, int add)
{
	int found = -1;
	EnterCriticalSection(&peers_lock);
	for (int i = 0; i < MAX_PEERS && found < 0; i++)
		if (peers[i] == id)
			found = i;
	for (int i = 0; add && found < 0 && i < MAX_PEERS; i++)
		if (!peers[i]) {
			peers[i] = id;
			found = i;
			log_printf("steamnet: peer %016llx is 240.10.0.%d", (unsigned long long)id, i + 1);
		}
	LeaveCriticalSection(&peers_lock);
	return found;
}

static int is_virtual(const uint8_t *ip)
{
	return ip[0] == VIRTUAL_A && ip[1] == VIRTUAL_B && ip[2] == 0 && ip[3] >= 1 && ip[3] <= MAX_PEERS;
}

uint64_t steamnet_peer_id(const uint8_t ip[4])
{
	if (!enabled || !is_virtual(ip))
		return 0;
	EnterCriticalSection(&peers_lock);
	const uint64_t id = peers[ip[3] - 1];
	LeaveCriticalSection(&peers_lock);
	return id;
}

int steamnet_address_of(uint64_t id, uint8_t ip[4])
{
	if (!enabled || !id)
		return 0;
	const int n = peer_index(id, 1);
	if (n < 0)
		return 0;
	ip[0] = VIRTUAL_A, ip[1] = VIRTUAL_B, ip[2] = 0, ip[3] = (uint8_t)(n + 1);
	return 1;
}

static int fb_match(const struct sockaddr_in *a) // (under peers_lock)
{
	const uint16_t port = ntohs(a->sin_port);
	for (int k = 0; fb.id && k < 2; k++)
		if (memcmp(&a->sin_addr, fb.ip[k], 4) == 0 && (!fb.port[k] || fb.port[k] == port))
			return 1;
	return 0;
}

int steamnet_send(const char *buf, int len, const struct sockaddr *to)
{
	if (!enabled || !to || to->sa_family != AF_INET)
		return 0;
	const uint8_t *ip = (const uint8_t *)&((const struct sockaddr_in *)to)->sin_addr;
	if (!is_virtual(ip)) {
		if (!fb.id || fb.heard)
			return 0;
		// the fallback: a packet to the watched host's address
		uint64_t id = 0;
		EnterCriticalSection(&peers_lock);
		if (fb_match((const struct sockaddr_in *)to) && !fb.heard) {
			if (!fb.through) {
				const DWORD now = GetTickCount();
				if (!fb.first_send) {
					fb.first_send = now ? now : 1;
					fb.alias = *(const struct sockaddr_in *)to; // (steamnet_receive: the host's own packets through Steam can end the wait)
				} else if (now - fb.first_send >= FALLBACK_MS) {
					fb.alias = *(const struct sockaddr_in *)to;
					InterlockedExchange(&fb.through, 1);
					log_printf("steamnet: nothing came from the host %u.%u.%u.%u:%u in %d s: its packets go through Steam from now on", ip[0], ip[1], ip[2],
						   ip[3], (unsigned)ntohs(fb.alias.sin_port), FALLBACK_MS / 1000);
				}
			}
			if (fb.through)
				id = fb.id;
		}
		LeaveCriticalSection(&peers_lock);
		if (!id)
			return 0;
		p2p_send(id, buf, (uint32_t)len);
		return 1;
	}
	uint64_t id = peers[ip[3] - 1];
	if (id)
		p2p_send(id, buf, (uint32_t)len);
	return 1; // handled (a virtual address never goes to the real network)
}

void steamnet_note_received(const struct sockaddr *from)
{
	if (!fb.id || fb.heard || fb.through || !from || from->sa_family != AF_INET)
		return;
	const uint8_t *ip = (const uint8_t *)&((const struct sockaddr_in *)from)->sin_addr;
	EnterCriticalSection(&peers_lock);
	const int match = fb_match((const struct sockaddr_in *)from) && !fb.through;
	if (match)
		InterlockedExchange(&fb.heard, 1);
	LeaveCriticalSection(&peers_lock);
	if (match)
		log_printf("steamnet: the host %u.%u.%u.%u answers straight: no Steam needed", ip[0], ip[1], ip[2], ip[3]);
}

int steamnet_receive(char *buf, int len, struct sockaddr *from, int *fromlen)
{
	if (!enabled)
		return 0;
	char packet[P2P_PACKET_MAX]; // (on the stack: the game's reads and the briefing drain thread of net.c can both be here, audit 2026-11-18)
	uint64_t id = 0;
	uint32_t got = 0;
	do {
		if (!p2p_read(packet, sizeof(packet), &got, &id))
			return 0;
	} while (got == sizeof(HELLO) && memcmp(packet, HELLO, sizeof(HELLO)) == 0); // (a friend's game asks for the session: Steam has it now, nothing for the game)
	if (id && id == fb.id && InterlockedExchange(&fb.steam_heard, 1) == 0)
		log_printf("steamnet: the host answers through Steam, %lu ms after the join", (unsigned long)(GetTickCount() - fb.armed));
	// The watched host sends through Steam before the 3 s are over: a rejoin, whose host still has this PC at its Steam address (issue 38's QA pair,
	// 2026-12-12: the host's packets came as from 240.10.0.1 for those 3 s, and the guard of net.c dropped them as a stranger's). His packets come the way
	// they came before: ours go through Steam from now on too.
	if (id && id == fb.id && !fb.through && !fb.heard && fb.first_send) {
		EnterCriticalSection(&peers_lock);
		const int now_through = id == fb.id && !fb.through && !fb.heard && fb.first_send;
		if (now_through)
			InterlockedExchange(&fb.through, 1);
		LeaveCriticalSection(&peers_lock);
		if (now_through) {
			const uint8_t *ip = (const uint8_t *)&fb.alias.sin_addr;
			log_printf("steamnet: the host %u.%u.%u.%u:%u sends through Steam: this PC's packets go through Steam from now on", ip[0], ip[1], ip[2], ip[3],
				   (unsigned)ntohs(fb.alias.sin_port));
		}
	}
	if (fb.through && id == fb.id) { // the fallback: the host's packets come as from his own address
		if ((int)got > len)
			return 0;
		memcpy(buf, packet, got);
		if (from && fromlen && *fromlen >= (int)sizeof(struct sockaddr_in)) {
			EnterCriticalSection(&peers_lock);
			memcpy(from, &fb.alias, sizeof(fb.alias));
			LeaveCriticalSection(&peers_lock);
			*fromlen = sizeof(struct sockaddr_in);
		}
		return (int)got;
	}
	if (fake_sock != INVALID_SOCKET && peer_index(id, 0) < 0 && is_fake_id(id)) {
		if (!steam_friend(id)) { // (the rule of on_session_request, which the real Steam asks: a session is taken from a Steam friend only)
			static volatile LONG said;
			if (InterlockedIncrement(&said) == 1)
				log_printf("steamnet: QA Steam stand-in: a session from %016llx ignored: not a Steam friend", (unsigned long long)id);
			return 0;
		}
		log_printf("steamnet: QA Steam stand-in: a session from %016llx accepted (Steam friend)", (unsigned long long)id);
	}
	int n = peer_index(id, 1);
	if (n < 0 || (int)got > len)
		return 0;
	memcpy(buf, packet, got);
	if (from && fromlen && *fromlen >= (int)sizeof(struct sockaddr_in)) {
		struct sockaddr_in *in = (struct sockaddr_in *)from;
		memset(in, 0, sizeof(*in));
		in->sin_family = AF_INET;
		in->sin_port = htons(settings_port());
		uint8_t *ip = (uint8_t *)&in->sin_addr;
		ip[0] = VIRTUAL_A, ip[1] = VIRTUAL_B, ip[2] = 0, ip[3] = (uint8_t)(n + 1);
		*fromlen = sizeof(*in);
	}
	return (int)got;
}

// ---------------------------------------------------------------- P2P session requests

// A C++ CCallbackBase for SteamAPI_RegisterCallback: vtable {Run(param), Run(param, io failure,
// call), GetCallbackSizeBytes()}, then uint8 flags at +8, int callback id at +12.
typedef struct {
	void **vtable;
	uint8_t flags;
	uint8_t pad[3];
	int id;
} CallbackBase;

static void THISCALL on_session_request(void *self, void *param)
{
	(void)self;
	uint64_t id = *(uint64_t *)param; // P2PSessionRequest_t {CSteamID remote}
	void *net = networking();
	int ok = steam_friend(id);
	if (ok && net)
		((char (THISCALL *)(void *, uint64_t))VT(net, 3))(net, id);
	log_printf("steamnet: P2P session from %016llx %s", (unsigned long long)id, ok ? "accepted (Steam friend)" : "ignored");
}

// P2PSessionConnectFail_t {CSteamID remote; uint8 error}
static void THISCALL on_connect_fail(void *self, void *param)
{
	(void)self;
	static const char *const why[] = {"none", "he is not running this game", "no rights to the game", "he is not logged in to Steam", "time-out: no way to him was found"};
	uint64_t id;
	memcpy(&id, param, 8);
	const uint8_t error = ((const uint8_t *)param)[8];
	log_printf("steamnet: the Steam session with %016llx failed: error %u (%s)", (unsigned long long)id, (unsigned)error,
		   error < sizeof(why) / sizeof(why[0]) ? why[error] : "?");
}

static void THISCALL on_connect_fail_io(void *self, void *param, char io_failure, uint64_t call)
{
	(void)io_failure, (void)call;
	on_connect_fail(self, param);
}

static int THISCALL connect_fail_size(void *self)
{
	(void)self;
	return 9; // (packed)
}

static void THISCALL on_session_request_io(void *self, void *param, char io_failure, uint64_t call)
{
	(void)io_failure, (void)call;
	on_session_request(self, param);
}

static int THISCALL session_request_size(void *self)
{
	(void)self;
	return 8;
}

static void *callback_vtable[] = {(void *)on_session_request, (void *)on_session_request_io, (void *)session_request_size};
static CallbackBase session_request = {callback_vtable, 0, {0}, CALLBACK_P2P_SESSION_REQUEST};
static void *fail_vtable[] = {(void *)on_connect_fail, (void *)on_connect_fail_io, (void *)connect_fail_size};
static CallbackBase connect_fail = {fail_vtable, 0, {0}, CALLBACK_P2P_CONNECT_FAIL};

// The menus' tick (the main thread): the join's longer wait ends with the join, and the log gets what Steam says about the session while its packets go there
void steamnet_tick(int joining)
{
	if (!enabled || !lobby_wait_set)
		return;
	static DWORD said;
	const DWORD now = GetTickCount();
	if (fb.id && fb.through && !fb.steam_heard && joining && now - said >= 3000 && fake_sock == INVALID_SOCKET) {
		said = now;
		void *net = networking();
		uint8_t st[32] = {0}; // P2PSessionState_t {uint8 active, connecting, error, using relay; int32 bytes, packets queued; uint32 ip; uint16 port}
		if (net && ((char (THISCALL *)(void *, uint64_t, void *))VT(net, 6))(net, fb.id, st))
			log_printf("steamnet: %lu ms into the join, the Steam session: active %u, connecting %u, error %u, through a relay %u", (unsigned long)(now - fb.armed),
				   (unsigned)st[0], (unsigned)st[1], (unsigned)st[2], (unsigned)st[3]);
		else
			log_printf("steamnet: %lu ms into the join, Steam has no session with the host", (unsigned long)(now - fb.armed));
	}
	const DWORD since = now - fb.armed;
	const int answered = fb.heard || fb.steam_heard;
	if (since < 2000 || (since < LONG_WAIT_MS && (joining || answered || !fb.id)))
		return;
	InterlockedExchange(&lobby_wait_set, 0);
	lobby_waits(JOIN_WAIT_DEFAULT_S, LOBBY_WAIT_DEFAULT_S);
	if (fb.id && !answered)
		log_printf("steamnet: the join is over after %lu ms, the host answered neither straight nor through Steam", (unsigned long)(now - fb.armed));
}

// ---------------------------------------------------------------- the client's Steam join

// 0x22dda0(localClient, hostInfo, *ip, *port), called by the Steam lobby join (0x28f1b0) only.
// hostInfo (64 bytes): +0 the host's XUID = SteamID, +8 internal IPv4, +0xc external IPv4,
// +0x10/+0x12 ports (see party.c). 64 bits: the original body is repeated after the rewrite.
// 32 bits: VA 0x4090c0, cdecl (localClient, hostInfo, *ip, *port) too: it ends the co-op shutdown of an earlier session and jumps to
// PartyClient_Join (VA 0x42fc40) with the same stack arguments, so the replacement rewrites the host info and calls the original.
static void lobby_wait_longer(void)
{
	InterlockedExchange(&lobby_wait_set, 1);
	lobby_waits(JOIN_WAIT_S, LOBBY_WAIT_S);
}

// the fallback watches this join: the host's address answers, or its packets go through Steam (see the top)
static void fallback_arm(uint64_t host, const uint8_t *internal_ip, uint16_t internal_port, const uint8_t *external_ip, uint16_t external_port, const char *how)
{
	EnterCriticalSection(&peers_lock);
	memset(&fb, 0, sizeof(fb));
	memcpy(fb.ip[0], internal_ip, 4);
	memcpy(fb.ip[1], external_ip, 4);
	fb.port[0] = internal_port, fb.port[1] = external_port;
	fb.id = host;
	fb.armed = GetTickCount();
	LeaveCriticalSection(&peers_lock);
	if (!GetEnvironmentVariableA("MW2COOP_QA_OLDJOIN", NULL, 0)) { // (QA: 1 joins as v1.8.2 did)
		p2p_send(host, HELLO, sizeof(HELLO)); // Steam begins the session now, not when it is needed
		lobby_wait_longer();
	}
	log_printf("steamnet: %s %016llx at %u.%u.%u.%u:%u / %u.%u.%u.%u:%u; through Steam if nothing comes back from there in %d s", how, (unsigned long long)host,
		   internal_ip[0], internal_ip[1], internal_ip[2], internal_ip[3], (unsigned)internal_port, external_ip[0], external_ip[1], external_ip[2],
		   external_ip[3], (unsigned)external_port, FALLBACK_MS / 1000);
}

void steamnet_qa_join(const uint8_t ip[4], uint16_t port)
{
	if (enabled && fallback && fake_sock != INVALID_SOCKET)
		fallback_arm(FAKE_ID | fake_peer, ip, port, ip, port, "QA: joining the stand-in's host");
}

static void steam_host_info(uint8_t *host_info)
{
	uint64_t host;
	memcpy(&host, host_info, 8);
	if (!always) {
		menus_join_begins(host_info + 8, host_info + 0xc);
		if (fallback && host) {
			uint16_t internal_port, external_port;
			memcpy(&internal_port, host_info + 0x10, 2);
			memcpy(&external_port, host_info + 0x12, 2);
			fallback_arm(host, host_info + 8, internal_port, host_info + 0xc, external_port, "joining host");
		}
		return;
	}
	int n = peer_index(host, 1);
	if (n >= 0) {
		uint8_t ip[4] = {VIRTUAL_A, VIRTUAL_B, 0, (uint8_t)(n + 1)};
		uint16_t port = settings_port();
		menus_join_begins(ip, NULL);
		memcpy(host_info + 8, ip, 4);
		memcpy(host_info + 0xc, ip, 4);
		memcpy(host_info + 0x10, &port, 2);
		memcpy(host_info + 0x12, &port, 2);
		log_printf("steamnet: joining host %016llx through Steam (240.10.0.%d)", (unsigned long long)host, n + 1);
		fb.armed = GetTickCount(); // (fb.id stays 0: nothing to fall back to)
		lobby_wait_longer();
	}
}

#ifdef _WIN64
#define RVA_STEAM_JOIN XR(0x22dda0)
#define RVA_PARTY_CLIENT_JOIN XR(0x0d7cb0)
#define RVA_PARTY_STOP XR(0x0d7dd0)

static char steam_join(int local_client, uint8_t *host_info, uint8_t *ip_out, uint16_t *port_out)
{
	steam_host_info(host_info);
	// the original 0x22dda0
	if (base[XR(0x52fb5c)]) {
		base[XR(0x52fb5c)] = 0;
		base[XR(0x1905302)] = 0;
		((void (*)(void *, char))(base + XR(0x26d800)))(*(void **)(base + XR(0x1905308)), 0);
		((void (*)(void))(base + RVA_PARTY_STOP))();
	}
	return ((char (*)(int, uint8_t *, uint8_t *, uint16_t *))(base + RVA_PARTY_CLIENT_JOIN))(local_client, host_info,
												 ip_out, port_out);
}

static const uint8_t steam_join_bytes[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24};
#else
#define RVA_STEAM_JOIN XR(0x90c0)

static char (*steam_join_original)(int, uint8_t *, uint8_t *, uint16_t *);

static char steam_join(int local_client, uint8_t *host_info, uint8_t *ip_out, uint16_t *port_out)
{
	steam_host_info(host_info);
	return steam_join_original(local_client, host_info, ip_out, port_out);
}

// cmp byte ptr [<the co-op running flag>], 0, the first instruction: 7 bytes, no relative operand. The flag's address is the running build's (official VA 0x88897c),
// so the bytes match on the iw4x-sp exe and on a build whose addresses moved too (steamnet_install fills it in).
static uint8_t steam_join_bytes[] = {0x80, 0x3d, 0x7c, 0x89, 0x88, 0x00, 0x00};
#endif

// (the older 32-bit game) the interface is asked for once the game has started Steam, without waiting for a packet: the relay is allowed and the log says it at once
static DWORD WINAPI client_probe(LPVOID unused)
{
	(void)unused;
	for (int i = 0; i < 120 && !networking(); i++)
		Sleep(1000);
	if (!networking())
		log_printf("steamnet: the Steam client gave no ISteamNetworking005 in 2 minutes (Steam not running, or the game did not start it)");
	return 0;
}

void steamnet_install(void)
{
	always = settings_steam_relay();
	// (the iw4x-sp client has no Steam of the game's: its fallback was never tried there, steam_relay=1 still turns the relay on)
	fallback = !always && settings_steam_fallback() && !game_is_iw4x();
	enabled = always || fallback;
	if (!enabled)
		return;
	InitializeCriticalSection(&peers_lock);
	fake_install();
	if (fake_sock == INVALID_SOCKET && !steam_has_networking_005(GetModuleHandleA(STEAM_DLL))) {
		// (the older 32-bit game: its steam_api's ISteamNetworking003 has no channels; the Steam client gives 005 by name, once the game has started Steam)
		if (!GetModuleHandleA(STEAM_DLL) || !GetProcAddress(GetModuleHandleA(STEAM_DLL), "SteamClient")) {
			log_printf("steamnet: off: no %s with SteamClient here%s", STEAM_DLL, always ? "; steam_relay=1 is not used" : "");
			enabled = always = fallback = 0;
			return;
		}
		net_from_client = 1;
		log_printf("steamnet: this game's %s has ISteamNetworking003 only: ISteamNetworking005 will be asked of the Steam client", STEAM_DLL);
		HANDLE t = CreateThread(NULL, 0, client_probe, NULL, 0, NULL);
		if (t)
			CloseHandle(t);
	}
	base = (uint8_t *)GetModuleHandleA(NULL);
	uint8_t *at = base + RVA_STEAM_JOIN;
#ifndef _WIN64
	{
		const uint32_t flag_va = (uint32_t)(uintptr_t)(base + XR(0x48897c)); // the co-op running flag of this build
		memcpy(steam_join_bytes + 2, &flag_va, 4);
	}
#endif
	if (memcmp(at, steam_join_bytes, sizeof(steam_join_bytes)) != 0) {
		log_printf("steamnet: unexpected code at rva 0x%x, Steam relay off", RVA_STEAM_JOIN);
		enabled = 0;
		return;
	}
#ifdef _WIN64
	hook_jump(at, 14, steam_join, 0x90);
#else
	if (!hook_function(at, steam_join_bytes, sizeof(steam_join_bytes), steam_join, (void **)&steam_join_original)) {
		log_printf("steamnet: could not hook the Steam join at rva 0x%x, Steam relay off", RVA_STEAM_JOIN);
		enabled = 0;
		return;
	}
#endif

	HMODULE h = GetModuleHandleA(STEAM_DLL);
	void (*reg)(void *, int) = h ? (void (*)(void *, int))GetProcAddress(h, "SteamAPI_RegisterCallback") : NULL;
	if (reg) {
		reg(&session_request, CALLBACK_P2P_SESSION_REQUEST);
		reg(&connect_fail, CALLBACK_P2P_CONNECT_FAIL);
	}
	void *net = fake_sock == INVALID_SOCKET && !net_from_client ? networking() : NULL; // (from the Steam client: when first used, after the game's SteamAPI_Init)
	if (net)
		((char (THISCALL *)(void *, char))VT(net, 7))(net, 1); // AllowP2PPacketRelay
	if (always)
		log_printf("steamnet: on (Steam joins go through Steam P2P, channel %d)", CHANNEL);
	else
		log_printf("steamnet: fallback on (a Steam join whose host does not answer in %d s goes through Steam P2P, channel %d; Steam friends' sessions accepted)",
			   FALLBACK_MS / 1000, CHANNEL);
}
