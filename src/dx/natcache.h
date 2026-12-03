#pragma once
// A disk cache for compiled shaders (included by nat11.c and nat12.c): the translated HLSL of a shader is compiled the first time the game uses it, which stalls the frame for tens of
// milliseconds each (a new effect that appears in a level: snow, a sandstorm, water). The compiled code is kept in mw2coop\shadercache\<hash>.cso, keyed by the HLSL text and the stage:
// the next run (and every later one) loads it instead. A file that does not match (length or second hash) or is cut short is ignored and compiled again.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "sm3.h"

static uint64_t nc_fnv(const char *s, size_t n, uint64_t h)
{
	for (size_t i = 0; i < n; i++)
		h = (h ^ (unsigned char)s[i]) * 0x100000001b3ull;
	return h;
}

static void nc_path(char *out, size_t size, const char *hlsl, int is_vs, uint64_t *check)
{
	const size_t n = strlen(hlsl);
	const uint64_t h = nc_fnv(hlsl, n, 0xcbf29ce484222325ull ^ (is_vs ? 0x5656 : 0x5050));
	*check = nc_fnv(hlsl, n, 0x84222325cbf29ce4ull) ^ n;
	snprintf(out, size, "mw2coop\\shadercache\\%016llx.cso", (unsigned long long)h);
}

// The cache key of an HLSL text (its file's name), the keys this run has met (a shader made for a draw, a variant the warm-up went through: what the loaded levels
// use), and the compiled code of a key. For the pipeline recipes of natdraw12.c: a pipeline of an earlier run is made again before a level's first picture when
// both its shaders are of this run.
static inline uint64_t nc_key(const char *hlsl, int is_vs)
{
	return nc_fnv(hlsl, strlen(hlsl), 0xcbf29ce484222325ull ^ (is_vs ? 0x5656 : 0x5050));
}
#define NC_SEEN_SLOTS (1u << 16)
static SRWLOCK nc_seen_lock = SRWLOCK_INIT;
static uint64_t nc_seen[NC_SEEN_SLOTS];
static unsigned nc_seen_stamp[NC_SEEN_SLOTS]; // the generation a key was last met in (nc_seen_gen: raised when a level's pipelines have been made)
static volatile LONG nc_seen_gen = 1;
static inline void nc_seen_add(uint64_t key)
{
	if (!key)
		return;
	AcquireSRWLockExclusive(&nc_seen_lock);
	for (unsigned i = (unsigned)key & (NC_SEEN_SLOTS - 1), n = 0; n < NC_SEEN_SLOTS / 2; i = (i + 1) & (NC_SEEN_SLOTS - 1), n++) {
		if (nc_seen[i] == key || !nc_seen[i]) {
			nc_seen[i] = key;
			nc_seen_stamp[i] = (unsigned)nc_seen_gen;
			break;
		}
	}
	ReleaseSRWLockExclusive(&nc_seen_lock);
}
static inline unsigned nc_seen_has(uint64_t key) // the generation the key was last met in, 0: never
{
	unsigned has = 0;
	if (!key)
		return 0;
	AcquireSRWLockShared(&nc_seen_lock);
	for (unsigned i = (unsigned)key & (NC_SEEN_SLOTS - 1), n = 0; n < NC_SEEN_SLOTS / 2 && nc_seen[i]; i = (i + 1) & (NC_SEEN_SLOTS - 1), n++)
		if (nc_seen[i] == key) {
			has = nc_seen_stamp[i];
			break;
		}
	ReleaseSRWLockShared(&nc_seen_lock);
	return has;
}
static inline void *nc_load_key(uint64_t key, size_t *size)
{
	char path[96];
	snprintf(path, sizeof(path), "mw2coop\\shadercache\\%016llx.cso", (unsigned long long)key);
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	uint64_t head[2] = {0, 0};
	void *data = NULL;
	if (fread(head, sizeof(head), 1, f) == 1 && head[1] > 16 && head[1] < (64u << 20)) {
		data = malloc((size_t)head[1]);
		if (data && fread(data, 1, (size_t)head[1], f) != (size_t)head[1]) {
			free(data);
			data = NULL;
		}
	}
	fclose(f);
	if (data)
		*size = (size_t)head[1];
	return data;
}
// the HLSL's compiled code is in the cache (the warm-up's test: a whole read of every cached shader at each level was disk time for nothing, audit
// 2026-11-18, DX F10; a damaged file is found when it is loaded for a draw, which compiles it again)
static int nc_exists(const char *hlsl, int is_vs)
{
	char path[96];
	uint64_t check;
	nc_path(path, sizeof(path), hlsl, is_vs, &check);
	return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

// the compiled code of the HLSL, or NULL: the caller frees it
static void *nc_load(const char *hlsl, int is_vs, size_t *size)
{
	char path[96];
	uint64_t check;
	nc_path(path, sizeof(path), hlsl, is_vs, &check);
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	uint64_t head[2] = {0, 0};
	void *data = NULL;
	if (fread(head, sizeof(head), 1, f) == 1 && head[0] == check && head[1] > 16 && head[1] < (64u << 20)) {
		data = malloc((size_t)head[1]);
		if (data && fread(data, 1, (size_t)head[1], f) != (size_t)head[1]) {
			free(data);
			data = NULL;
		}
	}
	fclose(f);
	if (data)
		*size = (size_t)head[1];
	return data;
}

static void nc_store(const char *hlsl, int is_vs, const void *data, size_t size)
{
	char path[96], tmp[112];
	uint64_t check;
	nc_path(path, sizeof(path), hlsl, is_vs, &check);
	CreateDirectoryA("mw2coop", NULL);
	CreateDirectoryA("mw2coop\\shadercache", NULL);
	snprintf(tmp, sizeof(tmp), "%s.%lx", path, (unsigned long)GetCurrentThreadId());
	FILE *f = fopen(tmp, "wb");
	if (!f)
		return;
	const uint64_t head[2] = {check, (uint64_t)size};
	const int ok = fwrite(head, sizeof(head), 1, f) == 1 && fwrite(data, 1, size, f) == size;
	fclose(f);
	if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING))
		DeleteFileA(tmp);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ background warm-up
