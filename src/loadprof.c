// QA tool ([native] loadprof=<seconds>, 64-bit): a sampling profile of the game (its start and level load, or with loadprofat=<s> a stretch of play). A thread looks at every
// other thread of the process every few milliseconds, notes where a thread that used processor time stands (the game's image: the address in 256-byte buckets; this mod: in
// 64-byte buckets, for llvm-addr2line on a build with symbols; another module: its name and the mod's or the game's code that called it) and, after the given time, writes
// the busiest places to the log in milliseconds of processor time per second of play.
#include <windows.h>
#include <tlhelp32.h>
#include <intrin.h>
#include <stdint.h>
#include <string.h>

#include "log.h"
#include "loadprof.h"
#include "game.h"

#ifdef _WIN64
#define MAX_KEYS 4096
static struct {
	char key[64];
	ULONG64 w; // processor cycles
} keys[MAX_KEYS];
static int nkeys;

static void note_w(const char *key, ULONG64 w)
{
	for (int i = 0; i < nkeys; i++)
		if (!strcmp(keys[i].key, key)) {
			keys[i].w += w;
			return;
		}
	if (nkeys < MAX_KEYS) {
		lstrcpynA(keys[nkeys].key, key, sizeof(keys[0].key));
		keys[nkeys++].w = w;
	}
}

static unsigned prof_delay;
static int prof_wall; // [native] loadprofwall=1: where every thread STANDS (wall time, the waits too), with the caller's caller; default: where the processor time goes
void loadprof_wall(int on)
{
	prof_wall = on;
}

// The profile is weighted by processor time, not by samples: at each sample a thread's QueryThreadCycleTime is read, and the cycles it used since its sample before go to
// the place it stands at now. A waiting thread (its own cycles do not move) weighs nothing, wherever it waits, so the system's modules need not be left out: a thread that is
// busy inside the system (a file write, VirtualQuery, a lock) is seen, and it is put down to the code that called the system: the first return address on its stack that
// points into this mod's code (key "mod>...") or the game's ("exe>...").
#define MAX_THREADS 256
static struct {
	DWORD tid;
	ULONG64 cycles;
} seen[MAX_THREADS];
static int nseen;

static ULONG64 cycles_since(DWORD tid, ULONG64 now) // the thread's cycles since its sample before; 0 at its first
{
	for (int i = 0; i < nseen; i++)
		if (seen[i].tid == tid) {
			const ULONG64 d = now - seen[i].cycles;
			seen[i].cycles = now;
			return d;
		}
	if (nseen < MAX_THREADS) {
		seen[nseen].tid = tid;
		seen[nseen++].cycles = now;
	}
	return 0;
}

static void text_range(const uint8_t *image, const uint8_t **lo, const uint8_t **hi) // the image's code section
{
	const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
	const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
	*lo = *hi = image;
	for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
		if (s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) {
			*lo = image + s[i].VirtualAddress;
			*hi = *lo + s[i].Misc.VirtualSize;
			return;
		}
}

static int after_call(const uint8_t *ret) // 1 when the bytes before a return address are a call instruction (the common forms)
{
	return ret[-5] == 0xe8 || (ret[-2] == 0xff && (ret[-1] & 0x38) == 0x10) || (ret[-3] == 0xff && (ret[-2] & 0x38) == 0x10) || (ret[-6] == 0xff && ret[-5] == 0x15) ||
	       (ret[-7] == 0xff && (ret[-6] & 0x38) == 0x10);
}

