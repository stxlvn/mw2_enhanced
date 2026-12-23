// winmm.dll proxy: every export in winmm_stubs.S jumps through winmm_real[], which points at
// the real System32 winmm.dll. The game loads winmm.dll from its own folder first, which is
// how this DLL gets into the process.
#include <windows.h>

#include "log.h"
#include "wine.h"
#include <winmm_names.h>

void *winmm_real[WINMM_EXPORT_COUNT];

// An iw4x-sp client by its file name: AlterWare's iw4x-sp.exe, or a build of it under a name of its own, iw4x-sp-<name>.exe (2026-12-21: the Briefing mod's
// iw4x-sp-briefing.exe, which its Briefing.bat copies to the game folder and starts there with +set fs_game mods/Briefing). Which game code runs is still told
// by the 1.0.159 file's hash (main32.c, iw4x_known).
int proxy_iw4x_client_name(const char *name)
{
	const int n = lstrlenA(name);
	return lstrcmpiA(name, "iw4x-sp.exe") == 0 || (n > 12 && CompareStringA(LOCALE_INVARIANT, NORM_IGNORECASE, name, 8, "iw4x-sp-", 8) == CSTR_EQUAL && lstrcmpiA(name + n - 4, ".exe") == 0);
}

// The mod runs only in the single-player game: iw4sp.exe (Steam's, 64 or 32 bits) and an iw4x-sp client (above). Any other program that loads this DLL from the
// game folder (the multiplayer iw4mp.exe, IW4x's iw4x.exe and its launcher, a tool) gets a plain winmm proxy: no log, no hook, no thread, nothing of the mod
// (2026-11-21: until then the DLL captured the Direct3D import and started its thread in whatever process loaded it). QA: MW2COOP_ANYHOST=1 lifts it.
int proxy_host_is_game(void)
{
	char path[MAX_PATH];
	DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
	if (n == 0 || n >= MAX_PATH)
		return 0;
	const char *name = path + n;
	while (name > path && name[-1] != '\\' && name[-1] != '/')
		name--;
	if (lstrcmpiA(name, "iw4sp.exe") == 0 || proxy_iw4x_client_name(name))
		return 1;
	char v[8];
	return GetEnvironmentVariableA("MW2COOP_ANYHOST", v, sizeof(v)) > 0 && v[0] == '1';
}

int proxy_init(void)
{
	wchar_t path[MAX_PATH];
	UINT n = GetSystemDirectoryW(path, MAX_PATH);
	if (n == 0 || n > MAX_PATH - 12)
		return 0;
	lstrcatW(path, L"\\winmm.dll");

	HMODULE real = LoadLibraryW(path);
	if (!real)
		return 0;

	int missing = 0;
	for (int i = 0; i < WINMM_EXPORT_COUNT; i++) {
		winmm_real[i] = (void *)GetProcAddress(real, winmm_names[i]);
		if (!winmm_real[i])
			missing++;
	}
	log_printf("proxy: real winmm at %p, %d exports, %d missing", (void *)real, WINMM_EXPORT_COUNT, missing);
	char wine[128];
	wine_describe(wine, sizeof(wine));
	if (wine[0])
		log_printf("wine: %s", wine);
	return 1;
}
