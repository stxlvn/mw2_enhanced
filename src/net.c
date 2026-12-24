// Packet logging for QA: iw4sp.exe imports sendto (#20) and recvfrom (#17) from WSOCK32.dll by
// ordinal; their IAT slots are pointed at wrappers that log the game's UDP traffic.
// They also carry mw2coop's own packets: the lobby's ready state (menus.c), and the start point,
// sent by the host just before each coopLaunch it sends (see progress.c).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "access.h"
#include "game.h"
#include "hang.h"
#include "log.h"
#include "net.h"
#include "netwatch.h"
#include "nick.h"
#include "netguard.h"
#include "settings.h"
#include "menus.h"
#include "progress.h"
#include "rejoin.h"
#include "report.h"
#include "voice.h"
#include "chat.h"
#include "saves.h"
#include "saveshare.h"
#include "steamnet.h"
#include "modver.h"

typedef int(WINAPI *sendto_t)(SOCKET, const char *, int, int, const struct sockaddr *, int);
typedef int(WINAPI *recvfrom_t)(SOCKET, char *, int, int, struct sockaddr *, int *);

static sendto_t real_sendto;
static recvfrom_t real_recvfrom;
static volatile LONG budget = 150; // max logged packets per run

// The co-op partner: the host learns it from the client's coopConnect, the client from its own.
// mw2coop's lobby packets (net_send_mod) go there on the game's socket.
static SOCKET peer_socket = INVALID_SOCKET;
static struct sockaddr_in peer;
static CRITICAL_SECTION peer_lock;
// the game's UDP socket (the one its out-of-band packets use), for broadcasts
static volatile SOCKET game_socket = INVALID_SOCKET;
// The socket the game sends its Steam peers' packets on (steamnet.c), the only one their packets are read on. The game polls more than one socket in each
// frame (64 bits, 0x293940: its IP socket and, after it, a second one, an IPX socket Windows no longer makes, -1; another function reads a third), and a
// packet that came through Steam went to whichever was read first after it came: the game threw away those that came on another socket (issue 38, a 64-bit
// pair over the QA Steam stand-in, 2026-12-12: the host's frames got lost, the level ran at half speed, and at a mission's end the host's last frames never
// came, the partner never reached the end and the game ended his session after 10 s). It is learnt from the game's own channel packets (not 0xffffffff:
// the mod's packets go on game_socket, which an out-of-band packet on another socket can change); until one went through Steam, game_socket.
static volatile SOCKET steam_socket = INVALID_SOCKET;

static void log_packet(const char *dir, const struct sockaddr *sa, const char *buf, int len)
{
	// skip DemonWare traffic (not 0xffffffff out-of-band) and the lobby bandwidth test ("bw")
	if (len < 6 || *(const unsigned int *)buf != 0xffffffffu || (buf[4] == 'b' && buf[5] == 'w'))
		return;
	if (len >= 17 && memcmp(buf + 4, "mw2coop_ready", 13) == 0) // menus.c's, once a second
		return;
	if (InterlockedDecrement(&budget) < 0)
		return;
	char addr[64] = "?";
	if (sa && sa->sa_family == AF_INET) {
		const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
		const unsigned char *ip = (const unsigned char *)&in->sin_addr;
		snprintf(addr, sizeof(addr), "%u.%u.%u.%u:%u", ip[0], ip[1], ip[2], ip[3], ntohs(in->sin_port));
	}
	char text[200];
	int n = 0;
	for (int i = 0; i < len && n < (int)sizeof(text) - 5; i++) {
		unsigned char c = (unsigned char)buf[i];
		if (c >= 0x20 && c < 0x7f && c != '\\')
			text[n++] = (char)c;
		else
			n += snprintf(text + n, sizeof(text) - n, "\\x%02x", c);
	}
	text[n] = 0;
	log_printf("net: %s %s len %d: %s", dir, addr, len, text);
}

// a co-op connect frame: "ÿÿÿÿ" 'R' 0 <sequence byte> "coopConnect" (the command at its start, as netguard.c reads co-op frames)
static int is_coop_connect(const char *buf, int len)
{
	static const char word[] = "coopConnect";
	return len >= 7 + (int)sizeof(word) - 1 && *(const unsigned int *)buf == 0xffffffffu && buf[4] == 'R' && buf[5] == 0 && memcmp(buf + 7, word, sizeof(word) - 1) == 0;
}

static int contains(const char *buf, int len, const char *word)
{
	int wl = (int)strlen(word);
	for (int i = 0; i + wl <= len; i++)
		if (memcmp(buf + i, word, wl) == 0)
			return 1;
	return 0;
}

// the text word followed by its NUL (a whole command: "coopAccept" is not found in "coopAcceptAck")
static int contains_word(const char *buf, int len, const char *word)
{
	int wl = (int)strlen(word) + 1;
	for (int i = 0; i + wl <= len; i++)
		if (memcmp(buf + i, word, wl) == 0)
			return 1;
	return 0;
}

// QA (2026-11-21, issue 27: "out of sync" over Steam while both games look the same): an internet link between two test copies on one PC. The environment
// variables MW2COOP_QALAG (one-way delay in ms), MW2COOP_QAJITTER (up to that many ms more for each packet, the order kept) and MW2COOP_QALOSS (packets lost per
// 1000; MW2COOP_QABURST "<enter>,<leave>,<lost>", each per 1000: bursts of loss begin and end with that chance at each packet) hold this copy's packets to IPv4 addresses other than loopback in a queue that a thread sends when they are due. Unset (players): nothing changes.
typedef struct {
	LONGLONG due;
	SOCKET s;
	int len, flags, tolen;
	struct sockaddr_storage to;
	char data[1500];
} lag_packet_t;
#define LAG_Q 512
static lag_packet_t *lag_q;
static int lag_head, lag_count, qa_lag, qa_jitter, qa_loss, qa_burst[3], qa_in_burst, lag_on;
static LONGLONG lag_last_due;
static long lag_lost, lag_sent;
static CRITICAL_SECTION lag_lock;
static LONGLONG lag_now_us(void)
{
	static LARGE_INTEGER hz;
	LARGE_INTEGER c;
	if (!hz.QuadPart)
		QueryPerformanceFrequency(&hz);
	QueryPerformanceCounter(&c);
	return c.QuadPart * 1000000 / hz.QuadPart;
}
static int env_int(const char *name)
{
	char v[32];
	const DWORD n = GetEnvironmentVariableA(name, v, sizeof(v));
	return n && n < sizeof(v) ? atoi(v) : 0;
}
static DWORD WINAPI lag_thread(LPVOID unused)
{
	(void)unused;
	static lag_packet_t p;
	DWORD said = GetTickCount();
	for (;;) {
		Sleep(1);
		for (;;) {
			int have = 0;
			EnterCriticalSection(&lag_lock);
			if (lag_count && lag_now_us() >= lag_q[lag_head].due) {
				p = lag_q[lag_head];
				lag_head = (lag_head + 1) % LAG_Q;
				lag_count--;
				have = 1;
			}
			LeaveCriticalSection(&lag_lock);
			if (!have)
				break;
			real_sendto(p.s, p.data, p.len, p.flags, (const struct sockaddr *)&p.to, p.tolen);
			lag_sent++;
		}
		if (GetTickCount() - said >= 10000) {
			said = GetTickCount();
			log_printf("net: QA link: %ld packets sent late, %ld lost in the last 10 s", lag_sent, lag_lost);
			lag_sent = lag_lost = 0;
		}
	}
	return 0;
}
static void lag_install(void)
{
	qa_lag = env_int("MW2COOP_QALAG"), qa_jitter = env_int("MW2COOP_QAJITTER"), qa_loss = env_int("MW2COOP_QALOSS");
	char burst[32] = "";
	if (GetEnvironmentVariableA("MW2COOP_QABURST", burst, sizeof(burst)))
		sscanf(burst, "%d,%d,%d", &qa_burst[0], &qa_burst[1], &qa_burst[2]);
	if (qa_lag <= 0 && qa_jitter <= 0 && qa_loss <= 0 && qa_burst[0] <= 0)
		return;
	lag_q = (lag_packet_t *)calloc(LAG_Q, sizeof(lag_packet_t));
	if (!lag_q)
		return;
	InitializeCriticalSection(&lag_lock);
	CreateThread(NULL, 0, lag_thread, NULL, 0, NULL);
	lag_on = 1;
	log_printf("net: QA link: this copy's packets %d ms late, up to %d ms more, %d of 1000 lost, bursts %d/%d/%d", qa_lag, qa_jitter, qa_loss, qa_burst[0], qa_burst[1], qa_burst[2]);
}
static int lag_send(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int tolen) // 1: queued or lost (the caller returns len)
{
	if (!lag_on || !to || to->sa_family != AF_INET || ((const struct sockaddr_in *)to)->sin_addr.S_un.S_un_b.s_b1 == 127 || len <= 0 || len > 1500 ||
	    tolen > (int)sizeof(struct sockaddr_storage))
		return 0;
	if (qa_burst[0] > 0 && rand() % 1000 < (qa_in_burst ? qa_burst[1] : qa_burst[0]))
		qa_in_burst = !qa_in_burst;
	if (rand() % 1000 < (qa_in_burst ? qa_burst[2] : qa_loss)) {
		lag_lost++;
		return 1;
	}
	LONGLONG due = lag_now_us() + (LONGLONG)qa_lag * 1000 + (qa_jitter > 0 ? (LONGLONG)(rand() % (qa_jitter + 1)) * 1000 : 0);
	EnterCriticalSection(&lag_lock);
	if (due < lag_last_due)
		due = lag_last_due; // (the order kept)
	if (lag_count == LAG_Q) { // full: this one goes now
		LeaveCriticalSection(&lag_lock);
		return 0;
	}
	lag_packet_t *p = &lag_q[(lag_head + lag_count) % LAG_Q];
	p->due = due, p->s = s, p->len = len, p->flags = flags, p->tolen = tolen;
	memcpy(&p->to, to, (size_t)tolen);
	memcpy(p->data, buf, (size_t)len);
	lag_count++;
	lag_last_due = due;
	LeaveCriticalSection(&lag_lock);
	return 1;
}