static DWORD WINAPI prof_thread(LPVOID arg)
{
	DWORD seconds = (DWORD)(uintptr_t)arg, self = GetCurrentThreadId(), pid = GetCurrentProcessId();
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	HMODULE mod_self = NULL; // this DLL: its own buckets are told apart from the real winmm.dll
	GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)prof_thread, &mod_self);
	const uint8_t *mod_lo, *mod_hi, *exe_lo, *exe_hi;
	text_range((const uint8_t *)mod_self, &mod_lo, &mod_hi);
	text_range(base, &exe_lo, &exe_hi);
	if (prof_delay) { // [native] loadprofat=<s>: the profile starts that many seconds after the game started (a level's fight, not its load)
		Sleep(prof_delay * 1000);
		log_printf("loadprof: sampling now");
	}
	DWORD start = GetTickCount();
	LARGE_INTEGER q0, q1, qf;
	QueryPerformanceCounter(&q0);
	QueryPerformanceFrequency(&qf);
	const ULONG64 tsc0 = __rdtsc();
	unsigned samples = 0;
	ULONG64 round_tsc = __rdtsc();
	while (GetTickCount() - start < seconds * 1000) {
		const ULONG64 round_cycles = __rdtsc() - round_tsc;
		round_tsc += round_cycles;
		HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
		THREADENTRY32 te = {.dwSize = sizeof(te)};
		if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te))
			do {
				if (te.th32OwnerProcessID != pid || te.th32ThreadID == self)
					continue;
				HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
				if (!h)
					continue;
				ULONG64 cyc = 0;
				if (QueryThreadCycleTime(h, &cyc)) {
					// (loadprofwall: every thread weighs the wall time since the round before, waiting or not: where the threads stand, not where they work)
					const ULONG64 w = prof_wall ? round_cycles : cycles_since(te.th32ThreadID, cyc);
					if (w && SuspendThread(h) != (DWORD)-1) { // (a thread that used no cycles is not stopped at all)
						CONTEXT c;
						memset(&c, 0, sizeof(c));
						c.ContextFlags = prof_wall ? CONTEXT_FULL : CONTEXT_CONTROL;
						const BOOL got = GetThreadContext(h, &c);
						// loadprofwall: the thread's call chain, walked while it stands (the unwinder reads its stack); up to 28 frames
						uint64_t frames[28];
						int nframes = 0;
						if (prof_wall && got) {
							CONTEXT u = c;
							while (nframes < 28 && u.Rip > 0x10000) {
								frames[nframes++] = u.Rip;
								DWORD64 image = 0;
								PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(u.Rip, &image, NULL);
								if (!fe) { // a leaf function: its return address is on top of the stack
									uint64_t ret = 0;
									SIZE_T n = 0;
									if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)u.Rsp, &ret, 8, &n) || n != 8)
										break;
									u.Rip = ret;
									u.Rsp += 8;
								} else {
									void *handler_data = NULL;
									DWORD64 establisher = 0;
									RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, u.Rip, fe, &u, &handler_data, &establisher, NULL);
								}
							}
						}
						uint64_t stack[192];
						SIZE_T have = 0;
						if (got && !ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)c.Rsp, stack, sizeof(stack), &have))
							have = 0;
						// (the thread goes on before the module lookup: GetModuleHandleEx takes the loader lock, which a suspended thread may hold during a
						// level load, and the profiler then waited for ever with the game stopped, audit 2026-11-18, glue F7)
						ResumeThread(h);
						if (got && prof_wall) { // the chain: the modules from where it stands outwards (each once in a row), the game's and the mod's frames with their place
							char key[64];
							int kl = 0;
							char last[8] = "";
							int placed = 0;
							for (int i = 0; i < nframes && kl < 50 && placed < 3; i++) {
								const uint8_t *a = (const uint8_t *)(uintptr_t)frames[i];
								if (a >= exe_lo && a < exe_hi) {
									kl += wsprintfA(key + kl, "%sexe+%06x", kl ? "<" : "", (unsigned)((a - base) & ~0x3full));
									placed++, last[0] = 0;
									continue;
								}
								if (a >= mod_lo && a < mod_hi) {
									kl += wsprintfA(key + kl, "%smod+%06x", kl ? "<" : "", (unsigned)((a - (const uint8_t *)mod_self) & ~0x3full));
									placed++, last[0] = 0;
									continue;
								}
								HMODULE sm = NULL;
								char sn[MAX_PATH], shortn[8] = "?";
								if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &sm) && sm) {
									DWORD n = GetModuleFileNameA(sm, sn, sizeof(sn));
									while (n > 0 && sn[n - 1] != 0x5c)
										n--;
									lstrcpynA(shortn, sn + n, 7);
								}
								if (lstrcmpiA(shortn, last)) {
									kl += wsprintfA(key + kl, "%s%s", kl ? "<" : "", shortn);
									lstrcpynA(last, shortn, sizeof(last));
								}
							}
							wsprintfA(key + kl, " t%lu", (unsigned long)(te.th32ThreadID % 100000));
							note_w(key, w);
							samples++;
						} else if (got) {
							HMODULE m = NULL;
							char key[64], name[MAX_PATH];
							const char *file = "?";
							if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)c.Rip, &m) && m) {
								DWORD n = GetModuleFileNameA(m, name, sizeof(name));
								while (n > 0 && name[n - 1] != 0x5c)
									n--;
								file = name + n;
							}
							const unsigned long t = (unsigned long)(te.th32ThreadID % 100000);
							if (m == (HMODULE)base)
								wsprintfA(key, "exe+%06x t%lu", (unsigned)(((uint8_t *)c.Rip - base) & ~0xffull), t);
							else if (m == mod_self)
								wsprintfA(key, "mod+%06x t%lu", (unsigned)(((uint8_t *)c.Rip - (uint8_t *)m) & ~0x3full), t);
							else { // the system or another module: put down to the mod's or the game's code that called it
								const uint8_t *from = NULL, *from2 = NULL;
								int in_mod = 0;
								for (SIZE_T i = 0; i < have / 8 && !from2; i++) {
									const uint8_t *r = (const uint8_t *)(uintptr_t)stack[i];
									const int m_hit = r >= mod_lo + 8 && r < mod_hi && after_call(r), e_hit = !m_hit && r >= exe_lo + 8 && r < exe_hi && after_call(r);
									if (!m_hit && !e_hit)
										continue;
									if (!from)
										from = r, in_mod = m_hit;
									else if (r != from)
										from2 = r;
									if (!prof_wall)
										break;
								}
								if (prof_wall == 2 && from) { // the modules between where it stands and that caller (an overlay's or a driver's hook in the way)
									char chain[28];
									int cl = wsprintfA(chain, "%.6s", file);
									char last[8];
									lstrcpynA(last, file, 7);
									for (SIZE_T i = 0; i < have / 8 && (const uint8_t *)(uintptr_t)stack[i] != from && cl < 20; i++) {
										HMODULE sm = NULL;
										char sn[MAX_PATH], shortn[8];
										if (stack[i] < 0x10000 || stack[i] >> 47 ||
										    !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)stack[i], &sm) || !sm)
											continue;
										DWORD n = GetModuleFileNameA(sm, sn, sizeof(sn));
										while (n > 0 && sn[n - 1] != 0x5c)
											n--;
										lstrcpynA(shortn, sn + n, 7);
										if (lstrcmpiA(shortn, last)) {
											cl += wsprintfA(chain + cl, "<%s", shortn);
											lstrcpynA(last, shortn, sizeof(last));
										}
									}
									wsprintfA(key, "%s>%s+%06x t%lu", in_mod ? "mod" : "exe", chain, (unsigned)((from - (in_mod ? (const uint8_t *)mod_self : base)) & ~0x3full), t);
								} else if (prof_wall && from) // (the caller's caller too: which wait of the game's or the mod's it is)
									wsprintfA(key, "%s>%.10s+%06x<%c%06x t%lu", in_mod ? "mod" : "exe", file, (unsigned)((from - (in_mod ? (const uint8_t *)mod_self : base)) & ~0x3full),
										  !from2 ? '-' : from2 >= mod_lo && from2 < mod_hi ? 'm' : 'e',
										  from2 ? (unsigned)((from2 - (from2 >= mod_lo && from2 < mod_hi ? (const uint8_t *)mod_self : base)) & ~0x3full) : 0, t);
								else if (from && in_mod)
									wsprintfA(key, "mod>%.12s+%06x t%lu", file, (unsigned)((from - (const uint8_t *)mod_self) & ~0x3full), t);
								else if (from)
									wsprintfA(key, "exe>%.12s+%06x t%lu", file, (unsigned)((from - base) & ~0xffull), t);
								else
									wsprintfA(key, "%.20s t%lu", file, t);
							}
							note_w(key, w);
							samples++;
						}
					}
				}
				CloseHandle(h);
			} while (Thread32Next(snap, &te));
		if (snap != INVALID_HANDLE_VALUE)
			CloseHandle(snap);
		Sleep(2);
	}
	QueryPerformanceCounter(&q1);
	const double wall = (double)(q1.QuadPart - q0.QuadPart) / (double)qf.QuadPart;
	const double cyc_per_ms = (double)(__rdtsc() - tsc0) / (wall * 1000.0);
	// the busiest first
	for (int i = 0; i < nkeys; i++)
		for (int j = i + 1; j < nkeys; j++)
			if (keys[j].w > keys[i].w) {
				typeof(keys[0]) t = keys[i];
				keys[i] = keys[j];
				keys[j] = t;
			}
	log_printf("loadprof: %u busy thread samples in %.1f s (weighted by each thread's processor cycles)", samples, wall);
	{ // where the work was: the game, this mod (its own code, and the system called from it), the rest (graphics driver, system)
		ULONG64 exe_w = 0, mod_w = 0, modsys_w = 0, other_w = 0, all = 0;
		for (int i = 0; i < nkeys; i++) {
			all += keys[i].w;
			if (!strncmp(keys[i].key, "exe+", 4) || !strncmp(keys[i].key, "exe>", 4))
				exe_w += keys[i].w;
			else if (!strncmp(keys[i].key, "mod+", 4))
				mod_w += keys[i].w;
			else if (!strncmp(keys[i].key, "mod>", 4))
				modsys_w += keys[i].w;
			else
				other_w += keys[i].w;
		}
		if (!all)
			all = 1;
		log_printf("loadprof: processor time, ms per second of play: all %.0f = game %.0f (%.1f%%), this mod's code %.1f (%.2f%%), the system called by this mod %.1f (%.2f%%), other modules %.0f (%.1f%%)",
			   (double)all / cyc_per_ms / wall, (double)exe_w / cyc_per_ms / wall, 100.0 * (double)exe_w / (double)all, (double)mod_w / cyc_per_ms / wall, 100.0 * (double)mod_w / (double)all,
			   (double)modsys_w / cyc_per_ms / wall, 100.0 * (double)modsys_w / (double)all, (double)other_w / cyc_per_ms / wall, 100.0 * (double)other_w / (double)all);
	}
	{ // what the process read and how long each thread worked (CPU time, user + kernel) in that time: a thread that worked less than the clock was waiting (disk, GPU, locks)
		IO_COUNTERS io;
		if (GetProcessIoCounters(GetCurrentProcess(), &io))
			log_printf("loadprof: process read %llu MB in %llu reads, wrote %llu MB", (unsigned long long)(io.ReadTransferCount >> 20), (unsigned long long)io.ReadOperationCount, (unsigned long long)(io.WriteTransferCount >> 20));
		HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
		THREADENTRY32 te = {.dwSize = sizeof(te)};
		if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te))
			do {
				if (te.th32OwnerProcessID != pid)
					continue;
				HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
				FILETIME c, e, k, u;
				if (h && GetThreadTimes(h, &c, &e, &k, &u)) {
					unsigned long long ms = (((unsigned long long)u.dwHighDateTime << 32 | u.dwLowDateTime) + ((unsigned long long)k.dwHighDateTime << 32 | k.dwLowDateTime)) / 10000;
					if (ms > 300) {
						// where Windows may run it: the affinity the game (or the mod) gave it and its ideal processor (the game pins its threads, rva of its
						// SetThreadAffinityMask import 0x31c...: a 2009 engine that takes each logical processor for a core)
						GROUP_AFFINITY ga = {0};
						PROCESSOR_NUMBER ideal = {0};
						GetThreadGroupAffinity(h, &ga);
						GetThreadIdealProcessorEx(h, &ideal);
						log_printf("loadprof: thread %lu worked %llu ms (user %llu, kernel %llu), affinity 0x%llx, ideal processor %u, priority %d", (unsigned long)te.th32ThreadID, ms,
							   (((unsigned long long)u.dwHighDateTime << 32 | u.dwLowDateTime) / 10000), (((unsigned long long)k.dwHighDateTime << 32 | k.dwLowDateTime) / 10000),
							   (unsigned long long)ga.Mask, (unsigned)ideal.Number, GetThreadPriority(h));
					}
				}
				if (h)
					CloseHandle(h);
			} while (Thread32Next(snap, &te));
		if (snap != INVALID_HANDLE_VALUE)
			CloseHandle(snap);
	}
	// the mod's places first (every one), then the busiest of all
	for (int i = 0; i < nkeys; i++)
		if (!strncmp(keys[i].key, "mod", 3) && (double)keys[i].w / cyc_per_ms / wall >= 0.02)
			log_printf("loadprof: mod %7.2f ms/s  %s", (double)keys[i].w / cyc_per_ms / wall, keys[i].key);
	for (int i = 0; i < nkeys && i < (prof_wall ? 160 : 60); i++)
		log_printf("loadprof: %7.2f ms/s  %s", (double)keys[i].w / cyc_per_ms / wall, keys[i].key);
	return 0;
}

