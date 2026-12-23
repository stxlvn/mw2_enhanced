// The game under Wine or Steam's Proton (Linux, Steam Deck). The mod is the same winmm.dll there: the player's Wine only has to prefer it to its own
// (WINEDLLOVERRIDES="winmm=n,b", or the same in the prefix's registry: content/release/mw2coop-linux.sh). What the mod does otherwise under Wine hangs on
// wine_version(): the Windows Firewall is not asked (src/firewall.c), and a report names Wine and leaves out the Linux home folder (src/report.c).
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "wine.h"

const char *wine_version(void)
{
	// (ntdll exports it under Wine only: Wine's own documented way to be told from Windows)
	const char *(CDECL *get)(void) = (const char *(CDECL *)(void))(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version");
	return get ? get() : NULL;
}

void wine_describe(char *out, int size)
{
	const char *version = wine_version(), *system = NULL, *release = NULL;
	if (size > 0)
		out[0] = 0;
	if (!version)
		return;
	void(CDECL * host)(const char **, const char **) = (void(CDECL *)(const char **, const char **))(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_host_version");
	if (host)
		host(&system, &release);
	snprintf(out, size, "Wine %s on %s %s", version, system ? system : "an unknown system", release ? release : "");
}

void wine_home(char *home, int home_size, char *name, int name_size)
{
	char v[MAX_PATH];
	home[0] = name[0] = 0;
	// (Wine gives it to every program as an NT path: \??\unix\home\name, or \??\Z:\home\name from an older Wine)
	const DWORD n = wine_version() ? GetEnvironmentVariableA("WINEHOMEDIR", v, sizeof(v)) : 0;
	if (!n || n >= sizeof(v))
		return;
	char *p = v;
	if (!strncmp(p, "\\??\\", 4))
		p += 4;
	if (!_strnicmp(p, "unix\\", 5))
		p += 4;
	else if (p[0] && p[1] == ':')
		p += 2;
	if (p[0] != '\\')
		return;
	// \home\name\.var\app\... (Steam from Flatpak has a home of its own inside the player's): the player's part of it
	if (!strncmp(p, "\\home\\", 6)) {
		char *end = strchr(p + 6, '\\');
		if (end)
			*end = 0;
	}
	size_t len = strlen(p);
	while (len > 1 && p[len - 1] == '\\')
		p[--len] = 0;
	if (len < 4)
		return;
	lstrcpynA(home, p, home_size);
	lstrcpynA(name, strrchr(p, '\\') + 1, name_size);
}