// QA (2026-11-21): the real internet between two test copies on one PC, through a relay on a server (tools/qa_relay.py). MW2COOP_QARELAY=<ip>:<port>: every game packet to a
// private (LAN) address and a game port (28900-29099) goes to the relay as "MWR1" + destination ip (4) + port (2) + the packet; the relay sends it to the copy that registered
// that port, as "MWR1" + the sender's ip and port + the packet, and the receive below gives the game the packet as from that address. Each copy registers its game sockets
// ("MWRH" + its port) every second from those sockets, so only outgoing packets leave this PC: the router lets the answers in, nothing to forward on it.
static int relay_on;
static struct sockaddr_in relay_addr;
static SOCKET relay_sockets[4];
static uint16_t relay_ports[4];
static volatile LONG relay_out, relay_in, relay_acks;
static int private_ipv4(const uint8_t *a)
{
	return a[0] == 10 || (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168);
}
static void relay_note_socket(SOCKET s)
{
	for (int i = 0; i < 4; i++) {
		if (relay_sockets[i] == s)
			return;
		if (!relay_sockets[i]) {
			struct sockaddr_in me;
			int ml = sizeof(me);
			if (getsockname(s, (struct sockaddr *)&me, &ml) != 0 || me.sin_family != AF_INET)
				return;
			relay_ports[i] = ntohs(me.sin_port);
			relay_sockets[i] = s;
			log_printf("net: QA relay: game socket on port %u registers at the relay", (unsigned)relay_ports[i]);
			return;
		}
	}
}
static DWORD WINAPI relay_thread(LPVOID unused)
{
	(void)unused;
	DWORD said = GetTickCount();
	for (;;) {
		Sleep(1000);
		for (int i = 0; i < 4; i++)
			if (relay_sockets[i]) {
				char hello[6] = {'M', 'W', 'R', 'H', (char)(relay_ports[i] >> 8), (char)(relay_ports[i] & 0xff)};
				real_sendto(relay_sockets[i], hello, sizeof(hello), 0, (const struct sockaddr *)&relay_addr, sizeof(relay_addr));
			}
		if (GetTickCount() - said >= 10000) {
			said = GetTickCount();
			log_printf("net: QA relay: %ld packets out, %ld in, %ld answers to the registrations, in the last 10 s", (long)InterlockedExchange(&relay_out, 0), (long)InterlockedExchange(&relay_in, 0),
				   (long)InterlockedExchange(&relay_acks, 0));
		}
	}
	return 0;
}
static void relay_install(void)
{
	char v[64];
	const DWORD n = GetEnvironmentVariableA("MW2COOP_QARELAY", v, sizeof(v));
	if (!n || n >= sizeof(v))
		return;
	char *colon = strchr(v, ':');
	unsigned a[4];
	if (!colon || sscanf(v, "%u.%u.%u.%u", &a[0], &a[1], &a[2], &a[3]) != 4 || a[0] > 255 || a[1] > 255 || a[2] > 255 || a[3] > 255)
		return;
	memset(&relay_addr, 0, sizeof(relay_addr));
	relay_addr.sin_family = AF_INET;
	relay_addr.sin_port = htons((u_short)atoi(colon + 1));
	uint8_t *ip = (uint8_t *)&relay_addr.sin_addr;
	ip[0] = (uint8_t)a[0], ip[1] = (uint8_t)a[1], ip[2] = (uint8_t)a[2], ip[3] = (uint8_t)a[3];
	relay_on = 1;
	CreateThread(NULL, 0, relay_thread, NULL, 0, NULL);
	log_printf("net: QA relay: game packets to LAN addresses go through the relay at port %u", (unsigned)ntohs(relay_addr.sin_port));
}
static int relay_send(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to) // 1: sent through the relay
{
	if (!relay_on || !to || to->sa_family != AF_INET || len <= 0 || len > 1490)
		return 0;
	const struct sockaddr_in *in = (const struct sockaddr_in *)to;
	const uint16_t port = ntohs(in->sin_port);
	if (!private_ipv4((const uint8_t *)&in->sin_addr) || port < 28900 || port > 29099)
		return 0;
	relay_note_socket(s);
	char pkt[1500];
	memcpy(pkt, "MWR1", 4);
	memcpy(pkt + 4, &in->sin_addr, 4);
	pkt[8] = (char)(port >> 8), pkt[9] = (char)(port & 0xff);
	memcpy(pkt + 10, buf, (size_t)len);
	InterlockedIncrement(&relay_out);
	if (lag_on && lag_send(s, pkt, len + 10, flags, (const struct sockaddr *)&relay_addr, sizeof(relay_addr)))
		return 1;
	real_sendto(s, pkt, len + 10, flags, (const struct sockaddr *)&relay_addr, sizeof(relay_addr));
	return 1;
}
static int relay_receive(char *buf, int r, struct sockaddr *from, int *fromlen) // the packet's length for the game: unwrapped when it came through the relay; 0 a relay's own packet
{
	if (!relay_on || r < 6 || !from || from->sa_family != AF_INET)
		return r;
	struct sockaddr_in *in = (struct sockaddr_in *)from;
	if (in->sin_addr.s_addr != relay_addr.sin_addr.s_addr || in->sin_port != relay_addr.sin_port)
		return r;
	if (memcmp(buf, "MWRA", 4) == 0) { // the relay's answer to a registration: the way in works
		InterlockedIncrement(&relay_acks);
		return 0;
	}
	if (r < 10 || memcmp(buf, "MWR1", 4) != 0)
		return r;
	memcpy(&in->sin_addr, buf + 4, 4);
	in->sin_port = htons((u_short)(((uint8_t)buf[8] << 8) | (uint8_t)buf[9]));
	if (fromlen)
		*fromlen = sizeof(struct sockaddr_in);
	memmove(buf, buf + 10, (size_t)(r - 10));
	InterlockedIncrement(&relay_in);
	return r - 10;
}

// What goes to the partner and comes from him, the game's packets and the mod's (lockstep.c writes it beside its line: a link too slow for it shows there)
static volatile LONG tr_up_bytes, tr_up_packets, tr_up_biggest, tr_down_bytes, tr_down_packets;
static int from_partner(const struct sockaddr *from);
void net_traffic(int *up_bytes, int *up_packets, int *up_biggest, int *down_bytes, int *down_packets)
{
	*up_bytes = (int)InterlockedExchange(&tr_up_bytes, 0);
	*up_packets = (int)InterlockedExchange(&tr_up_packets, 0);
	*up_biggest = (int)InterlockedExchange(&tr_up_biggest, 0);
	*down_bytes = (int)InterlockedExchange(&tr_down_bytes, 0);
	*down_packets = (int)InterlockedExchange(&tr_down_packets, 0);
}

// every send of the game and of mw2coop: a Steam peer's virtual address goes through Steam
static int send_to(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int tolen)
{
	if (len > 0 && to && from_partner(to)) {
		InterlockedExchangeAdd(&tr_up_bytes, len);
		InterlockedIncrement(&tr_up_packets);
		if (len > tr_up_biggest)
			InterlockedExchange(&tr_up_biggest, len);
	}
	if (steamnet_send(buf, len, to)) {
		if (len > 4 && *(const unsigned int *)buf != 0xffffffffu && steam_socket != s && InterlockedExchangePointer((PVOID volatile *)&steam_socket, (PVOID)s) != (PVOID)s) {
			struct sockaddr_in own;
			int own_len = sizeof(own);
			if (getsockname(s, (struct sockaddr *)&own, &own_len) == 0 && own.sin_family == AF_INET)
				log_printf("net: packets through Steam are read on the game's socket of port %u", (unsigned)ntohs(own.sin_port));
		}
		return len;
	}
	if (relay_on && relay_send(s, buf, len, flags, to))
		return len;
	if (lag_on && lag_send(s, buf, len, flags, to, tolen))
		return len;
	return real_sendto(s, buf, len, flags, to, tolen);
}

// --- the session's token (2026-12-22; CoD4 Enhanced takes its session packets by IP and port, carried over in the way MW2's NAT rule allows) ---
// The mod's session packets (start, ready, checkpoint, retry, resync, desync, notices, nick, briefing, report, chat, voice) were taken from any sender with the
// partner's IP (from_partner: the port a NAT gives may differ). Another PC behind his router or his provider's NAT, or a forged source address, could so change
// one PC's session settings, ask for a checkpoint load or put a line into the chat. Each PC now makes a random number for its partner and tells it to the
// address its game talks to (IP and port: remember_peer); the partner ends every such packet with it, and tells his own the same way. Somebody who cannot read
// the packets between the two PCs does not know either number. Until the partner has shown that he holds this PC's (one round trip after the join) packets are
// taken as before. The game's own co-op commands ("R" packets) are not covered: netguard.c still takes them by IP.
#define TOK_MARK 0x1e
static const char restart_mark[] = "\x1dmw2coop:"; // saves.c: before the host's word (one letter) at the end of its coopRestart command
#define RESTART_TAIL ((int)sizeof(restart_mark)) // (the mark and the letter)
#define TOK_LEN 9 // the mark and the eight bytes
static uint64_t tok_mine, tok_his; // (peer_lock) mine: what his packets end with; his: what this PC's end with
#define TOK_LEVEL 2		   // what this mod knows, said in its hello: 1 the token's packets (2026-12-22), 2 also the dvar reads' question (2026-12-23, netwatch.c)
static int tok_level;		   // (peer_lock) the partner's
static int tok_known;		   // (peer_lock) he has sent a packet that held mine
static DWORD tok_said_at, tok_since;
static volatile LONG tok_wait; // the hello goes again until he answers (tok_tick)
static volatile LONG tok_ignored;

static uint64_t tok_random(void)
{
	typedef BOOLEAN(WINAPI * gen_random_t)(PVOID, ULONG);
	static gen_random_t gen;
	if (!gen) { // RtlGenRandom (advapi32 SystemFunction036), loaded here as in settings.c: no new import for the DLL
		HMODULE advapi = LoadLibraryA("advapi32.dll");
		gen = advapi ? (gen_random_t)(void *)GetProcAddress(advapi, "SystemFunction036") : NULL;
	}
	uint64_t x = 0;
	if (!gen || !gen(&x, sizeof(x)) || !x) {
		LARGE_INTEGER q;
		QueryPerformanceCounter(&q);
		x = ((uint64_t)q.QuadPart * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)GetCurrentProcessId() << 32) ^ GetTickCount();
		x ^= x << 13, x ^= x >> 7, x ^= x << 17;
		if (!x)
			x = 1;
	}
	return x;
}

// (peer_lock held) this PC's number and the one it holds of his go to the partner's address
static void tok_hello_locked(void)
{
	if (peer_socket == INVALID_SOCKET || !real_sendto || netwatch_send_paused())
		return;
	char pkt[80];
	// (the third word is this mod's level, TOK_LEVEL: a mod that does not know it reads the two numbers and stops there)
	const int n = snprintf(pkt, sizeof(pkt), "\xff\xff\xff\xffmw2coop_sess %016llx %016llx %d", (unsigned long long)tok_mine, (unsigned long long)tok_his, TOK_LEVEL);
	const SOCKET use = game_socket != INVALID_SOCKET ? game_socket : peer_socket;
	send_to(use, pkt, n, 0, (const struct sockaddr *)&peer, sizeof(peer));
	tok_said_at = GetTickCount();
}

