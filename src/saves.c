// The game's own saves in a co-op campaign: its checkpoints are taken as in single player, and a failed mission loads the last one on both machines.
//
// How single player saves (64-bit build, Ghidra 2026-11-17; the 32-bit build has the same functions):
// - Script SaveGame / SaveGameNoCommit (rva 0x193310 / 0x193460) queue a pending save (SV_AddPendingSave 0x232b00: up to 3, 400 bytes each from 0x19c5f40).
//   At the end of the server frame SV_ProcessPendingSaves (0x233930, from the frame 0x233190) writes each: 0x180930 -> 0x181a00 -> G_SaveGame 0x180cf0 into a
//   memory file of 1 MB (two of them, 0xf56e00 and 0x1056e00: "current" 0x1156e08 and "last commit" 0x1156e00). CommitSave (0x1935f0) swaps them (0x1aed80)
//   and writes the committed one to disk (0x1af150), which it skips in a co-op session (0x233d90). vid_restart and snd_restart save and load the game the same way
//   ("internal/vid_restart", 0x2341a0).
// - What G_SaveGame writes, in segments (each compressed): the level's globals and time, the script VM (variables, every waiting thread), the 2048 entities
//   (0x2a0 each, by field descriptors), up to two clients (gclient 0xafe0: player state, weapons, ammo, health), 32 actors (0x1560), 50 sentients (0x88),
//   vehicles, path nodes, badplaces, the configstrings 0x10..0x8f (objectives and more), physics bodies, effects, sounds, and per local client its cgame
//   state (0xc95f0) and its reliable server commands (0x233aa0). About 2 MB before compression on Estate.
// - loadgame_continue (0x22c6c0) loads the last commit: the same map restart as fast_restart (0x22c970) with G_LoadGame (0x17f8e0, from 0x17f3b0) in place of
//   the level's start. The engine has the co-op paths (DAT 0x52fb5c: the session's two slots at 0x540bb0, stride 0x2650), but over the network the partner is
//   only sent coopRestart and runs a plain fast_restart (0x22f990).
//
// In a co-op campaign (maps\_mw2coop.gsc: saves_on) both machines run the level's autosaves in lockstep and keep the same save in memory (QA nativesave,
// 2026-11-17: host 1978145 and client 1977163 bytes, the difference being each machine's own local client block). A failed mission sets the dvar mw2coop_retry
// "load" on both; the host runs fast_restart, the client runs it on the coopRestart the map restart sends, and here both load their own copy.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "hook.h"
#include "log.h"
#include "looks.h"
#include "native.h"
#include "net.h"
#include "netwatch.h"
#include "progress.h"
#include "saves.h"
#include "transplant.h"

#ifdef _WIN64
#define RVA_SV_CMD_FAST_RESTART 0x1904d80 // the server command node of fast_restart ({next, name, dir, ext, function})
#define RVA_FAST_RESTART_FN     0x22c680
#define RVA_LOADGAME_MF_FN      0x22c7e0 // loadgame_continue_missionfailed: 0x22c6c0 (0, 1), the last commit when it is this map's, else a fast restart
#define RVA_SAVE_COMMITTED      0x1156e00 // the last committed save in memory (its map checksum at +4, its name at +0x3e0)
#define RVA_MAP_CHECKSUM        0x19c3864
#define RVA_CLC_RING            0x54784c // local client 0's reliable command ring (0x1400ca250: 0x54784c + client * 0x3218)
#define RVA_CGS_SEQUENCE        0x40cab0 // the cgame's last server command sequence (set by 0xa9230 when a save is loaded)
#define RVA_SITE_RING_CALL      0x233b25 // the call of the ring getter in the block writer 0x233aa0 (RVA_: tools/addrsig.py collects it)
#define SITE_RING_CALL          RVA_SITE_RING_CALL
#define RVA_SITE_SEQ_CALL       0x2337b0 // the call of the sequence setter in the block reader 0x2336e0
#define SITE_SEQ_CALL           RVA_SITE_SEQ_CALL
#define RVA_COOP_FLAG           0x52fb5c // the co-op session byte
#define RVA_SV_CMD_MAP          0x1904f10 // the server command node of "map" (handler 0x22cb70)
#define RVA_MAP_FN              0x22cb70
#define RVA_LOAD_NAME           0xf4e140 // the saved game G_InitGame loads (0x40 characters; 0x1819e0 sets it, 0x1807f0 reads it)
#define RVA_SITE_LOAD_CALL      0x17f3f3 // the call of G_LoadGame in 0x17f3b0
#define SITE_LOAD_CALL          RVA_SITE_LOAD_CALL
#define RVA_COMMIT_SITE_1       0x1809b8 // the calls of the disk write 0x1af150
#define RVA_COMMIT_SITE_2       0x180a04
#define RVA_COMMIT_SITE_3       0x17f337
#define RVA_COMMIT_SITE_4       0x22cd75
#define RVA_LEVEL_TIME          0xd96ec8
#else
// 32 bits (VA = rva + 0x400000): Cmd_AddServerCommand 0x45f330 in 0x493340, loadgame_continue 0x659c50, the commit check 0x4af8d0, G_SaveGame 0x5c6530,
// G_LoadGame 0x5c6d20, the block writer 0x49cff0 (ring getter 0x40f9a0) and reader 0x4a9730 (sequence setter 0x41daf0)
// (REF_: tools/gen_addr159.py maps these for the iw4x-sp 1.0.159 exe)
#define REF_SV_CMD_FAST_RESTART 0x166acb8
#define REF_FAST_RESTART_FN     0xfb250
#define REF_LOADGAME_MF_FN      0x259d40
#define REF_SAVE_COMMITTED      0xecb480
#define REF_MAP_CHECKSUM        0x172130c
#define REF_CLC_RING            0x48e33c
#define REF_CGS_SEQUENCE        0x35f2b0
#define REF_RING_CALL           0x9d061
#define REF_SEQ_CALL            0xa97f8
#define REF_COOP_FLAG           0x48897c
#define REF_SV_CMD_MAP          0x166abc8 // the server command node of "map" (0x493340 registers it, handler 0x659780)
#define REF_MAP_FN              0x259780
#define REF_LOAD_NAME           0xcb87f0  // the saved game G_InitGame loads (0x424d00 reads it)
#define REF_LEVEL_TIME          0xca3c44
#define REF_LOAD_CALL           0x885d    // the call of G_LoadGame 0x5c6d20 in 0x408820
#define REF_COMMIT_BODY         0xfac9c   // the disk write 0x4fac90 (cdecl, the slot; its state at +0x4a4) past its first 12 bytes (call 0x490020, test, jz, ret)
#define RVA_COOP_FLAG           REF_COOP_FLAG
#define RVA_SV_CMD_MAP          REF_SV_CMD_MAP
#define RVA_MAP_FN              REF_MAP_FN
#define RVA_LOAD_NAME           REF_LOAD_NAME
#define RVA_LEVEL_TIME          REF_LEVEL_TIME
#define SITE_LOAD_CALL          REF_LOAD_CALL
#define RVA_SV_CMD_FAST_RESTART REF_SV_CMD_FAST_RESTART
#define RVA_FAST_RESTART_FN     REF_FAST_RESTART_FN
#define RVA_LOADGAME_MF_FN      REF_LOADGAME_MF_FN
#define RVA_SAVE_COMMITTED      REF_SAVE_COMMITTED
#define RVA_MAP_CHECKSUM        REF_MAP_CHECKSUM
#define RVA_CLC_RING            REF_CLC_RING
#define RVA_CGS_SEQUENCE        REF_CGS_SEQUENCE
#define SITE_RING_CALL          REF_RING_CALL
#define SITE_SEQ_CALL           REF_SEQ_CALL
#endif

