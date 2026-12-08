// The dead screen of a failed co-op mission: the game's own, as single player shows it (owner, 2026-12-08: the black screen alone was too plain; both players
// must see the same quote; "take the original's logic whole and use it").
//
// The original: MissionFailed() (64-bit rva 0x1939f0) calls the death's screen function (rva 0x15f980, also the player's death, 0x15be30) and marks the
// failure. That function sets g_reloading, starts the reload timer (now + g_deathDelay, 3000 ms of real time) and sends every client "snd_fade 0 <delay>",
// "clear_blur", "scr_blur <delay> 32 1 2", "time_slow <delay> 1 0.1" and "opendeadscreen <ui_deadquote>": the sound fades out, the picture blurs, the time slows
// down, and the cgame sets cg.deadquoteStartTime = cg.time, from which the HUD's owner draw 0x61 fades the quote in over hud_deathQuoteFadeTime ms. When the timer
// runs out the frame's reload check (rva 0x170e60) runs "loadgame_continue_missionfailed"; the restart and the map's start undo all of it (rva 0x170db0, from
// 0x230f50: "snd_fade 1 0", "scr_fade 0 0 0", "clear_blur", "time_slow 0 1 1", "closedeadscreen", g_reloading 0).
// In a co-op session that reload check ends at once (the so game mode), so maps\_mw2coop::mission_failed calls MissionFailed() for all of the above on both PCs
// (in lockstep) and asks the host for the restart, and this file holds the host's restart until g_deathDelay has passed since the failure, as the engine's timer
// would (deadquote_hold_restart). The script's mark (mw2coop_deadscreen, the failure's level time) tells this DLL the screen is the co-op's.
//
// The split screen (both players on one PC): one quote for both, laid out for the whole screen, as single player places it on its one picture (owner,
// 2026-12-08: "the quote must be shared by both players in the split screen"). Only player 1's context runs "opendeadscreen" (native.c's p2cmd filter), and each
// half draws its 2D with its own placement, so the game would draw the quote in player 1's half only, at the half's scale. A half's 2D is placed relative to its
// own view and cut to it, so the shared quote is made the way the level's title lines are (native.c's hudelem_hook, exp11titles): each half draws its part of
// the one quote. Player 1's call of the wrapped text draw gets the full screen's placement (the top part), and its arguments (the text, the item's rectangle,
// font, scale, colour with the fade-in's alpha, style) are kept; once the frame's cgame draw is over (player 2's frame is still the open one) the same call is
// made again, moved up by where player 2's view starts (the bottom part: native.c's cg_draw_hook -> deadquote_draw). The quote keeps single player's place, a
// little above the middle of the screen: the game's death hints (a grenade's icon and pointer, a burning car's icon) go under it, and the _load patch marks them
// so that they are laid out once over the whole screen too.
//
//   64-bit:  the server command handler 0xb4890: "opendeadscreen" -> [0x431b08] = [0x422434] (cg.time); the owner draw in 0xaeb30, case 0x61 (0xaedab): its text
//            goes to UI_DrawWrappedText 0x25b650 (call at 0xaeeb8) with the placement of 0xdaf10 (cg.localClientNum): per client, or the full screen's 0x5e0bf0
//   32-bit:  official 0x56d060 (VA 0x56d454: mov eax,[0x774c20]; ... mov [0x783b18],eax); iw4x-sp 1.0.159: [0x786b18] = [0x777c20]. The draw is VA 0x568e90 (cg in
//            EDI, called at VA 0x4a36b4), its text to VA 0x4bb1c0 (call at VA 0x568f63), the placement from VA 0x448a30 (per client 0x937500 + 0x6c * lc, full 0x937578)
//   Both: UI_DrawWrappedText(placement, text, rect {x, y, w, h, horizontal align, vertical align}, font, x, y, scale, colour, style, text align 1, out rect, 0)
//
// While the screen is open the game's message windows are not drawn (owner, 2026-12-08: "subtitles still show on this screen; that must not be"): the level runs on
// behind the screen, and its dialogue put its subtitles (window 2) over the quote, as could the notices (0) and the bold centre messages (1). Their draw (64-bit
// 0xcb4f0, 32-bit VA 0x4713b0; native.c's msgwin_hook sits on it in the split screen) has one call, from the HUD's owner draw: 64-bit 0x2551a3, VA 0x624047.
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "addr.h"
#include "deadquote.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "native.h"