// (peer_lock held) another partner: another number
static void tok_new_partner_locked(void)
{
	tok_mine = tok_random();
	tok_his = 0;
	tok_known = 0;
	tok_level = 0;
	tok_since = GetTickCount();
	InterlockedExchange(&tok_wait, 1);
	tok_hello_locked();
}

// QA (mw2coop_netqa_tokreset): this PC's side of the token as a game that was started again has it: a new number of its own, none of the partner's. The
// partner still holds the old ones; the two hellos must bring both to the new pair (a game that crashed and joins the session again: rejoin.c).
void net_qa_token_reset(void)
{
	EnterCriticalSection(&peer_lock);
	const int had = peer_socket != INVALID_SOCKET;
	if (had)
		tok_new_partner_locked();
	LeaveCriticalSection(&peer_lock);
	log_printf("net: QA: this PC's token is made anew, the partner's is forgotten, as after a start of the game%s", had ? "" : " (no partner: nothing done)");
}

// each read of the game's socket: the hello again, four times a second, until the partner has answered it (40 s at most: a host that never lets this PC in)
static void tok_tick(void)
{
	if (!tok_wait)
		return;
	EnterCriticalSection(&peer_lock);
	const DWORD now = GetTickCount();
	if (peer_socket == INVALID_SOCKET || tok_known || now - tok_since > 40000)
		InterlockedExchange(&tok_wait, 0);
	else if (now - tok_said_at >= 250)
		tok_hello_locked();
	LeaveCriticalSection(&peer_lock);
}

static int from_partner(const struct sockaddr *from);
// 1 = the packet was a hello (never the game's to see)
static int tok_on_hello(const char *buf, int r, const struct sockaddr *from)
{
	static const char hello[] = "\xff\xff\xff\xffmw2coop_sess ";
	if (r < (int)sizeof(hello) - 1 || memcmp(buf, hello, sizeof(hello) - 1) != 0)
		return 0;
	char t[40] = "", *e = NULL;
	const int k = r - (int)(sizeof(hello) - 1);
	memcpy(t, buf + sizeof(hello) - 1, k < 39 ? k : 39);
	char *e2 = NULL;
	const uint64_t his = _strtoui64(t, &e, 16), echo = e && *e == ' ' ? _strtoui64(e + 1, &e2, 16) : 0;
	const int level = e2 && *e2 == ' ' && atoi(e2 + 1) > 0 ? atoi(e2 + 1) : 1; // (a mod of 2026-12-22 sends none: the token's packets only)
	if (!his || !from_partner(from))
		return 1;
	int news = 0;
	EnterCriticalSection(&peer_lock);
	const DWORD now = GetTickCount();
	if (tok_mine && echo == tok_mine) { // he holds this PC's number, which went to the partner's own address only: the number he names is the partner's
		news = !tok_known || tok_his != his;
		tok_known = 1;
		tok_his = his;
		if (news || now - tok_said_at > 1000) // (he goes on asking while this PC's answer was lost)
			tok_hello_locked();
	} else { // he does not hold it (his first hello, or his game was started again): he is told. His number is taken on trust only while none is held
		if (!tok_his)
			tok_his = his;
		if (now - tok_said_at >= 100)
			tok_hello_locked();
	}
	if (tok_his == his)
		tok_level = level;
	LeaveCriticalSection(&peer_lock);
	if (news)
		log_printf("net: the partner holds this session's token: a packet of the mod's from his address without it is ignored from now on");
	return 1;
}

// (peer_lock held) the partner's number at the end of a packet of the mod's for him; pkt has room for TOK_LEN more bytes
static int tok_append_locked(char *pkt, int n)
{
	if (!tok_his)
		return n;
	pkt[n] = TOK_MARK;
	memcpy(pkt + n + 1, &tok_his, 8);
	return n + TOK_LEN;
}

// The end of a packet of the mod's that came from the partner's IP: 1 = this session's token (*r becomes the length without it), 0 = none, -1 = another one
static int tok_take(const char *buf, int *r)
{
	if (*r <= 4 + TOK_LEN || (unsigned char)buf[*r - TOK_LEN] != TOK_MARK)
		return 0;
	EnterCriticalSection(&peer_lock);
	const int mine = tok_mine && memcmp(buf + *r - 8, &tok_mine, 8) == 0;
	if (mine)
		tok_known = 1;
	LeaveCriticalSection(&peer_lock);
	if (!mine)
		return -1;
	*r -= TOK_LEN;
	return 1;
}

// is a session packet with that end the partner's own? (QA MW2COOP_QA_NOTOKEN=1: the rule before the token, the mutant tools/forge_test.py must catch)
static int tok_trusted(int tok)
{
	static int mutant = -1;
	if (mutant < 0)
		mutant = env_int("MW2COOP_QA_NOTOKEN") > 0;
	if (tok > 0 || (mutant && tok == 0))
		return 1;
	EnterCriticalSection(&peer_lock);
	const int known = tok_known;
	LeaveCriticalSection(&peer_lock);
	return tok == 0 && !known;
}

// Has the partner's mod said the token's hello? It then knows the other packets added with it (2026-12-22: the word in the restart command, mw2coop_cpok,
// mw2coop_ents); an older mod is sent none of them.
static int tok_partner_said(void)
{
	EnterCriticalSection(&peer_lock);
	const int said = tok_known || tok_his != 0;
	LeaveCriticalSection(&peer_lock);
	return said;
}
int net_partner_has_token(void)
{
	return tok_partner_said();
}
// What the partner's mod knows, by its hello: 0 no token (a mod before 2026-12-22), 1 the token and the packets added with it, 2 also the question about the
// dvars the scripts read (netwatch.c: mw2coop_dvq / mw2coop_dva)
int net_partner_level(void)
{
	EnterCriticalSection(&peer_lock);
	const int level = tok_known || tok_his != 0 ? (tok_level > 0 ? tok_level : 1) : 0;
	LeaveCriticalSection(&peer_lock);
	return level;
}

static void hold_push(const struct sockaddr *from, int fromlen, const char *data, int len);

// rejoin.c: the engine's coopDis, either way ("\xff\xff\xff\xff" "R" <2 bytes> "coopDis\0" <reason> "\0"); the reason is a word (COOP_CLIENTDROP, ..._END_GAME) or,
// from a client that timed out, the error's text in the game's language
static void note_coopdis(int sent, const char *buf, int len)
{
	static const char word[] = "coopDis"; // (compared with its 0)
	if (len < 16 || *(const unsigned int *)buf != 0xffffffffu)
		return;
	for (int i = 4; i < 12 && i + (int)sizeof(word) < len; i++)
		if (memcmp(buf + i, word, sizeof(word)) == 0) {
			char reason[48];
			int k = len - i - (int)sizeof(word);
			if (k > (int)sizeof(reason) - 1)
				k = (int)sizeof(reason) - 1;
			memcpy(reason, buf + i + sizeof(word), k);
			reason[k] = 0;
			rejoin_on_coopdis(sent, reason);
			return;
		}
}

static void remember_peer(SOCKET s, const struct sockaddr *sa)
{
	if (!sa || sa->sa_family != AF_INET)
		return;
	EnterCriticalSection(&peer_lock);
	if (peer_socket != s || memcmp(&peer, sa, sizeof(peer)) != 0) {
		peer_socket = s;
		memcpy(&peer, sa, sizeof(peer));
		const unsigned char *ip = (const unsigned char *)&peer.sin_addr;
		log_printf("net: co-op partner %u.%u.%u.%u:%u", ip[0], ip[1], ip[2], ip[3], ntohs(peer.sin_port));
		tok_new_partner_locked();
	}
	LeaveCriticalSection(&peer_lock);
}

void net_log_budget(int packets)
{
	InterlockedExchange(&budget, packets);
	log_printf("net: logging the next %d packets", packets);
}

int net_send_mod_to(const uint8_t ip[4], uint16_t port, const char *text)
{
	SOCKET s = game_socket;
	char pkt[256];
	int n = snprintf(pkt, sizeof(pkt), "\xff\xff\xff\xff%s", text);
	if (s == INVALID_SOCKET || !real_sendto || n <= 0 || n >= (int)sizeof(pkt))
		return 0;
	struct sockaddr_in to = {0};
	to.sin_family = AF_INET;
	to.sin_port = htons(port);
	memcpy(&to.sin_addr, ip, 4);
	return send_to(s, pkt, n, 0, (struct sockaddr *)&to, sizeof(to)) == n;
}

int net_send_mod(const char *text)
{
	char pkt[256 + TOK_LEN];
	int n = snprintf(pkt, 256, "\xff\xff\xff\xff%s", text);
	if (n <= 0 || n >= 256 || !real_sendto)
		return 0;
	if (netwatch_send_paused())
		return 1; // QA (mw2coop_netpause): as if sent
	EnterCriticalSection(&peer_lock);
	n = tok_append_locked(pkt, n);
	// the game's own socket as it is now (the one the game sent its last out-of-band packet from) is the one its receiver listens with; the one noted at the join may be gone
	SOCKET use = game_socket != INVALID_SOCKET ? game_socket : peer_socket;
	int sent_n = use != INVALID_SOCKET && peer_socket != INVALID_SOCKET ? send_to(use, pkt, n, 0, (const struct sockaddr *)&peer, sizeof(peer)) : -2;
	int ok = sent_n == n;
	LeaveCriticalSection(&peer_lock);
	return ok;
}

// a packet of the mod's that is not text (its "\xff\xff\xff\xff" included) or longer than net_send_mod takes: the partner's voice (voice.c), the pieces of his log
// for a bug report (report.c); up to 1400 bytes
int net_send_mod_bin(const void *data, int len)
{
	if (len <= 4 || len > 1400 || !real_sendto)
		return 0;
	char pkt[1400 + TOK_LEN];
	memcpy(pkt, data, len);
	EnterCriticalSection(&peer_lock);
	len = tok_append_locked(pkt, len);
	SOCKET use = game_socket != INVALID_SOCKET ? game_socket : peer_socket;
	int sent_n = use != INVALID_SOCKET && peer_socket != INVALID_SOCKET ? send_to(use, pkt, len, 0, (const struct sockaddr *)&peer, sizeof(peer)) : -2;
	LeaveCriticalSection(&peer_lock);
	return sent_n == len;
}

