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
typedef struct nc_job {
	struct nc_job *next;
	uint32_t *code;
	size_t dwords;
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

// a vertex declaration's integer inputs (sig: their hash, as nd_decl's); 1 when the set is new
static int nc_note_ints(const sm3_int_input *in, int n, unsigned sig)
{
	if (!in || n <= 0 || !sig)
		return 0;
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
	return added;
}

// a pixel shader variant's shadow sampler mask; 1 when it is new
static int nc_note_mask(unsigned mask)
{
	mask &= 0xffffu;
	if (!mask)
		return 0;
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
		for (int k = 0; k < n; k++)
			compile(j->code, j->dwords, base, sets[k].in, sets[k].n);
	} else {
		unsigned masks[8];
		AcquireSRWLockShared(&nc_sets_lock);
		const int n = nc_nmasks;
		memcpy(masks, nc_masks, sizeof(masks));
		ReleaseSRWLockShared(&nc_sets_lock);
		for (int k = 0; k < n; k++)
			compile(j->code, j->dwords, base | (int)SM3_SHADOW_MASK(masks[k]), NULL, 0);
	}
}

static DWORD WINAPI nc_thread(void *unused)
{
	(void)unused;
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
	for (;;) {
		EnterCriticalSection(&nc_lock);
		nc_job *j = nc_head;
		if (j) {
			nc_head = j->next;
			if (!nc_head)
				nc_tail = NULL;
		} else if ((j = nc_later_head) != NULL) {
			nc_later_head = j->next;
			if (!nc_later_head)
				nc_later_tail = NULL;
		}
		LeaveCriticalSection(&nc_lock);
		if (!j) {
			WaitForSingleObject(nc_event, INFINITE);
			continue;
		}
		nc_work(j);
		if (j->variant == 1) {
			AcquireSRWLockExclusive(&nc_urgent_lock);
			nc_urgent--;
			ReleaseSRWLockExclusive(&nc_urgent_lock);
			WakeAllConditionVariable(&nc_urgent_done);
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
		free(j->code);
		free(j);
	}
	return 0;
}

static int nc_start(void (*work)(const nc_job *))
{
	if (getenv("MW2COOP_NOPREWARM"))
		return 0;
	if (InterlockedCompareExchange(&nc_started, 1, 0) == 0) {
		InitializeCriticalSection(&nc_lock);
		nc_work = work;
		MemoryBarrier();
		nc_event = CreateEventA(NULL, FALSE, FALSE, NULL); // (auto reset: one worker wakes per signal)
		// as many workers as the processor leaves free, 2 to 6: a level without a film before it loads in some 8 s, and two workers had not made its common variants by
		// then (QA 2026-12-03, 'ending' with an empty cache: 57 shaders compiled at the first frame, 1.5 s)
		SYSTEM_INFO si;
		GetSystemInfo(&si);
		int workers = (int)si.dwNumberOfProcessors - 2;
		workers = workers < 2 ? 2 : workers > 6 ? 6 : workers;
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
	nc_push(j, 0);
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