#ifdef _WIN64
#define REF_DEADQUOTE_START 0x431b08 // int cg.deadquoteStartTime
#define REF_DQ_CG_TIME 0x422434	     // int cg.time (native.c's RVA_CG_TIME)
#define REF_DQ_WRAPPED 0x25b650	     // UI_DrawWrappedText
#define REF_DQ_WRAPCALL 0xaeeb8	     // the quote's call of it (in the owner draw 0xaeb30)
#define REF_DQ_FULLPLACE 0x5e0bf0    // the full screen's placement
#define REF_DQ_MSGWIN 0xcb4f0	     // the game message window draw
#define REF_DQ_MSGWINCALL 0x2551a3   // its one call
#else
#define REF_DEADQUOTE_START 0x383b18 // VA 0x783b18
#define REF_DQ_CG_TIME 0x374c20	     // VA 0x774c20
#define REF_DQ_WRAPPED 0x0bb1c0	     // VA 0x4bb1c0 (cdecl)
#define REF_DQ_WRAPCALL 0x168f63     // VA 0x568f63
#define REF_DQ_FULLPLACE 0x537578    // VA 0x937578
#define REF_DQ_MSGWIN 0x0713b0	     // VA 0x4713b0
#define REF_DQ_MSGWINCALL 0x224047   // VA 0x624047
#endif

static volatile LONG opened_mark; // (main thread) the mw2coop_deadscreen value (a level time, never 0) the screen is open for, 0: none
static volatile LONG opened_at;	  // (main thread) player 1's cg.time when this DLL saw the mark (0: not open)
static volatile LONG game_seen;	  // (main thread) the game's dead screen was seen open (cg.deadquoteStartTime set by "opendeadscreen")
static volatile LONG queued_at;	  // (control thread) GetTickCount when the tick was queued, 0 when it ran
static volatile LONG mark_seen, mark_seen_at; // (control thread) the newest mark and the GetTickCount it was first seen at: the failure's real time
static volatile LONG restart_held;	       // (control thread) the host's restart waits for g_deathDelay

// player 1's cg field: context 0's copy in the split screen (whichever context is live), else the one cg
static volatile int *cg_int(unsigned ref)
{
	void *p = native_ctx_addr(0, ref);
	return p ? (volatile int *)p : (volatile int *)((uint8_t *)GetModuleHandleA(NULL) + XR(ref));
}

static void close_screen(const char *why)
{
	char rl[16] = "?";
	game_dvar_raw("g_reloading", rl, sizeof(rl));
	log_printf("deadquote: the dead screen is closed (%s; g_reloading %s)", why, rl);
	InterlockedExchange(&opened_at, 0);
	InterlockedExchange(&game_seen, 0);
}

// mw2coop_deadscreen_tick (main thread): notes a new mark (the game's MissionFailed() opens its screen in the same frame), and closes when the mark is gone (the
// level's start, a checkpoint load) or the level's clock went back (the restart; the engine itself sent "closedeadscreen" then)
static void tick_f(void)
{
	InterlockedExchange(&queued_at, 0);
	char buf[32] = "";
	game_dvar_raw("mw2coop_deadscreen", buf, sizeof(buf));
	const int mark = atoi(buf);
	const int start = *cg_int(REF_DEADQUOTE_START);
	const int now = *cg_int(REF_DQ_CG_TIME);
	if (opened_at) {
		if (mark <= 0)
			close_screen("the level restarted or a checkpoint was loaded");
		else if (now < opened_at)
			close_screen("the level's clock went back");
		else if (start && !game_seen) {
			InterlockedExchange(&game_seen, 1);
			log_printf("deadquote: the game's dead screen is open (cg.deadquoteStartTime %d, %d ms of cg.time after the mark was seen)", start, (int)(start - opened_at));
		}
	}
	if (mark <= 0) {
		InterlockedExchange(&opened_mark, 0);
		return;
	}
	if (mark == opened_mark || now <= 0)
		return;
	InterlockedExchange(&opened_at, now);
	InterlockedExchange(&opened_mark, mark);
	char quote[96] = "";
	game_dvar_raw("ui_deadquote", quote, sizeof(quote));
	log_printf("deadquote: the mission failed (level time %d, quote '%s', cg.time %d%s)", mark, quote, now,
		   native_split_active() ? "; the split screen: one quote across both halves" : "");
}

