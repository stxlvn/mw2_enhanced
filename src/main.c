// mw2coop: campaign co-op for Modern Warfare 2 (2009), 64-bit Steam build.
// Milestone 2: run console commands from a file and watch dvars (QA remote control).
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "access.h"
#include "enhopts.h"
#include "netwatch.h"
#include "shadergate.h"
#include "control.h"
#include "crash.h"
#include "d3dcap.h"
#include "dx/natboot.h"
#include "firewall.h"
#include "gpu.h"
#include "update.h"
#include "devices.h"
#include "console.h"
#include "guards.h"
#include "climbads.h"
#include "window.h"
#include "native.h"
#include "natguard.h"
#include "game.h"
#include "localize.h"
#include "lockstep.h"
#include "log.h"
#include "menus.h"
#include "mirror.h"
#include "rumble.h"
#include "net.h"
#include "party.h"
#include "progress.h"
#include "rejoin.h"
#include "report.h"
#include "weaponfov.h"
#include "markers.h"
#include "voice.h"
#include "chat.h"
#include "saves.h"
#include "saveshare.h"
#include "scrdebug.h"
#include "shadowq.h"
#include "cinema.h"
#include "settings.h"
#include "shot.h"
#include "fpslog.h"
#include "fov.h"
#include "steamnet.h"
#include "transplant.h"
#include "upnp.h"
#include "zones.h"
#include "looks.h"
#include "scripts.h"
#include "ping.h"
#include "matfix.h"
#include "sndfx.h"
#include "sndpos.h"

int proxy_init(void);
int proxy_host_is_game(void);

static BOOL CALLBACK find_game_window(HWND h, LPARAM out)
{
	DWORD pid;
	char cls[32];
	GetWindowThreadProcessId(h, &pid);
	if (pid == GetCurrentProcessId() && GetClassNameA(h, cls, sizeof(cls)) && lstrcmpA(cls, "IW4") == 0) {
		*(HWND *)out = h;
		return FALSE;
	}
	return TRUE;
}

static DWORD WINAPI watcher(LPVOID unused)
{
	(void)unused;
	crash_stack_watch(); // (a start that hangs before the window can still be asked for its stacks)
	DWORD start = GetTickCount();
	HWND game = NULL;
	while (!game && GetTickCount() - start < 120000) {
		Sleep(10); // (was 100 ms: the mod came in up to 0.1 s after the window)
		EnumWindows(find_game_window, (LPARAM)&game);
	}
	if (!game) {
		log_printf("main: no game window after 120 s");
		return 0;
	}
	log_printf("main: game window %p after %lu ms", (void *)game, GetTickCount() - start);
	addr_own_patches_close(); // (the 64-bit build is known by its exe's time stamp, not by its code: addr.h)
	if (game_init()) {
		crash_install();
		addr_scratch_check("after crash_install");
		scripts_install();
		addr_scratch_check("after scripts_install");
		mirror_install();
		addr_scratch_check("after mirror_install");
		rumble_install();
		addr_scratch_check("after rumble_install");
		transplant_install();
		addr_scratch_check("after transplant_install");
		zones_install();
		addr_scratch_check("after zones_install");
		looks_install();
		addr_scratch_check("after looks_install");
		localize_install();
		addr_scratch_check("after localize_install");
		scrdebug_install();
		addr_scratch_check("after scrdebug_install");
		net_install();
		addr_scratch_check("after net_install");
		party_install();
		addr_scratch_check("after party_install");
		progress_install();
		addr_scratch_check("after progress_install");
		rejoin_install();
		report_install();
		weaponfov_install();
		markers_install();
		voice_install();
		chat_install();
		saves_install();
		saveshare_install();
		addr_scratch_check("after saves_install");
		menus_install();
		addr_scratch_check("after menus_install");
		access_install();
		enhopts_install();
		netwatch_install();
		lockstep_install();
		shadergate_install();
		addr_scratch_check("after access_install");
		upnp_install();
		addr_scratch_check("after upnp_install");
		steamnet_install();
		addr_scratch_check("after steamnet_install");
		firewall_install();
		addr_scratch_check("after firewall_install");
		gpu_install();
		update_install(); // (asks GitHub for a newer release: [update] check)
		ping_install();   // (the co-op markers' key: [input] ping_key)
		shot_install();
		addr_scratch_check("after shot_install");
		fov_install();
	cinema_install(); // (the cinematic look: the hook on the game's film constants, src/cinema.c)
		sndfx_install(); // (the reverb and the equalizer the 64-bit build lost: src/sndfx.c)
		matfix_install(); // (the Black Hawk's rotors, invisible in the 64-bit build: src/matfix.c)
		sndpos_install(); // (the music goes on from a saved game's position: src/sndpos.c)
		addr_scratch_check("after fov_install");
		devices_install();
		addr_scratch_check("after devices_install");
		native_install();
		addr_scratch_check("after native_install");
		guards_install();
		addr_scratch_check("after guards_install");
		climbads_install();
		addr_scratch_check("after climbads_install");
		window_install();
		addr_scratch_check("after window_install");
		console_install();
		addr_scratch_check("after console_install");
		control_start();
		log_printf("main: the mod is in, %lu ms after the start of the wait for the window", GetTickCount() - start);
	}
	return 0;
}