static uint8_t *base;

// ---- the split screen's client blocks
// A split screen session (native.c) runs both players' client side as local client 0, each context with its own copy of client 0's statics; the game's local
// client 1 statics are not used. The save's per-client block of reliable server commands takes a local client's command ring from the client side when the
// server's copy is all acknowledged, and for client 1 read garbage there (QA nativesave 2026-11-17: a size of about 1 GB; the load then read past the end of
// the save, "Trying to read corrupted file"). Each client's ring is its context's copy of client 0's, and so is the sequence the load sets.
static void *(*clc_ring_orig)(int);
static void (*cgs_seq_orig)(int, int);
static void *clc_ring_hook(int lc)
{
	void *p = native_ctx_addr(lc, RVA_CLC_RING);
	return p ? p : clc_ring_orig(lc);
}
static void cgs_seq_hook(int lc, int seq)
{
	int *p = (int *)native_ctx_addr(lc, RVA_CGS_SEQUENCE);
	if (p)
		*p = seq;
	else
		cgs_seq_orig(lc, seq);
}

#ifndef _WIN64
// The official 32-bit exe hashes its own code and some data (docs/32bit-plan.md: VA 0x400ffc-0x408000, 0x417ffc-0x428000, 0x42fffc-0x440000, 0x6a9ffc-0x6aa378)
// and quits with exit code 0x8000dead when they differ. QA (env MW2COOP_HASHDIFF): before a load, the bytes in those ranges that differ from the exe on disk.
static void hash_ranges_diff(void)
{
	static const uint32_t r[][2] = {{0x400ffc, 0x408000}, {0x417ffc, 0x428000}, {0x42fffc, 0x440000}, {0x6a9ffc, 0x6aa378}};
	char path[MAX_PATH];
	GetModuleFileNameA(NULL, path, sizeof(path));
	HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (f == INVALID_HANDLE_VALUE)
		return;
	IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
	IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
	IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
	int shown = 0;
	for (int k = 0; k < 4; k++)
		for (uint32_t va = r[k][0]; va < r[k][1]; va++) {
			uint32_t rva = va - 0x400000, off = 0;
			for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
				if (rva >= sec[i].VirtualAddress && rva < sec[i].VirtualAddress + sec[i].SizeOfRawData)
					off = rva - sec[i].VirtualAddress + sec[i].PointerToRawData;
			if (!off)
				continue;
			uint8_t b = 0;
			DWORD got = 0;
			SetFilePointer(f, (LONG)off, NULL, FILE_BEGIN);
			if (ReadFile(f, &b, 1, &got, NULL) && got == 1 && b != base[rva] && shown < 40) {
				log_printf("saves: hashed byte differs at VA 0x%x: file %02x, memory %02x", va, b, base[rva]);
				shown++;
			}
		}
	CloseHandle(f);
	log_printf("saves: hashed ranges checked, %d byte(s) differ%s", shown, shown >= 40 ? " (first 40)" : "");
}
#endif

// ---- both PCs hold the same checkpoint
// Each checkpoint's tag (<map>_<level time>_<net|split>, taken when it is committed: the same frame on both lockstep PCs) is kept; a network client sends
// it to the host ("mw2coop_cp <tag>"). Before a failed mission loads the checkpoint, the host compares the two: when they differ (the client's save failed,
// or it has none) both restart the level at its start point instead, and the host tells the client which it is ("mw2coop_retry load|restart", sent before its
// fast_restart, whose coopRestart starts the client's). Owner, 2026-11-17: "what if the host loads its save and the client does not have it?"
static char own_tag[64], partner_tag[64], host_decision[16];
// A checkpoint that leads straight back to the failure (2026-11-18, Just Like Old Times: the owner shot the control room's explosives during the breach, a checkpoint was
// taken a moment after the hit and before the failure; every load of it exploded again, and the mod loaded it again 3 s later: twelve times until the run ended). Such a
// replay fails at the same game time each time; a player who dies again in a hard fight after a load does not. The second load of the same checkpoint whose failure came at
// the same game time restarts the level at its start point instead (as with no checkpoint).
// Only when that failure comes within 3 s of the load (2026-12-23, from CoD4 Enhanced, which found it in Mile High Club's hostage timer): a timer of the
// level's that is already running in the checkpoint fails the mission at the same game time on every try as well, and those tries are the players' own.
// Contingency takes three checkpoints on the timed run to the submarine (with 40 to 90 s left), and two runs that came too late would have started the
// level again. The 3 s are counted from the level time the load brought back (g_load_hook), not from the checkpoint's tag: the tag is the commit's time,
// a save holds the moment it was begun. The failure's time is that of the script's request, which after a death comes 1.7 s later than the death.
// QA: MW2COOP_QA_NODOOMBOUND=1 is the rule before (any time after the load); scenarios doomedcp (2 s: the level restarts) and timercp (6 s: it does not).
#define DOOM_AFTER_MS 3000
static int restart_req_time, last_load_req_time, loaded_at_time;
static char last_load_tag[64];
void saves_note_restart_request(int game_time)
{
	restart_req_time = game_time;
}
static volatile DWORD host_decision_at;

// The checkpoint tag and the failed mission's decision go once over plain UDP and nothing acknowledges them: a lost one made the two PCs differ (the host
// restarting the level while the client loaded its checkpoint). Three copies; the handlers take a repeat as the same message (audit 2026-11-18, SAV-1).
static void send_thrice(const char *text)
{
	for (int i = 0; i < 3; i++)
		net_send_mod(text);
}

// The host's word rides in its restart command (2026-12-22; in CoD4 Enhanced the two PCs decide the reload from what the lockstep frames themselves carry, so no
// message with the decision exists that could be lost). Three copies lost in one burst still gave SAV-1 here: the host restarted the level while the client loaded
// its checkpoint, and a lost mw2coop_resync left the client restarting while the host loaded. The game sends the client "coopRestart" as a reliable command (resent
// until acknowledged); net.c ends that packet with a mark and 'L' (the host loads the checkpoint) or 'R' (it restarts the level at its start point) and takes
// both off again on the client before the game reads it: the client cannot get the restart without the word. The mw2coop_retry packets still go as before.
// QA: MW2COOP_QA_NORIDE=1 (the host leaves the word out: the rule before), MW2COOP_QA_DROPRETRY=1 (the client ignores the mw2coop_retry / mw2coop_resync packets,
// as when every copy was lost).
static char ride_word;
static DWORD ride_at;
static int ride_said;
static void ride_set(char word)
{
	ride_word = word;
	ride_at = GetTickCount();
	ride_said = 0;
}
// net.c, the host: the word for an outgoing coopRestart ('L', 'R', or 0: none). Every restart of the host's goes through fast_restart_cmd, which sets the word
// right before the game sends the command; the command's resends (until the client acknowledges it) come within seconds and keep it.
char saves_restart_word(void)
{
	static int off = -1;
	if (off < 0)
		off = GetEnvironmentVariableA("MW2COOP_QA_NORIDE", NULL, 0) != 0;
	if (!ride_word || off || GetTickCount() - ride_at > 15000)
		return 0;
	if (!ride_said++)
		log_printf("saves: the host's word goes with its restart command: %s", ride_word == 'L' ? "load the checkpoint" : "restart the level");
	return ride_word;
}
// net.c, the client: the word that came with the host's restart command
void saves_host_word(char word)
{
	const char *text = word == 'L' ? "load" : "restart";
	if (strcmp(host_decision, text) != 0 || GetTickCount() - host_decision_at > 2000) // (the command's resends: logged once)
		log_printf("saves: the host's word came with its restart command: %s", text);
	lstrcpynA(host_decision, text, sizeof(host_decision));
	host_decision_at = GetTickCount();
}
static int qa_drop_retry(void)
{
	static int on = -1;
	if (on < 0)
		on = GetEnvironmentVariableA("MW2COOP_QA_DROPRETRY", NULL, 0) != 0;
	return on;
}

