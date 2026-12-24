// The guard of the mod's own Direct3D 11 / 12 renderers (src/dx, 64-bit build): what happens when one of them cannot start, and when the graphics card is lost in the game.
//
// Before it (up to v1.8.4): a renderer that could not make its device closed the game at every start until the player put directx12=0 into settings.ini by hand, and a lost
// device (the driver was reset or updated, the card hung) left the last picture on the screen for good.
//
// The mod's parts choose their way (native.c, modtex.c, logo.c, shot.c, d3dcap.c) by the renderer the settings name before the game makes its window, so the renderer cannot be
// changed in the running game, and the level's images are gone with a lost device (the game keeps no copy of them). So the answer to both is a new start of the game
// (update.c's restart helper), with what happened written down in mw2coop\renderer.ini:
//   - the device could not be made:   the game starts again with DirectX 9;
//   - a start that never got to its GOOD_FRAMES-th picture (a crash, a hang, the process was ended): the next start is one with DirectX 9;
//   - the device was lost:            the game starts again with the same renderer; lost again within LOST_WINDOW seconds: with DirectX 9.
// "With DirectX 9" is settings.ini [display] directx11=0 / directx12=0, the choice the Enhanced page shows, so the player can take it back there. A note in the main menu says what
// happened. The restart ends the process like a crash does and not with the game's quit: a quit tells the other player of a network game that this one left on purpose, and
// then neither game offers to go on from the last checkpoint (rejoin.c).
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ctexts.h"
#include "game.h"
#include "localize.h"
#include "log.h"
#include "menus.h"
#include "menus_ui.h"
#include "natguard.h"
#include "update.h"

#define SECTION "renderer"
#define GOOD_FRAMES 120	 // so many pictures shown: the renderer has started
#define LOST_WINDOW 1800 // seconds: a second loss within them is no accident

enum { NOTE_NONE, NOTE_NOSTART, NOTE_UNFINISHED, NOTE_LOST, NOTE_LOST_AGAIN };

static char ini[MAX_PATH];		   // <game dir>\mw2coop\renderer.ini
static int note, note_api;		   // what the main menu tells the player
static int begun_api;			   // the renderer whose device was asked for in this process (11, 12), 0 = none
static volatile LONG started, restarting;  // GOOD_FRAMES were shown; the process is being ended for a restart
static long (*removed_reason)(void);	   // the renderer's device: why it was removed (a DXGI error), 0 while it is fine

// ---------------------------------------------------------------------------------------------- QA (environment variables)

static int guard_off(void) // MW2COOP_QA_NATGUARD=0: as it was before the guard
{
	char v[4];
	return GetEnvironmentVariableA("MW2COOP_QA_NATGUARD", v, sizeof(v)) == 1 && v[0] == '0';
}

static int qa_fail(const char *what) // MW2COOP_QA_NATFAIL=create | crash | hang: a renderer that cannot start
{
	char v[16];
	const DWORD n = GetEnvironmentVariableA("MW2COOP_QA_NATFAIL", v, sizeof(v));
	return n > 0 && n < sizeof(v) && !strcmp(v, what);
}

int natguard_qa_no_device(void)
{
	return qa_fail("create");
}

// ---------------------------------------------------------------------------------------------- renderer.ini

static int get_int(const char *key)
{
	return (int)GetPrivateProfileIntA(SECTION, key, 0, ini);
}

static int put(const char *key, const char *value) // (NULL removes the key)
{
	return WritePrivateProfileStringA(SECTION, key, value, ini) != 0;
}

static int put_int(const char *key, unsigned long value)
{
	char v[16];
	snprintf(v, sizeof(v), "%lu", value);
	return put(key, v);
}

static int process_born(HANDLE process, char *out, size_t size)
{
	FILETIME born, x, y, z;
	if (!GetProcessTimes(process, &born, &x, &y, &z))
		return 0;
	snprintf(out, size, "%08lx%08lx", (unsigned long)born.dwHighDateTime, (unsigned long)born.dwLowDateTime);
	return 1;
}

