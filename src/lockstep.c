// Network co-op on a bad link: what this PC's player notices of the waits.
//
// Clicks made during a wait. A usercmd carries the level's time on this PC (rva 0xcf340: the interpolated time 0x19ada80, which only the server's stepper
// 0x233400 moves). While this PC waits for the other one (the partner for the host's next frame, 0x22e7a0; the host for a partner too far behind, 0x22e170) the
// stepper does not run (0x233190), but a usercmd is still made for every drawn frame, all of them with that one time. The frame executor (0x2302d0) runs a
// player's usercmd only when its time is later than his last one's, so none of a wait's is run, and a short click, which is in one usercmd only, was gone on
// both PCs: no shot, no knife, no grenade. Here the buttons pressed in usercmds of a wait are kept and put into the first one after it, which runs on both
// PCs as any other. And a click whose packets are lost: each packet to the host has the usercmds of the one before it too (cl_packetdup 1), and no more than
// coop_maxPacketUserCmds of them, which the game sets at the launch by the link's speed, down to 3 (a tick's worth at 60 frames a second): here the last four packets'
// usercmds, 32 at most, some 4 kB a second (found by the CoD4 session on 2026-12-08, whose mod had the same).
//
// The partner's picture. His PC runs the host's frames (50 ms each) as they come. The game, when more than two of them wait (coop_fastForwardThreshold, 100 ms),
// runs all of them at once, which is a jump, and keeps none: the next late packet stops the picture again, and after it there is the next jump. Here it never does
// that (the dvar is set out of reach); instead his game runs up to twice as fast until only a cushion is left: two frames, and after waits that come close together as
// much more as they took (a quarter of a second at most; it wears off). On a link without waits nothing changes. The price is that on a bad link his own steps show
// up to that much later. [network] smooth=0 in settings.ini: the game's way. (CoD4 Enhanced has the same: CoopNet.cpp PlayoutCap.)
//
// The log has a line a minute about the waits when there were any (how long the picture stood, the biggest step it then made).
#include <windows.h>
#include <stdint.h>

#include "addr.h"
#include "game.h"
#include "hook.h"
#include "lockstep.h"
#include "log.h"
#include "native.h"
#include "netwatch.h"
#include "settings.h"

#ifdef _WIN64
#define RVA_COOP_FLAG XR(0x52fb5c) // the co-op session byte (saves.c)
#define REF_DRIVER_CALL 0x1fc2ef   // Com_Frame's call of ...
#define REF_DRIVER 0x233190	   // ... void (int msec): the server's frame, with the co-op waits and the fast forward
#define REF_IS_HOST 0x1905302	   // uint8: this PC is the host of the lockstep session (netwatch.c NW_IS_HOST)
#define REF_RING 0x192d380	   // the frame ring (netwatch.c NW_RING): {int level time; int serverId; ...}
#define RING_STRIDE 0x38
#define REF_RING_NEWEST 0x1919378 // int: its newest entry
#define REF_SERVER_ID 0x19ada44	   // int: the level's serverId
#define REF_LEVEL_TIME 0x19c3868   // int: the level time stepped to
#define REF_LEVEL_REST 0x19b48c4   // int, 0..49: the time towards the next step
#else
#define RVA_COOP_FLAG XR(0x48897c)
#define REF_DRIVER_CALL 0x96d8d // VA 0x496d8d
#define REF_DRIVER 0xf3f30	// VA 0x4f3f30, cdecl
#define REF_IS_HOST 0x167f0d9
#define REF_RING 0x166ad00
#define RING_STRIDE 0x30
#define REF_RING_NEWEST 0x166acfc
#define REF_SERVER_ID 0x1713374
#define REF_LEVEL_TIME 0x1721310
#define REF_LEVEL_REST 0x171337c
#endif

// The buttons a click is meant for: fire, knife, use, reload, use or reload, jump, the two grenades, night vision and the other one-press ones. What is held or
// toggled (aim, stance, sprint, breath) is in every usercmd anyway, also in the first one after the wait.
#define BTN_FIRE 0x1u
#define CLICKS (BTN_FIRE | 0x4u | 0x8u | 0x10u | 0x20u | 0x400u | 0x4000u | 0x8000u | 0x40000u | 0x80000u)
#define CUSHION_MS 100 // playout: the frames kept in any case (the game's own threshold)
#define STALE_MS 2500.0 // a press this long before the wait's end is dropped (a grenade thrown long after the partner's link broke off and came back)
#define REPEAT_MS 100 // two presses of one button kept from a wait are run this far apart (a semi-automatic weapon takes one shot for each)

static uint8_t *base; // the game's image
static int qa_off = -1, qa_stat; // QA: MW2COOP_QA_LOSECLICKS=1 leaves the clicks lost (as before), MW2COOP_QASTAT=1 writes the line every 10 s, waits or not