// The game's shaders are known when its assets load, long before the first draw that uses them. Each one is queued here and low-priority worker threads translate and compile it into the
// disk cache, so the render thread finds the code ready. Not only the common variant (a vertex shader without integer inputs, a pixel shader without hardware shadow maps): until 2026-12-03
// only that one was made, and the variants the draws take as well (a pixel shader whose sampler 4 or 5 holds the sun's or a spot light's shadow map, a vertex shader fed by a declaration with
// UBYTE4 / SHORT inputs) were compiled on the render thread at their first draw, 25 to 60 ms each: a player's first run of a level stuttered for its first seconds (97 such compiles on the
// airport, the owner's tester: "lag spikes down to 15-35 fps"). Now a vertex shader is also compiled for each set of integer inputs of the declarations made so far (nc_note_ints), a pixel
// shader for each shadow sampler mask seen so far (nc_note_mask; samplers 4 and 5 from the start); a translation that gives the same text as one already made costs no compile (the
// cache is keyed by the text). The common variants come first: a shader's other variants go to a second queue, taken only while the first one is empty (QA 2026-12-03, a first run with
// the driver's caches off: with each shader's variants made right after it, the workers reached 4 common variants of the airport after their first draw). nc_enqueue_variant queues one
// variant at the front (natdraw12.c: the moving objects' velocity variants, made off the render thread).
// The warm-up works only while no level is being played (owner, 2026-12-03, the nightly with the variants above: "when I turn the camera the game lags badly, the models
// are not drawn at once", "it looked as if shaders were being compiled during the game"). QA the same day, the airport's split screen on DirectX 12 with both players
// turning, the caches empty and the driver's cache off, 8 cores / 16 threads: the six workers compiled other variants for the level's first 30 s, 770-830 % of a
// processor, the game at 79-102 fps instead of 115-140, and a variant a frame waited for stood in the queue behind a job that compiles every variant of one shader
// in a row (up to 24, 25-60 ms each): 41 frames over 25 ms in the minute of turning. Now a worker takes nothing but a variant a frame waits for while a level's picture is being drawn (a 3D scene in the last second:
// ng_scene_tick, natframe2.c): the common variants and the other ones are made on loading screens, in films and menus, where the processor is free. A job of many
// variants gives way between two of them (it goes back to its queue with its place), and the variant a frame waits for is compiled at normal priority.
// The compiling is done before the level begins (owner, the same evening: "the warm-up has to be done before the game loads, as MW2 Recompiled does it"): the game makes
// a level's shaders while the level loads, on its database thread, with the loading screen drawn by the main thread meanwhile. That thread now goes on only as fast as
// the workers compile (nc_enqueue waits while more than a few jobs are open), so the loading screen stays until the level's shaders and their variants are in the
// cache: a level's first load is longer, once, and its play compiles nothing of them. (The game's main thread makes shaders too and is never held: it draws the
// loading screen. What both leave open is waited for before the level's first picture, nc_before_scene.) A backlog that comes up while a level is played waits for
// the next loading screen.
extern volatile unsigned long ng_scene_tick; // natgfx.c
static LONG nc_outstanding; // warm-up jobs queued or in a worker's hands (not the variants a frame waits for)
static int nc_nworkers;
static int nc_in_play(void)
{
	const unsigned long t = ng_scene_tick;
	return t && GetTickCount() - t < 1000;
}
// The first picture after a loading screen, a film or a menu (render thread, natframe2.c): it is drawn when the warm-up has nothing open any more, so a level begins
// with its shaders made. The picture on the screen stays the loading screen's meanwhile; NC_HOLD_MS at most (then the rest is compiled when a frame needs it).
#define NC_HOLD_MS 90000
// In a network game the wait is short (owner, 2026-12-03: "and how will the other player wait, if he is on DX9 and the host on DX11 or DX12?"). The wait stands on
// this PC's first picture, when its server (or its client) already runs: the main thread stops within a frame or two, nothing is sent, and the partner, who has
// nothing to compile on DirectX 9 and is in the level, sees it stand still; after 10 s the game calls that "no signal" and drops the session. So with a network
// partner the picture waits NC_HOLD_NET_MS at most for the shaders and as long again for the pipelines; what is not made by then is made when a frame needs it,
// as before this wait existed. (Both players are kept on their loading screens until the compiling ends by the wait at the end of the level's load, further
// down and src/shadergate.c: this limit is for what that wait left open.)
#define NC_HOLD_NET_MS 1500
extern int net_partner_known(void); // net.c: a co-op partner on the network
static DWORD nc_hold_limit(void)
{
	static int qa = -1; // QA: MW2COOP_QA_NETHOLD=<ms> is the network game's limit instead (what a long wait does to the partner)
	if (qa < 0) {
		const char *v = getenv("MW2COOP_QA_NETHOLD");
		qa = v && atoi(v) > 0 ? atoi(v) : 0;
	}
	return net_partner_known() ? (qa ? (DWORD)qa : NC_HOLD_NET_MS) : NC_HOLD_MS;
}
extern void (*volatile ng_before_scene)(void); // natgfx.c
// While the first picture waits, the screen holds the loading screen's last frame: a small box over the game's window tells what is going on and how far it is
// (a window of its own on a thread of its own, never activated: the game's window keeps the keyboard). Shown when the wait has lasted 0.4 s.
static struct {
	volatile LONG show, total, left;
	HWND box;
} NCP;
static HWND ncp_game_window(void)
{
	HWND w = NULL;
	while ((w = FindWindowExA(NULL, w, "IW4", NULL)) != NULL) {
		DWORD pid = 0;
		GetWindowThreadProcessId(w, &pid);
		if (pid == GetCurrentProcessId())
			return w;
	}
	return NULL;
}
static LRESULT CALLBACK ncp_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
	if (msg == WM_PAINT) {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(w, &ps);
		RECT rc;
		GetClientRect(w, &rc);
		HBRUSH back = CreateSolidBrush(RGB(18, 18, 18)), bar = CreateSolidBrush(RGB(120, 200, 120)), rail = CreateSolidBrush(RGB(60, 60, 60));
		FillRect(dc, &rc, back);
		const LONG total = NCP.total > 0 ? NCP.total : 1, left = NCP.left < 0 ? 0 : NCP.left > total ? total : NCP.left;
		wchar_t text[96];
		_snwprintf(text, 96, PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN ? L"\u041a\u043e\u043c\u043f\u0438\u043b\u044f\u0446\u0438\u044f \u0448\u0435\u0439\u0434\u0435\u0440\u043e\u0432: \u043e\u0441\u0442\u0430\u043b\u043e\u0441\u044c %ld \u0438\u0437 %ld" : L"Compiling shaders: %ld of %ld left", (long)left, (long)total);
		text[95] = 0;
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, RGB(235, 235, 235));
		HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT), old = (HFONT)SelectObject(dc, font);
		RECT tr = {12, 8, rc.right - 12, 30};
		DrawTextW(dc, text, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
		SelectObject(dc, old);
		RECT rr = {12, 36, rc.right - 12, 44}, br = rr;
		FillRect(dc, &rr, rail);
		br.right = rr.left + (LONG)((long long)(rr.right - rr.left) * (total - left) / total);
		FillRect(dc, &br, bar);
		DeleteObject(back);
		DeleteObject(bar);
		DeleteObject(rail);
		EndPaint(w, &ps);
		return 0;
	}
	if (msg == WM_TIMER) {
		if (NCP.show) {
			HWND game = ncp_game_window();
			RECT gr;
			if (game && GetWindowRect(game, &gr)) {
				const int bw = 380, bh = 56;
				SetWindowPos(w, HWND_TOPMOST, gr.left + (gr.right - gr.left - bw) / 2, gr.bottom - bh - (gr.bottom - gr.top) / 8, bw, bh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
				InvalidateRect(w, NULL, FALSE);
			}
		} else if (IsWindowVisible(w))
			ShowWindow(w, SW_HIDE);
		return 0;
	}
	return DefWindowProcW(w, msg, wp, lp);
}
static DWORD WINAPI ncp_thread(void *unused)
{
	(void)unused;
	WNDCLASSW wc = {0};
	wc.lpfnWndProc = ncp_proc;
	wc.hInstance = GetModuleHandleW(NULL);
	wc.lpszClassName = L"mw2coop_shader_wait";
	RegisterClassW(&wc);
	NCP.box = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, 380, 56, NULL, NULL, wc.hInstance, NULL);
	if (!NCP.box)
		return 0;
	SetTimer(NCP.box, 1, 100, NULL);
	MSG m;
	while (GetMessageW(&m, NULL, 0, 0) > 0) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	return 0;
}
static void ncp_set(long left, long total) // the box is shown with these numbers (its thread starts at the first call)
{
	if (getenv("MW2COOP_NOWAITBOX"))
		return;
	static LONG started;
	if (InterlockedCompareExchange(&started, 1, 0) == 0)
		CloseHandle(CreateThread(NULL, 0, ncp_thread, NULL, 0, NULL));
	NCP.left = left;
	NCP.total = total;
	NCP.show = 1;
}
// The level's START waits first (src/shadergate.c, owner 2026-12-03: "keep both players on the loading screens until the compiling ends"): the game side holds the
// end of the level's load, with the loading screen drawn on, for as long as nc_gate_left says something is open; in a network game the partner's game waits for
// this PC meanwhile as it waits for any slow loader. First the shaders (the workers); then the pipelines of earlier runs (nat12): they are queued on the render
// thread, which draws the loading screen meanwhile (nc_frame_tick), and waited for the same way. The first picture's wait below is what is left when that wait
// is not there (a build without its addresses, MW2COOP_NOSHADERGATE) or gave up at its limit.
#include "shadergate.h"
static void (*nc_pipes_start)(void); // nat12.c: queue the recipes' pipelines (render thread) without waiting for them
static long (*nc_pipes_left)(void);  // nat12.c: those of them the workers have not made yet
static struct {
	LONG tick_serial, stage; // (render thread) the load it last looked at, and 1 when that load's pipelines are queued
	LONG used;		 // the load whose first picture found its pipelines queued here
	LONG wait_serial, most;	 // (the waiting thread) the load of this wait, and the most that was open in it (the box's total)
	DWORD idle;		 // (the waiting thread) when the shaders were all there and the render thread had not queued the pipelines yet
} NCG;
static long nc_gate_left(long *total) // (the game's main thread, in shadergate.c's wait)
{
	const LONG s = shader_gate.serial;
	if (NCG.wait_serial != s) {
		NCG.wait_serial = s;
		NCG.most = 0;
		NCG.idle = 0;
	}
	long left = nc_outstanding > 0 ? nc_outstanding : 0;
	if (left)
		NCG.idle = 0;
	else if (NCG.tick_serial == s && NCG.stage)
		left = nc_pipes_left ? nc_pipes_left() : 0;
	else if (nc_pipes_start) { // the render thread queues them at its next frame; one that shows no frame for a second is not waited for (the first picture makes them then)
		const DWORD now = GetTickCount();
		if (!NCG.idle)
			NCG.idle = now ? now : 1;
		left = now - NCG.idle < 1000 ? 1 : 0;
	}
	if (left > NCG.most)
		NCG.most = left;
	if (total)
		*total = NCG.most;
	return left;
}
static void nc_gate_box(int show, long left, long total)
{
	if (show)
		ncp_set(left, total);
	else
		NCP.show = 0;
}
static void nc_frame_tick(void) // (render thread, every frame it presents)
{
	if (!shader_gate.active)
		return;
	const LONG s = shader_gate.serial;
	if (NCG.tick_serial != s) {
		NCG.stage = 0;
		NCG.tick_serial = s;
	}
	if (NCG.stage || nc_outstanding > 0)
		return;
	if (nc_pipes_start)
		nc_pipes_start();
	NCG.stage = 1;
}
static void (*nc_after_warm)(void); // (nat12.c: the pipeline recipes, once the shaders are there)
static void nc_before_scene(void)
{
	if (nc_in_play())
		return;
	const DWORD t0 = GetTickCount(), limit = nc_hold_limit();
	const LONG total = nc_outstanding;
	while (nc_outstanding > 0 && GetTickCount() - t0 < limit) {
		Sleep(5);
		if (GetTickCount() - t0 >= 400)
			ncp_set(nc_outstanding, total);
	}
	NCP.show = 0;
	if (NCG.stage && NCG.tick_serial == shader_gate.serial && NCG.used != NCG.tick_serial) { // (this load waited for its pipelines already: nc_frame_tick)
		NCG.used = NCG.tick_serial;
		return;
	}
	if (nc_after_warm)
		nc_after_warm();
}
static int nc_hold_back(void) // a level's picture is being drawn and there is more open than a load's tail: the workers leave it for the next loading screen
{
	return nc_in_play() && nc_outstanding > 2 * nc_nworkers + 2;
}
typedef struct nc_job {
	struct nc_job *next;
	uint32_t *code;
	size_t dwords;
	int done, more; // (variant 2) the variants already made, and "gave way before the end": nc_thread puts the job back
	int variant; // 1: only the variant below; 0: the shader's common variant, then (2, in the second queue) its other warm-up variants
	int flags;
	sm3_int_input ints[32];
	int nints;
} nc_job;
static nc_job *nc_head, *nc_tail, *nc_later_head, *nc_later_tail;
// the variants queued by nc_enqueue_variant that are not compiled yet (nc_wait_variants: a frame waits for them, natdraw12.c nd_pipelines_hold)
static SRWLOCK nc_urgent_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE nc_urgent_done = CONDITION_VARIABLE_INIT;
static LONG nc_urgent;
static CRITICAL_SECTION nc_lock;
static HANDLE nc_event;
static LONG nc_started;
static void (*nc_work)(const nc_job *j);

