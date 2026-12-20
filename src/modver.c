// The mod's version and a fingerprint of its content, for the host's check of a join.
//
// Players with different versions of the mod joined each other without a word, and their games went apart from the first frame or later (the QA pairs whose
// copies ran scripts of two deploys "diverged" from the first frame, 2026-12-02; tools/qa_pair.sh refuses such a pair since, but the game itself did not).
// Now the joining PC sends "mw2coop_modver 1 <version> <content>" to the host before every coopConnect it sends (net.c), and the host lets the connect through only
// when the two match (access.c; [network] version_check=0 lets every version in). A host answers a mismatch with "mw2coop_modhost <version> <content>", so the
// joining PC can say which version the host has, and "coopReject"; a connect without a note (a mod from before this check) is held a few seconds (the game
// sends it again every few hundred ms, each time with a note) and then refused as an older mod.
//
// <version>: the build's MW2COOP_VERSION (build.sh; a release's or a nightly's tag, "dev" for a local build). Two builds with the same tag match; "dev"
// matches any version and is compared by content only (the developer's test copies).
// <content>: the first 16 hex digits of the SHA-256 of what the two games run in common: every file under mw2coop\scripts and mw2coop\patches and
// mw2coop\missions.csv (and mw2coop\looks, the looks add-on, when it works in this game), each as its path under mw2coop (lower case, '/'), a 0 byte,
// its size (8 bytes, little endian) and its bytes, in the order of the paths. When the looks add-on works in this game: "-looks" and the first 8 hex
// digits of the same hash of the add-on's files after them (a hash of its own, so the mod's part is the same with the add-on and without: access.c
// tells the player that only the add-on differs; its ver_word keeps letters, digits, '.', '_' and '-' only, and a '+' was dropped). The 64-bit, 32-bit and
// iw4x-sp archives of one version carry the same files there, so those builds still play together. The add-on's fitting room holds the level and dresses
// both players on both PCs: a pair needs it on both (the iw4x-sp client has it off, so it cannot join a host with it; access.c says why).
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "looks.h"
#include "modver.h"

#ifndef MW2COOP_VERSION
#define MW2COOP_VERSION "dev"
#endif

static char version[48];
static char content[40];
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;

typedef struct {
	char key[MAX_PATH]; // the path under mw2coop, lower case, '/'
	char rel[MAX_PATH]; // the same as Windows has it
} entry_t;
static entry_t *entries;
static int count, cap;

static void add(const char *rel)
{
	if (count == cap) {
		int n = cap ? cap * 2 : 256;
		entry_t *e = realloc(entries, (size_t)n * sizeof(*e));
		if (!e)
			return;
		entries = e;
		cap = n;
	}
	entry_t *e = &entries[count++];
	lstrcpynA(e->rel, rel, sizeof(e->rel));
	lstrcpynA(e->key, rel, sizeof(e->key));
	for (char *p = e->key; *p; p++)
		*p = *p == '\\' ? '/' : (*p >= 'A' && *p <= 'Z' ? (char)(*p - 'A' + 'a') : *p);
}

static void walk(const char *root, const char *rel, int depth)
{
	char pattern[2 * MAX_PATH];
	if (depth > 8 || snprintf(pattern, sizeof(pattern), "%s%s\\*", root, rel) >= (int)sizeof(pattern))
		return;
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do {
		if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, ".."))
			continue;
		char sub[MAX_PATH];
		if (snprintf(sub, sizeof(sub), "%s\\%s", rel, fd.cFileName) >= (int)sizeof(sub))
			continue;
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			if (_stricmp(sub, "looks\\cache") != 0) // the looks add-on's zones built on this PC (src/looks.c): not the add-on itself
				walk(root, sub, depth + 1);
		} else
			add(sub);
	} while (FindNextFileA(h, &fd));
	FindClose(h);
}

static int by_key(const void *a, const void *b)
{
	return strcmp(((const entry_t *)a)->key, ((const entry_t *)b)->key);
}

// SHA-256 of entries[from, to) in the order of their keys: each one's key, a 0 byte, its size (8 bytes, little endian) and its bytes
static int hash_entries(const char *root, int from, int to, UCHAR digest[32], long long *bytes, int *unread)
{
	qsort(entries + from, (size_t)(to - from), sizeof(*entries), by_key);
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE hash = NULL;
	static UCHAR chunk[65536];
	int ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 && BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) == 0;
	for (int i = from; ok && i < to; i++) {
		char p[2 * MAX_PATH];
		snprintf(p, sizeof(p), "%s%s", root, entries[i].rel);
		HANDLE f = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		LARGE_INTEGER size = {0};
		if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &size)) {
			size.QuadPart = -1; // (a file that cannot be read counts as such: the same on both PCs is still the same)
			(*unread)++;
		}
		uint8_t le[8];
		for (int k = 0; k < 8; k++)
			le[k] = (uint8_t)((unsigned long long)size.QuadPart >> (8 * k));
		ok = BCryptHashData(hash, (PUCHAR)entries[i].key, (ULONG)strlen(entries[i].key) + 1, 0) == 0 && BCryptHashData(hash, le, 8, 0) == 0;
		if (f != INVALID_HANDLE_VALUE) {
			DWORD got;
			while (ok && ReadFile(f, chunk, sizeof(chunk), &got, NULL) && got) {
				ok = BCryptHashData(hash, chunk, got, 0) == 0;
				*bytes += got;
			}
			CloseHandle(f);
		}
	}
	ok = ok && BCryptFinishHash(hash, digest, 32, 0) == 0;
	if (hash)
		BCryptDestroyHash(hash);
	if (alg)
		BCryptCloseAlgorithmProvider(alg, 0);
	return ok;
}