// The client's checkpoint tag is said again until the host has answered it (mw2coop_cpok): three copies lost left the host with "not known (no packet)", and it
// then loaded its own checkpoint on trust.
static char cp_said[64];
static volatile LONG cp_owed; // tries left
static DWORD cp_said_at;
void saves_poll(void)
{
	if (cp_owed <= 0 || GetTickCount() - cp_said_at < 500)
		return;
	if (native_split_active() || !*(base + XR(RVA_COOP_FLAG)) || game_peek(RVA_PARTY_IS_HOST, 1) || !net_partner_has_token()) { // (an older host never answers)
		InterlockedExchange(&cp_owed, 0);
		return;
	}
	char text[96];
	snprintf(text, sizeof(text), "mw2coop_cp %s", cp_said);
	net_send_mod(text);
	cp_said_at = GetTickCount();
	if (InterlockedDecrement(&cp_owed) == 0)
		log_printf("saves: the host has not answered this PC's checkpoint %s in 20 s: it is not said again", cp_said);
}

void saves_note_checkpoint(const char *tag)
{
	lstrcpynA(own_tag, tag, sizeof(own_tag));
	if (!native_split_active() && *(base + XR(RVA_COOP_FLAG)) && !game_peek(RVA_PARTY_IS_HOST, 1)) {
		char text[96];
		lstrcpynA(cp_said, GetEnvironmentVariableA("MW2COOP_QA_FAKETAG", NULL, 0) ? "qa_fake_net" : tag, sizeof(cp_said)); // (QA: a client whose checkpoint differs)
		snprintf(text, sizeof(text), "mw2coop_cp %s", cp_said);
		send_thrice(text);
		cp_said_at = GetTickCount();
		InterlockedExchange(&cp_owed, 40);
	}
}

int saves_on_packet(const char *buf, int len)
{
	static const char cp[] = "\xff\xff\xff\xffmw2coop_cp ", retry[] = "\xff\xff\xff\xffmw2coop_retry ", resync[] = "\xff\xff\xff\xffmw2coop_resync ";
	static const char cpok[] = "\xff\xff\xff\xffmw2coop_cpok ";
	char text[64];
	if (len > (int)sizeof(cpok) - 1 && memcmp(buf, cpok, sizeof(cpok) - 1) == 0) { // the host has this PC's checkpoint tag
		int n = len - ((int)sizeof(cpok) - 1) < (int)sizeof(text) - 1 ? len - ((int)sizeof(cpok) - 1) : (int)sizeof(text) - 1;
		memcpy(text, buf + sizeof(cpok) - 1, n);
		text[n] = 0;
		if (!strcmp(text, cp_said) && InterlockedExchange(&cp_owed, 0) > 0)
			log_printf("saves: the host has this PC's checkpoint %s", text);
		return 1;
	}
	if (qa_drop_retry() && ((len > (int)sizeof(resync) - 1 && memcmp(buf, resync, sizeof(resync) - 1) == 0) ||
				(len > (int)sizeof(retry) - 1 && memcmp(buf, retry, sizeof(retry) - 1) == 0))) {
		static int said;
		if (!said++)
			log_printf("saves: QA: the host's mw2coop_retry / mw2coop_resync packets are ignored here, as when every copy was lost");
		return 1;
	}
	if (len > (int)sizeof(resync) - 1 && memcmp(buf, resync, sizeof(resync) - 1) == 0) { // the host loads the last common checkpoint (saves_resync): so does this PC
		int n = len - ((int)sizeof(resync) - 1) < (int)sizeof(text) - 1 ? len - ((int)sizeof(resync) - 1) : (int)sizeof(text) - 1;
		memcpy(text, buf + sizeof(resync) - 1, n);
		text[n] = 0;
		static DWORD said_at;
		if (GetTickCount() - said_at > 5000) { // (sent three times)
			said_at = GetTickCount();
			log_printf("saves: the host loads the last common checkpoint %s to bring the games together (this PC's %s)", text, own_tag[0] ? own_tag : "none");
			game_cbuf_addtext("set mw2coop_retry load\n"); // read by fast_restart_cmd when the host's map restart (coopRestart) comes
			netwatch_resync_started();
		}
		return 1;
	}
	if (len > (int)sizeof(cp) - 1 && memcmp(buf, cp, sizeof(cp) - 1) == 0) {
		int n = len - ((int)sizeof(cp) - 1) < (int)sizeof(text) - 1 ? len - ((int)sizeof(cp) - 1) : (int)sizeof(text) - 1;
		memcpy(text, buf + sizeof(cp) - 1, n);
		text[n] = 0;
		if (strcmp(partner_tag, text) != 0) { // (sent three times: logged once)
			lstrcpynA(partner_tag, text, sizeof(partner_tag));
			log_printf("saves: the partner's checkpoint %s (this PC's %s)", partner_tag, own_tag[0] ? own_tag : "none");
		}
		if (game_peek(RVA_PARTY_IS_HOST, 1) && net_partner_has_token()) { // (the client says it again until this answer comes)
			char ok[96];
			snprintf(ok, sizeof(ok), "mw2coop_cpok %s", text);
			net_send_mod(ok);
		}
		return 1;
	}
	if (len > (int)sizeof(retry) - 1 && memcmp(buf, retry, sizeof(retry) - 1) == 0) {
		int n = len - ((int)sizeof(retry) - 1) < (int)sizeof(host_decision) - 1 ? len - ((int)sizeof(retry) - 1) : (int)sizeof(host_decision) - 1;
		const DWORD before = host_decision_at;
		char was[sizeof(host_decision)];
		lstrcpynA(was, host_decision, sizeof(was));
		memcpy(host_decision, buf + sizeof(retry) - 1, n);
		host_decision[n] = 0;
		host_decision_at = GetTickCount();
		if (strcmp(was, host_decision) != 0 || host_decision_at - before > 2000) // (sent three times: logged once)
			log_printf("saves: the host's failed mission: %s", host_decision);
		return 1;
	}
	return 0;
}

