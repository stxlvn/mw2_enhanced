// A checkpoint sent to a partner who lacks it (2026-12-23; carried over from CoD4 Enhanced's CoopSaveShare).
//
// A save with a checkpoint goes on from that checkpoint on both PCs, so the partner must hold the same one (menus.c start_launch): until now only the
// player it was made with could continue it, and anyone else was offered a new game. Now the partner's lobby asks him whether to get the host's copy:
//
//   host    -> partner  mw2coop_svoffer <key> <tag> <build>      with each ready packet while the partner's copy is another one (or none)
//   partner -> host     mw2coop_svask <key> <tag>                after the player's Yes, every 500 ms until answered (16 tries)
//   host    -> partner  mw2coop_svinfo <key> <tag> <id> <size> <sha-256>   or   mw2coop_svno <key> <tag>
//   partner -> host     mw2coop_svreq <id> <piece> <piece> ...   up to 40 pieces on their way at a time, asked for when half of them have come
//   host    -> partner  mw2coop_svdat <id 4 bytes> <piece 2 bytes> <up to 1000 bytes>
//   partner -> host     mw2coop_svdone <id> <ok|bad>
//
// What is sent: 4 bytes of length, the checkpoint file (players\save\mw2coop_<key>.svg) and the lines the mod keeps with it (saves.c keep_dvars).
// It is taken only: in a campaign lobby, from the partner of this session (net.c: his address and this session's token), for the playthrough the host's
// lobby names, after this PC's player said Yes, from the same build of the mod (a checkpoint loads only in the build that made it, progress.c), when the
// SHA-256 of what arrived is the one announced, the file names itself as that playthrough's checkpoint and every kept line is one the mod writes itself
// (they are run as console commands after the load). The copy this PC had stays beside it as mw2coop_<key>.old.
// A piece counts as lost when one asked for later has come (the host sends them in the order asked), or when nothing has come for 400 ms. Not by its own
// age: the game takes one packet of the mod's at each poll of its socket (net.c gives it "no packet" for each of ours), so a burst of 40 waits in the
// socket for 40 polls, and pieces asked again by age alone came several times over (the first pair run, 2026-12-23: 1256 pieces sent for a file of 188).
// The file is one the game loads, as a save a friend sends by hand is: the question says whose it is, and nothing is taken without the Yes.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "log.h"
#include "net.h"
#include "progress.h"
#include "saves.h"
#include "saveshare.h"
#include "updcore.h"

#define PIECE	      1000
#define SVG_HEADER    0x480				    // (saves.c SLOT_HEADER)
#define SVG_MOST      (0x100000 + SVG_HEADER)		    // the most snapshot_write keeps
#define KEPT_MOST     2047
#define BLOB_MOST     (4 + SVG_MOST + KEPT_MOST)
#define OFFER_AFTER   3000 // ms the host's offer must stand before the player is asked (its lobby may still move to another save)
#define OFFER_FRESH   4000
#define ASK_EVERY     500
#define ASK_TRIES     16
#define WINDOW	      40
#define REASK_MS      400 // nothing came for this long: what was on its way is asked again
#define REORDER	      4	  // a piece is lost once one asked this many places after it has come
#define QUIET_MS      10000
#define NOTE_MS	      6000

static CRITICAL_SECTION lock;
static int installed;
static int qa_drop;	   // QA: MW2COOP_QA_SVDROP=<percent> of the pieces are not sent by the host
static int qa_bad;	   // QA: MW2COOP_QA_SVBAD=1 the host sends one byte changed after the SHA-256 was taken
static int qa_yes;	   // QA: MW2COOP_QA_SVYES=1 the partner's question is answered Yes at once

// the host's side: the checkpoint being given
static struct {
	char key[48], tag[64], sha[65];
	uint8_t *blob;
	int size;
	unsigned id;
	char ask_key[48], ask_tag[64];
	int asked;     // an ask of the partner's waits for the lobby tick
	DWORD busy_at; // the partner's last ask or request (0: none)
	int sent, told;
} give;

