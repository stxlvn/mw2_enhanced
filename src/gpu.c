// The graphics card of a PC that has two: a laptop with one in the processor and one of its own, a desktop whose monitor hangs on the mainboard.
//
// What decides which one a program gets is, on Windows 10 1803 and later, the program's line in Settings > System > Display > Graphics
// (HKCU\Software\Microsoft\DirectX\UserGpuPreferences, the exe's path = "GpuPreference=2;"). Direct3D 9, 11 and 12 all follow it. The variables a program can export for
// NVIDIA's and AMD's drivers (NvOptimusEnablement, AmdPowerXpressRequestHighPerformance) are read from the exe, which is the game's and stays as it is.
//
// The line moves the whole program: the card it names comes first and all monitors hang on it (tried 2026-12-24 on a laptop with a Radeon and an RTX 3060, whose main monitor
// hangs on the RTX and whose own screen on the Radeon: "1" puts the game on the Radeon on both; "2", where the RTX comes first anyway, changes nothing, and Direct3D 9 still
// has the Radeon for its own screen). And it answers the program's own question for the fast card too: with "1"
// Windows calls the Radeon the high-performance card.
//
// So the mod looks at the card the game's device was made on, at the one Windows gives by itself (DXGI's first) and at the one it calls the high-performance one. If the
// game runs on a slower one that Windows gave it, and the player has chosen nothing in Windows, the main menu asks: Yes writes that line for this exe and starts the game again, No writes [display] gpuask=0 (the mod does not ask again). Nothing is written
// without a Yes. The mod does not make its Direct3D 11 / 12 device on the other card by itself: the picture would then have to be copied to the card with the monitor, and
// the game's own Direct3D 9 would not follow.
//
// The same way as CoD4 Enhanced's CoopGpu.cpp.
#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <dxgi1_6.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ctexts.h"
#include "game.h"
#include "gpu.h"
#include "localize.h"
#include "log.h"
#include "menus.h"
#include "menus_ui.h"
#include "settings.h"
#include "update.h"
#include "wine.h"

#define PREFERENCES L"Software\\Microsoft\\DirectX\\UserGpuPreferences"
#define KEY L"GpuPreference="
#define MENU_NAME "mw2coop_gpu"
#define DVAR_INIT 0x800 // the console may not set it (console.c)

typedef struct {
	unsigned vendor, device;
	char name[128];
} card_t;

static card_t now, best;	     // the card the game runs on (written before have is set), the fast one (before wanted is set)
static volatile LONG have, wanted; // now is known; the question is to be asked

void gpu_card(unsigned vendor, unsigned device, const char *name)
{
	if (InterlockedCompareExchange(&have, 1, 0) != 0) // (a vid_restart makes the device again: on the same card)
		return;
	now.vendor = vendor;
	now.device = device;
	lstrcpynA(now.name, name, sizeof(now.name));
	InterlockedExchange(&have, 2);
}

// ---------------------------------------------------------------------------------------------- Windows' line for this exe

static int exe_path(WCHAR *out, DWORD size)
{
	return QueryFullProcessImageNameW(GetCurrentProcess(), 0, out, &size) != 0;
}

static void preference(WCHAR *out, DWORD chars) // "" = none
{
	WCHAR exe[2 * MAX_PATH];
	DWORD size = (chars - 1) * sizeof(WCHAR);
	memset(out, 0, chars * sizeof(WCHAR));
	if (!exe_path(exe, 2 * MAX_PATH) || RegGetValueW(HKEY_CURRENT_USER, PREFERENCES, exe, RRF_RT_REG_SZ, NULL, out, &size) != ERROR_SUCCESS)
		out[0] = 0;
}

static int qa_noline(void) // MW2COOP_QA_GPU=noline: "power saving", with which a test puts the game on the slow card, counts as no choice
{
	char v[8];
	return GetEnvironmentVariableA("MW2COOP_QA_GPU", v, sizeof(v)) == 6 && !strcmp(v, "noline");
}

// 0: Windows decides (or no line), 1: power saving, 2: high performance, more: a card the player named (Windows 11)
static int chosen(const WCHAR *line)
{
	const WCHAR *at = wcsstr(line, KEY);
	const int v = at ? _wtoi(at + wcslen(KEY)) : 0;
	return v == 1 && qa_noline() ? 0 : v;
}