static struct {
	int have, time;			 // the last usercmd that runs: its level time
	unsigned run, made;		 // its buttons; the last made one's buttons, as the player pressed them
	uint8_t pend[32];		 // presses of each button kept from a wait, still to run
	int pressed_at[32];		 // the level time of each button's last press that ran
	double pend_wall[32];		 // when each kept press was made (ms)
	double wall, made_wall;		 // when it, and the last usercmd at all (the last drawn frame's), was made (ms)
} c;
static struct {
	double since;
	int waits, steps, fires, kept;
	double stood, longest;
	int biggest;
} st;

static struct {
	int waiting, wait, since_wait; // a wait now, its length, the time since the last one ended (ms of the level's clock)
	float buffer, carry;
} p;

static double wall_ms(void)
{
	static LARGE_INTEGER hz;
	LARGE_INTEGER n;
	if (!hz.QuadPart)
		QueryPerformanceFrequency(&hz);
	QueryPerformanceCounter(&n);
	return (double)n.QuadPart * 1000.0 / (double)hz.QuadPart;
}

static void stat_line(double now)
{
	if (!st.since)
		st.since = now;
	if (now - st.since < (qa_stat ? 10000.0 : 60000.0))
		return;
	if (st.waits || st.kept || qa_stat)
		log_printf("lockstep: in the last %.0f s this PC (%s) waited %d times, %.0f ms in all (%.1f%%), the longest %.0f ms; %d jumps of more than 60 ms, the biggest %d ms; "
			   "the cushion %d ms; %d clicks kept over a wait; fire pressed %d times",
			   (now - st.since) / 1000.0, netwatch_this_pc_hosts() ? "the host" : "the partner", st.waits, st.stood, st.stood * 100.0 / (now - st.since), st.longest,
			   st.steps, st.biggest, CUSHION_MS + (int)p.buffer, st.kept, st.fires);
	memset(&st, 0, sizeof(st));
	st.since = now;
}

#define BUFFER_MS 250	    // the most the waits add to them
#define BUFFER_DECAY 25	    // ms taken off that each second
#define WAITS_TOGETHER 10000 // a wait alone adds nothing (the host's PC loading something): only one within this time (ms) of the last
#define SNAP_MS 1500	    // farther behind than this: the rest at once
#define CATCHUP_MS 400	    // this far behind: twice the speed; nearer, less of it, down to 1.1 times
#define FF_NEVER 0x3fffffff // coop_fastForwardThreshold while the game runs smoothly

static void (*driver_original)(int msec);

// this PC is the one that joined a network co-op session
static int joined(void)
{
	return base[RVA_COOP_FLAG] && !base[XR(REF_IS_HOST)] && !native_split_active();
}

// An int dvar of the game held at a value while `on`, at what the game gave it otherwise. Returns 1 while held.
typedef struct {
	const char *name;
	int want;
	dvar_t *d;
	int native;
} hold_t;
static int hold(hold_t *h, int on)
{
	if (!h->d) {
		if (!(h->d = game_find_dvar(h->name)))
			return 0;
		h->native = h->d->current.integer;
	}
	if (h->d->type != DVAR_TYPE_INT)
		return 0;
	if (h->d->current.integer != h->want)
		h->native = h->d->current.integer;
	const int v = on ? h->want : h->native;
	if (h->d->current.integer != v)
		h->d->current.integer = v;
	return on;
}

// The time the server's frame gets in this drawn frame (msec: what has passed).
static int playout(int msec)
{
	static hold_t ff = {"coop_fastForwardThreshold", FF_NEVER, NULL, 0};
	if (!hold(&ff, joined())) {
		memset(&p, 0, sizeof(p));
		return msec;
	}
	const int *newest = (const int *)(base + XR(REF_RING) + (size_t)*(const int *)(base + XR(REF_RING_NEWEST)) * RING_STRIDE);
	const int time = *(const int *)(base + XR(REF_LEVEL_TIME)), rest = *(const int *)(base + XR(REF_LEVEL_REST));
	const int held = newest[0] && newest[1] == *(const int *)(base + XR(REF_SERVER_ID)) ? newest[0] - time : 0;
	if (msec <= 0 || held <= 0 || rest < 0 || rest > 49) {
		p.waiting = 1;
		p.wait += msec;
		return msec;
	}
	if (p.waiting) {
		if (p.wait > 30 && p.wait < 3000) {
			if (p.since_wait < WAITS_TOGETHER)
				p.buffer = p.buffer + (float)p.wait > BUFFER_MS ? BUFFER_MS : p.buffer + (float)p.wait;
			p.since_wait = 0;
		}
		p.waiting = p.wait = 0;
	}
	p.since_wait += msec;
	p.buffer -= (float)(msec * BUFFER_DECAY) / 1000.0f;
	if (p.buffer < 0.0f)
		p.buffer = 0.0f;
	const int over = held - rest - CUSHION_MS - (int)p.buffer - msec;
	if (over > SNAP_MS) {
		p.carry = 0.0f;
		msec += over;
	} else if (over > 0) {
		float speed = (float)over / CATCHUP_MS;
		speed = speed < 0.1f ? 0.1f : speed > 1.0f ? 1.0f : speed;
		p.carry += (float)msec * speed;
		const int extra = (int)p.carry < over ? (int)p.carry : over;
		p.carry -= (float)(int)p.carry;
		msec += extra;
	}
	const int last = held + 49 - rest; // as far as the frames that are here go
	return msec < last ? msec : last;
}