enum { T_IDLE, T_OFFERED, T_ASKING, T_RECEIVING, T_COMPLETE, T_DONE, T_FAILED };
// the partner's side: the checkpoint being taken
static struct {
	int state;
	char key[48], tag[64]; // what the host's lobby continues
	int same_build;
	DWORD offer_first, offer_last;
	char declined[120]; // "<key>:<tag>" the player said No to, or that failed: not asked again in this run of the game
	char sha[65];
	unsigned id;
	int size, pieces, have, tries, dropped, asks;
	uint8_t *blob, *got;
	DWORD *asked_at;
	unsigned *asked_seq, seq, seq_seen; // the order the pieces were asked in; the latest place in it that has come
	DWORD last_ask, last_data, began, note_until;
} take;

static int is_word(const char *s, int most)
{
	int n = 0;
	for (; s[n]; n++)
		if (n >= most || !(s[n] == '_' || (s[n] >= '0' && s[n] <= '9') || (s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z')))
			return 0;
	return n > 0;
}

static unsigned stamp_digest(void)
{
	char stamp[96];
	progress_build_stamp(stamp, sizeof(stamp));
	unsigned h = 2166136261u;
	for (const char *c = stamp; *c; c++)
		h = (h ^ (unsigned char)*c) * 16777619u;
	return h;
}

static void take_free_locked(void)
{
	HeapFree(GetProcessHeap(), 0, take.blob);
	HeapFree(GetProcessHeap(), 0, take.got);
	HeapFree(GetProcessHeap(), 0, take.asked_at);
	HeapFree(GetProcessHeap(), 0, take.asked_seq);
	take.blob = take.got = NULL;
	take.asked_at = NULL;
	take.asked_seq = NULL;
	take.pieces = take.have = take.size = 0;
}

static void take_fail_locked(const char *why)
{
	log_printf("saveshare: the host's checkpoint %s of %s was not taken: %s", take.tag, take.key, why);
	if (take.id) {
		char text[64];
		snprintf(text, sizeof(text), "mw2coop_svdone %08x bad", take.id);
		net_send_mod(text);
	}
	snprintf(take.declined, sizeof(take.declined), "%s:%s", take.key, take.tag);
	take_free_locked();
	take.state = T_FAILED;
	take.note_until = GetTickCount() + NOTE_MS;
}

static int piece_len(int size, int n)
{
	const int left = size - n * PIECE;
	return left > PIECE ? PIECE : left;
}

// a piece that was asked for and will not come
static int lost_locked(int i, DWORD now)
{
	return (take.seq_seen > take.asked_seq[i] + REORDER) || (now - take.last_data >= REASK_MS && now - take.asked_at[i] >= REASK_MS);
}

// the pieces that are not here and not on their way: asked for in one packet once half the window is free, so that WINDOW are on their way
static void request_locked(DWORD now)
{
	int flying = 0;
	for (int i = 0; i < take.pieces; i++)
		flying += !take.got[i] && take.asked_at[i] && !lost_locked(i, now);
	if (flying > WINDOW / 2)
		return;
	char text[250];
	int n = snprintf(text, sizeof(text), "mw2coop_svreq %08x", take.id), count = 0;
	for (int i = 0; i < take.pieces && flying < WINDOW && n < (int)sizeof(text) - 8; i++)
		if (!take.got[i] && (!take.asked_at[i] || lost_locked(i, now))) {
			n += snprintf(text + n, sizeof(text) - (size_t)n, " %d", i);
			take.asked_at[i] = now | 1;
			take.asked_seq[i] = ++take.seq;
			flying++, count++;
		}
	if (count) {
		net_send_mod(text);
		take.asks += count;
	}
}

static void on_offer(const char *t)
{
	char key[48] = "", tag[64] = "";
	unsigned stamp = 0;
	if (sscanf(t, "%47s %63s %x", key, tag, &stamp) != 3 || !is_word(key, 47) || !is_word(tag, 63))
		return;
	const DWORD now = GetTickCount();
	if (strcmp(key, take.key) != 0 || strcmp(tag, take.tag) != 0) {
		if (take.state == T_ASKING || take.state == T_RECEIVING || take.state == T_COMPLETE)
			return; // (one at a time: the host's lobby cannot change its save while it gives one)
		lstrcpynA(take.key, key, sizeof(take.key));
		lstrcpynA(take.tag, tag, sizeof(take.tag));
		take.offer_first = now;
		take.state = T_IDLE;
		take.id = 0;
		take.same_build = stamp == stamp_digest();
		log_printf("saveshare: the host's lobby continues the checkpoint %s of %s, which this PC does not hold%s", tag, key,
			   take.same_build ? "" : "; it was made by another build of the mod than this PC's: it cannot be taken");
	}
	take.offer_last = now;
}

static void on_info(const char *t)
{
	char key[48] = "", tag[64] = "", sha[80] = "";
	unsigned id = 0;
	int size = 0;
	if (take.state != T_ASKING || sscanf(t, "%47s %63s %x %d %79s", key, tag, &id, &size, sha) != 5 || strcmp(key, take.key) != 0 || strcmp(tag, take.tag) != 0)
		return;
	take.id = id;
	if (size <= 4 + SVG_HEADER || size > BLOB_MOST || strlen(sha) != 64) {
		take_fail_locked("the host announced a size or a checksum that no checkpoint has");
		return;
	}
	take.size = size;
	take.pieces = (size + PIECE - 1) / PIECE;
	take.have = take.dropped = take.asks = 0;
	take.seq = take.seq_seen = 0;
	lstrcpynA(take.sha, sha, sizeof(take.sha));
	take.blob = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)size);
	take.got = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)take.pieces);
	take.asked_at = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)take.pieces * sizeof(DWORD));
	take.asked_seq = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)take.pieces * sizeof(unsigned));
	if (!take.blob || !take.got || !take.asked_at || !take.asked_seq) {
		take_fail_locked("no memory");
		return;
	}
	take.state = T_RECEIVING;
	take.began = take.last_data = GetTickCount();
	log_printf("saveshare: the host gives its checkpoint %s of %s: %d bytes in %d pieces", tag, key, size, take.pieces);
	request_locked(take.began);
}