// Every IPv4 network the PC is on (LAN, Wi-Fi, Radmin VPN, Hamachi...) gets the packet at its
// broadcast address, plus 255.255.255.255; port in host order.
int net_broadcast_mod(const char *text, uint16_t port)
{
	SOCKET s = game_socket;
	if (s == INVALID_SOCKET || !real_sendto)
		return 0;
	char pkt[256];
	int n = snprintf(pkt, sizeof(pkt), "\xff\xff\xff\xff%s", text);
	if (n <= 0 || n >= (int)sizeof(pkt))
		return 0;
	BOOL on = TRUE;
	setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof(on));
	struct sockaddr_in to = {0};
	to.sin_family = AF_INET;
	to.sin_port = htons(port);
	to.sin_addr.s_addr = INADDR_BROADCAST;
	int sent = real_sendto(s, pkt, n, 0, (struct sockaddr *)&to, sizeof(to)) == n;

	ULONG size = 16384;
	IP_ADAPTER_ADDRESSES *list = HeapAlloc(GetProcessHeap(), 0, size);
	if (list && GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
					 NULL, list, &size) == NO_ERROR) {
		for (IP_ADAPTER_ADDRESSES *a = list; a; a = a->Next) {
			if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
				continue;
			for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next) {
				if (u->Address.lpSockaddr->sa_family != AF_INET || u->OnLinkPrefixLength >= 32)
					continue;
				ULONG ip = ntohl(((struct sockaddr_in *)u->Address.lpSockaddr)->sin_addr.s_addr);
				ULONG mask = u->OnLinkPrefixLength ? 0xffffffffu << (32 - u->OnLinkPrefixLength) : 0;
				to.sin_addr.s_addr = htonl(ip | ~mask);
				sent += real_sendto(s, pkt, n, 0, (struct sockaddr *)&to, sizeof(to)) == n;
			}
		}
	}
	if (list)
		HeapFree(GetProcessHeap(), 0, list);
	return sent;
}

// mw2coop's start packet (the host's session dvars and difficulty) and ready packet (the partner's id and
// readiness) mean something only from the other player of this session. Anybody who knew the port could send
// them, so they are acted on only when they come from the address the game talks to (remember_peer; by IP: the
// port a NAT gives may differ). The lobby's own packets (access, list of games) are answered as before.
static volatile LONG ignored_packets;

static const char desync_prefix[] = "\xff\xff\xff\xffmw2coop_desync "; // netwatch.c: the partner's PC found the games apart
static const char nw_prefix[] = "\xff\xff\xff\xffmw2coop_nw ";	  // netwatch.c: the rest of its messages
static const char resync_prefix[] = "\xff\xff\xff\xffmw2coop_resync "; // saves.c: the host loads the common checkpoint
static const char nick_prefix[] = "\xff\xff\xff\xffmw2coop_nick ";	      // nick.c: the partner's name in the lobby
static const char start_prefix[] = "\xff\xff\xff\xffmw2coop_start";
static int is_session_packet(const char *buf, int len)
{
	if ((len >= (int)sizeof(desync_prefix) - 1 && memcmp(buf, desync_prefix, sizeof(desync_prefix) - 1) == 0) ||
	    (len >= (int)sizeof(nw_prefix) - 1 && memcmp(buf, nw_prefix, sizeof(nw_prefix) - 1) == 0) ||
	    (len >= (int)sizeof(nick_prefix) - 1 && memcmp(buf, nick_prefix, sizeof(nick_prefix) - 1) == 0) ||
	    (len >= (int)sizeof(resync_prefix) - 1 && memcmp(buf, resync_prefix, sizeof(resync_prefix) - 1) == 0))
		return 1;
	static const char report[] = "\xff\xff\xff\xffmw2coop_report_"; // report.c: the partner's log asked for and sent
	if (len >= (int)sizeof(report) - 1 && memcmp(buf, report, sizeof(report) - 1) == 0)
		return 1;
	static const char ready[] = "\xff\xff\xff\xffmw2coop_ready";
	static const char brief[] = "\xff\xff\xff\xffmw2coop_briefdone";
	static const char cp[] = "\xff\xff\xff\xffmw2coop_cp ", retry[] = "\xff\xff\xff\xffmw2coop_retry "; // saves.c: the checkpoint each PC holds
	static const char sv[] = "\xff\xff\xff\xffmw2coop_sv"; // saveshare.c: a checkpoint given to a partner who lacks it
	if (len >= (int)sizeof(sv) - 1 && memcmp(buf, sv, sizeof(sv) - 1) == 0)
		return 1;
	static const char lnk[] = "\xff\xff\xff\xffmw2coop_lnk "; // the link's figures (link_on_packet)
	if (len >= (int)sizeof(lnk) - 1 && memcmp(buf, lnk, sizeof(lnk) - 1) == 0)
		return 1;
	static const char cpok[] = "\xff\xff\xff\xffmw2coop_cpok "; // saves.c: the host has the client's checkpoint tag
	if (len >= (int)sizeof(cpok) - 1 && memcmp(buf, cpok, sizeof(cpok) - 1) == 0)
		return 1;
	static const char ents[] = "\xff\xff\xff\xffmw2coop_ent"; // netwatch.c: mw2coop_ents (the client's entity values of the differing frame), mw2coop_entdiff (the host's answer)
	if (len >= (int)sizeof(ents) - 1 && memcmp(buf, ents, sizeof(ents) - 1) == 0)
		return 1;
	static const char dv[] = "\xff\xff\xff\xffmw2coop_dv"; // netwatch.c: mw2coop_dvq (the dvars the client's scripts read in a step), mw2coop_dva (the host's answer)
	if (len >= (int)sizeof(dv) - 1 && memcmp(buf, dv, sizeof(dv) - 1) == 0)
		return 1;
	return (len >= (int)sizeof(start_prefix) - 1 && memcmp(buf, start_prefix, sizeof(start_prefix) - 1) == 0) ||
	       (len >= (int)sizeof(ready) - 1 && memcmp(buf, ready, sizeof(ready) - 1) == 0) ||
	       (len >= (int)sizeof(brief) - 1 && memcmp(buf, brief, sizeof(brief) - 1) == 0) ||
	       (len >= (int)sizeof(cp) - 1 && memcmp(buf, cp, sizeof(cp) - 1) == 0) ||
	       (len >= (int)sizeof(retry) - 1 && memcmp(buf, retry, sizeof(retry) - 1) == 0);
}

static int from_partner(const struct sockaddr *from)
{
	if (!from || from->sa_family != AF_INET)
		return 0;
	EnterCriticalSection(&peer_lock);
	int same = peer_socket != INVALID_SOCKET &&
		   ((const struct sockaddr_in *)from)->sin_addr.s_addr == peer.sin_addr.s_addr;
	LeaveCriticalSection(&peer_lock);
	return same;
}

static void hs_sent(const char *buf, int len, const struct sockaddr *to);

// --- the host's settings at the launch ---
// The host's settings for the mission ("mw2coop_start", progress.c: the difficulty, friendly fire, the saves...) go to the partner just before each coopLaunch. The
// game sends coopLaunch again until the partner's game has answered it; the settings were one packet nobody answered. When that one was lost, the partner's game
// started with settings of its own and the two games went apart (found 2026-12-11 on a test link that loses 8% of the packets). So the host sends copies of it
// over the next 7 s, also while his game loads (a thread of their own), and the partner's PC keeps a coopLaunch that came without them until they are there. Not
// for long: a host who loads sends the lobby nothing, and after 12 s of that the partner's game leaves the lobby (coop_lobbyTimeout). The settings name their
// coopLaunch (" launch=<its hash>": the same in each copy the game sends of it, another at each launch), so older ones are not taken for this mission's.
static CRITICAL_SECTION launch_lock;
static struct {
	SOCKET s;
	struct sockaddr_storage to;
	int tolen, len;
	char data[512];
} launch_copy; // the host: the settings packet the thread sends again
static volatile LONG launch_copies_run;

// Each copy ends with the session's token as it is when the copy goes (2026-12-23: the token was put on once, at the coopLaunch; a launch within a moment of
// the join, before the partner had said his number, left every later copy without it, and the partner, who by then held this PC's, ignored them: seen in a
// pair run, where the first copies had come in time. Had those been lost, his game would have started with settings of its own).
static void settings_send_once(SOCKET s, const char *pkt, int n, const struct sockaddr *to, int tolen)
{
	static volatile LONG lose = -1; // QA: MW2COOP_QA_LOSESTART=<n>: the first n of these packets are lost
	if (lose < 0)
		InterlockedCompareExchange(&lose, env_int("MW2COOP_QA_LOSESTART"), -1);
	if (lose > 0 && InterlockedDecrement(&lose) >= 0) {
		log_printf("net: QA: the settings packet of the launch is lost");
		return;
	}
	char out[512 + TOK_LEN];
	if (n <= 0 || n > 512)
		return;
	memcpy(out, pkt, (size_t)n);
	EnterCriticalSection(&peer_lock);
	n = tok_append_locked(out, n);
	LeaveCriticalSection(&peer_lock);
	send_to(s, out, n, 0, to, tolen);
}

static DWORD WINAPI launch_copies_thread(LPVOID unused)
{
	(void)unused;
	static const int after[] = {40, 80, 160, 320, 640, 800, 1000, 1200, 1400, 1400};
	for (int i = 0; i < (int)(sizeof(after) / sizeof(after[0])); i++) {
		Sleep(after[i]);
		char data[512];
		struct sockaddr_storage to;
		EnterCriticalSection(&launch_lock);
		const SOCKET s = launch_copy.s;
		const int len = launch_copy.len, tolen = launch_copy.tolen;
		memcpy(data, launch_copy.data, sizeof(data));
		to = launch_copy.to;
		LeaveCriticalSection(&launch_lock);
		settings_send_once(s, data, len, (const struct sockaddr *)&to, tolen); // (it takes peer_lock: not under launch_lock)
	}
	InterlockedExchange(&launch_copies_run, 0);
	return 0;
}

static void settings_send(SOCKET s, const char *pkt, int n, const struct sockaddr *to, int tolen)
{
	settings_send_once(s, pkt, n, to, tolen);
	if (n <= 0 || n > (int)sizeof(launch_copy.data) || !to || tolen <= 0 || tolen > (int)sizeof(launch_copy.to))
		return;
	EnterCriticalSection(&launch_lock);
	launch_copy.s = s;
	launch_copy.len = n;
	launch_copy.tolen = tolen;
	memcpy(launch_copy.data, pkt, n);
	memcpy(&launch_copy.to, to, tolen);
	LeaveCriticalSection(&launch_lock);
	if (InterlockedCompareExchange(&launch_copies_run, 1, 0) == 0) {
		HANDLE t = CreateThread(NULL, 0, launch_copies_thread, NULL, 0, NULL);
		if (t)
			CloseHandle(t);
		else
			InterlockedExchange(&launch_copies_run, 0);
	}
}

