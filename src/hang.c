// The hang log: a game that stops answering used to leave nothing behind. The stacks of a hung game were only written on request (crash.c: the QA's file
// mw2coop\dumpstacks), and a player who has to end the game from the task manager could send a log that just stops. Now the mod notices it by itself and writes into
// mw2coop.log, which is what players send, for each thread of the game: where it is, what called it, and whether it runs in a circle or waits (its processor time).
//
// Noticed how: a message that does nothing (WM_NULL) is sent to the game's window; Windows hands it over as soon as the game's main thread looks at its messages, which it
// does in every frame, in the menus, in the pause menu, minimized and while the window is moved. Whatever hangs (the renderer's thread, the database thread, a script that
// never ends), the main thread soon waits for it and stops doing that. The second sign is the main loop itself (hang_frame): a loop inside the game can look at the
// messages and still never come back.
//
// The watch takes no lock of the game's, of the log's or of the loader's: a hung game may hold any of them (crash.c, stack_rvas; the control thread stopped with the log's,
// 2026-10-24). So it writes to the log's file by itself (log_file_handle) and the state of the game comes from the last poll (hang_state).
// Time is counted in steps of the watch, not by the clock: a PC that slept, or a game that a tool stopped for an hour, has not hung.
#include <windows.h>
#include <psapi.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "crash.h"
#include "hang.h"
#include "log.h"
#include "scrdebug_stack.h"

#define ASK_MS	    1000  // one question's time to answer
#define STEP_MAX    2500  // the most one round counts for
#define SILENT_MS   15000 // the window has not answered for this long
#define LOOP_MS     60000 // it answers, but the main loop has not come round
#define LOAD_TIMES  4	  // ... and so many times longer while a level loads (2 and 3.5 s on the test PC; an old laptop needs ten times as long)
#define NOWINDOW_MS 60000 // no window at all: a start that does not get that far, an end that does not end
#define BUSY_MS	    2000  // the time the threads' processor use is measured over
#define MAX_RECORDS 4	  // in one run of the game; one that turned out to be a wait does not count, up to MAX_WAITS of them
#define MAX_WAITS   8

static volatile LONG frames;
void hang_frame(void)
{
	InterlockedIncrement(&frames);
}

static char st_map[64];
static volatile int st_ui = -1, st_client = -1, st_server;
void hang_state(const char *map, int ui, int client, int server)
{
	if (strcmp(st_map, map))
		lstrcpynA(st_map, map, sizeof(st_map));
	st_ui = ui, st_client = client, st_server = server;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
	char line[1100];
	SYSTEMTIME t;
	GetLocalTime(&t);
	int n = wsprintfA(line, "%02d:%02d:%02d.%03d [%5lu] HANG: ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId());
	va_list ap;
	va_start(ap, fmt);
	n += wvsprintfA(line + n, fmt, ap); // (at most 1024 characters)
	va_end(ap);
	line[n++] = '\n';
	DWORD wrote;
	WriteFile(log_file_handle(), line, n, &wrote, NULL);
}

typedef struct {
	HWND game, other; // the game's window; any other window of the game that is shown (an error's)
} windows_t;
static BOOL CALLBACK find_windows(HWND h, LPARAM out)
{
	windows_t *w = (windows_t *)out;
	DWORD pid = 0;
	char cls[32] = "";
	GetWindowThreadProcessId(h, &pid);
	if (pid != GetCurrentProcessId())
		return TRUE;
	if (GetClassNameA(h, cls, sizeof(cls)) && lstrcmpA(cls, "IW4") == 0)
		w->game = h;
	else if (IsWindowVisible(h))
		w->other = h;
	return TRUE;
}

static void script_position(void)
{
	uint32_t at[8];
	char line[900], name[160];
	const int n = scrdebug_stack_offsets(at, 8);
	int len = 0;
	for (int i = 0; i < n; i++)
		if (at[i] && scrdebug_stack_name(at[i], name, sizeof(name))[0])
			len += wsprintfA(line + len, "%s%s", len ? " < " : "", name);
	if (len)
		say("the last script function that ran: %s", line);
}

static void record(const char *why, DWORD main_thread, int seconds)
{
	MEMORYSTATUSEX m = {.dwLength = sizeof(m)};
	PROCESS_MEMORY_COUNTERS pm = {.cb = sizeof(pm)};
	GlobalMemoryStatusEx(&m);
	K32GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof(pm));
	say("the game has stopped: %s for %d s (level %s, ui state %d, client state %d%s; memory: %lu MB of %lu free, the game has %lu MB of it, %lu MB asked for). "
	    "What its threads are doing follows; when it goes on by itself, a line says so",
	    why, seconds, st_map[0] ? st_map : "none", st_ui, st_client, st_server ? ", server up" : "", (unsigned long)(m.ullAvailPhys >> 20),
	    (unsigned long)(m.ullTotalPhys >> 20), (unsigned long)(pm.WorkingSetSize >> 20), (unsigned long)(pm.PagefileUsage >> 20));
	if (st_client >= 0)
		script_position();
	crash_threads_to(log_file_handle(), "HANG: thread", main_thread, BUSY_MS);
}

