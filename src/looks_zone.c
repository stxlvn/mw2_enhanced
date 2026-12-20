// The looks add-on's own zones: small zone files the mod writes once on the player's PC from a source zone loaded in memory (owner, 2026-12-15: "own zones
// instead of the museum"), so that a level loads one head and one body (a few MB) instead of the 254 MB museum. Nothing of the game is shipped: the files are
// made from the player's own zones and stay in mw2coop\looks\cache.
//
// The zone file (observed, local report 2026-12-14-character-looks.md section 8.1): a 0x15-byte header ("IWffu100", version 0x114, 1, 8 bytes of
// time), then one zlib stream: XFile {size, externalSize, blockSize[8]}, XAssetList (32 bytes, 16 in the 32-bit game, in TEMP), the XAsset array (16 bytes
// each, 8 in the 32-bit game, VIRTUAL), then the assets as the game's Load_* functions read them. The two games' zones differ in their pointers' size only
// (and what follows from it: looks_assets.c), and the writer gives each game its own. Alignment is in the blocks' memory only, not in the stream; TEMP is released after each asset. A pointer
// whose data follows is -1. Each asset is written once, in the order of what needs what; a later pointer to it is a stub of its type whose only field is the
// name ",<name>", which DB_AddXAsset resolves to the asset already registered (rva 0xf0570: a name starting with ',' is looked up, not added).
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "hook.h"
#include "log.h"
#include "looks.h"
#include "looks_zone.h"

static uint8_t *img(void)
{
	return (uint8_t *)GetModuleHandleA(NULL);
}

// ---- where the game finds a zone: <base>\<folder><zone>.ff, the folder from rva 0x290a80 (its one caller at rva 0xf1810), "zone\<language>\" or
// "zone\dlc\". The add-on's zones are in mw2coop\looks\cache.
#ifdef _WIN64
#define RVA_ZONE_DIR_CALL XR(0xf1810)
#else
#define RVA_ZONE_DIR_CALL XRA(0x18039c) // (the folder function 0x4f61c0 is given the file's name, "<zone>.ff")
#endif
#define CACHE_DIR "mw2coop\\looks\\cache\\"
static const char *(*zone_dir_original)(const char *zone);
static const char *zone_dir(const char *zone)
{
	if (zone && _strnicmp(zone, LOOKS_ZONE_PREFIX, sizeof(LOOKS_ZONE_PREFIX) - 1) == 0)
		return CACHE_DIR;
	return zone_dir_original(zone);
}

// ---- the images as their zone had them. In the 64-bit game a zone's image has no pixels (they come from main\iw_*.iwd): its loadDef is 16 bytes (the
// format at +8, resourceSize 0 at +0xc), read into TEMP and handed to Load_Texture (rva 0x23db0, its one caller at rva 0xde846), which then changes the image
// (its pointer to the loadDef, its card memory at +0x10 that it reads first, a flag at +0x1e). The image struct (0x28 bytes) and its loadDef are kept here
// while the source zones load, by image name, for a written zone to give back. The 32-bit game does the same (Load_Texture 0x520a10; its one call lies in the
// code the exe checks itself, so the function is hooked): image 0x20 bytes, the name +0x1c, the category +6, its memory +0xc and +0x10.
#ifdef _WIN64
#define RVA_LOAD_TEXTURE_CALL XR(0xde846)
#else
#define RVA_LOAD_TEXTURE XRA(0x120a10)
#endif
#define LOADDEFS 16384
static struct { uint64_t hash; uint8_t image[IMAGE_SIZE], def[16]; } loaddef[LOADDEFS];
static volatile LONG capturing, no_textures;
static void (*load_texture_original)(void **texture, uint8_t *image);
#ifndef _WIN64
static volatile LONG skipped_textures;
#endif

static uint64_t name_hash(const char *s)
{
	uint64_t h = 1469598103934665603ull;
	for (; *s; s++)
		h = (h ^ (uint8_t)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s)) * 1099511628211ull;
	return h ? h : 1;
}