// The process that wrote "starting" still runs: another copy of the game from the same folder is starting right now, and its mark is no failed start.
static int starter_runs(void)
{
	char born[32] = "", now[32] = "";
	const DWORD pid = (DWORD)get_int("pid");
	GetPrivateProfileStringA(SECTION, "born", "", born, sizeof(born), ini);
	if (!pid || !born[0] || pid == GetCurrentProcessId())
		return 0;
	HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
	if (!p)
		return 0;
	const int runs = WaitForSingleObject(p, 0) == WAIT_TIMEOUT && process_born(p, now, sizeof(now)) && !strcmp(now, born);
	CloseHandle(p);
	return runs;
}

static void clear_starting(void)
{
	put("starting", NULL);
	put("pid", NULL);
	put("born", NULL);
}

// ---------------------------------------------------------------------------------------------- the start

int natguard_start(int api, const char *settings_ini)
{
	DWORD n = GetModuleFileNameA(NULL, ini, MAX_PATH - 32);
	while (n > 0 && ini[n - 1] != '\\')
		n--;
	ini[n] = 0;
	lstrcatA(ini, "mw2coop\\renderer.ini");
	if (guard_off() || GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES)
		return api;
	const int failed = get_int("failed"), lost = get_int("lost"), losses = get_int("losses");
	int starting = get_int("starting");
	char why[160];
	GetPrivateProfileStringA(SECTION, "why", "", why, sizeof(why), ini);
	if (starting && starter_runs())
		starting = 0; // (its mark stays)
	else if (starting)
		clear_starting();
	put("failed", NULL);
	put("lost", NULL);
	put("why", NULL);
	if (!api) // the player has chosen DirectX 9 since then
		return 0;
	note = failed == api ? NOTE_NOSTART : starting == api ? NOTE_UNFINISHED : lost == api ? (losses >= 2 ? NOTE_LOST_AGAIN : NOTE_LOST) : NOTE_NONE;
	note_api = api;
	if (note == NOTE_NONE)
		return api;
	if (note == NOTE_LOST) {
		log_printf("natguard: the game was restarted: the DirectX %d device was lost (%s); it starts with DirectX %d again", api, why, api);
		return api;
	}
	put("losses", NULL);
	put("lost_at", NULL);
	const int saved = WritePrivateProfileStringA("display", "directx11", "0", settings_ini) & WritePrivateProfileStringA("display", "directx12", "0", settings_ini);
	log_printf("natguard: %s (DirectX %d%s%s): this start and the next ones use DirectX 9%s", note == NOTE_NOSTART ? "the renderer could not start" :
		   note == NOTE_UNFINISHED ? "the last start did not get to its first pictures: a crash, a hang, or the game was ended" : "the graphics card was lost twice in half an hour",
		   api, why[0] ? ", " : "", why, saved ? " (settings.ini [display] directx11=0 directx12=0; Settings > Enhanced changes it)" : ", but settings.ini could not be written");
	return 0;
}

void natguard_device_begin(int api, long (*removed)(void))
{
	removed_reason = removed;
	if (begun_api)
		return; // (a vid_restart: the renderer has started before)
	begun_api = api;
	if (guard_off())
		return;
	char born[32] = "";
	process_born(GetCurrentProcess(), born, sizeof(born));
	put_int("pid", GetCurrentProcessId());
	put("born", born);
	if (!put_int("starting", (unsigned long)api))
		log_printf("natguard: %s cannot be written (error %lu): a start that fails is not noticed", ini, (unsigned long)GetLastError());
}