static cmd_function_t tick_cmd = {NULL, "mw2coop_deadscreen_tick", NULL, NULL, tick_f CMD_NODE_FLAG};

// --- the split screen's one quote ---

typedef void (*wrapped_t)(const void *placement, const char *text, const void *rect, void *font, float x, float y, float scale, const float *color, int style,
			  int align, void *out_rect, char flag);
static wrapped_t wrapped_orig;
static struct {
	int have;
	char text[1024];
	uint8_t rect[24]; // rectDef_s: x, y, w, h (floats), horizontal and vertical align (ints)
	void *font;
	float x, y, scale, color[4];
	int style, align;
	char flag;
} kept; // (main thread)

static const void *full_placement(void)
{
	return (uint8_t *)GetModuleHandleA(NULL) + XR(REF_DQ_FULLPLACE);
}

// The quote's call of the wrapped text draw. In the split screen, player 1's half draws its part of the whole screen's quote, and the call is kept for player 2's part
// (deadquote_draw); a call in player 2's context (the game's own dead screen of his) draws nothing: his part comes from player 1's.
static void wrapped_hook(const void *placement, const char *text, const void *rect, void *font, float x, float y, float scale, const float *color, int style, int align,
			 void *out_rect, char flag)
{
	const int split = native_split_active() && text && rect && color;
	if (split && native_live_ctx() != 0)
		return;
	if (!split) {
		wrapped_orig(placement, text, rect, font, x, y, scale, color, style, align, out_rect, flag);
		return;
	}
	wrapped_orig(full_placement(), text, rect, font, x, y, scale, color, style, align, out_rect, flag);
	lstrcpynA(kept.text, text, sizeof(kept.text));
	memcpy(kept.rect, rect, sizeof(kept.rect));
	kept.font = font, kept.x = x, kept.y = y, kept.scale = scale, kept.style = style, kept.align = align, kept.flag = flag;
	memcpy(kept.color, color, sizeof(kept.color));
	kept.have = 1;
}

void deadquote_draw(void)
{
	if (!kept.have)
		return;
	kept.have = 0;
	float ox, oy;
	if (!wrapped_orig || !native_split_active() || !native_p2_view_offset(&ox, &oy))
		return;
	uint8_t out_rect[64] = {0};
	wrapped_orig(full_placement(), kept.text, kept.rect, kept.font, kept.x - ox, kept.y - oy, kept.scale, kept.color, kept.style, kept.align, out_rect, kept.flag);
	static int logged;
	if (!logged++)
		log_printf("deadquote: the split screen's quote is laid out for the whole screen, each half draws its part (rect %.0f %.0f %.0f %.0f, scale %.3f, style %d; "
			   "player 2's part moved by %.1f %.1f)",
			   (double)((const float *)kept.rect)[0], (double)((const float *)kept.rect)[1], (double)((const float *)kept.rect)[2],
			   (double)((const float *)kept.rect)[3], (double)kept.scale, kept.style, (double)ox, (double)oy);
}

// --- no message windows over the screen ---

typedef void (*msgwin_t)(int lc, int window, int x, int y, int horz, int vert, void *font, float scale, const float *color, int style, int align, int how);
static msgwin_t msgwin_orig;
static void msgwin_hook(int lc, int window, int x, int y, int horz, int vert, void *font, float scale, const float *color, int style, int align, int how)
{
	if (opened_at) {
		static int logged;
		if (!logged++)
			log_printf("deadquote: the game's message windows (subtitles, notices) are not drawn while the dead screen is open");
		return;
	}
	msgwin_orig(lc, window, x, y, horz, vert, font, scale, color, style, align, how);
}