static void load_texture(void **texture, uint8_t *image)
{
	if (capturing && texture && *texture && image) {
		const char *name = *(const char **)(image + IMAGE_NAME);
		if (name && !IsBadReadPtr(*texture, 16)) {
			const uint64_t h = name_hash(name);
			for (unsigned i = (unsigned)h % LOADDEFS, n = 0; n < LOADDEFS; i = (i + 1) % LOADDEFS, n++)
				if (!loaddef[i].hash || loaddef[i].hash == h) {
					loaddef[i].hash = h;
					memcpy(loaddef[i].image, image, IMAGE_SIZE);
					memcpy(loaddef[i].def, *texture, 16);
					break;
				}
		}
	}
#ifndef _WIN64
	// A source zone while the own zones are built: nothing is drawn from it, and its images (a level's: up to 900 MB in their .iwd files) beside the running
	// level's would not fit the 32-bit game's address space. The image keeps no texture, the state Load_Texture itself gives when nothing is rendered.
	// Water (category 5) has no file and stays the game's.
	if (no_textures && texture && *texture && image && image[6] != 5 && !*(const uint32_t *)((const uint8_t *)*texture + 0xc)) {
		memset(image, 0, 4);
		memset(image + 0xc, 0, 8);
		InterlockedIncrement(&skipped_textures);
		return;
	}
#endif
	load_texture_original(texture, image);
}

void looks_zone_textures(int on)
{
#ifndef _WIN64
	if (on && skipped_textures)
		log_printf("looks: %ld images of the source zone were left without a texture", skipped_textures);
	InterlockedExchange(&skipped_textures, 0);
#endif
	InterlockedExchange(&no_textures, !on);
}

const uint8_t *looks_zone_loaddef(const char *image_name, const uint8_t **image)
{
	const uint64_t h = name_hash(image_name);
	for (unsigned i = (unsigned)h % LOADDEFS, n = 0; n < LOADDEFS && loaddef[i].hash; i = (i + 1) % LOADDEFS, n++)
		if (loaddef[i].hash == h) {
			*image = loaddef[i].image;
			return loaddef[i].def;
		}
	return NULL;
}

void looks_zone_capture(int on)
{
	InterlockedExchange(&capturing, on);
}

void looks_zone_capture_reset(void)
{
	memset(loaddef, 0, sizeof(loaddef));
}

void looks_zone_install(void)
{
	int ok = hook_call(img() + RVA_ZONE_DIR_CALL, (void *)zone_dir, (void **)&zone_dir_original);
#ifdef _WIN64
	ok &= hook_call(img() + RVA_LOAD_TEXTURE_CALL, (void *)load_texture, (void **)&load_texture_original);
#else
	static const uint8_t head[] = {0x55, 0x8b, 0xec, 0x83, 0xe4, 0xf8}; // push ebp; mov ebp, esp; and esp, -8
	ok &= hook_function(img() + RVA_LOAD_TEXTURE, head, sizeof(head), (void *)load_texture, (void **)&load_texture_original);
#endif
	log_printf("looks: own zones %s (folder " CACHE_DIR ")", ok ? "can be loaded" : "could not be hooked");
}

// ---- the writer. The positions of the eight blocks are kept as the game's loader moves them (PUSH rva 0xf3e60, POP rva 0xf3e20 which gives TEMP back,
// ALLOC rva 0xf3cf0, Load_Stream rva 0xf3fc0), so that each block's size in the header is what the load takes.
enum { B_TEMP, B_PHYSICAL, B_RUNTIME, B_VIRTUAL, B_LARGE, B_CALLBACK, B_VERTEX, B_INDEX };

void zw_init(zw_t *z)
{
	memset(z, 0, sizeof(*z));
}

void zw_free(zw_t *z)
{
	free(z->buf);
	memset(z, 0, sizeof(*z));
}

void zw_bytes(zw_t *z, const void *p, size_t n)
{
	if (z->bad || !n)
		return;
	if (z->len + n > z->cap) {
		size_t cap = z->cap ? z->cap : 1 << 16;
		while (cap < z->len + n)
			cap *= 2;
		uint8_t *nb = realloc(z->buf, cap);
		if (!nb) {
			z->bad = 1;
			return;
		}
		z->buf = nb;
		z->cap = cap;
	}
	if (p)
		memcpy(z->buf + z->len, p, n);
	else
		memset(z->buf + z->len, 0, n);
	z->len += n;
	z->pos[z->block] += n;
	if (z->pos[z->block] > z->top[z->block])
		z->top[z->block] = z->pos[z->block];
}

void zw_ptr(zw_t *z, int follows)
{
	const uintptr_t v = follows ? (uintptr_t)-1 : 0;
	zw_bytes(z, &v, sizeof(v));
}