// ---- a divergence goes back to the last checkpoint both PCs took before it (netwatch.c; owner 2026-11-19: "add a way to bring the world back in sync",
// rather than the host's world held while the other player loads it, as the Cyberpunk 2077 co-op mod Nightcoop does)
// The lockstep has nothing that brings two simulations together once they differ. A checkpoint both PCs took in the same frame BEFORE the first differing
// frame holds the same world on both: both load their own copy, as after a failed mission (the host's fast_restart with mw2coop_retry "load", the client's
// on the coopRestart it sends), and play on from there together. The host decides (the client found the divergence and sent its level time): the checkpoints'
// tags must be the same and older than that time, saves on (the official 32-bit exe cannot load them). The same checkpoint is loaded for this at most twice in
// a row: when the games go apart again after it (the cause is still in the world), the players are told to restart the level.
static int supported; // (defined below: the game's checkpoints can be loaded in a co-op session on this build)
static char resync_tag[64];
static int resync_count;
static DWORD resync_at;
static int tag_level_time(const char *tag) // <map>_<level time>_<net|split>
{
	const char *kind = strrchr(tag, '_');
	if (!kind || kind == tag)
		return -1;
	const char *p = kind - 1;
	while (p > tag && *p != '_')
		p--;
	return *p == '_' ? atoi(p + 1) : -1;
}
static volatile LONG resync_gen; // netwatch_level_gen() when the load was decided
static DWORD WINAPI resync_restart(LPVOID unused)
{
	(void)unused;
	Sleep(1500); // the players read the notice first ("both PCs load the common checkpoint"), and the client has set its mw2coop_retry before the map restart reaches it
	if (netwatch_level_gen() != (unsigned)resync_gen) { // a restart or a load came meanwhile (a failed mission): it brought both games to one start, and a second one at once
		// crashed the host (2026-11-21)
		log_printf("saves: the level was restarted or loaded while the checkpoint load waited: the load is left out");
		return 0;
	}
	game_cbuf_addtext("set mw2coop_retry load\nfast_restart\n");
	return 0;
}
int saves_resync(int diverged_at, char *why, int why_size)
{
	char v[8] = "";
	if (!supported || (game_dvar_raw("mw2coop_saves", v, sizeof(v)) && v[0] == '0')) {
		snprintf(why, why_size, "the checkpoints are off in this session");
		return -1;
	}
	if (!own_tag[0] || strcmp(own_tag, partner_tag) != 0) {
		snprintf(why, why_size, "no checkpoint both PCs hold (host %s, client %s)", own_tag[0] ? own_tag : "none", partner_tag[0] ? partner_tag : "none");
		return -2;
	}
	const int t = tag_level_time(own_tag);
	if (t < 0 || t >= diverged_at) {
		snprintf(why, why_size, "the last checkpoint %s was taken at or after the divergence (level time %d)", own_tag, diverged_at);
		return -3;
	}
	if (GetTickCount() - resync_at < 15000)
		return 0; // one is on its way
	if (!strcmp(resync_tag, own_tag) && resync_count >= 2) {
		snprintf(why, why_size, "the games went apart again after loading checkpoint %s twice", own_tag);
		return -4;
	}
	resync_count = strcmp(resync_tag, own_tag) ? 1 : resync_count + 1;
	lstrcpynA(resync_tag, own_tag, sizeof(resync_tag));
	resync_at = GetTickCount();
	char text[96];
	snprintf(text, sizeof(text), "mw2coop_resync %s", own_tag);
	send_thrice(text);
	log_printf("saves: the games differ from level time %d on: both PCs load checkpoint %s (taken at %d, load %d of it for this)", diverged_at, own_tag, t, resync_count);
	InterlockedExchange(&resync_gen, (LONG)netwatch_level_gen());
	CloseHandle(CreateThread(NULL, 0, resync_restart, NULL, 0, NULL));
	return 1;
}

// ---- a failed mission goes back to the last checkpoint
// maps\_mw2coop::mission_failed() sets mw2coop_retry ("load", or "restart" with mw2coop_saves 0) on both machines, then the host runs fast_restart; the map
// restart sends the client coopRestart, on which the client runs fast_restart too (0x22f990). The server command's handler is replaced: with "load" it runs
// loadgame_continue_missionfailed, so both machines load their own copy of the same save (or both restart the level when it has none).
static void (*fast_restart_orig)(void);
static void fast_restart_cmd(void)
{
	netwatch_level_switch();
	char v[16];
	const int net_host = *(base + XR(RVA_COOP_FLAG)) && !native_split_active() && game_peek(RVA_PARTY_IS_HOST, 1);
	const int net_client = *(base + XR(RVA_COOP_FLAG)) && !native_split_active() && !game_peek(RVA_PARTY_IS_HOST, 1);
	// the client follows the host's word (it came with the restart command that started this, or in a mw2coop_retry packet): "load" also when this PC's own
	// mw2coop_retry was not set (a lost mw2coop_resync left the client restarting the level while the host loaded its checkpoint)
	const int host_loads = net_client && host_decision_at && GetTickCount() - host_decision_at < 20000 && strcmp(host_decision, "load") == 0;
	if (host_loads) {
		if (!game_dvar_raw("mw2coop_retry", v, sizeof(v)) || strcmp(v, "load") != 0)
			log_printf("saves: the host loads its checkpoint and this PC was not told before the restart came: it loads its own %s", own_tag[0] ? own_tag : "(none)");
		host_decision_at = 0;
	}
	if (!host_loads && (!game_dvar_raw("mw2coop_retry", v, sizeof(v)) || strcmp(v, "load") != 0)) {
		// A network host's plain map restart: the client is told so before the restart reaches it. A client whose mw2coop_retry was set to "load" by a
		// resync (mw2coop_resync, saves_resync) would load its checkpoint on this restart while this PC restarts the level (Second Sun, network tour
		// 2026-11-23: a divergence reported at a section change, the host's own restart 20 ms later overtook the resync's load; the client loaded, the
		// host restarted, and 10 s later the host dropped the client with COOP_CLIENTDROP). The client follows a "restart" from the host (host_decision).
		if (net_host) {
			send_thrice("mw2coop_retry restart");
			ride_set('R');
		}
		fast_restart_orig();
		return;
	}
	const int network = *(base + XR(RVA_COOP_FLAG)) && !native_split_active();
	const int again = restart_req_time && last_load_req_time && abs(restart_req_time - last_load_req_time) < 300 && !strcmp(last_load_tag, own_tag) &&
			  (!network || game_peek(RVA_PARTY_IS_HOST, 1));
	// (no load since the failure before: the level has no checkpoint in memory and restarted, and it does so again below either way)
	const int since_load = loaded_at_time > 0 && restart_req_time >= loaded_at_time ? restart_req_time - loaded_at_time : -1;
	static int no_bound = -1;
	if (no_bound < 0)
		no_bound = GetEnvironmentVariableA("MW2COOP_QA_NODOOMBOUND", NULL, 0) != 0;
	const int doomed = again && (since_load < 0 || since_load <= DOOM_AFTER_MS || no_bound);
	if (again && !doomed)
		log_printf("saves: the mission failed again at the same moment (game time %d), but %d ms after checkpoint %s was loaded: a timer of the level's, not the "
			   "checkpoint: it is loaded again", restart_req_time, since_load, own_tag[0] ? own_tag : "(no tag)");
	if (doomed) {
		log_printf("saves: the mission failed again at the same moment (game time %d, %d ms after checkpoint %s was loaded): the checkpoint leads to the failure, the "
			   "level restarts at its start point%s", restart_req_time, since_load, own_tag[0] ? own_tag : "(no tag)",
			   no_bound && since_load > DOOM_AFTER_MS ? " (QA: at any time after the load)" : "");
		last_load_req_time = 0;
		restart_req_time = 0;
		if (network) {
			send_thrice("mw2coop_retry restart");
			ride_set('R');
		}
		game_cbuf_addtext("set mw2coop_retry \"\"\n");
		fast_restart_orig();
		return;
	}
	last_load_req_time = restart_req_time;
	lstrcpynA(last_load_tag, own_tag, sizeof(last_load_tag));
	restart_req_time = 0;
	loaded_at_time = 0; // (the load that follows sets it)
	if (network && game_peek(RVA_PARTY_IS_HOST, 1)) {
		const int same = !partner_tag[0] || strcmp(partner_tag, own_tag) == 0;
		send_thrice(same ? "mw2coop_retry load" : "mw2coop_retry restart");
		if (!same) {
			log_printf("saves: the checkpoints differ (host %s, client %s): both restart the level at its start point", own_tag, partner_tag);
			game_cbuf_addtext("set mw2coop_retry \"\"\n");
			ride_set('R');
			fast_restart_orig();
			return;
		}
		if (!partner_tag[0])
			log_printf("saves: the client's checkpoint is not known (no packet): loading this PC's %s", own_tag[0] ? own_tag : "none");
	} else if (network && host_decision_at && GetTickCount() - host_decision_at < 20000 && strcmp(host_decision, "restart") == 0) {
		log_printf("saves: the host restarts the level (a plain restart, or the checkpoints differ: this PC's %s)", own_tag);
		host_decision_at = 0;
		game_cbuf_addtext("set mw2coop_retry \"\"\n");
		fast_restart_orig();
		return;
	}
	uint8_t *slot = *(uint8_t **)(base + XR(RVA_SAVE_COMMITTED));
	int same_map = slot && *(int *)(slot + 4) == *(int *)(base + XR(RVA_MAP_CHECKSUM)) && slot[0x3e0];
	log_printf("saves: fast_restart after a failed mission: %s", same_map ? "the last checkpoint is loaded" : "no checkpoint of this map in memory, the level restarts");
	game_cbuf_addtext("set mw2coop_retry \"\"\n");
	if (net_host)
		ride_set(same_map ? 'L' : 'R'); // (what this PC does now)
	if (!same_map) {
		// A plain map restart, not loadgame_continue_missionfailed: without this map's commit in memory that one looks for the map's save ON DISK (0x22c6c0:
		// 0x1adc50 opens players\save\<name>.svg and checks its header, 0x22c340 restarts the map loading it). That is the player's own single-player save of
		// the map, or an old one, of another session or build: the host on Roadkill (roadkill.svg of 2026-11-13) on 2026-11-21 and the client on S.S.D.D.
		// (trainer.svg of 2026-11-17) on 2026-11-23 crashed in that load's entity spawn (rva 0x220d8c, the field name lookup 0x220d70 under 0x19a820).
		fast_restart_orig();
		return;
	}
#ifndef _WIN64
	if (GetEnvironmentVariableA("MW2COOP_HASHDIFF", NULL, 0))
		hash_ranges_diff();
#endif
	((void (*)(void))(base + XR(RVA_LOADGAME_MF_FN)))();
}