static void on_data(const uint8_t *d, int len)
{
	if (take.state != T_RECEIVING || len < 7)
		return;
	unsigned id;
	uint16_t piece;
	memcpy(&id, d, 4);
	memcpy(&piece, d + 4, 2);
	if (id != take.id || piece >= take.pieces || len - 6 != piece_len(take.size, piece))
		return;
	const DWORD now = GetTickCount();
	take.last_data = now;
	if (take.asked_seq[piece] > take.seq_seen)
		take.seq_seen = take.asked_seq[piece];
	if (!take.got[piece]) {
		memcpy(take.blob + (size_t)piece * PIECE, d + 6, (size_t)len - 6);
		take.got[piece] = 1;
		take.have++;
	} else
		take.dropped++;
	if (take.have == take.pieces)
		take.state = T_COMPLETE; // (checked and written by the lobby tick, on the game's main thread)
	else
		request_locked(now);
}

static void on_ask(const char *t)
{
	char key[48] = "", tag[64] = "";
	if (sscanf(t, "%47s %63s", key, tag) != 2 || !is_word(key, 47) || !is_word(tag, 63))
		return;
	lstrcpynA(give.ask_key, key, sizeof(give.ask_key));
	lstrcpynA(give.ask_tag, tag, sizeof(give.ask_tag));
	give.asked = 1;
}

static void on_req(const char *t)
{
	char *e = NULL;
	const unsigned id = (unsigned)strtoul(t, &e, 16);
	if (!give.blob || id != give.id || !e)
		return;
	give.busy_at = GetTickCount() | 1;
	const int pieces = (give.size + PIECE - 1) / PIECE;
	for (int k = 0; k < WINDOW && *e == ' '; k++) {
		const long n = strtol(e + 1, &e, 10);
		if (n < 0 || n >= pieces)
			return;
		static const char tag[] = "\xff\xff\xff\xffmw2coop_svdat ";
		uint8_t pkt[sizeof(tag) - 1 + 6 + PIECE];
		const int l = piece_len(give.size, (int)n);
		const uint16_t piece = (uint16_t)n;
		memcpy(pkt, tag, sizeof(tag) - 1);
		memcpy(pkt + sizeof(tag) - 1, &give.id, 4);
		memcpy(pkt + sizeof(tag) - 1 + 4, &piece, 2);
		memcpy(pkt + sizeof(tag) - 1 + 6, give.blob + (size_t)n * PIECE, (size_t)l);
		if (qa_bad && n == 1)
			pkt[sizeof(tag) - 1 + 6 + 10] ^= 0x40;
		if (qa_drop && rand() % 100 < qa_drop)
			continue;
		net_send_mod_bin(pkt, (int)sizeof(tag) - 1 + 6 + l);
		give.sent++;
	}
}