void zw_align(zw_t *z, unsigned a)
{
	z->pos[z->block] = (z->pos[z->block] + a - 1) & ~(uint64_t)(a - 1);
	if (z->pos[z->block] > z->top[z->block])
		z->top[z->block] = z->pos[z->block];
}

void zw_push(zw_t *z, int block)
{
	if (z->depth >= (int)(sizeof(z->stack) / sizeof(z->stack[0]))) {
		z->bad = 1;
		return;
	}
	z->stack[z->depth].block = z->block;
	z->stack[z->depth].temp = z->pos[block];
	z->depth++;
	z->block = block;
}

void zw_pop(zw_t *z)
{
	if (z->depth <= 0) {
		z->bad = 1;
		return;
	}
	z->depth--;
	if (z->block == B_TEMP)
		z->pos[B_TEMP] = z->stack[z->depth].temp;
	z->block = z->stack[z->depth].block;
}

// A NUL-terminated string in the stream (Load_XString / Load_CString: ALLOC(1), then the characters).
void zw_string(zw_t *z, const char *s)
{
	zw_align(z, 1);
	zw_bytes(z, s, strlen(s) + 1);
}

// ---- the file: header, then the stream in stored (uncompressed) deflate blocks inside a zlib wrapper, which the game's inflate reads like any other.
static uint32_t adler32(uint32_t a, const uint8_t *p, size_t n)
{
	uint32_t s1 = a & 0xffff, s2 = a >> 16;
	while (n) {
		size_t k = n < 5552 ? n : 5552;
		n -= k;
		while (k--) {
			s1 += *p++;
			s2 += s1;
		}
		s1 %= 65521;
		s2 %= 65521;
	}
	return (s2 << 16) | s1;
}

static int put(HANDLE f, const void *p, DWORD n, uint32_t *adler)
{
	DWORD done = 0;
	if (adler)
		*adler = adler32(*adler, p, n);
	return WriteFile(f, p, n, &done, NULL) && done == n;
}

// Writes the zone: `list` is the XAsset array already in the stream after the XAssetList (the caller wrote both, then the assets). Returns the file size or 0.
long long zw_save(zw_t *z, const char *path)
{
	if (z->bad || z->depth)
		return 0;
	uint32_t head[10] = {(uint32_t)z->len, 0};
	for (int b = 0; b < 8; b++)
		head[2 + b] = z->top[b] ? (uint32_t)(z->top[b] + z->top[b] / 16 + 4096) : 0; // (slack: a block a little larger than the load takes costs nothing)
	char tmp[MAX_PATH];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	HANDLE f = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE)
		return 0;
	FILETIME ft;
	GetSystemTimeAsFileTime(&ft);
	uint8_t fh[0x15] = {'I', 'W', 'f', 'f', 'u', '1', '0', '0', 0x14, 0x01, 0, 0, 1};
	memcpy(fh + 13, &ft.dwHighDateTime, 4);
	memcpy(fh + 17, &ft.dwLowDateTime, 4);
	const uint8_t zhead[2] = {0x78, 0x01};
	int ok = put(f, fh, sizeof(fh), NULL) && put(f, zhead, 2, NULL);
	uint32_t adler = 1;
	// The data: the 40-byte XFile header, then the stream, cut in stored blocks of at most 65535 bytes.
	const size_t total = sizeof(head) + z->len;
	size_t done = 0;
	while (ok && done < total) {
		size_t n = total - done < 65535 ? total - done : 65535;
		const uint8_t bh[5] = {(uint8_t)(done + n == total), (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)~n, (uint8_t)(~n >> 8)};
		ok = put(f, bh, 5, NULL);
		for (size_t i = 0; ok && i < n;) { // the part of the block in the header, then the part in the stream
			const size_t at = done + i;
			const uint8_t *p = at < sizeof(head) ? (const uint8_t *)head + at : z->buf + (at - sizeof(head));
			const size_t left = at < sizeof(head) ? sizeof(head) - at : z->len - (at - sizeof(head));
			const size_t k = left < n - i ? left : n - i;
			ok = put(f, p, (DWORD)k, &adler);
			i += k;
		}
		done += n;
	}
	const uint8_t tail[4] = {(uint8_t)(adler >> 24), (uint8_t)(adler >> 16), (uint8_t)(adler >> 8), (uint8_t)adler};
	ok = ok && put(f, tail, 4, NULL);
	LARGE_INTEGER size = {{0, 0}};
	GetFileSizeEx(f, &size);
	CloseHandle(f);
	if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
		DeleteFileA(tmp);
		return 0;
	}
	return size.QuadPart;
}