static void map_cmd(void);
static void (*map_orig)(void);

static DWORD WINAPI fast_restart_wait(LPVOID unused)
{
	(void)unused;
	cmd_function_t *node = (cmd_function_t *)(base + XR(RVA_SV_CMD_FAST_RESTART));
	for (int i = 0; i < 600; i++) { // the server registers its commands once, early
		if (node->function == (void (*)(void))(base + XR(RVA_FAST_RESTART_FN))) {
			fast_restart_orig = node->function;
			node->function = fast_restart_cmd;
			log_printf("saves: fast_restart goes back to the last checkpoint after a failed mission");
			cmd_function_t *map = (cmd_function_t *)(base + XR(RVA_SV_CMD_MAP)); // (registered by the same function, 0x22bef0)
			if (map->function == (void (*)(void))(base + XR(RVA_MAP_FN))) {
				map_orig = map->function;
				map->function = map_cmd;
				log_printf("saves: the map command starts a continued session from its checkpoint");
			} else
				log_printf("saves: the server's map command was not found (%p): Continue starts at the start point", (void *)map->function);
			return 0;
		}
		if (node->function == fast_restart_cmd)
			return 0;
		Sleep(100);
	}
	log_printf("saves: the server's fast_restart command was not found (%p): a failed mission restarts the level", (void *)node->function);
	return 0;
}

// ---- a co-op checkpoint stays in memory
// A committed save also goes to disk (0x1af150 -> 0x1adce0: players\save\<map>.svg, save\autosave\<map>-<name>.svg), unless 0x233d90 says not to: arcade mode,
// Spec Ops, or a running server with sv_saveOnStartMap 0, which is how the co-op session had it while the mod turned the game's saves off. With them on, a
// co-op campaign wrote its checkpoints over the player's single player saves of that level (the 32-bit split screen's console log 2026-11-17: "Writing
// savegame ... to file save\estate.svg"). In a co-op session the write is left out; the checkpoint is loaded from memory. The game's own temporary save of a
// vid_restart / snd_restart (internal/...) is still written: the restart loads it back from the disk.
#ifdef _WIN64
static const uint32_t commit_write_sites[] = {RVA_COMMIT_SITE_1, RVA_COMMIT_SITE_2, RVA_COMMIT_SITE_3, RVA_COMMIT_SITE_4};
#endif
// (32 bits: the function itself, from its 13th byte: the iw4x-sp exe reached it from another place than the two calls of the official one, and the level's autosaves
// went to players\save\autosave there; QA 2026-11-17)
static uintptr_t (*commit_write_orig)(void *); // (32 bits: cdecl, the slot pushed)

// ---- snapshots: the co-op checkpoint on disk, for "Continue" in a later session
// At each co-op checkpoint both PCs write their own copy to players\save\mw2coop_<key>.svg (the key: the session dvar mw2coop_snapkey, the host's playthrough,
// progress.c) in the game's file layout (0x1adce0: the slot's first 0x480 bytes, then its data, *(slot + 0x44c) bytes from *(slot + 0x480)), and its tag
// <map>_<level time>_<net|split> next to the playthrough (lockstep: the same on both PCs). Not with the game's writer: it ends with 0x233cc0, which makes the
// file the profile's last save, and single player's "Resume game" would load the co-op checkpoint. The map command (map_cmd) loads it when a session starts.
#define SLOT_HEADER    0x480

// The dvars the mod's scripts set for this DLL are no part of a save: after a load they kept what they were before it (a load in the same session), or what
// the level's main() set in its first frames, which the load then threw away (a continued session): the split screen never showed both halves (main() sets
// mw2coop_split_view 0 and leaves the 1 to a thread of the intro; QA snapsave in split screen, 2026-11-17). Their values at each checkpoint are kept (with
// the snapshot too) and set again once G_LoadGame is done (g_load_hook). Lockstep: the same values on both PCs.
// ui_deadquote and mw2coop_deadscreen: a failed mission's death quote and the mark that opened the dead screen (maps\_mw2coop::mission_failed, deadquote.c) go
// back to the checkpoint's (none, or a hint the level set ahead), which closes the dead screen after "back to the last checkpoint".
// mw2coop_look_b0 ...: the models the looks add-on's copies of the players' models and first-person hands copy (maps\_mw2coop_looks::player_models,
// hands_copies), which a continued session needs before its load (map_cmd: transplant_look_sources), with or without the add-on now.
static const char *const kept_names[] = {"mw2coop_split_view", "mw2coop_hide_names", "mw2coop_ride", "mw2coop_fov_pilot", "ui_deadquote", "mw2coop_deadscreen",
					  "mw2coop_look_b0", "mw2coop_look_h0", "mw2coop_look_b1", "mw2coop_look_h1", "mw2coop_look_v0", "mw2coop_look_v1"};