// a call of `callee` at `site` (both reference rvas) redirected to `hook`; why: for the log
static int hook_site(unsigned site_ref, unsigned callee_ref, void *hook, void **original, const char *what)
{
	if (!addr_resolved(site_ref) || !addr_resolved(callee_ref)) {
		log_printf("deadquote: %s is not known in this build", what);
		return 0;
	}
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	uint8_t *site = base + XR(site_ref);
	if (site[0] != 0xe8 || site + 5 + *(const int32_t *)(site + 1) != base + XR(callee_ref)) {
		log_printf("deadquote: unexpected code at %s (rva 0x%x)", what, (unsigned)(site - base));
		return 0;
	}
	if (!hook_call(site, hook, original)) {
		log_printf("deadquote: %s could not be hooked", what);
		return 0;
	}
	return 1;
}

void deadquote_install(void)
{
	game_add_command(&tick_cmd);
	if (!addr_resolved(REF_DQ_FULLPLACE) || !hook_site(REF_DQ_WRAPCALL, REF_DQ_WRAPPED, (void *)wrapped_hook, (void **)&wrapped_orig, "the quote's text draw"))
		log_printf("deadquote: in the split screen each half shows its own quote");
	if (!hook_site(REF_DQ_MSGWINCALL, REF_DQ_MSGWIN, (void *)msgwin_hook, (void **)&msgwin_orig, "the message windows' draw"))
		log_printf("deadquote: subtitles may show over the dead screen");
}

// the failure's real time (control thread): the first time this PC saw each new mark; "" (the level's start, a load) forgets it
static void note_mark(void)
{
	char buf[32] = "";
	game_dvar_raw("mw2coop_deadscreen", buf, sizeof(buf));
	const int mark = atoi(buf);
	if (mark <= 0) {
		InterlockedExchange(&mark_seen, 0);
		InterlockedExchange(&mark_seen_at, 0);
	} else if (mark != mark_seen) {
		InterlockedExchange(&mark_seen, mark);
		InterlockedExchange(&mark_seen_at, (LONG)(GetTickCount() | 1));
	}
}

// ms left of the game's reload delay (g_deathDelay, 3000 by default) since the failure was seen
static int restart_wait_ms(void)
{
	char v[16] = "";
	game_dvar_raw("g_deathDelay", v, sizeof(v));
	int delay = atoi(v);
	if (delay <= 0 || delay > 15000)
		delay = 3000;
	return delay - (int)(GetTickCount() - (DWORD)mark_seen_at);
}

int deadquote_hold_restart(void)
{
	note_mark();
	if (!mark_seen_at)
		return 0;
	const int left = restart_wait_ms();
	if (left <= 0)
		return 0;
	InterlockedExchange(&restart_held, 1);
	log_printf("deadquote: the restart waits %d ms more, until g_deathDelay has passed since the failure (the game's own reload time)", left);
	return 1;
}

void deadquote_poll(void)
{
	note_mark();
	if (restart_held) {
		if (!mark_seen_at) {
			InterlockedExchange(&restart_held, 0);
			log_printf("deadquote: the held restart is dropped (the failure's mark is gone)");
		} else if (restart_wait_ms() <= 0) {
			InterlockedExchange(&restart_held, 0);
			log_printf("deadquote: g_deathDelay is over: the restart");
			game_cbuf_addtext("fast_restart\n"); // as control.c's "restart" request: SV_MapRestart sends coopRestart to the client
		}
	}
	static int ready = -1;
	if (ready < 0) {
		ready = addr_resolved(REF_DEADQUOTE_START) && addr_resolved(REF_DQ_CG_TIME);
		if (!ready)
			log_printf("deadquote: the dead screen's addresses are not known in this build: subtitles may show over it");
	}
	if (!ready)
		return;
	const int mark = mark_seen;
	if (!(mark > 0 && mark != opened_mark) && !opened_at)
		return;
	const LONG q = queued_at;
	if (q && GetTickCount() - (DWORD)q < 2000) // still in the command buffer (a buffer a level load threw away is asked again)
		return;
	InterlockedExchange(&queued_at, (LONG)(GetTickCount() | 1));
	game_cbuf_addtext("mw2coop_deadscreen_tick\n");
}