static unsigned launch_id(const char *buf, int len)
{
	unsigned h = 2166136261u;
	for (int i = 0; i < len; i++)
		h = (h ^ (uint8_t)buf[i]) * 16777619u;
	return h ? h : 1;
}

#define LAUNCH_KEEP_MS 7000 // a coopLaunch whose settings do not come goes to the game after so long
static struct {
	struct sockaddr_storage from;
	int len;
	DWORD since;
	unsigned id;
	char data[512];
} launch_kept; // the partner's PC: the coopLaunch that waits for the host's settings (len 0: none)
static unsigned launch_passed, settings_id; // ... the last one the game got, and the one the settings came for

static void launch_kept_pass(void)
{
	hold_push((const struct sockaddr *)&launch_kept.from, sizeof(struct sockaddr_in), launch_kept.data, launch_kept.len);
	launch_passed = launch_kept.id;
	launch_kept.len = 0;
}

// The partner's PC: a packet of the host's for the game. 1: a coopLaunch, kept until his settings are there
static int launch_keep(const char *buf, int len, const struct sockaddr *from)
{
	if (len < 12 || len > (int)sizeof(launch_kept.data) || *(const unsigned int *)buf != 0xffffffffu || !from || from->sa_family != AF_INET ||
	    !contains_word(buf, len, "coopLaunch") || game_peek(RVA_PARTY_IS_HOST, 1))
		return 0;
	const unsigned id = launch_id(buf, len);
	int keep = 0;
	EnterCriticalSection(&launch_lock);
	if (id == launch_passed || id == settings_id) {
		launch_passed = id;
	} else {
		if (!launch_kept.len || launch_kept.id != id) {
			launch_kept.since = GetTickCount();
			log_printf("net: the host starts the mission and his settings have not come: they are waited for");
		}
		launch_kept.id = id;
		launch_kept.len = len;
		memcpy(launch_kept.data, buf, len);
		memset(&launch_kept.from, 0, sizeof(launch_kept.from));
		memcpy(&launch_kept.from, from, sizeof(struct sockaddr_in));
		keep = 1;
	}
	LeaveCriticalSection(&launch_lock);
	return keep;
}

// The partner's PC, every time his game looks for a packet: a coopLaunch is not kept for long
static void launch_keep_poll(void)
{
	if (!launch_kept.len || GetTickCount() - launch_kept.since < LAUNCH_KEEP_MS)
		return;
	EnterCriticalSection(&launch_lock);
	if (launch_kept.len && GetTickCount() - launch_kept.since < LAUNCH_KEEP_MS + 4000) {
		log_printf("net: the host's settings have not come in %d s: the mission starts without them", LAUNCH_KEEP_MS / 1000);
		launch_kept_pass();
	}
	launch_kept.len = 0; // (older: his game has left the lobby meanwhile)
	LeaveCriticalSection(&launch_lock);
}

// The partner's PC: the host's settings. They are set once for a launch, and a coopLaunch that waits for them goes to the game
static void settings_on_packet(const char *buf, int len)
{
	char text[512];
	const int n = len < (int)sizeof(text) - 1 ? len : (int)sizeof(text) - 1;
	memcpy(text, buf, n);
	text[n] = 0;
	const char *at = strstr(text, " launch=");
	const unsigned id = at ? (unsigned)strtoul(at + 8, NULL, 16) : 0;
	if (id && id == settings_id)
		return; // (a copy)
	progress_on_packet(buf, len);
	EnterCriticalSection(&launch_lock);
	settings_id = id;
	if (launch_kept.len && (!id || id == launch_kept.id)) {
		log_printf("net: the host's settings have come %u ms after his start: the mission starts", (unsigned)(GetTickCount() - launch_kept.since));
		settings_id = launch_kept.id;
		launch_kept_pass();
	}
	LeaveCriticalSection(&launch_lock);
}

static int WINAPI my_sendto(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int tolen)
{
	if (len > 4 && *(const unsigned int *)buf == 0xffffffffu)
		game_socket = s;
	if (len > 4 && *(const unsigned int *)buf == 0xffffffffu && !game_peek(RVA_PARTY_IS_HOST, 1) &&
	    contains(buf, len, "coopConnect")) {
		remember_peer(s, to);
		// the host lets the connect through only when this note says the same mod (access.c, modver.c); before each connect, the game's resends included
		char note[128];
		const int n = modver_packet(note, sizeof(note));
		if (n > 0) {
			static volatile LONG said;
			if (!InterlockedExchange(&said, 1))
				log_printf("net: this mod's version goes to the host before each connect: %s %s", modver_version(), modver_content());
			send_to(s, note, n, flags, to, tolen);
		}
	}
	// The host's partner is the one its game accepts (audit 2026-11-18, NET-A: a later connect let through by access.c, a Steam friend pressing Join during a
	// mission or one forged packet in open mode, made its sender the partner, and the real partner's commands were then dropped as a stranger's).
	if (len > 4 && *(const unsigned int *)buf == 0xffffffffu && game_peek(RVA_PARTY_IS_HOST, 1) && contains_word(buf, len, "coopAccept"))
		remember_peer(s, to);
	// The party resends coopLaunch until the client acks it; the start packet goes along each time.
	if (len > 4 && *(const unsigned int *)buf == 0xffffffffu && game_peek(RVA_PARTY_IS_HOST, 1) &&
	    contains(buf, len, "coopLaunch")) {
		char pkt[512];
		int n = progress_launch_packet(pkt, sizeof(pkt));
		if (n > 0 && n < (int)sizeof(pkt) - 20)
			n += snprintf(pkt + n, sizeof(pkt) - n, " launch=%08x", launch_id(buf, len));
		log_packet("send", to, pkt, n);
		settings_send(s, pkt, n, to, tolen); // (the session's token is put on each copy as it goes)
	}
	if (netwatch_send_paused() && to && to->sa_family == AF_INET && from_partner(to))
		return len; // QA (mw2coop_netpause): as if sent
	note_coopdis(1, buf, len);
	// rejoin.c: the partner's game says goodbye to its host after a break ("R" <sequence, 2 bytes> "coopDis" ..., resent every 300 ms until the host answers
	// "RA <sequence>"). A host whose game crashed never answers: the goodbye went on about 2.5 minutes, and no join of the partner's got through meanwhile (QA
	// 2026-11-23: the host's game killed and started again, the partner back only at his 21st attempt). Once the break is known here, the mod answers it in
	// the host's place; a host that is still there answers too, and the second answer is one the game has no use for.
	// The same the other way round: a partner whose game came back within seconds (natguard.c restarts it by itself) did not know the host's goodbye to the game before it,
	// the host went on sending it, and it ended the partner's new join (QA 2026-12-24: he was in the lobby for a second).
	if (len > 8 && to && to->sa_family == AF_INET && *(const unsigned int *)buf == 0xffffffffu && buf[4] == 'R' && !memcmp(buf + 7, "coopDis", 8) &&
	    (rejoin_state() == REJOIN_CLIENT_JOIN || rejoin_state() == REJOIN_HOST_WAIT) && from_partner(to)) {
		char ack[24];
		const unsigned seq = (unsigned)(uint8_t)buf[5] << 8 | (uint8_t)buf[6];
		const int n = snprintf(ack, sizeof(ack), "\xff\xff\xff\xffRA %u", seq) + 1; // (with its 0, as the game sends it)
		hold_push(to, tolen < (int)sizeof(struct sockaddr_storage) ? tolen : (int)sizeof(struct sockaddr_storage), ack, n);
		static volatile LONG told;
		if (!InterlockedExchange(&told, 1))
			log_printf("net: this game's goodbye after the break is answered in the other player's place (RA %u)", seq);
	}
	log_packet("send", to, buf, len);
	hs_sent(buf, len, to);
	// saves.c: the host's word about a failed mission (load the checkpoint, or restart the level) rides at the end of the restart command it belongs to
	if (len > 8 && len <= 1400 && to && to->sa_family == AF_INET && *(const unsigned int *)buf == 0xffffffffu && buf[4] == 'R' && game_peek(RVA_PARTY_IS_HOST, 1) &&
	    contains_word(buf, len, "coopRestart") && from_partner(to) && tok_partner_said()) { // (a partner whose mod says the token's hello takes the word off again)
		const char word = saves_restart_word();
		if (word) {
			char pkt[1400 + RESTART_TAIL];
			memcpy(pkt, buf, len);
			memcpy(pkt + len, restart_mark, RESTART_TAIL - 1);
			pkt[len + RESTART_TAIL - 1] = word;
			return send_to(s, pkt, len + RESTART_TAIL, flags, to, tolen) == len + RESTART_TAIL ? len : SOCKET_ERROR;
		}
	}
	return send_to(s, buf, len, flags, to, tolen);
}


// While a briefing waits (menus.c) the engine's server frame does not read its socket, so a partner's "my briefing is over" would stay in the socket until the wait is over. A thread reads
// the socket meanwhile (recv_filtered: our packets are acted on there) and keeps what is the game's in a queue, which the game's own reads empty first: nothing is lost. Packets of the
// connection (not out of band) are kept only the last 64: the netchan resends what matters.
typedef struct {
	int len, fromlen;
	struct sockaddr_storage from;
	char data[1500];
} held_packet_t;
#define HOLD_Q 128
static held_packet_t hold_q[HOLD_Q];
static int hold_head, hold_count;
static CRITICAL_SECTION hold_lock;

static int recv_filtered(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *fromlen);

// Diagnostics of a briefing hold (the iw4x overflow hunt, 2026-11-24): the partner's game packets (not out of band) kept and dropped while the briefing waits, this
// PC's game packets to the partner meanwhile, and the sizes of the game packets read from and sent to the partner in the 2 s after the hold.
static struct {
	LONG kept, dropped, kept_bytes, kept_max, sent, sent_bytes, sent_max;
	DWORD released;
	char read_after[400], sent_after[400];
} hs;
static CRITICAL_SECTION hs_lock;

static void hs_add(char *list, int len)
{
	size_t n = strlen(list);
	if (n < 380)
		snprintf(list + n, 400 - n, "%s%d", n ? " " : "", len);
}