static char kept[1024]; // "set <name> \"<value>\"\n" for each, ready for the command buffer
static void keep_dvars(void)
{
	int n = 0;
	kept[0] = 0;
	for (size_t i = 0; i < sizeof(kept_names) / sizeof(kept_names[0]); i++) {
		char v[128] = "";
		game_dvar_raw(kept_names[i], v, sizeof(v));
		v[strcspn(v, "\"\r\n;")] = 0;
		n += snprintf(kept + n, sizeof(kept) - (size_t)n, "set %s \"%s\"\n", kept_names[i], v);
		if (n >= (int)sizeof(kept)) {
			kept[0] = 0;
			return;
		}
	}
}

static void snapshot_write(const uint8_t *slot)
{
	char map[64] = "", key[48] = "", tag[64];
	game_dvar_raw("mapname", map, sizeof(map));
	snprintf(tag, sizeof(tag), "%s_%d_%s", map, *(const int *)(base + XR(RVA_LEVEL_TIME)), native_split_active() ? "split" : "net");
	saves_note_checkpoint(tag);
	keep_dvars();
	if (!game_dvar_raw("mw2coop_snapkey", key, sizeof(key)) || !key[0] || strpbrk(key, "\\/:. "))
		return;
	const int size = *(const int *)(slot + 0x44c);
	const uint8_t *data = *(const uint8_t *const *)(slot + SLOT_HEADER);
	if (!data || size <= 0 || size > 0x100000)
		return;
	static uint8_t header[SLOT_HEADER];
	memcpy(header, slot, sizeof(header));
	snprintf((char *)header + 0x3e0, 0x40, "save\\mw2coop_%s.svg", key);
	char dir[MAX_PATH], tmp[MAX_PATH], file[MAX_PATH];
	DWORD n = GetModuleFileNameA(NULL, dir, sizeof(dir));
	while (n && dir[n - 1] != '\\')
		n--;
	dir[n] = 0;
	snprintf(tmp, sizeof(tmp), "%splayers\\save\\mw2coop_%s.tmp", dir, key);
	snprintf(file, sizeof(file), "%splayers\\save\\mw2coop_%s.svg", dir, key);
	FILE *f = fopen(tmp, "wb");
	int ok = f && fwrite(header, 1, sizeof(header), f) == sizeof(header) && fwrite(data, 1, (size_t)size, f) == (size_t)size;
	if (f)
		ok = (fclose(f) == 0) && ok;
	if (!ok || !MoveFileExA(tmp, file, MOVEFILE_REPLACE_EXISTING)) {
		log_printf("saves: the checkpoint %s could not be written to %s", tag, file);
		DeleteFileA(tmp);
		return;
	}
	const int host = native_split_active() || (int)game_peek(RVA_PARTY_IS_HOST, 1);
	progress_snapshot_note(key, tag, kept, host);
	log_printf("saves: checkpoint %s kept for Continue (players\\save\\mw2coop_%s.svg, %d bytes)", tag, key, size + SLOT_HEADER);
}

// ---- saveshare.c: this PC's checkpoint file of a playthrough read whole (its length, 0 for none), and the host's put in its place
static void snapshot_paths(const char *key, char *tmp, char *file, char *old)
{
	char dir[MAX_PATH];
	DWORD n = GetModuleFileNameA(NULL, dir, sizeof(dir));
	while (n && dir[n - 1] != '\\')
		n--;
	dir[n] = 0;
	snprintf(tmp, MAX_PATH, "%splayers\\save\\mw2coop_%s.tmp", dir, key);
	snprintf(file, MAX_PATH, "%splayers\\save\\mw2coop_%s.svg", dir, key);
	snprintf(old, MAX_PATH, "%splayers\\save\\mw2coop_%s.old", dir, key);
}

int saves_snapshot_read(const char *key, uint8_t *out, int most)
{
	char tmp[MAX_PATH], file[MAX_PATH], old[MAX_PATH];
	if (!key[0] || strpbrk(key, "\\/:. "))
		return 0;
	snapshot_paths(key, tmp, file, old);
	FILE *f = fopen(file, "rb");
	if (!f)
		return 0;
	const int n = (int)fread(out, 1, (size_t)most, f);
	const int more = fgetc(f) != EOF;
	fclose(f);
	return more ? 0 : n;
}

int saves_snapshot_put(const char *key, const uint8_t *data, int len)
{
	char tmp[MAX_PATH], file[MAX_PATH], old[MAX_PATH];
	if (!key[0] || strpbrk(key, "\\/:. ") || len <= SLOT_HEADER)
		return 0;
	snapshot_paths(key, tmp, file, old);
	char dir[MAX_PATH];
	lstrcpynA(dir, file, sizeof(dir));
	*strrchr(dir, '\\') = 0;
	CreateDirectoryA(dir, NULL); // (players\save: there on a PC that has saved before; players itself is the game's)
	FILE *f = fopen(tmp, "wb");
	int ok = f && fwrite(data, 1, (size_t)len, f) == (size_t)len;
	if (f)
		ok = (fclose(f) == 0) && ok;
	if (ok && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) // the copy this PC had stays beside it
		MoveFileExA(file, old, MOVEFILE_REPLACE_EXISTING);
	if (!ok || !MoveFileExA(tmp, file, MOVEFILE_REPLACE_EXISTING)) {
		DeleteFileA(tmp);
		return 0;
	}
	return 1;
}

// 1 if every line is one keep_dvars writes: set <a kept name> "<a value without a quote, a semicolon or a control character>"
int saves_kept_ok(const char *text)
{
	while (*text) {
		const char *end = strchr(text, '\n');
		if (!end || strncmp(text, "set ", 4) != 0)
			return 0;
		const char *name = text + 4, *sp = memchr(name, ' ', (size_t)(end - name));
		int known = 0;
		for (size_t i = 0; sp && i < sizeof(kept_names) / sizeof(kept_names[0]); i++)
			known |= strlen(kept_names[i]) == (size_t)(sp - name) && !strncmp(kept_names[i], name, (size_t)(sp - name));
		if (!known || sp[1] != '"' || end - sp < 3 || end[-1] != '"')
			return 0;
		for (const char *c = sp + 2; c < end - 1; c++)
			if (*c == '"' || *c == ';' || (unsigned char)*c < 0x20 || (unsigned char)*c == 0x7f)
				return 0;
		text = end + 1;
	}
	return 1;
}

static uintptr_t commit_write_hook(void *slot)
{
	const char *name = (const char *)slot + 0x3e0;
	if ((native_split_active() || *(base + XR(RVA_COOP_FLAG))) && !strstr(name, "internal")) {
		static int told;
		if (!told++)
			log_printf("saves: co-op checkpoints stay in memory, not written over the single player saves ('%.60s')", name);
		snapshot_write((const uint8_t *)slot);
		return 0;
	}
	return commit_write_orig(slot);
}