// ---- the build: a model and every asset it needs, read from memory (the source zone loaded), written as the game's loader reads them.
#ifdef _WIN64
#define RVA_SL_BUFFER XR(0x1466008) // char *: the script strings' memory, 16 bytes a string, its text at +4 (SL_GetStringOfSize, rva 0x21af60)
#else
#define RVA_SL_BUFFER XRA(0x128bd80)
#endif
#define T_PHYSPRESET 0
#define T_PHYSCOLLMAP 1
#define T_XMODELSURFS 3
#define T_XMODEL 4
#define T_MATERIAL 5
#define T_PIXELSHADER 6
#define T_VERTEXSHADER 7
#define T_VERTEXDECL 8
#define T_TECHSET 9
#define T_IMAGE 10

const char *looks_sl_string(unsigned idx)
{
	char *buf = *(char **)(img() + RVA_SL_BUFFER);
	return idx && buf ? buf + (size_t)idx * 16 + 4 : NULL;
}

#define MAX_DEPS 4096
#define MAX_STRS 2048
struct build {
	zw_t z;
	struct {
		int type;
		const uint8_t *h;
	} dep[MAX_DEPS];
	int ndep;
	const char *str[MAX_STRS]; // the zone's script strings; [0] is the empty one
	int nstr;
	char error[200];
};

static void fail(build_t *b, const char *what)
{
	if (!b->error[0])
		lstrcpynA(b->error, what, sizeof(b->error));
}

// Adds an asset after what it needs (the callers add those first), once.
void bd_dep(build_t *b, int type, const uint8_t *h)
{
	if (!h)
		return;
	for (int i = 0; i < b->ndep; i++)
		if (b->dep[i].h == h && b->dep[i].type == type)
			return;
	if (b->ndep >= MAX_DEPS) {
		fail(b, "too many assets");
		return;
	}
	b->dep[b->ndep].type = type;
	b->dep[b->ndep].h = h;
	b->ndep++;
}

int bd_has(build_t *b, int type, const uint8_t *h)
{
	for (int i = 0; i < b->ndep; i++)
		if (b->dep[i].h == h && b->dep[i].type == type)
			return 1;
	return 0;
}

// The index of a script string (a game-wide one, `idx`) in this zone's list, which the loader maps back to the game's (rva 0xf4100).
uint16_t bd_str(build_t *b, unsigned idx)
{
	const char *s = looks_sl_string(idx);
	if (!s)
		return 0;
	for (int i = 1; i < b->nstr; i++)
		if (strcmp(b->str[i], s) == 0)
			return (uint16_t)i;
	if (b->nstr >= MAX_STRS) {
		fail(b, "too many script strings");
		return 0;
	}
	b->str[b->nstr] = s;
	return (uint16_t)b->nstr++;
}

zw_t *bd_z(build_t *b)
{
	return &b->z;
}

void bd_fail(build_t *b, const char *what)
{
	fail(b, what);
}

// <game>\mw2coop\looks\cache\<prefix><name>.ff (the folder made when missing); a name's characters other than letters, digits and _ become _.
static int cache_path(char *path, size_t n, const char *prefix, const char *name)
{
	char dir[MAX_PATH];
	const DWORD got = GetModuleFileNameA(NULL, dir, sizeof(dir));
	char *slash = got && got < sizeof(dir) ? strrchr(dir, '\\') : NULL;
	if (!slash)
		return 0;
	*slash = 0;
	char safe[96];
	size_t i = 0;
	for (; name[i] && i < sizeof(safe) - 1; i++) {
		const char c = name[i];
		safe[i] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ? c : '_';
	}
	safe[i] = 0;
	snprintf(path, n, "%s\\mw2coop\\looks", dir);
	CreateDirectoryA(path, NULL);
	snprintf(path, n, "%s\\mw2coop\\looks\\cache", dir);
	CreateDirectoryA(path, NULL);
	snprintf(path, n, "%s\\mw2coop\\looks\\cache\\%s%s.ff", dir, prefix, safe);
	return 1;
}