// the sets of integer inputs of the vertex declarations made so far, and the masks of samplers that held hardware shadow maps
#define NC_MAX_SETS 24
static SRWLOCK nc_sets_lock = SRWLOCK_INIT;
static struct {
	sm3_int_input in[32];
	int n;
	unsigned sig;
} nc_sets[NC_MAX_SETS];
static int nc_nsets;
static unsigned nc_masks[8] = {0x10, 0x20}; // (the game's samplers 4 and 5: QA 2026-12-03, airport, every pixel shader variant compiled at its draw had one of them)
static int nc_nmasks = 2;

// The sets and masks are kept between runs (mw2coop\shadercache\variants.bin): a vertex shader is compiled for the sets known when it is queued, and in a run's first
// level load the shaders made before a declaration with a new set missed that variant.
#define NC_SETS_MAGIC 0x3156434eu // "NCV1"
static LONG nc_sets_loaded;
static void nc_sets_load(void)
{
	if (InterlockedCompareExchange(&nc_sets_loaded, 1, 0) != 0)
		return;
	FILE *f = fopen("mw2coop\\shadercache\\variants.bin", "rb");
	if (!f)
		return;
	unsigned head[3] = {0};
	AcquireSRWLockExclusive(&nc_sets_lock);
	if (fread(head, sizeof(head), 1, f) == 1 && head[0] == NC_SETS_MAGIC && head[1] <= NC_MAX_SETS && head[2] <= 8 && head[2] >= 2 &&
	    fread(nc_sets, sizeof(nc_sets[0]), head[1], f) == head[1] && fread(nc_masks, sizeof(nc_masks[0]), head[2], f) == head[2]) {
		nc_nsets = (int)head[1];
		nc_nmasks = (int)head[2];
		for (int k = 0; k < nc_nsets; k++)
			if (nc_sets[k].n < 0 || nc_sets[k].n > 32)
				nc_nsets = 0; // (a damaged file: start again)
	} else {
		nc_nsets = 0, nc_nmasks = 2;
		nc_masks[0] = 0x10, nc_masks[1] = 0x20;
	}
	ReleaseSRWLockExclusive(&nc_sets_lock);
	fclose(f);
}
static void nc_sets_save(void)
{
	static SRWLOCK file_lock = SRWLOCK_INIT;
	AcquireSRWLockExclusive(&file_lock);
	CreateDirectoryA("mw2coop\\shadercache", NULL);
	FILE *f = fopen("mw2coop\\shadercache\\variants.tmp", "wb");
	if (f) {
		AcquireSRWLockShared(&nc_sets_lock);
		const unsigned head[3] = {NC_SETS_MAGIC, (unsigned)nc_nsets, (unsigned)nc_nmasks};
		const int ok = fwrite(head, sizeof(head), 1, f) == 1 && fwrite(nc_sets, sizeof(nc_sets[0]), head[1], f) == head[1] && fwrite(nc_masks, sizeof(nc_masks[0]), head[2], f) == head[2];
		ReleaseSRWLockShared(&nc_sets_lock);
		fclose(f);
		if (ok)
			MoveFileExA("mw2coop\\shadercache\\variants.tmp", "mw2coop\\shadercache\\variants.bin", MOVEFILE_REPLACE_EXISTING);
	}
	ReleaseSRWLockExclusive(&file_lock);
}