void hang_tick(void)
{
	static int on = -1, measure;
	static DWORD last, silent, still, nowindow, main_thread;
	static LONG frames_seen;
	static HWND window;
	static int had_window, records, waits, recorded;
	const DWORD now = GetTickCount();
	DWORD step = last ? now - last : 0;
	last = now;
	if (step > STEP_MAX)
		step = STEP_MAX;
	if (on < 0) {
		char ini[MAX_PATH];
		DWORD n = GetModuleFileNameA(NULL, ini, MAX_PATH);
		while (n > 0 && ini[n - 1] != '\\')
			n--;
		ini[n] = 0;
		lstrcatA(ini, "mw2coop\\settings.ini");
		on = GetPrivateProfileIntA("log", "hanglog", 1, ini) != 0;
		measure = getenv("MW2COOP_QA_HANGLOG") != NULL; // QA: every silence of a second or more is logged when it ends
	}
	if (!on || IsDebuggerPresent())
		return;
	if (!window || !IsWindow(window)) {
		windows_t w = {0};
		EnumWindows(find_windows, (LPARAM)&w);
		window = w.game;
		if (window || (w.other && SendMessageTimeoutA(w.other, WM_NULL, 0, 0, SMTO_NORMAL, ASK_MS, NULL)))
			nowindow = 0; // (another window that answers: an error's, the game waits for the player; the 32-bit game's start picture does not answer in a start that hangs)
		else
			nowindow += step;
		if (window)
			had_window = 1;
		if (window || (w.other && !had_window))
			main_thread = GetWindowThreadProcessId(window ? window : w.other, NULL);
	}
	const char *why = NULL;
	DWORD since = 0;
	const int times = st_client > 0 && st_client < 6 ? LOAD_TIMES : 1; // (client state 0: menus, 6 and more: in a level)
	if (window) {
		DWORD_PTR r;
		nowindow = 0;
		if (SendMessageTimeoutA(window, WM_NULL, 0, 0, SMTO_NORMAL, ASK_MS, &r)) {
			if (measure && silent >= 1000)
				say("(QA) the window was silent for about %lu ms, ui state %d, client state %d", silent, st_ui, st_client);
			silent = 0;
		} else if (IsWindow(window))
			silent += step;
		const LONG f = frames;
		if (f != frames_seen) {
			if (measure && still >= 1000)
				say("(QA) the main loop stood still for about %lu ms, ui state %d, client state %d", still, st_ui, st_client);
			frames_seen = f, still = 0;
		} else if (f)
			still += step;
		if (silent >= (DWORD)(SILENT_MS * times))
			why = "its window has not answered", since = silent;
		else if (still >= (DWORD)(LOOP_MS * times))
			why = "its main loop has not come round", since = still;
	} else if (nowindow >= NOWINDOW_MS)
		why = had_window ? "its window is gone but the program has not ended" : "it has had no window since the start", since = nowindow;
	if (why && !recorded) {
		recorded = 1;
		if (records < MAX_RECORDS) {
			records++, recorded = 2;
			record(why, main_thread, (int)(since / 1000));
		}
	} else if (recorded && !why) {
		if (recorded == 2 && waits < MAX_WAITS)
			waits++, records--;
		recorded = 0;
		say("the game goes on (it was a wait, not the end)");
	}
}