// Writes the asset `name` of `type` (loaded now) and everything it needs into mw2coop\looks\cache\<prefix><name>.ff. Returns the file size, or 0 with the
// reason in msg.
long long looks_zone_build(int type, const char *name, const char *prefix, char *msg, size_t msgn)
{
	const uint8_t *h = looks_find_header(type, name);
	if (!h) {
		snprintf(msg, msgn, "not loaded");
		return 0;
	}
	build_t *b = calloc(1, sizeof(*b));
	if (!b) {
		snprintf(msg, msgn, "no memory");
		return 0;
	}
	zw_init(&b->z);
	b->nstr = 1; // [0]: the empty string
	looks_asset_deps(b, type, h);
	zw_t *z = &b->z;
	zw_push(z, 0); // XAssetList in TEMP
	zw_align(z, sizeof(void *));
	struct { // (each count and type takes a pointer's size: zeros fill the 64-bit game's up)
		uintptr_t strings, string_list, assets, asset_list;
	} list = {b->nstr > 1 ? (uintptr_t)b->nstr : 0, b->nstr > 1 ? (uintptr_t)-1 : 0, (uintptr_t)b->ndep, (uintptr_t)-1};
	zw_bytes(z, &list, sizeof(list));
	zw_push(z, 3);
	if (b->nstr > 1) {
		zw_align(z, sizeof(void *));
		for (int i = 0; i < b->nstr; i++)
			zw_ptr(z, i != 0);
		for (int i = 1; i < b->nstr; i++)
			zw_string(z, b->str[i]);
	}
	zw_align(z, sizeof(void *));
	for (int i = 0; i < b->ndep; i++) {
		const struct {
			uintptr_t type, header;
		} a = {(uintptr_t)b->dep[i].type, (uintptr_t)-1};
		zw_bytes(z, &a, sizeof(a));
	}
	for (int i = 0; i < b->ndep && !b->error[0]; i++)
		looks_asset_write(b, b->dep[i].type, b->dep[i].h);
	zw_pop(z);
	zw_pop(z);
	long long size = 0;
	char path[MAX_PATH];
	if (b->error[0])
		snprintf(msg, msgn, "%s", b->error);
	else if (!cache_path(path, sizeof(path), prefix, name) || !(size = zw_save(z, path)))
		snprintf(msg, msgn, "the file could not be written");
	else {
		int count[43] = {0};
		for (int i = 0; i < b->ndep; i++)
			count[b->dep[i].type]++;
		int len = snprintf(msg, msgn, "%d assets (", b->ndep);
		for (int t = 0; t < 43 && len > 0 && (size_t)len < msgn; t++)
			if (count[t])
				len += snprintf(msg + len, msgn - (size_t)len, "%s%d of type %d", len > 1 && msg[len - 1] != '(' ? ", " : "", count[t], t);
		if (len > 0 && (size_t)len < msgn)
			snprintf(msg + len, msgn - (size_t)len, "), %d script strings, stream %zu bytes, blocks temp %llu virtual %llu vertex %llu index %llu", b->nstr - 1, z->len,
				 (unsigned long long)z->top[0], (unsigned long long)z->top[3], (unsigned long long)z->top[6], (unsigned long long)z->top[7]);
	}
	zw_free(z);
	free(b);
	return size;
}

// Whether two zone files have the same content (the 0x15-byte header, with its time, left out): the round trip check of the writer.
int looks_zone_same(const char *prefix_a, const char *prefix_b, const char *name, char *msg, size_t msgn)
{
	char pa[MAX_PATH], pb[MAX_PATH];
	if (!cache_path(pa, sizeof(pa), prefix_a, name) || !cache_path(pb, sizeof(pb), prefix_b, name))
		return 0;
	FILE *fa = fopen(pa, "rb"), *fb = fopen(pb, "rb");
	int same = fa && fb;
	long long at = 0;
	if (same) {
		fseek(fa, 0x15, SEEK_SET);
		fseek(fb, 0x15, SEEK_SET);
		for (;; at++) {
			const int ca = fgetc(fa), cb = fgetc(fb);
			if (ca != cb) {
				same = 0;
				break;
			}
			if (ca == EOF)
				break;
		}
	}
	snprintf(msg, msgn, same ? "the same" : fa && fb ? "different from byte %lld of the zlib data" : "a file is missing", at);
	if (fa)
		fclose(fa);
	if (fb)
		fclose(fb);
	return same;
}