static int choose_fast(void)
{
	WCHAR exe[2 * MAX_PATH], line[512], out[600];
	preference(line, 512);
	WCHAR *at = wcsstr(line, KEY);
	if (at) { // the line's other parts (AppStatus, AutoHDREnable) stay
		const WCHAR *end = wcschr(at, L';');
		*at = 0;
		_snwprintf(out, 600, L"%ls" KEY L"2;%ls", line, end ? end + 1 : L"");
	} else {
		const size_t n = wcslen(line);
		_snwprintf(out, 600, L"%ls%ls" KEY L"2;", line, n && line[n - 1] != L';' ? L";" : L"");
	}
	out[599] = 0;
	const LSTATUS s = exe_path(exe, 2 * MAX_PATH) ? RegSetKeyValueW(HKEY_CURRENT_USER, PREFERENCES, exe, REG_SZ, out, (DWORD)((wcslen(out) + 1) * sizeof(WCHAR))) :
							(LSTATUS)GetLastError();
	if (s == ERROR_SUCCESS)
		log_printf("gpu: Windows' graphics settings now give the game the high-performance card (%ls)", out);
	else
		log_printf("gpu: Windows' graphics settings could not be written (error %ld): the game keeps its card", (long)s);
	return s == ERROR_SUCCESS;
}

// ---------------------------------------------------------------------------------------------- the comparison

#define FIRST_CARD 0 // the one a program gets that asks for none
#define FAST_CARD (-1)

static int card_of(IDXGIFactory6 *factory, int which, DXGI_ADAPTER_DESC1 *d) // 0: there is none, or it is Windows' software renderer
{
	IDXGIAdapter1 *adapter = NULL;
	const HRESULT hr = which == FAST_CARD ? IDXGIFactory6_EnumAdapterByGpuPreference(factory, 0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, &IID_IDXGIAdapter1, (void **)&adapter) :
						IDXGIFactory6_EnumAdapters1(factory, (UINT)which, &adapter);
	memset(d, 0, sizeof(*d));
	if (FAILED(hr) || !adapter)
		return 0;
	const int ok = SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, d)) && !(d->Flags & DXGI_ADAPTER_FLAG_SOFTWARE);
	IDXGIAdapter1_Release(adapter);
	return ok;
}

// a thread of its own: asking DXGI for the cards may wake one that sleeps
static DWORD WINAPI compare(LPVOID arg)
{
	(void)arg;
	typedef HRESULT(WINAPI * create_t)(REFIID, void **);
	HMODULE dxgi = LoadLibraryExA("dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	const create_t create = dxgi ? (create_t)(void *)GetProcAddress(dxgi, "CreateDXGIFactory1") : NULL;
	IDXGIFactory6 *factory = NULL;
	DXGI_ADAPTER_DESC1 d, first;
	if (!create || FAILED(create(&IID_IDXGIFactory6, (void **)&factory)) || !factory) {
		log_printf("gpu: the game runs on %s; this Windows does not say which card is the fast one", now.name);
		return 0; // (before Windows 10 1803)
	}
	int got = card_of(factory, FIRST_CARD, &first) && card_of(factory, FAST_CARD, &d);
	if (got && qa_noline()) // (the line that put the game on the slow card also makes Windows call it the fast one: the card with the most memory)
		for (UINT i = 0; i < 8; i++) {
			DXGI_ADAPTER_DESC1 o;
			if (card_of(factory, (int)i, &o) && o.DedicatedVideoMemory > d.DedicatedVideoMemory)
				d = o;
		}
	IDXGIFactory6_Release(factory);
	if (!got)
		return 0;
	best.vendor = d.VendorId;
	best.device = d.DeviceId;
	WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, best.name, sizeof(best.name) - 1, NULL, NULL);
	WCHAR line[512];
	preference(line, 512);
	const int choice = chosen(line), same = best.vendor == now.vendor && best.device == now.device;
	// Windows gives the fast card by itself, and the game opened on a monitor of the other one: the line would change nothing
	const int monitor = !same && first.VendorId == best.vendor && first.DeviceId == best.device;
	char by[80] = "";
	if (choice)
		snprintf(by, sizeof(by), " (chosen in Windows' graphics settings: GpuPreference=%d)", choice);
	log_printf("gpu: the game runs on %s; the high-performance card is %s%s%s", now.name, same ? "the same" : best.name, by,
		   monitor ? "; the game's monitor hangs on the slower card: open the game on the other monitor" : "");
	if (!same && !choice && !monitor)
		InterlockedExchange(&wanted, 1);
	return 0;
}

// ---------------------------------------------------------------------------------------------- the question