// A session that continues a playthrough starts by loading its snapshot on both PCs: the lobby (menus.c) sets mw2coop_snapload 1 only when the partner's copy
// has the host's tag, and the start packet takes it to the client. Both PCs start the level with the map command (the party's 0x22e1a0: "map <coop_mapName>");
// with mw2coop_snapload the map command is given the snapshot instead (its handler 0x22cb70 takes a .svg: it reads the map from the file's header and starts
// the server with a saved game), and the name G_InitGame loads (0xf4e140, set by 0x1819e0) is the file.
static void (*map_orig)(void);
static char loading_key[48]; // the snapshot the map command gave the game, until G_LoadGame is done with it (g_load_hook); saves_on_drop

void saves_on_drop(const char *reason)
{
	if (!loading_key[0] || !reason)
		return;
	char low[64];
	lstrcpynA(low, reason, sizeof(low));
	CharLowerA(low);
	if (!strstr(low, "save game") && !strstr(low, "savegame")) // (the game's own load errors: "Save game saved with different script files", "G_LoadGame: ...")
		return;
	progress_snapshot_refuse(loading_key);
	log_printf("saves: the game refused the checkpoint of %s ('%s'): it is not loaded again, the session goes on from the mission's start point", loading_key, reason);
	loading_key[0] = 0;
}

static void map_cmd(void)
{
	netwatch_level_switch();
	char v[8] = "", key[48] = "";
	if (game_dvar_raw("mw2coop_snapload", v, sizeof(v)) && strcmp(v, "1") == 0 && game_dvar_raw("mw2coop_snapkey", key, sizeof(key)) && key[0]) {
		char tag[64] = "", want[80];
		const char *map = game_sv_cmd_argv(1);
		const size_t ml = strlen(map);
		game_cbuf_addtext("set mw2coop_snapload 0\n");
		snprintf(want, sizeof(want), "_%s", native_split_active() ? "split" : "net");
		const size_t tl = progress_snapshot_tag(key, tag, sizeof(tag)) ? strlen(tag) : 0;
		if (ml && tl > ml + strlen(want) && strncmp(tag, map, ml) == 0 && tag[ml] == '_' && strcmp(tag + tl - strlen(want), want) == 0) {
			lstrcpynA(loading_key, key, sizeof(loading_key));
			static char file[96];
			snprintf(file, sizeof(file), "save/mw2coop_%s.svg", key);
			lstrcpynA((char *)(base + XR(RVA_LOAD_NAME)), file, 0x40);
			const char *old = game_sv_cmd_set_argv(1, file);
			progress_snapshot_extra(key, kept, sizeof(kept)); // (set again when the load is done: g_load_hook)
			transplant_look_sources(kept);
			log_printf("saves: the session goes on from the checkpoint %s (%s)", tag, file);
			map_orig();
			if (old)
				game_sv_cmd_set_argv(1, old);
			return;
		}
		log_printf("saves: no checkpoint of '%s' under %s on this PC (tag '%s'): the level starts at its start point", map, key, tag);
	}
	map_orig();
}

// ---- after a load the mod's dvars of the checkpoint are set again (keep_dvars); on 64 bits the trace counts the bytes too
#ifdef _WIN64
#define LOAD_CC
#else
#define LOAD_CC __attribute__((fastcall)) // (32 bits: G_LoadGame 0x5c6d20 takes its save in ECX)
#endif
static void(LOAD_CC *g_load_orig)(void *);
#ifdef _WIN64
static int trace_on(void);
static void trace_begin(int op, const char *what);
static void trace_end_load(void);
#endif
static void LOAD_CC g_load_hook(void *f)
{
#ifdef _WIN64
	int on = trace_on();
	if (on)
		trace_begin('r', "G_LoadGame");
#endif
	g_load_orig(f);
	loaded_at_time = *(const int *)(base + XR(RVA_LEVEL_TIME)); // the level time the save was begun at: the level goes on from here
	log_printf("saves: the level goes on from level time %d", loaded_at_time);
	const int continued = loading_key[0] != 0;
	loading_key[0] = 0; // (the load went through; an error of the game's ends it before this line)
#ifdef _WIN64
	if (on)
		trace_end_load();
#endif
	if (kept[0] && (native_split_active() || *(base + XR(RVA_COOP_FLAG)))) { // the scripts' dvars for this DLL as they were at the checkpoint (keep_dvars)
		game_cbuf_addtext(kept);
		log_printf("saves: the mod's dvars of the checkpoint set again after the load");
	}
	if (continued)
		looks_after_continue(); // (the looks add-on: the players wear their kept choice)
	// QA (dvar mw2coop_qa_loaddelay <ms>, set on the host only, e.g. by qa_pair.sh's MW2COOP_QA_LATE): the host holds its first frame after a checkpoint load,
	// so the client finishes its load first (netwatch.c wait_for_frame; the Favela drop of 2026-11-23)
	char qd[16];
	if (game_dvar_raw("mw2coop_qa_loaddelay", qd, sizeof(qd)) && atoi(qd) > 0 && game_peek(RVA_PARTY_IS_HOST, 1)) {
		log_printf("saves: QA: the host waits %d ms after the load", atoi(qd));
		Sleep((DWORD)atoi(qd));
	}
}

#ifdef _WIN64
// ---- trace (dvar mw2coop_saves 1, 64 bits): the bytes G_SaveGame writes and G_LoadGame reads, by the place in either function that asked for them. For each
// place, the first time it is reached the bytes so far are logged; a save and the load of it must list the same numbers in the same order (the place in the
// per local client part 0xc95f0 is logged by itself). Only the main thread saves.
#define RVA_MEM_WRITE   0x270c90 // void (memfile *, int size, const void *src)
#define RVA_MEM_READ    0x26feb8 // void (memfile *, int size, void *dst), past its test edx / jz (the first 8 bytes)
#define RVA_G_SAVEGAME  0x180cf0
#define RVA_G_SAVE_END  0x1819e0
#define RVA_G_LOADGAME  0x17f8e0
#define RVA_G_LOAD_END  0x180930
#define RVA_SITE_SAVE_CALL 0x181b45 // the call of G_SaveGame in 0x181a00
#define SITE_SAVE_CALL  RVA_SITE_SAVE_CALL

static void (*mem_write_orig)(void *, int, const void *);
static void (*mem_read_orig)(void *, int, void *);
static void (*g_save_orig)(int, void *);

#define MAX_SITES 400
static struct {
	int op; // 0 none, 'w' save, 'r' load
	unsigned total;
	unsigned n;
	uint32_t site[MAX_SITES];
} tr;

static int trace_on(void)
{
	char v[8];
	return game_dvar_raw("mw2coop_saves", v, sizeof(v)) && v[0] == '1';
}

// the place inside [lo, hi) the stack passes through, as an rva; 0 when none
static uint32_t site_of(uint32_t lo, uint32_t hi)
{
	void *frames[24];
	USHORT n = RtlCaptureStackBackTrace(2, 24, frames, NULL);
	for (USHORT i = 0; i < n; i++) {
		uintptr_t a = (uintptr_t)frames[i];
		if (a >= (uintptr_t)base + lo && a < (uintptr_t)base + hi)
			return (uint32_t)(a - (uintptr_t)base);
	}
	return 0;
}