// QA: the engine's aspect numbers every 5 seconds (video aspect 0x4113738, pixel aspect 0x411373c, the cgame's aspect 0x43c640, the render side's 0x548c0c, window height 0x4113724)
static DWORD WINAPI aspect_thread(LPVOID unused)
{
	(void)unused;
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	for (;;) {
		Sleep(5000);
		log_printf("aspectlog: video %g pixel %g cgame %g render %g height %d", *(float *)(base + XR(0x4113738)), *(float *)(base + XR(0x411373c)), *(float *)(base + XR(0x43c640)), *(float *)(base + XR(0x548c0c)),
			   *(int *)(base + XR(0x4113724)));
		for (int n = 0; n < 6; n++) { // the screen placements (rva 0x5e0b80 + n * 0x70) and the flag the place lookup tests (0x5e0ccc)
			const float *q = (const float *)(base + XR(0x5e0b80) + n * 0x70);
			log_printf("aspectlog: placement %d: scale %g %g | full %g %g | real viewport %g %g %g %g | virt view %g %g %g %g | real view %g %g %g %g | last %g %g", n, q[0], q[1], q[2], q[3], q[6], q[7], q[8], q[9], q[10], q[11], q[12], q[13], q[14], q[15], q[16], q[17], q[26], q[27]);
		}
		log_printf("aspectlog: place lookup flag (0x5e0ccc) = %d", *(int *)(base + XR(0x5e0ccc)));
	}
	return 0;
}

