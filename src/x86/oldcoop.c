// The files of the old campaign co-op mod (2020, "iw4sp_codmod"), on the iw4x-sp client only. That mod's spdata\x_core.iwd has map object lists of its own for
// trainer, boneyard and ending (S.S.D.D.'s two gates commented out), and weapon files. iw4x-sp reads spdata too and puts both in place of the game's own (its
// map_ents.cpp and weapons.cpp), so a player who once had that mod plays other missions than his partner: a desync from the first frame of S.S.D.D. (player report
// 2026-12-10: ten objects less, the hash difference 204 x 2791 every frame; the same file in one test copy gives the same). Steam's check of the files leaves it there.
//
// The file is not touched: the game finds its .iwd archives by listing the folder (the CRT's _findfirst and _findnext), and the two calls of Windows in them go through
// here and pass over that name. QA: MW2COOP_QA_OLDCOOP=1 lets the file in.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "addr.h"
#include "game.h"
#include "log.h"
#include "oldcoop.h"

static const char old_iwd[] = "x_core.iwd";

static int hidden_name(const char *name)
{
	if (lstrcmpiA(name, old_iwd) != 0)
		return 0;
	static LONG said;
	if (InterlockedExchange(&said, 1) == 0)
		log_printf("oldcoop: %s of the old campaign co-op mod is in the game's folder: the game does not get it (it changes missions and weapons, and a partner without "
			   "it would play out of sync)", old_iwd);
	return 1;
}

static BOOL WINAPI find_next(HANDLE find, WIN32_FIND_DATAA *data)
{
	BOOL ok;
	do
		ok = FindNextFileA(find, data);
	while (ok && hidden_name(data->cFileName));
	return ok;
}

static HANDLE WINAPI find_first(const char *path, WIN32_FIND_DATAA *data)
{
	const HANDLE find = FindFirstFileA(path, data);
	if (find == INVALID_HANDLE_VALUE || !hidden_name(data->cFileName) || find_next(find, data))
		return find;
	FindClose(find);
	SetLastError(ERROR_FILE_NOT_FOUND);
	return INVALID_HANDLE_VALUE;
}

static void *const find_first_at = (void *)find_first, *const find_next_at = (void *)find_next; // (the game's calls read their target here)

void oldcoop_early(int last)
{
	static int done;
	if (done || !game_is_iw4x())
		return;
	char v[4];
	if (GetEnvironmentVariableA("MW2COOP_QA_OLDCOOP", v, sizeof(v))) {
		done = 1;
		log_printf("oldcoop: QA: %s is let in", old_iwd);
		return;
	}
	uint8_t *img = (uint8_t *)GetModuleHandleW(NULL);
	static const struct {
		uint32_t rva;
		uint8_t want[6]; // call dword ptr [the game's import]
		void *const *to;
	} sites[2] = {
	    {0x279565, {0xff, 0x15, 0xe4, 0x40, 0x69, 0x00}, &find_first_at}, // raw-ok: iw4x-sp 1.0.159, the bytes are checked: _findfirst, FindFirstFileA
	    {0x27969e, {0xff, 0x15, 0xe0, 0x40, 0x69, 0x00}, &find_next_at},  // raw-ok: iw4x-sp 1.0.159, the bytes are checked: _findnext, FindNextFileA
	};
	for (int i = 0; i < 2; i++) {
		const uint8_t *p = img + sites[i].rva;
		MEMORY_BASIC_INFORMATION mbi;
		if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || memcmp(p, sites[i].want, 6) != 0) {
			if (last)
				done = 1, log_printf("oldcoop: the game's listing of its archives is not at its known place: %s is not looked for", old_iwd);
			return; // (the client has not put the game's code in yet: the next call looks again)
		}
	}
	for (int i = 0; i < 2; i++) {
		uint8_t *p = img + sites[i].rva + 2;
		const uint32_t to = (uint32_t)(uintptr_t)sites[i].to;
		DWORD old;
		if (!VirtualProtect(p, 4, PAGE_EXECUTE_READWRITE, &old)) {
			log_printf("oldcoop: the game's code could not be written (error %lu): %s is not looked for", GetLastError(), old_iwd);
			break;
		}
		addr_note_own_patch(p, p, 4); // (the 32-bit build is known by its code's hash, taken after this)
		memcpy(p, &to, 4);
		VirtualProtect(p, 4, old, &old);
		FlushInstructionCache(GetCurrentProcess(), p, 4);
	}
	done = 1;
}

static void list_files(const char *dir, const char *what)
{
	char path[MAX_PATH + 40], out[700];
	int n = 0, files = 0;
	snprintf(path, sizeof(path), "%s%s", dir, what);
	WIN32_FIND_DATAA f;
	const HANDLE find = FindFirstFileA(path, &f);
	if (find == INVALID_HANDLE_VALUE)
		return;
	do {
		files++;
		if (n < 600)
			n += snprintf(out + n, sizeof(out) - n, " %.60s (%lu bytes)", f.cFileName, f.nFileSizeLow);
	} while (FindNextFileA(find, &f));
	FindClose(find);
	log_printf("oldcoop: files in the game's folder that can change missions, %s: %d:%s", what, files, out);
}

void oldcoop_list(void)
{
	char dir[MAX_PATH];
	DWORD n = GetModuleFileNameA(NULL, dir, sizeof(dir));
	if (!game_is_iw4x() || n == 0 || n >= sizeof(dir))
		return;
	while (n > 0 && dir[n - 1] != '\\')
		n--;
	dir[n] = 0;
	list_files(dir, "spdata\\*.iwd");
	list_files(dir, "spdata\\maps\\*.ents");
}