// a vertex declaration's integer inputs (sig: their hash, as nd_decl's); 1 when the set is new
static int nc_note_ints(const sm3_int_input *in, int n, unsigned sig)
{
	if (!in || n <= 0 || !sig)
		return 0;
	nc_sets_load();
	int added = 0;
	AcquireSRWLockExclusive(&nc_sets_lock);
	int k = 0;
	while (k < nc_nsets && nc_sets[k].sig != sig)
		k++;
	if (k == nc_nsets && nc_nsets < NC_MAX_SETS) {
		nc_sets[k].n = n > 32 ? 32 : n;
		memcpy(nc_sets[k].in, in, (size_t)nc_sets[k].n * sizeof(*in));
		nc_sets[k].sig = sig;
		nc_nsets++;
		added = 1;
	}
	ReleaseSRWLockExclusive(&nc_sets_lock);
	if (added)
		nc_sets_save();
	return added;
}

// a pixel shader variant's shadow sampler mask; 1 when it is new
static int nc_note_mask(unsigned mask)
{
	mask &= 0xffffu;
	if (!mask)
		return 0;
	nc_sets_load();
	int added = 0;
	AcquireSRWLockExclusive(&nc_sets_lock);
	int k = 0;
	while (k < nc_nmasks && nc_masks[k] != mask)
		k++;
	if (k == nc_nmasks && nc_nmasks < 8) {
		nc_masks[nc_nmasks++] = mask;
		added = 1;
	}
	ReleaseSRWLockExclusive(&nc_sets_lock);
	if (added)
		nc_sets_save();
	return added;
}