static void hs_sent(const char *buf, int len, const struct sockaddr *to)
{
	if (len < 4 || *(const unsigned int *)buf == 0xffffffffu || !from_partner(to))
		return;
	EnterCriticalSection(&hs_lock);
	if (menus_briefing_holds() || netwatch_recv_paused()) { // (and QA mw2coop_netqa_recvpause, counted the same way)
		hs.sent++;
		hs.sent_bytes += len;
		if (len > hs.sent_max)
			hs.sent_max = len;
	} else if (hs.released && GetTickCount() - hs.released < 2000)
		hs_add(hs.sent_after, len);
	LeaveCriticalSection(&hs_lock);
}

static void hs_read(const char *buf, int len, const struct sockaddr *from)
{
	if (len < 4 || *(const unsigned int *)buf == 0xffffffffu || !from_partner(from))
		return;
	EnterCriticalSection(&hs_lock);
	if (hs.released && GetTickCount() - hs.released < 2000)
		hs_add(hs.read_after, len);
	LeaveCriticalSection(&hs_lock);
}

// QA: this PC's reliable command ring (the client's commands to its server, resent in every packet until the server has run them): how many wait and the newest texts
static void hs_ring_log(DWORD now)
{
	static DWORD last;
	static int last_pending = -1;
	uint8_t *const base = (uint8_t *)GetModuleHandleA(NULL); // (the game image, as menus.c takes it)
	if (now - last < 1000 || !base)
		return;
	last = now;
#ifdef _WIN64
	const uint8_t *ring = base + XR(0x545844); // (seq, acknowledged, 128 texts of 0x40 bytes)
#else
	const uint8_t *ring = base + XR(0x48c330) + 4;
#endif
	const int seq = *(volatile const int *)ring, ack = *(volatile const int *)(ring + 4), pending = seq - ack;
	if (pending == last_pending || (pending < 4 && last_pending < 4)) {
		last_pending = pending;
		return;
	}
	last_pending = pending;
	char t[3][48] = {"", "", ""};
	for (int i = 0; i < 3 && i < pending; i++) {
		const char *s = (const char *)ring + 8 + ((seq - i) & 127) * 0x40;
		int k = 0;
		for (; k < 47 && s[k]; k++)
			t[i][k] = s[k] >= 0x20 && s[k] < 0x7f ? s[k] : '?';
		t[i][k] = 0;
	}
	log_printf("net: reliable commands waiting for the server: %d (sequence %d), newest '%s' '%s' '%s'", pending, seq, t[0], t[1], t[2]);
}

static void hs_tick(int holding)
{
	static int was;
	DWORD now = GetTickCount();
	hs_ring_log(now);
	EnterCriticalSection(&hs_lock);
	if (was && !holding) {
		log_printf("net: briefing hold over: partner's game packets kept %ld (%ld bytes, largest %ld), dropped %ld; this PC's game packets to the partner %ld (%ld bytes, largest %ld)",
			   hs.kept, hs.kept_bytes, hs.kept_max, hs.dropped, hs.sent, hs.sent_bytes, hs.sent_max);
		hs.released = now ? now : 1;
		hs.read_after[0] = hs.sent_after[0] = 0;
	}
	if (holding && !was)
		hs.kept = hs.dropped = hs.kept_bytes = hs.kept_max = hs.sent = hs.sent_bytes = hs.sent_max = 0;
	if (hs.released && now - hs.released >= 2000) {
		log_printf("net: game packets from the partner read in the 2 s after the hold: %s", hs.read_after[0] ? hs.read_after : "none");
		log_printf("net: game packets to the partner sent in the 2 s after the hold: %s", hs.sent_after[0] ? hs.sent_after : "none");
		hs.released = 0;
	}
	was = holding;
	LeaveCriticalSection(&hs_lock);
}

// a packet the game reads next as if it had come from <from> (my_sendto's answer in the host's place)
static void hold_push(const struct sockaddr *from, int fromlen, const char *data, int len)
{
	if (len <= 0 || len > 1500 || fromlen <= 0)
		return;
	EnterCriticalSection(&hold_lock);
	if (hold_count == HOLD_Q) {
		hold_head = (hold_head + 1) % HOLD_Q;
		hold_count--;
	}
	held_packet_t *h = &hold_q[(hold_head + hold_count) % HOLD_Q];
	h->len = len;
	h->fromlen = fromlen;
	memcpy(&h->from, from, fromlen);
	memcpy(h->data, data, len);
	hold_count++;
	LeaveCriticalSection(&hold_lock);
}

// The host, back in its lobby after a break: the partner's place there is held for his game of before until it has been silent for the lobby's 10 s or so, and the game answers a new
// connect from his address meanwhile only with the packet's receipt. A partner who came back sooner sat in the lobby until that time was over, was dropped, and got in at his next
// try 8 s after the first (QA 2026-12-24). So the game reads what a client that leaves a lobby sends by itself ("disLobby"), from his address: the place is free at once.
void net_partner_left_lobby(void)
{
	static const char bye[] = "\xff\xff\xff\xff" "disLobby"; // (with its 0)
	struct sockaddr_in to;
	EnterCriticalSection(&peer_lock);
	const int known = peer_socket != INVALID_SOCKET;
	to = peer;
	LeaveCriticalSection(&peer_lock);
	if (known)
		hold_push((const struct sockaddr *)&to, sizeof(to), bye, sizeof(bye));
}

// The game's UDP socket, learnt from its own polling: the game reads its socket every frame (NET_GetPacket), with or without a packet waiting. Until then
// game_socket was only learnt from a 0xffffffff packet sent or received, and a PC that had neither (the 32-bit game in its menus: no Steam traffic before a join)
// sent nothing when its Join button searched the networks (net_broadcast_mod returned 0; issue 30's check, 2026-11-26).
static void learn_polled_socket(SOCKET s)
{
	struct sockaddr_in own;
	int own_len = sizeof(own), type = 0, type_len = sizeof(type);
	if (getsockname(s, (struct sockaddr *)&own, &own_len) == 0 && own.sin_family == AF_INET &&
	    getsockopt(s, SOL_SOCKET, SO_TYPE, (char *)&type, &type_len) == 0 && type == SOCK_DGRAM &&
	    InterlockedCompareExchangePointer((PVOID volatile *)&game_socket, (PVOID)s, (PVOID)INVALID_SOCKET) == (PVOID)INVALID_SOCKET)
		log_printf("net: the game's socket (port %u) learnt from its polling", (unsigned)ntohs(own.sin_port));
}

// The co-op connection's fragment buffers. The host sends the client every game frame the client has not acknowledged yet, up to 20, in one message (rva
// 0x22f400; up to 0x4000 bytes, Netchan_Transmit 0x203200); a message longer than a packet comes in fragments that the client's channel puts together in its
// fragment buffer. The engine gives that buffer 0x1000 bytes (Netchan_Setup 0x203190, called by coopAccept 0x22d460 with the static buffer 0x5421d8), and
// Netchan_Process (0x202ff0) drops a message that does not fit without a word. Owner's session 2026-11-26, Exodus: the client's briefing waited 2 s for the
// host's, the host's frames of those 2 s made a message of 4937 bytes (Arcadia's opening street, its vehicles and soldiers), and the client dropped it each time
// the host sent it again: no new frame came for 10 s and the engine ended the session (COOP_HOSTTIMEOUT, 0x22e7a0). Other levels' messages after a briefing
// stayed under 0x1000 (3940 bytes at most in that session's log). Each slot's channel gets a buffer of 0x4000, the most the host can send; the 32-bit game
// has the same channel (0x48f550 + slot * 0x263c, buffer at +0x2c, size +0x30; Netchan_Process 0x4a76c0). Netchan_Setup puts the small buffer back at each
// connection: this runs before every packet the game reads (only the game's main thread reads the game's socket, and only that thread processes the channels).
#ifdef _WIN64
#define COOP_CHAN_REF 0x540ba0u // netchan_t of member slot 0 (the host)
#define COOP_CHAN_OFS 0
#define COOP_CHAN_STRIDE 0x2650
#define CHAN_FRAG_LEN 0x28  // int fragmentLength (bytes put together so far)
#define CHAN_FRAG_BUF 0x30  // byte *fragmentBuffer
#define CHAN_FRAG_SIZE 0x38 // int fragmentBufferSize
#else
#define COOP_CHAN_REF 0x48f560u // the type field of slot 0's address, 0x10 into its netchan_t (the address the iw4x-sp table knows)
#define COOP_CHAN_OFS (-0x10)
#define COOP_CHAN_STRIDE 0x263c
#define CHAN_FRAG_LEN 0x28
#define CHAN_FRAG_BUF 0x2c
#define CHAN_FRAG_SIZE 0x30
#endif
#define COOP_FRAG_SMALL 0x1000
#define COOP_FRAG_BIG 0x4000

static void coop_fragment_buffers(void)
{
	static uint8_t big[2][COOP_FRAG_BIG];
	static int usable = -1;
	if (usable < 0) // (QA: MW2COOP_NOFRAGBUF leaves the game's buffers, to see the failure)
		usable = addr_resolved(COOP_CHAN_REF) && !GetEnvironmentVariableA("MW2COOP_NOFRAGBUF", NULL, 0);
	if (!usable)
		return;
	uint8_t *const img = (uint8_t *)GetModuleHandleA(NULL);
	for (int i = 0; i < 2; i++) {
		uint8_t *const chan = img + XR(COOP_CHAN_REF) + COOP_CHAN_OFS + i * COOP_CHAN_STRIDE;
		int *const size = (int *)(chan + CHAN_FRAG_SIZE);
		uint8_t **const buf = (uint8_t **)(chan + CHAN_FRAG_BUF);
		if (*size != COOP_FRAG_SMALL || !*buf || *buf == big[i])
			continue;
		const int have = *(int *)(chan + CHAN_FRAG_LEN);
		if (have > 0 && have <= COOP_FRAG_SMALL)
			memcpy(big[i], *buf, (size_t)have); // (a message half put together goes on in the new buffer)
		*buf = big[i];
		*size = COOP_FRAG_BIG;
		static volatile LONG told[2];
		if (InterlockedIncrement(&told[i]) <= 3)
			log_printf("net: the co-op channel of slot %d puts messages together in 0x%x bytes (the game's 0x%x)", i, COOP_FRAG_BIG, COOP_FRAG_SMALL);
	}
}