static void on_done(const char *t)
{
	char *e = NULL;
	const unsigned id = (unsigned)strtoul(t, &e, 16);
	if (!give.blob || id != give.id || !e || give.told)
		return;
	give.told = 1;
	give.busy_at = 0;
	log_printf("saveshare: the partner %s the checkpoint %s of %s (%d pieces sent)", !strncmp(e, " ok", 3) ? "has taken" : "did not take", give.tag, give.key, give.sent);
}

int saveshare_on_packet(const char *buf, int len)
{
	static const char tag[] = "\xff\xff\xff\xffmw2coop_sv";
	const int tl = (int)sizeof(tag) - 1;
	if (len <= tl + 3 || memcmp(buf, tag, (size_t)tl) != 0)
		return 0;
	if (!installed || !net_partner_has_token()) // (the token is what says the packet is this session's partner's: net.c)
		return 1;
	const char *p = buf + tl;
	const int n = len - tl;
	char t[250] = "";
	const int host = (int)game_peek(RVA_PARTY_IS_HOST, 1);
	EnterCriticalSection(&lock);
	if (n > 4 && !memcmp(p, "dat ", 4)) {
		if (!host)
			on_data((const uint8_t *)p + 4, n - 4);
	} else {
		memcpy(t, p, n < 249 ? (size_t)n : 249);
		if (!strncmp(t, "offer ", 6) && !host)
			on_offer(t + 6);
		else if (!strncmp(t, "info ", 5) && !host)
			on_info(t + 5);
		else if (!strncmp(t, "no ", 3) && !host) {
			if (take.state == T_ASKING)
				take_fail_locked("the host's lobby no longer continues it");
		} else if (!strncmp(t, "ask ", 4) && host)
			on_ask(t + 4);
		else if (!strncmp(t, "req ", 4) && host)
			on_req(t + 4);
		else if (!strncmp(t, "done ", 5) && host)
			on_done(t + 5);
	}
	LeaveCriticalSection(&lock);
	return 1;
}

// ------------------------------------------------------------------------------------------------------------------------ the host's lobby

void saveshare_host_offer(const char *key, const char *tag)
{
	if (!installed || !net_partner_has_token() || !is_word(key, 47) || !is_word(tag, 63))
		return;
	char text[160];
	snprintf(text, sizeof(text), "mw2coop_svoffer %s %s %08x", key, tag, stamp_digest());
	net_send_mod(text);
}

int saveshare_host_asked(void)
{
	return installed && give.asked;
}