// a worker's job: compile(code, dwords, flags, ints, nints) puts one variant into the disk cache (base: the flags every variant has)
static void nc_warm_job(const nc_job *j, int base, void (*compile)(const uint32_t *, size_t, int, const sm3_int_input *, int))
{
	if (j->variant == 1) {
		compile(j->code, j->dwords, j->flags, j->nints ? j->ints : NULL, j->nints);
		return;
	}
	if (j->variant == 0) {
		compile(j->code, j->dwords, base, NULL, 0); // (the other variants: the same job again from the second queue, nc_thread)
		return;
	}
	const int is_vs = (j->code[0] >> 16) == 0xfffe;
	if (is_vs) {
		static _Thread_local struct {
			sm3_int_input in[32];
			int n;
		} sets[NC_MAX_SETS];
		AcquireSRWLockShared(&nc_sets_lock);
		const int n = nc_nsets;
		for (int k = 0; k < n; k++) {
			sets[k].n = nc_sets[k].n;
			memcpy(sets[k].in, nc_sets[k].in, sizeof(sets[k].in));
		}
		ReleaseSRWLockShared(&nc_sets_lock);
		for (int k = j->done; k < n; k++) {
			if (k > j->done && (nc_urgent > 0 || nc_hold_back())) { // (a frame waits for a variant, or a level's picture began with much left)
				((nc_job *)j)->done = k, ((nc_job *)j)->more = 1;
				return;
			}
			compile(j->code, j->dwords, base, sets[k].in, sets[k].n);
		}
	} else {
		unsigned masks[8];
		AcquireSRWLockShared(&nc_sets_lock);
		const int n = nc_nmasks;
		memcpy(masks, nc_masks, sizeof(masks));
		ReleaseSRWLockShared(&nc_sets_lock);
		for (int k = j->done; k < n; k++) {
			if (k > j->done && (nc_urgent > 0 || nc_hold_back())) {
				((nc_job *)j)->done = k, ((nc_job *)j)->more = 1;
				return;
			}
			compile(j->code, j->dwords, base | (int)SM3_SHADOW_MASK(masks[k]), NULL, 0);
		}
	}
}

