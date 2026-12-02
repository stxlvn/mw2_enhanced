// Raw mouse input: the game reads its mouse by the cursor (GetCursorPos each frame, the difference from the window's centre, then SetCursorPos back to the centre: the poll at rva
// 0x28ed00), so the view turns by what Windows has made of the movement (pointer speed, "enhance pointer precision") and by whatever the cursor could not do at a screen edge.
// Here a thread of its own registers the mouse for raw input and sums the movement; the poll's call of the consumer of the mouse movement (rva 0xcfc30, at 0x28ee87: x, y, dx, dy)
// gets the raw movement in place of the cursor's. The cursor handling stays as the game has it (menus read x and y). When no raw movement has come for 2 s while the cursor moves
// (a remote desktop sends absolute positions only) the cursor's delta is used.
// [input] rawmouse=0 in settings.ini keeps the game's own way.
#include <windows.h>
#include <stdint.h>

#include "hook.h"
#include "inputlog.h"
#include "log.h"
#include "rawinput.h"
#include "game.h"

#ifdef _WIN64
#define MOUSE_POLL_CALL XR(0x28ee87)
static volatile LONG raw_dx, raw_dy;
static volatile LONG raw_events;
static volatile LONG raw_last_tick; // GetTickCount of the last raw movement (0: none yet)
static volatile LONG raw_cursor_only; // polls with the cursor moved and no raw event yet, counted as no movement (QA: inputlog)
static uint64_t (*consumer_original)(int, int, int, int);

static LRESULT CALLBACK raw_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
	if (msg == WM_INPUT) {
		RAWINPUT in;
		UINT size = sizeof(in);
		if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &in, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 && in.header.dwType == RIM_TYPEMOUSE &&
		    !(in.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
			InterlockedAdd(&raw_dx, in.data.mouse.lLastX);
			InterlockedAdd(&raw_dy, in.data.mouse.lLastY);
			InterlockedIncrement(&raw_events);
			InterlockedExchange(&raw_last_tick, (LONG)(GetTickCount() | 1));
		}
		return 0;
	}
	return DefWindowProcA(w, msg, wp, lp);
}

static DWORD WINAPI raw_thread(LPVOID unused)
{
	(void)unused;
	// above the game's threads: under a full CPU the raw events of a poll came a frame late (a turn in steps); the thread only adds numbers
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
	WNDCLASSA wc = {0};
	wc.lpfnWndProc = raw_proc;
	wc.hInstance = GetModuleHandleA(NULL);
	wc.lpszClassName = "mw2coop_rawinput";
	RegisterClassA(&wc);
	HWND w = CreateWindowExA(0, wc.lpszClassName, "", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
	RAWINPUTDEVICE d = {0x01, 0x02, RIDEV_INPUTSINK, w}; // generic desktop, mouse; also while another window has the focus (the poll only runs for the game's foreground window)
	if (!w || !RegisterRawInputDevices(&d, 1, sizeof(d))) {
		log_printf("rawinput: could not register the mouse (error %lu)", GetLastError());
		return 0;
	}
	MSG m;
	while (GetMessageA(&m, NULL, 0, 0) > 0)
		DispatchMessageA(&m);
	return 0;
}

// the poll's call of the consumer: the cursor's delta replaced by the raw movement that came since the last poll
static uint64_t consumer(int x, int y, int dx, int dy)
{
	static LONG seen;
	static DWORD last_poll;
	LONG events = raw_events;
	LONG rdx = InterlockedExchange(&raw_dx, 0), rdy = InterlockedExchange(&raw_dy, 0);
	const int cursor_dx = dx, cursor_dy = dy;
	// The raw mouse is registered to be heard in the background too (RIDEV_INPUTSINK), and the poll runs only while the game's window is in front: the movement of a whole
	// Alt+Tab (or of a load) came in one poll and the view spun round (night audit SML-1). A poll after more than 250 ms without one (longer than any hitch of the game) starts from nothing.
	const DWORD now = GetTickCount();
	if (last_poll && now - last_poll > 250)
		rdx = rdy = 0;
	last_poll = now;
	// The raw movement is the mouse's: a poll that got none moved by none, also when the cursor has moved. Windows moves the cursor before this thread hears the raw events of the
	// same movement, so in a fast turn a poll could see the cursor's delta (with the pointer speed and acceleration on it) and the next poll the raw events of that movement
	// again: the view jumped (owner, 2026-12-02: "the stutters come when I turn the mouse very fast"). The cursor stands in only when no raw movement has come for 2 s.
	const DWORD last_raw = (DWORD)raw_last_tick;
	const int raw_alive = last_raw && now - last_raw < 2000;
	if (events != seen || raw_alive) {
		if (events == seen && (cursor_dx || cursor_dy))
			InterlockedIncrement(&raw_cursor_only);
		dx = (int)rdx, dy = (int)rdy;
	}
	if (inputlog_on() && (rdx || rdy || cursor_dx || cursor_dy))
		inputlog("RAW,%ld,%ld,%ld,%d,%d,%d,%d,%ld", (long)events, (long)rdx, (long)rdy, cursor_dx, cursor_dy, dx, dy, (long)raw_cursor_only);
	seen = events;
	return consumer_original(x, y, dx, dy);
}

void rawinput_install(void)
{
	char ini[MAX_PATH];
	DWORD n = GetModuleFileNameA(NULL, ini, MAX_PATH);
	while (n > 0 && ini[n - 1] != 0x5c)
		n--;
	ini[n] = 0;
	lstrcatA(ini, "mw2coop\\settings.ini");
	if (!GetPrivateProfileIntA("input", "rawmouse", 1, ini))
		return;
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	if (!hook_call(base + MOUSE_POLL_CALL, (void *)consumer, (void **)&consumer_original)) {
		log_printf("rawinput: the mouse poll is not as expected, the game keeps its own mouse reading");
		return;
	}
	HANDLE t = CreateThread(NULL, 0, raw_thread, NULL, 0, NULL);
	if (t)
		CloseHandle(t);
	log_printf("rawinput: raw mouse movement in place of the cursor's");
}
#else
void rawinput_install(void)
{
}
#endif
