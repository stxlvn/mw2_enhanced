// QA: MW2COOP_FPSLOG=<seconds> (1 = every 5 s): the frame rate and the frame times of what is shown, in any state of the mod, the game without it too
// (MW2COOP_QA_BARE=1: the DLL only passes the winmm calls on and runs this meter: the baseline of every optimisation, main.c).
// One line per period: the frames shown, their rate, the frame time's mean, median, 99th and 99.9th percentile and longest, and the process's CPU time in the
// period (all its threads, in percent of one core: what a weak processor has to find). Frames are counted at the game's Direct3D 9 EndScene (shot.c hooks it,
// once per frame in the game's own picture), or at the presents of the split screen and the native renderers when those tick (the split screen ends several
// scenes a frame).
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fpslog.h"
#include "game.h"
#include "log.h"
#include "shot.h"

#ifdef _WIN64
#define FPS_CG_TIME XR(0x422434) // cg.time (native.c's RVA_CG_TIME)
#else
#define FPS_CG_TIME XR(0x374c20)
#endif

#define MAXF 16384
typedef struct {
	unsigned n, lost;
	LONGLONG last;
	float ms[MAXF];
} source_t;
static source_t src[2]; // 0: EndScene, 1: presents
static CRITICAL_SECTION lock;
static volatile LONG on;
static LONGLONG hz;
static DWORD period_ms;

void fpslog_tick(int present)
{
	if (!on)
		return;
	LARGE_INTEGER c;
	QueryPerformanceCounter(&c);
	source_t *s = &src[present ? 1 : 0];
	EnterCriticalSection(&lock);
	if (s->last) {
		if (s->n < MAXF)
			s->ms[s->n++] = (float)((double)(c.QuadPart - s->last) * 1000.0 / (double)hz);
		else
			s->lost++;
	}
	s->last = c.QuadPart;
	LeaveCriticalSection(&lock);
}

// The game ends more than one scene in a frame (QA 2026-12-03: two, from two places of its code): a frame is an end from the place that was seen first.
static void *volatile sites[4];
static volatile LONG site_calls[4];

void fpslog_scene_end(void *caller)
{
	if (!on)
		return;
	for (int i = 0; i < 4; i++) {
		if (!sites[i])
			InterlockedCompareExchangePointer((PVOID volatile *)&sites[i], caller, NULL);
		if (sites[i] == caller) {
			InterlockedIncrement(&site_calls[i]);
			if (i == 0)
				fpslog_tick(0);
			return;
		}
	}
}

static int by_ms(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y;
}

static ULONGLONG cpu_100ns(void)
{
	FILETIME c, e, k, u;
	if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
		return 0;
	return (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime);
}