void natguard_frame(void)
{
	static int frames;
	if (started || !begun_api)
		return;
	frames++;
	if (frames == 20 && qa_fail("crash")) {
		log_printf("natguard: QA: a crash in the start");
		*(volatile int *)(uintptr_t)16 = 1;
	}
	if (frames == 20 && qa_fail("hang")) {
		log_printf("natguard: QA: a hang in the start");
		Sleep(INFINITE);
	}
	if (frames < GOOD_FRAMES)
		return;
	InterlockedExchange(&started, 1);
	if (guard_off())
		return;
	if ((DWORD)get_int("pid") == GetCurrentProcessId())
		clear_starting();
	log_printf("natguard: DirectX %d has started (%d pictures shown)", begun_api, frames);
}

void natguard_exit(void)
{
	if (begun_api && !started && !restarting && !guard_off() && (DWORD)get_int("pid") == GetCurrentProcessId())
		clear_starting(); // (the player closed the game within its first seconds: no failure)
}

// ---------------------------------------------------------------------------------------------- the end of a renderer

// Starts the game again and ends this process; does not return. key: what was written last and must be there (else the next start would do the same again, without an end).
static void restart(const char *key, int api)
{
	if (get_int(key) != api) {
		log_printf("natguard: %s cannot be written: the game ends", ini);
		MessageBoxA(NULL,
			    "The mod's DirectX 11 / 12 renderer stopped working, and the mod cannot write into its folder (mw2coop).\n\n"
			    "Set directx11=0 and directx12=0 in mw2coop\\settings.ini to play with DirectX 9.",
			    "MW2 Enhanced", MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
	} else
		update_relaunch_helper("natguard");
	Sleep(500); // (the other threads finish a file they are writing)
	{ // The game keeps a file with its process id beside the exe ("__iw4sp") and deletes it when it quits; found at a start, it makes the game ask about the safe mode first.
		char path[MAX_PATH + 8], *name;
		GetModuleFileNameA(NULL, path + 2, MAX_PATH);
		name = strrchr(path + 2, '\\');
		if (name) {
			memmove(path, path + 2, (size_t)(name - path - 1)); // the folder, two bytes further left: "__" goes in front of the name
			name[-1] = '_', name[0] = '_';
			char *dot = strrchr(name, '.');
			if (dot)
				*dot = 0;
			DeleteFileA(path);
		}
	}
	TerminateProcess(GetCurrentProcess(), 0);
	Sleep(INFINITE);
}

static DWORD restart_thread; // the thread that ends the process

// Another thread is ending the process for a restart: this one waits for that and does not end it first, without the restart (QA 2026-12-24: the card was lost while a level loaded,
// and the loader's "Couldn't load image" closed the game before the helper was started).
static void wait_for_restart(void)
{
	if (restarting && GetCurrentThreadId() != restart_thread)
		Sleep(INFINITE);
}

// 1: this thread ends the process; 0: it does so already (an error on the way)
static int take_restart(void)
{
	if (InterlockedCompareExchange(&restarting, 1, 0) == 0) {
		restart_thread = GetCurrentThreadId();
		return 1;
	}
	wait_for_restart();
	return 0;
}

void natguard_start_failed(int api, const char *why)
{
	log_printf("natguard: DirectX %d could not start: %s", api, why);
	if (guard_off() || !take_restart())
		return;
	char line[128];
	lstrcpynA(line, why, sizeof(line));
	for (char *p = line; *p; p++)
		if ((unsigned char)*p < ' ')
			*p = ' ';
	clear_starting();
	put("why", line);
	put_int("failed", (unsigned long)api);
	restart("failed", api);
}

void natguard_lost(int api, long reason, const char *where)
{
	static volatile LONG told;
	if (!InterlockedExchange(&told, 1))
		log_printf("natguard: the DirectX %d device was lost, seen at %s: %08lx (%s)", api, where, (unsigned long)reason,
			   (unsigned long)reason == 0x887a0006ul ? "the card hung" : (unsigned long)reason == 0x887a0005ul ? "removed: a driver update, a reset or a crash of the driver" :
			   (unsigned long)reason == 0x887a0007ul ? "reset" : (unsigned long)reason == 0x887a0020ul ? "an internal error of the driver" : "another reason");
	if (guard_off())
		return;
	if (!started) {
		char why[64];
		snprintf(why, sizeof(why), "the device was lost in the start, %08lx", (unsigned long)reason);
		natguard_start_failed(api, why);
		return;
	}
	if (!take_restart())
		return;
	const unsigned long now = (unsigned long)time(NULL), last = (unsigned long)get_int("lost_at");
	const int losses = last && now >= last && now - last < LOST_WINDOW ? get_int("losses") + 1 : 1;
	char why[24];
	snprintf(why, sizeof(why), "%08lx", (unsigned long)reason);
	put("why", why);
	put_int("losses", (unsigned long)losses);
	put_int("lost_at", now);
	put_int("lost", (unsigned long)api);
	log_printf("natguard: loss %d within half an hour: the game starts again with DirectX %d", losses, losses >= 2 ? 9 : api);
	restart("lost", api);
}

void natguard_on_error(const char *what)
{
	wait_for_restart();
	if (!begun_api || restarting)
		return;
	const long why = removed_reason ? removed_reason() : 0;
	if (why) // a call of the game into the lost device came before the present that would have said so
		natguard_lost(begun_api, why, what);
}

void natguard_engine_error(const char *text)
{
	natguard_on_error("an engine error");
	if (begun_api && !started)
		natguard_start_failed(begun_api, text);
}

int natguard_qa_lose(void)
{
	static int at = -1, most = 99, frames; // MW2COOP_QA_NATLOSE=<frame>[,<losses>]: the device is lost at that present, in so many starts of the game one after another
	static char file[MAX_PATH];	       // MW2COOP_QA_NATLOSE=file: when the file mw2coop\natlose appears (it is deleted): one copy of a network pair, at a moment of the script's choice
	if (at < 0) {
		char v[32];
		const DWORD n = GetEnvironmentVariableA("MW2COOP_QA_NATLOSE", v, sizeof(v));
		at = n > 0 && n < sizeof(v) ? atoi(v) : 0;
		if (n == 4 && !strcmp(v, "file")) {
			lstrcpynA(file, ini, sizeof(file));
			char *name = strrchr(file, '\\');
			if (name)
				lstrcpyA(name + 1, "natlose");
		}
		if (at > 0 && strchr(v, ','))
			most = atoi(strchr(v, ',') + 1);
		if (at > 0 && get_int("losses") >= most)
			at = 0;
	}
	frames++;
	if (file[0] ? frames % 30 != 0 || !DeleteFileA(file) : at <= 0 || frames != at)
		return 0;
	log_printf("natguard: QA: the device is lost now (present %d)", frames);
	return 1;
}

// ---------------------------------------------------------------------------------------------- the note in the main menu

void natguard_tick(int main_menu)
{
	static int shown;
	static DWORD since;
	if (note == NOTE_NONE || shown)
		return;
	menus_yes_no_popup("mw2coop_video_note");
	uint8_t *menu = ui_find_menu("mw2coop_video_note");
	menus_show_row(menu, "no", 0); // (one button: its second row is hidden)
	if (!main_menu) {
		since = 0;
		return;
	}
	if (!since)
		since = GetTickCount() | 1;
	if (!menu || GetTickCount() - since < 1500 || ui_error_popup_open()) // (the menu has been up a moment; an engine error pop-up is closed first)
		return;
	static const char *const keys[] = {"", "MW2COOP_VIDEO_NOSTART_FMT", "MW2COOP_VIDEO_UNFINISHED_FMT", "MW2COOP_VIDEO_LOST_FMT", "MW2COOP_VIDEO_LOST2_FMT"};
	const char *fmt = localize_text(keys[note]);
	shown = 1;
	if (!fmt || !ctexts_fmt_ok(fmt, "d"))
		return;
	char text[256];
	snprintf(text, sizeof(text), fmt, note_api);
	localize_set_text("MW2COOP_VIDEO_Q", text);
	game_cbuf_addtext("openmenu mw2coop_video_note\n");
	log_printf("natguard: the main menu tells the player (note %d)", note);
}