static DWORD WINAPI nc_thread(void *unused)
{
	(void)unused;
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	for (;;) {
		const int play = nc_hold_back();
		EnterCriticalSection(&nc_lock);
		nc_job *j = nc_head;
		if (j && (!play || j->variant == 1)) { // (the variants a frame waits for are at the queue's front: nc_enqueue_variant)
			nc_head = j->next;
			if (!nc_head)
				nc_tail = NULL;
		} else if (!j && !play && (j = nc_later_head) != NULL) {
			nc_later_head = j->next;
			if (!nc_later_head)
				nc_later_tail = NULL;
		} else
			j = NULL;
		LeaveCriticalSection(&nc_lock);
		if (!j) {
			WaitForSingleObject(nc_event, 250); // (a time-out: the work left over from a level goes on when its picture has stopped, which nothing signals)
			continue;
		}
		if (j->variant == 1) { // (a frame is held for it)
			SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
			nc_work(j);
			SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
			AcquireSRWLockExclusive(&nc_urgent_lock);
			nc_urgent--;
			ReleaseSRWLockExclusive(&nc_urgent_lock);
			WakeAllConditionVariable(&nc_urgent_done);
		} else
			nc_work(j);
		if (j->variant == 2 && j->more) { // gave way: back to the front of its queue, the rest of its variants later
			j->more = 0;
			EnterCriticalSection(&nc_lock);
			j->next = nc_later_head;
			nc_later_head = j;
			if (!nc_later_tail)
				nc_later_tail = j;
			LeaveCriticalSection(&nc_lock);
			if (nc_hold_back())
				Sleep(100);
			continue;
		}
		if (j->variant == 0) { // the common variant is made: the others when no shader waits for its common one
			j->variant = 2;
			j->next = NULL;
			EnterCriticalSection(&nc_lock);
			if (nc_later_tail)
				nc_later_tail->next = j;
			else
				nc_later_head = j;
			nc_later_tail = j;
			LeaveCriticalSection(&nc_lock);
			continue;
		}
		if (j->variant != 1)
			InterlockedDecrement(&nc_outstanding);
		free(j->code);
		free(j);
	}
	return 0;
}