static DWORD WINAPI meter(LPVOID p)
{
	(void)p;
	static float ms[MAXF];
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	ULONGLONG cpu0 = cpu_100ns();
	const DWORD start = GetTickCount();
	for (;;) {
		Sleep(period_ms);
		shot_hook_now(); // (the game's device, once it is there)
		QueryPerformanceCounter(&t1);
		const ULONGLONG cpu1 = cpu_100ns();
		EnterCriticalSection(&lock);
		const int which = src[1].n ? 1 : 0; // presents when they tick (the split screen, the native renderers), else the scene ends
		unsigned n = src[which].n;
		const unsigned lost = src[which].lost;
		memcpy(ms, src[which].ms, n * sizeof(ms[0]));
		src[0].n = src[1].n = src[0].lost = src[1].lost = 0;
		LeaveCriticalSection(&lock);
		const double secs = (double)(t1.QuadPart - t0.QuadPart) / (double)hz;
		const double cpu = secs > 0 ? (double)(cpu1 - cpu0) / 1e5 / secs : 0; // percent of one core
		t0 = t1;
		cpu0 = cpu1;
		{ // once: the places the scenes are ended from
			static int told;
			if (!told && site_calls[0] > 200) {
				told = 1;
				uint8_t *exe = (uint8_t *)GetModuleHandleA(NULL);
				log_printf("fps: scene ends by caller: %p (exe+0x%llx) %ld, %p %ld, %p %ld, %p %ld; frames are the first one's", sites[0],
					   (unsigned long long)((uint8_t *)sites[0] - exe), site_calls[0], sites[1], site_calls[1], sites[2], site_calls[2], sites[3], site_calls[3]);
			}
		}
#ifdef _WIN64
		{ // the inputs of the game's frame limiter (Com_Frame, rva 0x1fbf1b..0x1fbfd1: it sleeps 1 ms at a time until the frame's milliseconds reach 1000 / the limit):
		  // com_maxfps, and the float that caps it (rva 0x3c3960, used when it is below the constant at 0x385a0c, times the one at 0x31e6b0); raw-ok: QA, reference build
			const uint8_t *exe = (const uint8_t *)GetModuleHandleA(NULL);
			static int lines;
			const uint8_t *maxfps_dvar = *(const uint8_t *const *)(exe + XR(0x1325c28));
			if (lines < 40 && maxfps_dvar && !IsBadReadPtr(maxfps_dvar, 0x18)) {
				lines++;
				log_printf("fps: limiter: com_maxfps %d, cap float %g (used below %g, times %g)", *(const int *)(maxfps_dvar + 0x10), (double)*(const float *)(exe + XR(0x3c3960)),
					   (double)*(const float *)(exe + XR(0x385a0c)), (double)*(const float *)(exe + XR(0x31e6b0)));
			}
		}
#endif
		if (!n) {
			log_printf("fps: +%lu s: no frame in %.1f s, cpu %.0f%%", (GetTickCount() - start) / 1000, secs, cpu);
			continue;
		}
		double sum = 0;
		for (unsigned i = 0; i < n; i++)
			sum += ms[i];
		qsort(ms, n, sizeof(ms[0]), by_ms);
		// the level's time (the cgame's clock, ms since the level began): two runs are compared over the same stretch of a level by it
		const int level_ms = *(const volatile int *)((const uint8_t *)GetModuleHandleA(NULL) + FPS_CG_TIME);
		log_printf("fps: +%lu s: %s %u frames in %.1f s = %.1f fps; frame ms mean %.2f median %.2f p99 %.2f p99.9 %.2f max %.2f; cpu %.0f%%; level %d ms%s",
			   (GetTickCount() - start) / 1000, which ? "presents" : "scene ends", n + lost, secs, (double)(n + lost) / secs, sum / n, (double)ms[n / 2],
			   (double)ms[(unsigned)((double)n * 0.99)], (double)ms[(unsigned)((double)n * 0.999)], (double)ms[n - 1], cpu, level_ms,
			   lost ? " (more frames than the meter keeps: percentiles of the first)" : "");
#ifdef _WIN64
		{ // where the live player stands and looks (the cgame's player state, rva 0x422440: origin +0x1c, view pitch +0x108 and yaw +0x10c): a run whose player looks
		  // elsewhere draws another scene, and the game takes the PC's real mouse at its start (QA 2026-12-03: runs "in two speeds" were two view directions)
			const uint8_t *ps = (const uint8_t *)GetModuleHandleA(NULL) + XR(0x422440);
			log_printf("fps: view: origin %.0f %.0f %.0f, pitch %.1f, yaw %.1f (level %d ms)", (double)*(const float *)(ps + 0x1c), (double)*(const float *)(ps + 0x20),
				   (double)*(const float *)(ps + 0x24), (double)*(const float *)(ps + 0x108), (double)*(const float *)(ps + 0x10c), level_ms);
		}
#endif
	}
	return 0;
}

void fpslog_install(void)
{
	char v[16];
	const DWORD got = GetEnvironmentVariableA("MW2COOP_FPSLOG", v, sizeof(v));
	if (!got || got >= sizeof(v) || atoi(v) < 1)
		return;
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	hz = f.QuadPart;
	period_ms = (DWORD)(atoi(v) == 1 ? 5 : atoi(v)) * 1000;
	InitializeCriticalSection(&lock);
	InterlockedExchange(&on, 1);
	CloseHandle(CreateThread(NULL, 0, meter, NULL, 0, NULL));
	log_printf("fps: the meter is on, a line every %lu s (MW2COOP_FPSLOG)", period_ms / 1000);
}
