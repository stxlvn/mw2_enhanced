// A stand-in for the game's exe, to test how the mod's winmm.dll gets into a program under Wine or Proton (tools/wine_test.sh): named iw4sp.exe, it imports
// winmm.dll like the game does. It draws nothing and has none of the game's code, so the mod loads, writes its log, finds no game it knows and stays off.
//   iw4sp.exe             writes stub.txt next to itself: the winmm.dll it got, what src/wine.c says, a request to GitHub made like the updater's,
//                         the running winmm.dll moved aside and put back (the updater does that), and then starts the updater's restart helper
//   iw4sp.exe -again      what the helper starts once the first one has ended: writes again.txt
//   iw4sp.exe -hold <ms>  only stays up (is the prefix in use?)
#include <windows.h>
#include <mmsystem.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wine.h"

static char dir[MAX_PATH];

static const char *in_dir(const char *file)
{
	static char path[4][2 * MAX_PATH];
	static int k;
	k = (k + 1) % 4;
	snprintf(path[k], sizeof(path[k]), "%s%s", dir, file);
	return path[k];
}

// the status of a GET over TLS with the updater's calls (src/update.c), or minus the error
static int github(void)
{
	int result = -1;
	HINTERNET s = WinHttpOpen(L"mw2coop-wine-test", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	HINTERNET c = s ? WinHttpConnect(s, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0) : NULL;
	HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", L"/robots.txt", NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : NULL;
	DWORD status = 0, size = sizeof(status);
	if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, NULL) &&
	    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
		result = (int)status;
	else
		result = -(int)GetLastError();
	if (r)
		WinHttpCloseHandle(r);
	if (c)
		WinHttpCloseHandle(c);
	if (s)
		WinHttpCloseHandle(s);
	return result;
}

int main(int argc, char **argv)
{
	DWORD n = GetModuleFileNameA(NULL, dir, sizeof(dir));
	while (n && dir[n - 1] != '\\')
		n--;
	dir[n] = 0;
	timeBeginPeriod(1);
	const DWORD t = timeGetTime();
	Sleep(20);
	const DWORD step = timeGetTime() - t;
	timeEndPeriod(1);
	if (argc > 2 && !strcmp(argv[1], "-hold")) {
		Sleep((DWORD)atoi(argv[2]));
		return 0;
	}
	FILE *f = fopen(in_dir(argc > 1 ? "again.txt" : "stub.txt"), "wb");
	if (!f)
		return 1;
	char text[256], home[MAX_PATH], name[128];
	// (by an export only the mod's has: Wine gives its own winmm.dll the path of the file it found next to the program, the mod's)
	fprintf(f, "winmm %s\ntime %lu\n", GetProcAddress(GetModuleHandleA("winmm.dll"), "mw2coop_relaunch") ? "mod" : "system", (unsigned long)step);
	if (argc > 1) {
		fclose(f);
		return 0;
	}
	wine_describe(text, sizeof(text));
	wine_home(home, sizeof(home), name, sizeof(name));
	fprintf(f, "wine %s\nhome %s\nname %s\n", text, home, name);
	fprintf(f, "github %d\n", github());
	// the updater puts the new winmm.dll in the place of the one that runs
	const int aside = MoveFileExA(in_dir("winmm.dll"), in_dir("winmm.old"), MOVEFILE_REPLACE_EXISTING), put = CopyFileA(in_dir("winmm.old"), in_dir("winmm.dll"), FALSE);
	fprintf(f, "replace %d %d\n", aside, put);
	// the updater's restart (update_relaunch)
	FILE *r = fopen(in_dir("relaunch.txt"), "wb");
	if (r) {
		fprintf(r, "%lu\n%s\n\"%s\" -again\n%s\n", (unsigned long)GetCurrentProcessId(), in_dir("iw4sp.exe"), in_dir("iw4sp.exe"), dir);
		fclose(r);
	}
	char sys[MAX_PATH], cmd[4 * MAX_PATH];
	GetSystemDirectoryA(sys, sizeof(sys));
	snprintf(cmd, sizeof(cmd), "\"%s\\rundll32.exe\" \"%s\",mw2coop_relaunch %s", sys, in_dir("winmm.old"), in_dir("relaunch.txt"));
	STARTUPINFOA si = {.cb = sizeof(si)};
	PROCESS_INFORMATION pi;
	fprintf(f, "helper %d\n", (int)CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, dir, &si, &pi));
	fclose(f);
	return 0;
}