// The last fragment of a message from the partner (netchan header: long sequence with bit 31 for a fragment, long start, short length; a fragment shorter than
// 1300 bytes ends the message): a message longer than the game's own fragment buffer is logged (the first few), the case coop_fragment_buffers is for.
static void note_long_message(const char *buf, int len, const struct sockaddr *from)
{
	if (len < 10 || *(const unsigned *)buf == 0xffffffffu || !(*(const unsigned *)buf & 0x80000000u) || !from_partner(from))
		return;
	const int start = *(const int *)(buf + 4), flen = *(const uint16_t *)(buf + 8);
	static volatile LONG logged;
	if (flen < 1300 && start + flen > COOP_FRAG_SMALL && InterlockedIncrement(&logged) <= 8)
		log_printf("net: a message of %d bytes from the partner in %d fragments (more than the game's 0x%x)", start + flen, start / 1300 + 1, COOP_FRAG_SMALL);
}

static int WINAPI my_recvfrom(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *fromlen)
{
	hang_frame(); // (the game asks its socket in every turn of its main loop)
	if (game_socket == INVALID_SOCKET)
		learn_polled_socket(s);
	if (s == game_socket)
		coop_fragment_buffers();
	launch_keep_poll();
	if (hold_count && !(flags & MSG_PEEK)) {
		EnterCriticalSection(&hold_lock);
		if (hold_count) {
			held_packet_t *h = &hold_q[hold_head];
			int n = h->len < len ? h->len : len;
			memcpy(buf, h->data, n);
			if (from && fromlen && *fromlen >= h->fromlen) {
				memcpy(from, &h->from, h->fromlen);
				*fromlen = h->fromlen;
			}
			hold_head = (hold_head + 1) % HOLD_Q;
			hold_count--;
			LeaveCriticalSection(&hold_lock);
			hs_read(buf, n, from);
			note_long_message(buf, n, from);
			return n;
		}
		LeaveCriticalSection(&hold_lock);
	}
	int r = recv_filtered(s, buf, len, flags, from, fromlen);
	while (r >= 4 && !(flags & MSG_PEEK) && *(const unsigned *)buf != 0xffffffffu && netwatch_recv_paused() && from_partner(from)) {
		r = recv_filtered(s, buf, len, flags, from, fromlen); // (QA mw2coop_netqa_recvpause: the partner's game packets are dropped)
		if (r <= 0)
			return r;
	}
	if (r > 0 && !(flags & MSG_PEEK)) {
		hs_read(buf, r, from);
		note_long_message(buf, r, from);
	}
	return r;
}

static DWORD WINAPI hold_drain_thread(LPVOID unused)
{
	(void)unused;
	for (;;) {
		Sleep(5);
		const int holding = menus_briefing_holds();
		hs_tick(holding || netwatch_recv_paused());
		if (!holding)
			continue;
		EnterCriticalSection(&peer_lock);
		SOCKET s = peer_socket;
		LeaveCriticalSection(&peer_lock);
		if (s == INVALID_SOCKET)
			continue;
		for (int i = 0; i < 64; i++) {
			char buf[1500];
			struct sockaddr_storage from;
			int fl = sizeof(from);
			int r = recv_filtered(s, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
			if (r <= 0)
				break;
			EnterCriticalSection(&hold_lock);
			int oob = r >= 4 && *(const unsigned int *)buf == 0xffffffffu;
			if (hold_count == HOLD_Q || (!oob && hold_count >= 64)) { // drop the oldest
				hold_head = (hold_head + 1) % HOLD_Q;
				hold_count--;
				if (!oob)
					InterlockedIncrement(&hs.dropped);
			}
			if (!oob) {
				InterlockedIncrement(&hs.kept);
				InterlockedExchangeAdd(&hs.kept_bytes, r);
				if (r > hs.kept_max)
					hs.kept_max = r;
			}
			held_packet_t *h = &hold_q[(hold_head + hold_count) % HOLD_Q];
			h->len = r;
			h->fromlen = fl;
			memcpy(&h->from, &from, fl);
			memcpy(h->data, buf, r);
			hold_count++;
			LeaveCriticalSection(&hold_lock);
		}
	}
	return 0;
}

// --- the link's figures, on both PCs (2026-12-22; CoD4 Enhanced sends its status line to the other PC, so that one player's report holds both sides) ---
// "mw2coop_lnk ping <ms>" every 5 s while a partner is there, answered at once with "mw2coop_lnk pong <ms>": the round trip as the two games see it (each reads
// its socket once a frame, so a frame of each PC is in it). "mw2coop_lnk stat <text>": the partner's lockstep line (lockstep.c), written into this PC's log.
static volatile LONG rtt_last = -1, rtt_most = -1, rtt_count;
static DWORD link_ping_at;
static void link_tick(void)
{
	const DWORD now = GetTickCount();
	if (now - link_ping_at < 5000 || !tok_partner_said()) // (an older mod does not know the packet)
		return;
	link_ping_at = now;
	char text[48];
	snprintf(text, sizeof(text), "mw2coop_lnk ping %lu", (unsigned long)now);
	net_send_mod(text);
}
static int link_on_packet(const char *buf, int len)
{
	static const char tag[] = "\xff\xff\xff\xffmw2coop_lnk ";
	if (len <= (int)sizeof(tag) - 1 || memcmp(buf, tag, sizeof(tag) - 1) != 0)
		return 0;
	char t[250] = "";
	const int k = len - (int)(sizeof(tag) - 1);
	memcpy(t, buf + sizeof(tag) - 1, k < 249 ? k : 249);
	if (!strncmp(t, "ping ", 5)) {
		char text[48];
		snprintf(text, sizeof(text), "mw2coop_lnk pong %lu", strtoul(t + 5, NULL, 10));
		net_send_mod(text);
	} else if (!strncmp(t, "pong ", 5)) {
		const DWORD ms = GetTickCount() - (DWORD)strtoul(t + 5, NULL, 10);
		if (ms < 20000) {
			InterlockedExchange(&rtt_last, (LONG)ms);
			if ((LONG)ms > rtt_most)
				InterlockedExchange(&rtt_most, (LONG)ms);
			InterlockedIncrement(&rtt_count);
		}
	} else if (!strncmp(t, "stat ", 5)) {
		for (char *p = t + 5; *p; p++) // (text of the partner's: letters, digits and the line's own signs only)
			if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7e)
				*p = '?';
		log_printf("lockstep: the partner's PC says: %s", t + 5);
	}
	return 1;
}
// lockstep.c: the round trip of the last 5 s and the longest since the last call (-1: not measured), and this PC's line for the partner's log
void net_link_rtt(int *last, int *most)
{
	*last = (int)rtt_last;
	*most = (int)InterlockedExchange(&rtt_most, -1);
}
void net_link_stat(const char *line)
{
	if (!tok_partner_said())
		return;
	char text[250];
	snprintf(text, sizeof(text), "mw2coop_lnk stat %s", line);
	net_send_mod(text);
}

// QA (MW2COOP_QA_UNREACHABLE=1): this copy is a PC whose router lets nothing in: a packet from another address straight to its socket is dropped
// (127.0.0.1 and what comes through Steam pass; the known issue "joining over the internet", steamnet.c's fallback)
static int qa_unreachable_drop(const struct sockaddr *from)
{
	static int on = -1;
	if (on < 0)
		on = env_int("MW2COOP_QA_UNREACHABLE") > 0;
	if (!on || !from || from->sa_family != AF_INET)
		return 0;
	const uint8_t *ip = (const uint8_t *)&((const struct sockaddr_in *)from)->sin_addr;
	if (ip[0] == 127)
		return 0;
	static volatile LONG dropped;
	const LONG n = InterlockedIncrement(&dropped);
	if (n == 1 || n % 500 == 0)
		log_printf("net: QA unreachable: %ld packets from other addresses dropped (the last from %u.%u.%u.%u)", n, ip[0], ip[1], ip[2], ip[3]);
	return 1;
}