// "NVIDIA GeForce RTX 3060 Laptop GPU", "AMD Radeon(TM) Graphics" without the parts that say nothing: a line of the pop-up holds some 40 letters
static void short_name(const char *name, char *out, size_t size)
{
	static const char *const parts[] = {"(TM)", "(R)", " Laptop GPU"};
	lstrcpynA(out, name, (int)size);
	for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
		for (char *p; (p = strstr(out, parts[i])) != NULL;)
			memmove(p, p + strlen(parts[i]), strlen(p + strlen(parts[i])) + 1);
}

// another of the mod's questions is on the screen: this one waits
static int other_question(void)
{
	static const char *const names[] = {"mw2coop_update", "mw2coop_update_wait", "mw2coop_update_done", "mw2coop_update_note", "mw2coop_video_note", "mw2coop_rejoin"};
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		uint8_t *menu = ui_find_menu(names[i]);
		if (menu && *(const uint32_t *)(menu + ITEM_DYNAMIC_FLAGS) & WINDOW_VISIBLE)
			return 1;
	}
	return ui_error_popup_open();
}

void gpu_tick(int main_menu)
{
	static int looked, asked;
	static DWORD since;
	if (asked)
		return;
	if (!main_menu) {
		since = 0;
		return;
	}
	if (!since)
		since = GetTickCount() | 1;
	if (GetTickCount() - since < 2500) // (after the notes of a start: natguard.c, update.c)
		return;
	if (!looked) {
		if (InterlockedCompareExchange(&have, 0, 0) != 2)
			return;
		looked = 1;
		if (wine_version()) { // (Linux: the drivers' own switch, DRI_PRIME or prime-run)
			asked = 1;
			return;
		}
		HANDLE h = CreateThread(NULL, 0, compare, NULL, 0, NULL);
		if (h)
			CloseHandle(h);
		return;
	}
	if (!InterlockedCompareExchange(&wanted, 0, 0))
		return;
	if (!GetPrivateProfileIntA("display", "gpuask", 1, settings_ini_path())) {
		asked = 1;
		return;
	}
	menus_yes_no_popup(MENU_NAME);
	if (!ui_find_menu(MENU_NAME) || other_question())
		return;
	asked = 1;
	const char *fmt = localize_text("MW2COOP_GPU_FMT");
	if (!fmt || !ctexts_fmt_ok(fmt, "ss"))
		return;
	char text[256], a[40], b[40];
	short_name(now.name, a, sizeof(a));
	short_name(best.name, b, sizeof(b));
	snprintf(text, sizeof(text), fmt, a, b);
	localize_set_text("MW2COOP_GPU_Q", text);
	game_cbuf_addtext("openmenu " MENU_NAME "\n");
	log_printf("gpu: asked in the main menu");
}

// The game keeps the card's name in its config (the dvar sys_gpu) and compares it at each start: another card, and before its window it asks in a Windows box "The configuration
// of your computer has changed, set optimal settings?". Behind another window the box looks like a game that does not start, and its Yes puts the graphics settings of 2009
// in place of the player's (1024x768). The player has just answered our question about the card: the new name goes into the config, and the game does not ask.
static void keep_settings(void)
{
	dvar_t *d = game_find_dvar("sys_gpu");
	if (!d || d->type != DVAR_TYPE_STRING || strpbrk(best.name, "\";\\"))
		return;
	InterlockedAnd((volatile LONG *)&d->flags, ~(LONG)DVAR_INIT);
	char cmd[200];
	snprintf(cmd, sizeof(cmd), "seta sys_gpu \"%s\"\nwait 10\n", best.name); // (a dvar set in the frame of the quit is not saved)
	game_cbuf_addtext(cmd);
}

static void yes_f(void)
{
	if (InterlockedCompareExchange(&wanted, 0, 0) && choose_fast()) {
		keep_settings();
		update_relaunch("gpu");
	}
}

static void no_f(void)
{
	if (!InterlockedCompareExchange(&wanted, 0, 0))
		return;
	const int saved = WritePrivateProfileStringA("display", "gpuask", "0", settings_ini_path()) != 0;
	log_printf("gpu: the player keeps this card%s", saved ? " (settings.ini [display] gpuask=0)" : "; settings.ini could not be written: the next start asks again");
}

static cmd_function_t commands[] = {
	{NULL, "mw2coop_gpu_yes", NULL, NULL, yes_f CMD_NODE_FLAG},
	{NULL, "mw2coop_gpu_no", NULL, NULL, no_f CMD_NODE_FLAG},
};

void gpu_install(void)
{
	for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++)
		game_add_command(&commands[i]);
}
