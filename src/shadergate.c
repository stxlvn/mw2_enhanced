// A level's start waits for the renderer's shaders (owner, 2026-12-03: "keep both players on the loading screens until the compiling ends, so that there are none
// of these jerks either: for that the mod has to tie into the game's own start wait for the partner").
//
// The mod's DirectX 11 / 12 renderers compile a level's shaders, and DirectX 12 makes its pipelines, on worker threads while the level loads (src/dx/natcache.h).
// What was still open when the load ended was waited for on the level's first picture, on the render thread: the game already ran then. Alone or in the split
// screen that only held the picture. In a network game it stopped this PC's main thread with it, nothing was sent, and the partner, already in the level, saw it
// stand still; so the wait was cut to 1.5 s there and the rest was compiled while the level was played (the jerks).
//
// Now the end of the LOAD waits. The last thing a level's load does (SV_SpawnServer, 64-bit rva 0x2326a0, and the restart path 0x22c970) is to call rva 0xca600,
// which sets the local clients' connection state to 6, "in the level". Until then:
//  - the screen is the loading screen (the client frame draws the level only in state 6);
//  - the engine frame's server part does nothing but read the network (rva 0x233190 tests the state through 0xd5820), so the co-op start code (0x22e920) does
//    not run: a client has not sent "coopLoaded" yet, a host has not marked its own player loaded. The other PC therefore waits exactly as it waits for a partner
//    whose disk is slow: its level stands at the start with the game's own "waiting for the other player" text, and nothing has to be told to it.
// Both calls of 0xca600 go through gate_set_active below, which waits while the renderer says something is open (shader_gate.left) and then calls the game's
// function. While it waits the game's render thread draws the loading screen by itself, as it does while the level's files load (the main thread asks for that
// with rva 0xe950 and takes the screen back with 0xe9c0: the engine's "remote screen update", the pair SV_SpawnServer itself uses around its long steps).
//
// The partner's patience: the engine drops the session when a PC has waited coop_maxServerLoadWaitTime (90 s) for the other since its own load ended (host: rva
// 0x22eb41, client: 0x22e98a). netwatch.c raises that dvar on every PC with this mod (both builds: a DirectX 9 partner is the one who waits), and the wait here
// ends after GATE_NET_MS in a network game whatever is still open (then that is compiled when a frame needs it, as before this wait existed).
//
// Direct3D 9 (and the 32-bit build): nothing registers shader_gate.left, the hook only counts the load.
// QA: MW2COOP_NOSHADERGATE=1 switches the wait off (the first picture's wait of natcache.h is what remains); MW2COOP_QA_GATEHOLD=<ms> makes every load wait at
// least that long, as if shaders were still compiled (the partner's side of the wait, without emptying a cache).
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "addr.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "net.h"
#include "shadergate.h"

shader_gate_t shader_gate;

#define REF_SET_ACTIVE 0xca600	    // void (void): the local clients' connection state := 6
#define REF_SITE_SPAWN 0x232a59	    // its call at the end of SV_SpawnServer
#define REF_SITE_RESTART 0x22cad4   // its call in the restart path
#define REF_REMOTE_BEGIN 0xe950	    // void (void), main thread: the render thread draws the screen by itself from now on (nests)
#define REF_REMOTE_END 0xe9c0	    // void (void), main thread: ... until here (waits for the render thread's frame to end)
#define REF_CLS_STATE 0x533cb8	    // int: local client 0's connection state (4 and 7 while a level loads, 6 in the level)
#define GATE_MS 150000		    // alone and in the split screen: the shaders (natcache.h's own 90 s) and the pipelines
#define GATE_NET_MS 120000	    // with a network partner (who waits coop_maxServerLoadWaitTime at most: netwatch.c)

static uint8_t *base;
static void (*set_active_original)(void);

static void gate_wait(void)
{
	InterlockedIncrement(&shader_gate.serial);
	static int off = -1, qa_hold;
	if (off < 0) {
		const char *h = getenv("MW2COOP_QA_GATEHOLD");
		qa_hold = h ? atoi(h) : 0;
		off = getenv("MW2COOP_NOSHADERGATE") != NULL;
	}
	long (*left_fn)(long *) = shader_gate.left;
	void (*box)(int, long, long) = shader_gate.box;
	if (off || (!left_fn && qa_hold <= 0))
		return;
	// (should this call come with the client already in the level, the render thread would draw the level and not a loading screen: no wait then. The restart seen
	// in QA, a failed mission's fast_restart in the split screen, comes here in a loading state and waits like a load: 47 ms for 42 pipelines.)
	if (addr_resolved(REF_CLS_STATE) && *(volatile int *)(base + XR(REF_CLS_STATE)) == 6)
		return;
	long total = 0, left = left_fn ? left_fn(&total) : 0;
	if (left <= 0 && qa_hold <= 0)
		return;
	const long first = left;
	const int net = net_partner_known();
	const DWORD t0 = GetTickCount(), limit = net ? GATE_NET_MS : GATE_MS;
	InterlockedExchange(&shader_gate.active, 1);
	((void (*)(void))(base + XR(REF_REMOTE_BEGIN)))();
	for (;;) {
		const DWORD waited = GetTickCount() - t0;
		left = left_fn ? left_fn(&total) : 0;
		if ((left <= 0 && (int)waited >= qa_hold) || waited >= limit)
			break;
		if (waited >= 400 && box && left > 0)
			box(1, left, total);
		Sleep(10);
	}
	if (box)
		box(0, 0, 0);
	((void (*)(void))(base + XR(REF_REMOTE_END)))();
	InterlockedExchange(&shader_gate.active, 0);
	log_printf("shadergate: the level's load waited %u ms for the renderer (%ld shaders and pipelines open when the load ended, %ld at the most, %ld left%s%s)", (unsigned)(GetTickCount() - t0),
		   first, total, left, net ? "; a network partner waits meanwhile" : "", left > 0 ? "; the limit was reached: the rest is made when a frame needs it" : "");
}

static void gate_set_active(void)
{
	gate_wait();
	set_active_original();
}

void shadergate_install(void)
{
	base = (uint8_t *)GetModuleHandleA(NULL);
	if (!addr_resolved(REF_SET_ACTIVE) || !addr_resolved(REF_SITE_SPAWN) || !addr_resolved(REF_SITE_RESTART) || !addr_resolved(REF_REMOTE_BEGIN) || !addr_resolved(REF_REMOTE_END)) {
		log_printf("shadergate: the end of the level's load was not found in this build: the shaders are waited for on the level's first picture only");
		return;
	}
	const unsigned sites[2] = {REF_SITE_SPAWN, REF_SITE_RESTART};
	int n = 0;
	for (int i = 0; i < 2; i++) {
		uint8_t *site = base + XR(sites[i]);
		int32_t rel;
		memcpy(&rel, site + 1, 4);
		void *orig = NULL;
		if (site[0] != 0xe8 || site + 5 + rel != base + XR(REF_SET_ACTIVE) || !hook_call(site, (void *)gate_set_active, &orig)) {
			log_printf("shadergate: rva 0x%x is not the call that sets the clients active (byte %02x): that path does not wait", (unsigned)XR(sites[i]), site[0]);
			continue;
		}
		set_active_original = (void (*)(void))orig;
		n++;
	}
	log_printf("shadergate: a level's load waits for the renderer's shaders before the level starts (%d of 2 paths)", n);
}