void aspectlog_start(void)
{
	HANDLE t = CreateThread(NULL, 0, aspect_thread, NULL, 0, NULL);
	if (t)
		CloseHandle(t);
}


// QA ([native] readlog=1): the engine's ReadFile calls (its import at rva 0x31c308): how many, how big, and how long the process waited in them, per size class, logged every 10 seconds
static BOOL (WINAPI *readfile_original)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
static volatile LONG64 rf_calls[8], rf_bytes[8], rf_ticks[8];
static BOOL WINAPI readfile_hook(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov)
{
	LARGE_INTEGER a, b;
	QueryPerformanceCounter(&a);
	BOOL r = readfile_original(h, buf, n, got, ov);
	QueryPerformanceCounter(&b);
	int c = n <= 512 ? 0 : n <= 2048 ? 1 : n <= 8192 ? 2 : n <= 32768 ? 3 : n <= 131072 ? 4 : n <= 1048576 ? 5 : 6;
	InterlockedIncrement64(&rf_calls[c]);
	InterlockedAdd64(&rf_bytes[c], n);
	InterlockedAdd64(&rf_ticks[c], b.QuadPart - a.QuadPart);
	return r;
}
static DWORD WINAPI readlog_thread(LPVOID unused)
{
	(void)unused;
	static const char *const names[7] = {"<=512", "<=2K", "<=8K", "<=32K", "<=128K", "<=1M", ">1M"};
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	for (;;) {
		Sleep(10000);
		for (int c = 0; c < 7; c++)
			if (rf_calls[c])
				log_printf("readlog: %-6s %8lld calls %8lld KB %8.0f ms inside ReadFile", names[c], (long long)rf_calls[c], (long long)(rf_bytes[c] >> 10), 1000.0 * (double)rf_ticks[c] / (double)f.QuadPart);
	}
	return 0;
}