// the version as a word of [A-Za-z0-9._-] (what build.sh allows), at most 47 characters
static void set_version(const char *v)
{
	int n = 0;
	for (; v && *v && n < (int)sizeof(version) - 1; v++)
		if ((*v >= 'A' && *v <= 'Z') || (*v >= 'a' && *v <= 'z') || (*v >= '0' && *v <= '9') || *v == '.' || *v == '_' || *v == '-')
			version[n++] = *v;
	version[n] = 0;
	if (!n)
		lstrcpynA(version, "dev", sizeof(version));
}

// QA: MW2COOP_QA_VERSION=<version> for every copy, or <folder>:<version>[,<folder>:<version>...] for the copies in those folders (a pair on one PC shares
// its environment)
static int qa_version(char *out, int size)
{
	char env[256], exe[MAX_PATH];
	DWORD n = GetEnvironmentVariableA("MW2COOP_QA_VERSION", env, sizeof(env));
	DWORD length = GetModuleFileNameA(NULL, exe, sizeof(exe));
	char *slash = length && length < sizeof(exe) ? strrchr(exe, '\\') : NULL;
	if (!n || n >= sizeof(env) || !slash)
		return 0;
	*slash = 0;
	const char *folder = strrchr(exe, '\\');
	folder = folder ? folder + 1 : exe;
	for (char *e = strtok(env, ","); e; e = strtok(NULL, ",")) {
		char *colon = strchr(e, ':');
		if (!colon) {
			lstrcpynA(out, e, size);
			return 1;
		}
		*colon = 0;
		if (!lstrcmpiA(e, folder)) {
			lstrcpynA(out, colon + 1, size);
			return 1;
		}
	}
	return 0;
}

static BOOL CALLBACK make(PINIT_ONCE o, PVOID p, PVOID *c)
{
	(void)o, (void)p, (void)c;
	char qa[64];
	set_version(qa_version(qa, sizeof(qa)) ? qa : MW2COOP_VERSION);
	if (GetEnvironmentVariableA("MW2COOP_QA_CONTENT", qa, sizeof(qa)) - 1 < sizeof(qa) - 1) {
		lstrcpynA(content, qa, sizeof(content));
		for (char *s = content; *s; s++)
			if (*s == ' ')
				*s = '_';
		log_printf("modver: this mod is %s, content %s (MW2COOP_QA_CONTENT)", version, content);
		return TRUE;
	}
	const DWORD t0 = GetTickCount();
	char root[MAX_PATH];
	DWORD length = GetModuleFileNameA(NULL, root, sizeof(root));
	char *slash = length && length < sizeof(root) ? strrchr(root, '\\') : NULL;
	lstrcpynA(content, "none", sizeof(content));
	if (!slash || (size_t)(slash - root) + 10 >= sizeof(root))
		return TRUE;
	strcpy(slash + 1, "mw2coop\\");
	count = 0;
	walk(root, "scripts", 0);
	walk(root, "patches", 0);
	{
		char p[MAX_PATH];
		snprintf(p, sizeof(p), "%smissions.csv", root);
		if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES)
			add("missions.csv");
	}
	const int mod_files = count;
	const int looks = looks_active(); // (set in DllMain, before net.c starts this)
	if (looks)
		walk(root, "looks", 0);
	if (!mod_files) {
		log_printf("modver: this mod is %s; no mw2coop\\scripts, patches or missions.csv: content none", version);
		return TRUE;
	}
	long long bytes = 0;
	int unread = 0;
	UCHAR digest[32], addon[32];
	if (hash_entries(root, 0, mod_files, digest, &bytes, &unread)) {
		for (int i = 0; i < 8; i++)
			sprintf(content + 2 * i, "%02x", digest[i]);
		if (looks && hash_entries(root, mod_files, count, addon, &bytes, &unread)) {
			strcat(content, "-looks");
			for (int i = 0; i < 4; i++)
				sprintf(content + strlen(content), "%02x", addon[i]);
		}
	}
	log_printf("modver: this mod is %s, content %s (%d files, %lld bytes%s, %lu ms)", version, content, count, bytes, unread ? ", some unreadable" : "",
		   GetTickCount() - t0);
	free(entries);
	entries = NULL;
	count = cap = 0;
	return TRUE;
}

static void made(void)
{
	InitOnceExecuteOnce(&once, make, NULL, NULL);
}

const char *modver_version(void)
{
	made();
	return version;
}

const char *modver_content(void)
{
	made();
	return content;
}

static DWORD WINAPI start_thread(LPVOID p)
{
	(void)p;
	made();
	return 0;
}

void modver_start(void)
{
	HANDLE t = CreateThread(NULL, 0, start_thread, NULL, 0, NULL);
	if (t)
		CloseHandle(t);
}

int modver_packet(char *out, int size)
{
	int n = snprintf(out, (size_t)size, "\xff\xff\xff\xffmw2coop_modver 1 %s %s", modver_version(), modver_content());
	return n > 0 && n < size ? n : 0;
}

int modver_same(const char *v, const char *c)
{
	if (strcmp(c, modver_content()) != 0)
		return 0;
	return strcmp(v, modver_version()) == 0 || strcmp(v, "dev") == 0 || strcmp(modver_version(), "dev") == 0;
}