static int recv_filtered(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *fromlen)
{
	const SOCKET steam = steam_socket != INVALID_SOCKET ? steam_socket : game_socket;
	int r = s == steam && s != INVALID_SOCKET ? steamnet_receive(buf, len, from, fromlen) : 0; // (on that socket only: steam_socket)
	if (r <= 0) {
		const int cap = fromlen ? *fromlen : 0;
		for (;;) {
			if (fromlen)
				*fromlen = cap;
			r = real_recvfrom(s, buf, len, flags, from, fromlen);
			if (r <= 0 || !qa_unreachable_drop(from))
				break;
		}
		if (r > 0)
			steamnet_note_received(from);
	}
	if (relay_on) {
		relay_note_socket(s); // (the game polls its sockets every frame: they register at the relay before anything is sent or received)
		if (r > 0 && (r = relay_receive(buf, r, from, fromlen)) == 0) {
			WSASetLastError(WSAEWOULDBLOCK); // (the relay's own answer: nothing for the game)
			return SOCKET_ERROR;
		}
	}
	{ // rejoin.c: after a break the host that waits and the partner who looks for it send each other this, so that their routers let the other's packets in; the partner joins once he hears it
		static const char hello[] = "\xff\xff\xff\xffmw2coop_rejoin_hello";
		if (r >= (int)sizeof(hello) - 1 && memcmp(buf, hello, sizeof(hello) - 1) == 0) {
			rejoin_note_hello(); // (the partner joins only once he hears the host: a join that waits in the game's queue for a host that is gone spoils the next ones on the 32-bit game)
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}
	}
	// saves.c: the host's word at the end of its restart command, taken off before the guard and the game read the packet
	int restart_word = 0;
	if (r > 8 + RESTART_TAIL && *(const unsigned int *)buf == 0xffffffffu && buf[4] == 'R' && (buf[r - 1] == 'L' || buf[r - 1] == 'R') &&
	    !memcmp(buf + r - RESTART_TAIL, restart_mark, RESTART_TAIL - 1) && contains_word(buf, r - RESTART_TAIL, "coopRestart")) {
		restart_word = buf[r - 1];
		r -= RESTART_TAIL;
	}
	if (r > 0 && settings_netguard()) {
		// packets no co-op session sends and the game would act on (netguard.c): the game never sees them
		EnterCriticalSection(&peer_lock);
		int known = peer_socket != INVALID_SOCKET;
		LeaveCriticalSection(&peer_lock);
		const char *why = netguard_check(buf, r, known, from_partner(from));
		if (why) {
			static volatile LONG dropped;
			if (InterlockedIncrement(&dropped) <= 20)
				log_packet("dropped", from, buf, r);
			if (dropped <= 20)
				log_printf("net: guard dropped a packet: %s", why);
			WSASetLastError(WSAEWOULDBLOCK);
			return SOCKET_ERROR;
		}
	}
	if (restart_word && from_partner(from) && !game_peek(RVA_PARTY_IS_HOST, 1)) // (the guard let the command through: it is the partner's)
		saves_host_word((char)restart_word);
	tok_tick();
	link_tick();
	if (r > 0 && tok_on_hello(buf, r, from)) {
		WSASetLastError(WSAEWOULDBLOCK);
		return SOCKET_ERROR;
	}
	if (r > 0) {
		if (from && from_partner(from)) {
			InterlockedExchangeAdd(&tr_down_bytes, r);
			InterlockedIncrement(&tr_down_packets);
		}
		log_packet("recv", from, buf, r);
		if (from && from->sa_family == AF_INET)
			menus_join_packet((const uint8_t *)&((const struct sockaddr_in *)from)->sin_addr);
		{ // the session's token: a session packet from the partner's IP that does not end with it is nobody's (the token is taken off for the handlers)
			static const char mod[] = "\xff\xff\xff\xffmw2coop_", chat[] = "\xff\xff\xff\xffmw2coop_t", voice[] = "\xff\xff\xff\xffmw2coop_v";
			if (r > (int)sizeof(mod) - 1 && memcmp(buf, mod, sizeof(mod) - 1) == 0 && from_partner(from)) {
				const int tok = tok_take(buf, &r);
				if (!tok_trusted(tok) && (is_session_packet(buf, r) || (r > (int)sizeof(chat) - 1 && memcmp(buf, chat, sizeof(chat) - 1) == 0) ||
							  (r > (int)sizeof(voice) - 1 && memcmp(buf, voice, sizeof(voice) - 1) == 0))) {
					static volatile LONG other; // (the first five of each kind are logged, then every 200th)
					const LONG n = InterlockedIncrement(&tok_ignored), k = tok < 0 ? InterlockedIncrement(&other) : n - other;
					if (k <= 5 || n % 200 == 0) {
						char kind[16] = "";
						for (int i = 0; i < 15 && (int)sizeof(mod) - 1 + i < r; i++) {
							const char c = buf[sizeof(mod) - 1 + i];
							if (!((c >= 'a' && c <= 'z') || c == '_'))
								break;
							kind[i] = c;
						}
						log_printf("net: a packet of the mod's (%s) from the partner's address %s was ignored (%ld so far)", kind,
							   tok < 0 ? "with another session's token" : "without this session's token", n);
					}
					WSASetLastError(WSAEWOULDBLOCK);
					return SOCKET_ERROR;
				}
			}
		}
		if (from_partner(from)) {
			static const char chat[] = "\xff\xff\xff\xffmw2coop_t";
			if (r > (int)sizeof(chat) - 1 && memcmp(buf, chat, sizeof(chat) - 1) == 0) { // (chat.c: a chat line)
				chat_on_packet(buf, r);
				WSASetLastError(WSAEWOULDBLOCK);
				return SOCKET_ERROR;
			}
			static const char voice[] = "\xff\xff\xff\xffmw2coop_v";
			if (r > (int)sizeof(voice) - 1 && memcmp(buf, voice, sizeof(voice) - 1) == 0) { // (voice.c: his voice comes from a thread of its own, so it is not a sign of his game's life)
				voice_on_packet(buf, r);
				WSASetLastError(WSAEWOULDBLOCK);
				return SOCKET_ERROR;
			}
			netwatch_partner_packet(); // any packet of his: the lockstep frames, his usercmds, the mod's own
			note_coopdis(0, buf, r);
			if (!(flags & MSG_PEEK) && launch_keep(buf, r, from)) {
				WSASetLastError(WSAEWOULDBLOCK);
				return SOCKET_ERROR;
			}
		}
		// The partner is learnt from his connect only once access.c has let it through (night audit 2026-11-17, NET-1: any packet with the text "coopConnect" anywhere, a
		// refused connect included, made its sender the partner, and the real partner's start / ready packets were then ignored as a stranger's).
		const int connect = game_peek(RVA_PARTY_IS_HOST, 1) && is_coop_connect(buf, r);
		char reply[128];
		int reply_len = 0, lobby = 0;
		if (r > 4 && *(const unsigned int *)buf == 0xffffffffu && from && from->sa_family == AF_INET) {
			const struct sockaddr_in *in = (const struct sockaddr_in *)from;
			game_socket = s;
			lobby = access_on_packet(buf, r, (const uint8_t *)&in->sin_addr, ntohs(in->sin_port), reply,
						 sizeof(reply), &reply_len) ||
				menus_on_lobby_packet(buf, r, (const uint8_t *)&in->sin_addr, ntohs(in->sin_port), reply,
						      sizeof(reply), &reply_len);
			if (reply_len > 0 && reply_len < (int)sizeof(reply))
				send_to(s, reply, reply_len, 0, from, sizeof(struct sockaddr_in));
		}
		// (a refused connect is answered by access.c and consumed: lobby != 0). Once a partner is known, only the host's own coopAccept changes it (my_sendto).
		if (connect && !lobby) {
			EnterCriticalSection(&peer_lock);
			const int known = peer_socket != INVALID_SOCKET;
			LeaveCriticalSection(&peer_lock);
			if (!known)
				remember_peer(s, from);
		}
		int ours = lobby;
		if (!ours && is_session_packet(buf, r)) {
			// consumed either way: the game has nothing to do with it
			if (from_partner(from)) {
				if (r >= (int)sizeof(desync_prefix) - 1 && memcmp(buf, desync_prefix, sizeof(desync_prefix) - 1) == 0) {
					char t[40] = "", *e = NULL, *g = NULL; // "<level time> <server id> <frames that agreed before>" (an older build: the time, or the first two)
					const int k = r - (int)(sizeof(desync_prefix) - 1);
					memcpy(t, buf + sizeof(desync_prefix) - 1, k < 39 ? k : 39);
					const long time = strtol(t, &e, 10);
					const int sid = e ? (int)strtol(e, &g, 10) : 0;
					netwatch_on_desync_packet((int)time, sid, g && *g == ' ' ? atoi(g) : -1);
				} else if (r >= (int)sizeof(nw_prefix) - 1 && memcmp(buf, nw_prefix, sizeof(nw_prefix) - 1) == 0) {
					char t[160] = "";
					const int k = r - (int)(sizeof(nw_prefix) - 1);
					memcpy(t, buf + sizeof(nw_prefix) - 1, k < 159 ? k : 159);
					netwatch_on_packet(t);
				} else if (r >= (int)sizeof(nick_prefix) - 1 && memcmp(buf, nick_prefix, sizeof(nick_prefix) - 1) == 0) {
					char t[64] = "";
					const int k = r - (int)(sizeof(nick_prefix) - 1);
					memcpy(t, buf + sizeof(nick_prefix) - 1, k < 63 ? k : 63);
					nick_on_packet(t);
				} else if (r >= (int)sizeof(start_prefix) - 1 && memcmp(buf, start_prefix, sizeof(start_prefix) - 1) == 0) {
					settings_on_packet(buf, r);
				} else if (!link_on_packet(buf, r) && !saveshare_on_packet(buf, r) && !netwatch_on_ents_packet(buf, r) && !report_on_packet(buf, r) &&
					   !saves_on_packet(buf, r))
					menus_on_packet(buf, r);
			} else if (InterlockedIncrement(&ignored_packets) <= 5)
				log_printf("net: a start or ready packet from an address that is not the partner's was ignored");
			ours = 1;
		}
		if (ours) {
			WSASetLastError(WSAEWOULDBLOCK); // ours: the game sees "no packet this time"
			return SOCKET_ERROR;
		}
	}
	return r;
}

// the game's imports are patched in its own image: 64- or 32-bit PE
#ifdef _WIN64
typedef IMAGE_NT_HEADERS64 NT_HEADERS;
typedef IMAGE_THUNK_DATA64 THUNK_DATA;
#define SNAP_BY_ORDINAL IMAGE_SNAP_BY_ORDINAL64
#define ORDINAL_OF IMAGE_ORDINAL64
#else
typedef IMAGE_NT_HEADERS32 NT_HEADERS;
typedef IMAGE_THUNK_DATA32 THUNK_DATA;
#define SNAP_BY_ORDINAL IMAGE_SNAP_BY_ORDINAL32
#define ORDINAL_OF IMAGE_ORDINAL32
#endif

int net_partner_known(void)
{
	EnterCriticalSection(&peer_lock);
	const int known = peer_socket != INVALID_SOCKET;
	LeaveCriticalSection(&peer_lock);
	return known;
}

int net_partner_address(uint8_t ip[4], uint16_t *port)
{
	EnterCriticalSection(&peer_lock);
	const int known = peer_socket != INVALID_SOCKET;
	if (known) {
		memcpy(ip, &peer.sin_addr, 4);
		*port = ntohs(peer.sin_port);
	}
	LeaveCriticalSection(&peer_lock);
	return known;
}

void net_install(void)
{
	InitializeCriticalSection(&peer_lock);
	InitializeCriticalSection(&hold_lock);
	InitializeCriticalSection(&launch_lock);
	InitializeCriticalSection(&hs_lock);
	modver_start(); // (the content's fingerprint is read once, here on a thread of its own, before any join)
	CreateThread(NULL, 0, hold_drain_thread, NULL, 0, NULL);
	lag_install(); // (QA: MW2COOP_QALAG and the others; nothing when unset)
	relay_install(); // (QA: MW2COOP_QARELAY; nothing when unset)
	BYTE *base = (BYTE *)GetModuleHandleA(NULL);
	NT_HEADERS *nt = (NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
	IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++) {
		if (lstrcmpiA((const char *)(base + d->Name), "WSOCK32.dll") != 0)
			continue;
		THUNK_DATA *names = (THUNK_DATA *)(base + d->OriginalFirstThunk);
		THUNK_DATA *iat = (THUNK_DATA *)(base + d->FirstThunk);
		for (; names->u1.Ordinal; names++, iat++) {
			if (!SNAP_BY_ORDINAL(names->u1.Ordinal))
				continue;
			WORD ord = (WORD)ORDINAL_OF(names->u1.Ordinal);
			void *wrapper = NULL;
			if (ord == 20) {
				real_sendto = (sendto_t)iat->u1.Function;
				wrapper = (void *)my_sendto;
			} else if (ord == 17) {
				real_recvfrom = (recvfrom_t)iat->u1.Function;
				wrapper = (void *)my_recvfrom;
			}
			if (!wrapper)
				continue;
			DWORD old;
			VirtualProtect(&iat->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
			iat->u1.Function = (ULONG_PTR)wrapper;
			VirtualProtect(&iat->u1.Function, sizeof(void *), old, &old);
			log_printf("net: hooked WSOCK32 #%u", ord);
		}
	}
}