void readlog_start(void)
{
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	void **slot = (void **)(base + XR(0x31c308));
	DWORD old;
	if (*slot != (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "ReadFile") && *slot != (void *)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "ReadFile")) {
		log_printf("readlog: the ReadFile import is not where expected");
		return;
	}
	readfile_original = (BOOL(WINAPI *)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED))*slot;
	if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old))
		return;
	*slot = (void *)readfile_hook;
	VirtualProtect(slot, sizeof(void *), old, &old);
	HANDLE t = CreateThread(NULL, 0, readlog_thread, NULL, 0, NULL);
	if (t)
		CloseHandle(t);
	log_printf("readlog: ReadFile calls are counted");
}

// QA ([native] sleeplog=1, 64-bit): the game's Sleep calls (its import at rva 0x31c228, reached through the stub rva 0x203b70) by the place that called the stub: how
// many, the milliseconds asked for and the time they really took, every 5 s. For the frame limiter of Com_Frame (it sleeps 1 ms at a time while the frame's
// milliseconds are below 1000 / com_maxfps, or below 1), the waits of the split screen and whatever else sleeps on the game's threads.
static void (WINAPI *sleep_original)(DWORD);
#define SLEEP_SITES 24
static struct {
	void *volatile site;
	volatile LONG calls, asked;
	volatile LONG64 ticks;
} sleep_sites[SLEEP_SITES];
static void WINAPI sleep_hook(DWORD ms)
{
	void *site = __builtin_return_address(0);
	LARGE_INTEGER a, b;
	QueryPerformanceCounter(&a);
	sleep_original(ms);
	QueryPerformanceCounter(&b);
	for (int i = 0; i < SLEEP_SITES; i++) {
		if (!sleep_sites[i].site)
			InterlockedCompareExchangePointer((PVOID volatile *)&sleep_sites[i].site, site, NULL);
		if (sleep_sites[i].site == site) {
			InterlockedIncrement(&sleep_sites[i].calls);
			InterlockedExchangeAdd(&sleep_sites[i].asked, (LONG)ms);
			InterlockedExchangeAdd64(&sleep_sites[i].ticks, b.QuadPart - a.QuadPart);
			return;
		}
	}
}
static DWORD WINAPI sleeplog_thread(LPVOID unused)
{
	(void)unused;
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	for (;;) {
		SleepEx(5000, FALSE);
		for (int i = 0; i < SLEEP_SITES && sleep_sites[i].site; i++) {
			const LONG calls = InterlockedExchange(&sleep_sites[i].calls, 0), asked = InterlockedExchange(&sleep_sites[i].asked, 0);
			const LONG64 ticks = InterlockedExchange64(&sleep_sites[i].ticks, 0);
			if (calls)
				log_printf("sleeplog: 5 s: caller exe+0x%llx: %ld sleeps, %ld ms asked for, %.1f ms taken (%.2f ms each)", (unsigned long long)((uint8_t *)sleep_sites[i].site - base),
					   calls, asked, (double)ticks * 1000.0 / (double)f.QuadPart, (double)ticks * 1000.0 / (double)f.QuadPart / calls);
		}
	}
	return 0;
}
void sleeplog_start(void)
{
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	void **slot = (void **)(base + XR(0x31c228));
	DWORD old;
	if (*slot != (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "Sleep") && *slot != (void *)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "Sleep")) {
		log_printf("sleeplog: the Sleep import is not where expected");
		return;
	}
	sleep_original = (void(WINAPI *)(DWORD))*slot;
	if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old))
		return;
	*slot = (void *)sleep_hook;
	VirtualProtect(slot, sizeof(void *), old, &old);
	HANDLE t = CreateThread(NULL, 0, sleeplog_thread, NULL, 0, NULL);
	if (t)
		CloseHandle(t);
	log_printf("sleeplog: the game's Sleep calls are counted by caller");
}

void loadprof_start(unsigned seconds, unsigned delay)
{
	prof_delay = delay;
	HANDLE t = CreateThread(NULL, 0, prof_thread, (LPVOID)(uintptr_t)seconds, 0, NULL);
	if (t)
		CloseHandle(t);
}
#else
void readlog_start(void)
{
}
void aspectlog_start(void)
{
}
void sleeplog_start(void)
{
}
void loadprof_wall(int on)
{
	(void)on;
}
void loadprof_start(unsigned seconds, unsigned delay)
{
	(void)seconds;
	(void)delay;
}
#endif