static int nc_start(void (*work)(const nc_job *))
{
	if (getenv("MW2COOP_NOPREWARM"))
		return 0;
	nc_sets_load();
	if (InterlockedCompareExchange(&nc_started, 1, 0) == 0) {
		InitializeCriticalSection(&nc_lock);
		nc_work = work;
		MemoryBarrier();
		nc_event = CreateEventA(NULL, FALSE, FALSE, NULL); // (auto reset: one worker wakes per signal)
		// The main thread waits for the database thread at points of a level's load, and that thread now waits for the compiling: QA 2026-12-03, the airport's first
		// load with empty caches, one stretch of 7.6 s without a frame of the loading screen. Windows would mark the window "not responding" after 5 s.
		DisableProcessWindowsGhosting();
		ng_before_scene = nc_before_scene;
		shader_gate.left = nc_gate_left;
		shader_gate.box = nc_gate_box;
		// as many workers as the processor leaves free, 2 to 6: a level without a film before it loads in some 8 s, and two workers had not made its common variants by
		// then (QA 2026-12-03, 'ending' with an empty cache: 57 shaders compiled at the first frame, 1.5 s)
		SYSTEM_INFO si;
		GetSystemInfo(&si);
		int workers = (int)si.dwNumberOfProcessors - 2; // (they work while a loading screen waits for them, where the processor is theirs: natcache.h's top)
		workers = workers < 2 ? 2 : workers > 12 ? 12 : workers;
		nc_nworkers = workers;
		for (int i = 0; i < workers; i++)
			CloseHandle(CreateThread(NULL, 0, nc_thread, NULL, 0, NULL));
	}
	while (!*(void *volatile *)&nc_event) // (the first caller is still setting up)
		Sleep(0);
	return 1;
}