static void driver_hook(int msec)
{
	driver_original(playout(msec));
}

void lockstep_install(void)
{
	static const unsigned refs[] = {REF_DRIVER_CALL, REF_DRIVER, REF_IS_HOST, REF_RING, REF_RING_NEWEST, REF_SERVER_ID, REF_LEVEL_TIME, REF_LEVEL_REST};
	char v[8];
	base = (uint8_t *)GetModuleHandleA(NULL);
	if (!settings_smooth() || GetEnvironmentVariableA("MW2COOP_QA_NOSMOOTH", v, sizeof(v))) {
		log_printf("lockstep: the game's own fast forward ([network] smooth=0)");
		return;
	}
	for (size_t i = 0; i < sizeof(refs) / sizeof(refs[0]); i++)
		if (!addr_resolved(refs[i])) {
			log_printf("lockstep: no address for reference rva 0x%x in this build: the game's own fast forward", refs[i]);
			return;
		}
	uint8_t *site = base + XR(REF_DRIVER_CALL);
	int32_t rel;
	memcpy(&rel, site + 1, 4);
	if (site[0] != 0xe8 || site + 5 + rel != base + XR(REF_DRIVER) || !hook_call(site, (void *)driver_hook, (void **)&driver_original)) {
		log_printf("lockstep: the server frame's call is not where it should be: the game's own fast forward");
		return;
	}
	log_printf("lockstep: the partner's picture catches up smoothly after a wait");
}

void lockstep_cmd(uint8_t *cmd)
{
	if (qa_off < 0) {
		char v[8];
		base = (uint8_t *)GetModuleHandleA(NULL);
		qa_stat = GetEnvironmentVariableA("MW2COOP_QASTAT", v, sizeof(v)) != 0;
		qa_off = GetEnvironmentVariableA("MW2COOP_QA_LOSECLICKS", v, sizeof(v)) != 0;
	}
	static hold_t dup = {"cl_packetdup", 3, NULL, 0}, cmds = {"coop_maxPacketUserCmds", 32, NULL, 0};
	const int sends = !qa_off && joined();
	hold(&dup, sends);
	hold(&cmds, sends);
	if (native_split_active() || !base[RVA_COOP_FLAG]) {
		c.have = 0;
		st.since = 0;
		return;
	}
	const int time = *(const int *)cmd;
	unsigned *buttons = (unsigned *)(cmd + 4);
	const double now = wall_ms();
	const unsigned down = *buttons & ~c.made;
	c.made = *buttons;
	if (down & BTN_FIRE)
		st.fires++;
	stat_line(now);
	if (!c.have || time < c.time) { // a new session, a new level or a load
		const unsigned made = c.made;
		memset(&c, 0, sizeof(c));
		c.have = 1, c.time = time, c.run = c.made = made, c.wall = c.made_wall = now;
		return;
	}
	if (time == c.time) { // a wait: this usercmd will not run
		for (int i = 0; i < 32; i++)
			if ((down & CLICKS) >> i & 1) {
				if (c.pend[i] < ((1u << i) == BTN_FIRE ? 4 : 1))
					c.pend[i]++;
				c.pend_wall[i] = now;
			}
		c.made_wall = now;
		return;
	}
	for (int i = 0; i < 32 && !qa_off; i++) {
		const unsigned b = 1u << i;
		if (!c.pend[i])
			continue;
		if (now - c.pend_wall[i] > STALE_MS) {
			c.pend[i] = 0;
			continue;
		}
		if (c.run & b) // down when the last one ran: let go first, or the press is no new one
			*buttons &= ~b;
		else if (time - c.pressed_at[i] >= REPEAT_MS) {
			if (!(*buttons & b))
				st.kept++;
			*buttons |= b;
			c.pend[i]--;
		}
	}
	for (int i = 0; i < 32; i++)
		if ((*buttons & ~c.run) >> i & 1)
			c.pressed_at[i] = time;
	const double stood = now - c.wall;
	const int step = (time - c.time) - (int)(now - c.made_wall); // how much further the level went than the time since the last drawn frame: a jump
	if (stood > 60.0 && stood < 10000.0) {
		st.waits++;
		st.stood += stood;
		if (stood > st.longest)
			st.longest = stood;
	}
	if (step > 60) {
		st.steps++;
		if (step > st.biggest)
			st.biggest = step;
	}
	c.run = *buttons;
	c.time = time;
	c.wall = c.made_wall = now;
}