// the checkpoint the host's lobby continues now ("" for none): the partner's ask is answered
void saveshare_host_answer(const char *key, const char *tag)
{
	if (!installed)
		return;
	char text[200];
	EnterCriticalSection(&lock);
	if (!give.asked) {
		LeaveCriticalSection(&lock);
		return;
	}
	give.asked = 0;
	if (!key[0] || strcmp(key, give.ask_key) != 0 || strcmp(tag, give.ask_tag) != 0) {
		snprintf(text, sizeof(text), "mw2coop_svno %s %s", give.ask_key, give.ask_tag);
		log_printf("saveshare: the partner asked for the checkpoint %s of %s, which this lobby does not continue (it continues '%s' of '%s')", give.ask_tag,
			   give.ask_key, tag, key);
		LeaveCriticalSection(&lock);
		net_send_mod(text);
		return;
	}
	if (!give.blob || strcmp(key, give.key) != 0 || strcmp(tag, give.tag) != 0) {
		HeapFree(GetProcessHeap(), 0, give.blob);
		give.blob = NULL;
		uint8_t *blob = HeapAlloc(GetProcessHeap(), 0, BLOB_MOST);
		int svg = blob ? saves_snapshot_read(key, blob + 4, SVG_MOST) : 0;
		char kept[KEPT_MOST + 1] = "";
		const int kl = progress_snapshot_extra(key, kept, sizeof(kept));
		if (svg <= SVG_HEADER || !saves_kept_ok(kept)) {
			log_printf("saveshare: this PC's checkpoint %s of %s cannot be given (%s)", tag, key, svg <= SVG_HEADER ? "its file could not be read" : "its kept lines are not the mod's own");
			HeapFree(GetProcessHeap(), 0, blob);
			snprintf(text, sizeof(text), "mw2coop_svno %s %s", key, tag);
			LeaveCriticalSection(&lock);
			net_send_mod(text);
			return;
		}
		memcpy(blob, &svg, 4);
		memcpy(blob + 4 + svg, kept, (size_t)kl);
		give.blob = blob;
		give.size = 4 + svg + kl;
		lstrcpynA(give.key, key, sizeof(give.key));
		lstrcpynA(give.tag, tag, sizeof(give.tag));
		if (!upd_sha256(blob, (size_t)give.size, give.sha))
			give.sha[0] = 0;
		give.id = (GetTickCount() * 2654435761u) ^ (unsigned)(uintptr_t)blob ^ ((unsigned)rand() << 16);
		give.id = give.id ? give.id : 1;
		give.sent = give.told = 0;
		log_printf("saveshare: the partner asked for this lobby's checkpoint %s of %s: %d bytes are given (SHA-256 %.16s...)", tag, key, give.size, give.sha);
	}
	give.busy_at = GetTickCount() | 1;
	snprintf(text, sizeof(text), "mw2coop_svinfo %s %s %08x %d %s", give.key, give.tag, give.id, give.size, give.sha);
	LeaveCriticalSection(&lock);
	net_send_mod(text);
}

// ------------------------------------------------------------------------------------------------------------------------ the partner's lobby

// what arrived: checked and put in place as this PC's checkpoint of the playthrough
static void finish_locked(void)
{
	char sha[65] = "", want[0x40], kept[KEPT_MOST + 1];
	int svg = 0;
	memcpy(&svg, take.blob, 4);
	if (!upd_sha256(take.blob, (size_t)take.size, sha) || strcmp(sha, take.sha) != 0) {
		take_fail_locked("the SHA-256 of what arrived is not the one the host announced");
		return;
	}
	const int kl = take.size - 4 - svg;
	if (svg <= SVG_HEADER || svg > SVG_MOST || kl < 0 || kl > KEPT_MOST) {
		take_fail_locked("it is not a checkpoint file and its lines");
		return;
	}
	memset(want, 0, sizeof(want));
	snprintf(want, sizeof(want), "save\\mw2coop_%s.svg", take.key);
	if (memcmp(take.blob + 4 + 0x3e0, want, sizeof(want)) != 0) {
		take_fail_locked("the file does not name itself as this playthrough's checkpoint");
		return;
	}
	memcpy(kept, take.blob + 4 + svg, (size_t)kl);
	kept[kl] = 0;
	if ((int)strlen(kept) != kl || !saves_kept_ok(kept)) {
		take_fail_locked("its kept lines are not ones the mod writes");
		return;
	}
	if (!saves_snapshot_put(take.key, take.blob + 4, svg)) {
		take_fail_locked("the file could not be written");
		return;
	}
	progress_snapshot_note(take.key, take.tag, kept, 0);
	char text[64];
	snprintf(text, sizeof(text), "mw2coop_svdone %08x ok", take.id);
	net_send_mod(text);
	log_printf("saveshare: the host's checkpoint %s of %s is this PC's now: %d bytes in %lu ms, SHA-256 checked (%d pieces, asked for %d times in all, %d came twice)",
		   take.tag, take.key, take.size, (unsigned long)(GetTickCount() - take.began), take.pieces, take.asks, take.dropped);
	take_free_locked();
	take.state = T_DONE;
}