static void nc_push(nc_job *j, int front)
{
	EnterCriticalSection(&nc_lock);
	if (front) {
		j->next = nc_head;
		nc_head = j;
		if (!nc_tail)
			nc_tail = j;
	} else {
		if (nc_tail)
			nc_tail->next = j;
		else
			nc_head = j;
		nc_tail = j;
	}
	LeaveCriticalSection(&nc_lock);
	SetEvent(nc_event);
}

static void nc_enqueue(const uint32_t *code, size_t dwords, void (*work)(const nc_job *))
{
	if (!code || !dwords || !nc_start(work))
		return;
	nc_job *j = calloc(1, sizeof(*j));
	if (!j || !(j->code = malloc(dwords * 4))) {
		free(j);
		return;
	}
	memcpy(j->code, code, dwords * 4);
	j->dwords = dwords;
	InterlockedIncrement(&nc_outstanding);
	nc_push(j, 0);
	// A level loads (or a menu is up): wait for the workers, see nc_hold_back's comment. 30 s at most for one shader, whatever happens. Not on a thread with a window
	// (the game's main thread, which draws the loading screen and answers Windows): what it queues is not waited for.
	if (!nc_in_play() && !IsGUIThread(FALSE)) {
		const DWORD t0 = GetTickCount();
		while (nc_outstanding > 2 * nc_nworkers && GetTickCount() - t0 < 30000 && !nc_in_play())
			Sleep(2);
	}
}

// one variant (flags, integer inputs), compiled into the disk cache ahead of the shaders' warm-up; 0 when there are no workers (MW2COOP_NOPREWARM)
static inline int nc_enqueue_variant(const uint32_t *code, size_t dwords, int flags, const sm3_int_input *ints, int nints, void (*work)(const nc_job *))
{
	if (!code || !dwords || !nc_start(work))
		return 0;
	nc_job *j = calloc(1, sizeof(*j));
	if (!j || !(j->code = malloc(dwords * 4))) {
		free(j);
		return 0;
	}
	memcpy(j->code, code, dwords * 4);
	j->dwords = dwords;
	j->variant = 1;
	j->flags = flags;
	j->nints = ints && nints > 0 ? (nints > 32 ? 32 : nints) : 0;
	if (j->nints)
		memcpy(j->ints, ints, (size_t)j->nints * sizeof(*ints));
	AcquireSRWLockExclusive(&nc_urgent_lock);
	nc_urgent++;
	ReleaseSRWLockExclusive(&nc_urgent_lock);
	nc_push(j, 1);
	return 1;
}

// waits until the variants queued by nc_enqueue_variant are compiled, timeout_ms at most
static inline void nc_wait_variants(DWORD timeout_ms)
{
	const ULONGLONG end = GetTickCount64() + timeout_ms;
	AcquireSRWLockExclusive(&nc_urgent_lock);
	while (nc_urgent > 0) {
		const ULONGLONG now = GetTickCount64();
		if (now >= end)
			break;
		SleepConditionVariableSRW(&nc_urgent_done, &nc_urgent_lock, (DWORD)(end - now), 0);
	}
	ReleaseSRWLockExclusive(&nc_urgent_lock);
}