// QA (MW2COOP_QA_BARE=1): the one thing done to the game besides the frame meter: MW2COOP_QA_BARE_CMD, a console command line queued 6 s after the game's window shows
// (the game takes no "+devmap" from its command line once its profile menu is up), e.g. "devmap trainer". No hook, no patch.
static DWORD WINAPI bare_commands(LPVOID unused)
{
	(void)unused;
	static char cmd[256];
	const DWORD got = GetEnvironmentVariableA("MW2COOP_QA_BARE_CMD", cmd, sizeof(cmd) - 2);
	if (!got || got >= sizeof(cmd) - 2)
		return 0;
	HWND game = NULL;
	for (DWORD start = GetTickCount(); !game && GetTickCount() - start < 120000;) {
		Sleep(100);
		EnumWindows(find_game_window, (LPARAM)&game);
	}
	if (!game || !game_init())
		return 0;
	Sleep(6000);
	log_printf("main: MW2COOP_QA_BARE_CMD queued: %s", cmd);
	lstrcatA(cmd, "\n");
	game_cbuf_addtext(cmd);
	return 0;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved)
{
	if (reason == DLL_PROCESS_DETACH && reserved) {
		// the process is ending: log where in the game it was asked to (an exit before the game
		// window shows leaves no other trace; the game's own console log is not open yet)
		void *frames[48];
		USHORT n = RtlCaptureStackBackTrace(0, 48, frames, NULL);
		uint8_t *exe = (uint8_t *)GetModuleHandleA(NULL);
		char line[512] = "";
		for (USHORT i = 0; i < n; i++) {
			HMODULE mod = NULL;
			char name[MAX_PATH] = "?";
			if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					       (LPCSTR)frames[i], &mod)) {
				GetModuleFileNameA(mod, name, MAX_PATH);
			}
			const char *file = strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name;
			snprintf(line + strlen(line), sizeof(line) - strlen(line), " %s+0x%llx", (uint8_t *)mod == exe ? "exe" : file,
				 (unsigned long long)((uint8_t *)frames[i] - (uint8_t *)mod));
		}
		log_printf("main: process exit, stack:%s", line);
		natguard_exit();
		return TRUE;
	}
	if (reason != DLL_PROCESS_ATTACH)
		return TRUE;
	DisableThreadLibraryCalls(self);
	if (!proxy_host_is_game()) // not the single-player game (the multiplayer iw4mp.exe, a tool): only the system's winmm calls passed through (proxy.c)
		return proxy_init() ? TRUE : FALSE;
	log_open();
	{ // QA: MW2COOP_QA_BARE=1: the game as it is without the mod (no hook, no patch, no setting read), with only the frame meter (fpslog.c): the baseline a
	  // measurement of the mod's own cost is taken against
		char bare[4];
		if (GetEnvironmentVariableA("MW2COOP_QA_BARE", bare, sizeof(bare)) == 1 && bare[0] == '1') {
			log_printf("main: MW2COOP_QA_BARE: the mod is off, only the frame meter runs");
			shot_install();
			fpslog_install();
			CloseHandle(CreateThread(NULL, 0, bare_commands, NULL, 0, NULL));
			return proxy_init() ? TRUE : FALSE;
		}
	}
	fpslog_install(); // (QA: MW2COOP_FPSLOG)
	console_com_maxfps_capture_config(); // snapshot before the engine can rewrite config.cfg
	settings_load(); // before the game registers net_port
	enhopts_intro_first_start(); // before the game runs players\config.cfg: its intro off, once (owner, 2026-12-08)

	char exe[MAX_PATH];
	GetModuleFileNameA(NULL, exe, MAX_PATH);
	HMODULE base = GetModuleHandleA(NULL);
	SYSTEMTIME day;
	GetLocalTime(&day);
	log_printf("main: %04d-%02d-%02d, attached to %s, image base %p, pid %lu", day.wYear, day.wMonth, day.wDay, exe,
		   (void *)base, GetCurrentProcessId());

	native_light_cache_early(); // the model light cache sized for two views, before the game configures its renderer
	looks_early(); // the looks add-on (mw2coop\looks\): a larger zone memory and asset table, before the game makes them (src/looks.c)
	shadowq_early(); // [display] shadowmap: the sun shadow map's size, before the renderer makes it (src/shadowq.c)
	natboot_install(); // MW2COOP_NATIVE11=1: the native renderer in place of the Direct3D 9 back end
	d3dcap_install(); // [display] d3d9ex: the exe's import of Direct3DCreate9 is pointed at the extended Direct3D 9 before the game creates its device
	if (!proxy_init()) {
		log_printf("main: could not load the real winmm.dll");
		return FALSE;
	}
	CloseHandle(CreateThread(NULL, 0, watcher, NULL, 0, NULL));
	return TRUE;
}