int saveshare_partner_tick(int in_lobby, const char *lobby_key)
{
	if (!installed)
		return SAVESHARE_NOTHING;
	int out = SAVESHARE_NOTHING;
	const DWORD now = GetTickCount();
	EnterCriticalSection(&lock);
	if (!in_lobby) {
		if (take.state == T_ASKING || take.state == T_RECEIVING || take.state == T_COMPLETE)
			take_fail_locked("this PC left the lobby");
		if (take.state != T_IDLE || take.key[0]) {
			take.state = T_IDLE;
			take.key[0] = take.tag[0] = 0;
		}
		LeaveCriticalSection(&lock);
		return out;
	}
	char both[120];
	snprintf(both, sizeof(both), "%s:%s", take.key, take.tag);
	switch (take.state) {
	case T_IDLE:
		if (take.key[0] && take.same_build && now - take.offer_last < OFFER_FRESH && now - take.offer_first >= OFFER_AFTER && !strcmp(take.key, lobby_key) &&
		    strcmp(both, take.declined) != 0 && net_partner_has_token()) {
			char mine[64] = "";
			if (progress_snapshot_tag(take.key, mine, sizeof(mine)) && !strcmp(mine, take.tag))
				break; // (it is here: the host's offers stop with this PC's next ready packet)
			take.state = T_OFFERED;
			log_printf("saveshare: asking the player whether to get the host's checkpoint %s of %s", take.tag, take.key);
			out = SAVESHARE_ASK_PLAYER;
			if (qa_yes) {
				log_printf("saveshare: QA: answered Yes");
				take.state = T_ASKING, take.tries = 0, take.last_ask = 0;
				out = SAVESHARE_NOTHING;
			}
		}
		break;
	case T_ASKING:
		if (now - take.last_ask >= ASK_EVERY) {
			if (take.tries++ >= ASK_TRIES) {
				take_fail_locked("the host did not answer");
				break;
			}
			char text[160];
			snprintf(text, sizeof(text), "mw2coop_svask %s %s", take.key, take.tag);
			net_send_mod(text);
			take.last_ask = now;
		}
		break;
	case T_RECEIVING:
		if (now - take.last_data > QUIET_MS)
			take_fail_locked("nothing came from the host for 10 s");
		else
			request_locked(now);
		break;
	case T_COMPLETE:
		finish_locked();
		if (take.state == T_DONE)
			out = SAVESHARE_TAKEN;
		break;
	default:
		break;
	}
	LeaveCriticalSection(&lock);
	return out;
}

void saveshare_player_answer(int yes)
{
	if (!installed)
		return;
	EnterCriticalSection(&lock);
	if (take.state == T_OFFERED) {
		if (yes && GetTickCount() - take.offer_last < OFFER_FRESH) {
			take.state = T_ASKING, take.tries = 0, take.last_ask = 0;
			log_printf("saveshare: the player said Yes: asking the host for its checkpoint %s of %s", take.tag, take.key);
		} else {
			snprintf(take.declined, sizeof(take.declined), "%s:%s", take.key, take.tag);
			take.state = T_IDLE;
			log_printf("saveshare: %s: the host's checkpoint %s of %s is not taken", yes ? "the host's lobby no longer offers it" : "the player said No", take.tag, take.key);
		}
	}
	LeaveCriticalSection(&lock);
}

int saveshare_status(void)
{
	if (!installed)
		return SAVESHARE_NOTHING;
	const DWORD now = GetTickCount();
	if (take.state == T_ASKING || take.state == T_RECEIVING || take.state == T_COMPLETE)
		return SAVESHARE_TAKING;
	if (take.state == T_FAILED && (int)(take.note_until - now) > 0)
		return SAVESHARE_FAILED;
	if (give.busy_at && now - give.busy_at < 3000)
		return SAVESHARE_GIVING;
	return SAVESHARE_NOTHING;
}

void saveshare_install(void)
{
	char v[16];
	InitializeCriticalSection(&lock);
	if (GetEnvironmentVariableA("MW2COOP_QA_SVDROP", v, sizeof(v)))
		qa_drop = atoi(v);
	qa_bad = GetEnvironmentVariableA("MW2COOP_QA_SVBAD", v, sizeof(v)) != 0;
	qa_yes = GetEnvironmentVariableA("MW2COOP_QA_SVYES", v, sizeof(v)) != 0;
	if (qa_drop || qa_bad || qa_yes)
		log_printf("saveshare: QA: %d%% of the pieces dropped, a changed byte %d, the question answered Yes %d", qa_drop, qa_bad, qa_yes);
	installed = 1;
}