static void note(int op, int size)
{
	if (tr.op != op || size <= 0)
		return;
	uint32_t site = site_of(XR(0xc95f0), XR(0xc99c0));
	if (!site)
		site = op == 'w' ? site_of(XR(RVA_G_SAVEGAME), XR(RVA_G_SAVE_END)) : site_of(XR(RVA_G_LOADGAME), XR(RVA_G_LOAD_END));
	unsigned i;
	for (i = 0; i < tr.n && tr.site[i] != site; i++)
		;
	if (i == tr.n && tr.n < MAX_SITES) {
		tr.site[tr.n++] = site;
		log_printf("saves: %c #%u site 0x%x at %u bytes", op, tr.n, site, tr.total);
	}
	tr.total += (unsigned)size;
}

static void mem_write_hook(void *f, int size, const void *src)
{
	note('w', size);
	mem_write_orig(f, size, src);
}

static void mem_read_hook(void *f, int size, void *dst)
{
	note('r', size);
	mem_read_orig(f, size, dst);
}

static void trace_begin(int op, const char *what)
{
	memset(&tr, 0, sizeof(tr));
	tr.op = op;
	log_printf("saves: %s begins (slots %d/%d, %d/%d)", what, *(int *)(base + XR(0x540bb0)), *(uint16_t *)(base + XR(0x540bb8)),
		   *(int *)(base + XR(0x540bb0) + 0x2650), *(uint16_t *)(base + XR(0x540bb8) + 0x2650));
}

static void g_save_hook(int a, void *f)
{
	int on = trace_on();
	if (on)
		trace_begin('w', "G_SaveGame");
	g_save_orig(a, f);
	if (on) {
		log_printf("saves: G_SaveGame wrote %u bytes from %u places", tr.total, tr.n);
		tr.op = 0;
	}
}

static void trace_end_load(void)
{
	log_printf("saves: G_LoadGame read %u bytes from %u places", tr.total, tr.n);
	tr.op = 0;
}

static int trace_install(void)
{
	static const uint8_t write_bytes[14] = {0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x48, 0x83, 0xec, 0x40, 0x80, 0x79, 0x21, 0x00};
	static const uint8_t read_bytes[15] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x20};
	int ok = hook_function(base + XR(RVA_MEM_WRITE), write_bytes, sizeof(write_bytes), (void *)mem_write_hook, (void **)&mem_write_orig);
	ok += hook_function(base + XR(RVA_MEM_READ), read_bytes, sizeof(read_bytes), (void *)mem_read_hook, (void **)&mem_read_orig);
	ok += hook_call(base + XR(SITE_SAVE_CALL), (void *)g_save_hook, (void **)&g_save_orig);
	return ok;
}
#endif

static int supported; // the game's checkpoints can be loaded in a co-op session on this build

int saves_supported(void)
{
	return supported;
}

#ifndef _WIN64
// QA (env MW2COOP_HASHDIFF): the hashed ranges compared with the exe on disk at the start of a level too, from a thread a few seconds after the call
static DWORD WINAPI hashdiff_later(LPVOID unused)
{
	(void)unused;
	for (int i = 0; i < 6; i++) {
		Sleep(15000);
		hash_ranges_diff();
	}
	return 0;
}
#endif

void saves_install(void)
{
	base = (uint8_t *)GetModuleHandleA(NULL);
#ifndef _WIN64
	if (GetEnvironmentVariableA("MW2COOP_HASHDIFF", NULL, 0)) {
		HANDLE t = CreateThread(NULL, 0, hashdiff_later, NULL, 0, NULL);
		if (t)
			CloseHandle(t);
	}
	// The official 32-bit exe quits with 0x8000dead when it loads a save, in single player too and with no co-op code of ours in the hashed ranges (QA 2026-11-17:
	// nativesave in split screen and network co-op, and loadgame_continue in plain single player on mw2-32-b, all quit right after G_LoadGame restored the saved
	// dvars; MW2COOP_HASHDIFF found no differing byte in the four known hashed ranges). Until that is understood the 32-bit builds keep the game's saves off and
	// restart a failed mission at its start point; the hooks below stay for when it is (env MW2COOP_SAVES32 turns them on for a test).
	// The iw4x-sp client's exe has no such check: there the game's saves work (QA nativesave on mw2-iw4x-b, split screen, 2026-11-17).
	if (!game_is_iw4x() && !GetEnvironmentVariableA("MW2COOP_SAVES32", NULL, 0))
		game_cbuf_addtext("set mw2coop_saves 0\n");
	else
		supported = 1;
#else
	supported = 1;
#endif
	if (!addr_resolved(RVA_SV_CMD_FAST_RESTART) || !addr_resolved(RVA_FAST_RESTART_FN) || !addr_resolved(RVA_LOADGAME_MF_FN) ||
	    !addr_resolved(RVA_SAVE_COMMITTED) || !addr_resolved(RVA_MAP_CHECKSUM)) {
		log_printf("saves: this build's save functions are not known: the game's checkpoints stay off, a failed mission restarts the level");
		game_cbuf_addtext("set mw2coop_saves 0\n"); // (a session dvar: the host sends it to the client, so both machines leave them off)
		supported = 0;
		return;
	}
	CloseHandle(CreateThread(NULL, 0, fast_restart_wait, NULL, 0, NULL));
	int fixes = 0;
	if (!GetEnvironmentVariableA("MW2COOP_NOSAVEFIX", NULL, 0)) { // (QA bisect)
		fixes = hook_call(base + XR(SITE_RING_CALL), (void *)clc_ring_hook, (void **)&clc_ring_orig);
		fixes += hook_call(base + XR(SITE_SEQ_CALL), (void *)cgs_seq_hook, (void **)&cgs_seq_orig);
	}
	log_printf("saves: split screen client blocks of a save, %d of 2 calls", fixes);
	if (supported) { // (the official 32-bit exe, whose saves stay off, keeps these code bytes as they are)
		int writes = 0, nsites = 1;
#ifdef _WIN64
		nsites = (int)(sizeof(commit_write_sites) / sizeof(commit_write_sites[0]));
		for (int i = 0; i < nsites; i++) {
			void *orig = NULL;
			if (hook_call(base + XR(commit_write_sites[i]), (void *)commit_write_hook, &orig)) {
				commit_write_orig = (uintptr_t (*)(void *))orig; // (the same callee at every site)
				writes++;
			}
		}
#else
		static const uint8_t body[11] = {0x56, 0x8b, 0x74, 0x24, 0x08, 0x8b, 0x86, 0xa4, 0x04, 0x00, 0x00}; // push esi; mov esi, [esp+8]; mov eax, [esi+0x4a4]
		writes = hook_function(base + XR(REF_COMMIT_BODY), body, sizeof(body), (void *)commit_write_hook, (void **)&commit_write_orig);
#endif
		log_printf("saves: co-op checkpoints kept off the disk at %d of %d places", writes, nsites);
		log_printf("saves: the checkpoint's dvars after a load: %s",
			   hook_call(base + XR(SITE_LOAD_CALL), (void *)g_load_hook, (void **)&g_load_orig) ? "hooked" : "NOT hooked");
	}
#ifdef _WIN64
	log_printf("saves: save trace hooks %d of 3 (on with dvar mw2coop_saves 1)", trace_install());
#endif
}
