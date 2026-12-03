// Runtime bridge between Call of Duty .str files and the game's LocalizeEntry assets.
// The .str files are the source of truth: this file contains no translated text tables.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game.h"
#include "fonts.h"
#include "localize.h"
#include "ctexts.h"
#include "scripts.h"
#include "transplant.h"
#include "hook.h"
#include "log.h"

#define ASSET_TYPE_LOCALIZE_ENTRY 27
#define ASSET_TYPE_FONT 24

typedef struct {
	const char *value;
	const char *name;
} LocalizeEntry;

typedef void *(*db_find_header_t)(int type, const char *name);
static db_find_header_t original;
static volatile LONG russian = -1; // -1 unknown; an early non-Russian result is rechecked while assets initialize
static volatile LONG russian_probe_tick;

// One stable allocation per REFERENCE: the game may retain the LocalizeEntry pointer for the asset's lifetime.
typedef struct StrText {
	struct StrText *next;
	char *name;
	char *en_utf8, *ru_utf8; // console / tooling consumers use UTF-8
	char *en_game, *ru_game; // the game build expects Windows-1251
	LocalizeEntry entry;
} StrText;

#define STR_BUCKETS 512 // power of two; keeps menu / console lookups constant-time
static StrText *str_buckets[STR_BUCKETS];
static LONG str_text_count;

// The game's menus use these aliases as mutable slots (ready/start/join and rows filled at run time).
// Their initial and selected values are ordinary REFERENCEs from mw2coop.str.
typedef struct {
	const char *name;
	const char *first;
	volatile LONG mode; // 0: first reference; 1: selected reference; 2: custom Windows-1251 text
	const StrText *selected;
	char text[256];
	LocalizeEntry entry;
} Alias;

static Alias aliases[] = {
	{"MW2COOP_READY", "MW2COOP_READY_SET", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_START", "MW2COOP_START_GO", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_JOIN", "MW2COOP_JOIN_IDLE", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_ACCESS", "MW2COOP_ACCESS_OPEN", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_FF", "MW2COOP_FF_ON", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_PW", "MW2COOP_PW_UNSET", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_NICK", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_VER_REJECT", "MW2COOP_VER_DIFFERS", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_SKILL1", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_SKILL2", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_EDIT_TITLE", "MW2COOP_EDIT_PASSWORD", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_EDIT_LABEL", "MW2COOP_LABEL_PASSWORD", 0, NULL, "", {NULL, NULL}},
	{"MW2COOP_CONTINUE", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_LOBBY_1", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_SAVE_1", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_PARTNER_Q", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_MEMBER_Q", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_NEWGAME_Q", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_SAVE_2", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_SAVE_3", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_SAVE_4", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_LOBBY_2", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_UPDATE_Q", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_UPDATE_WAIT_Q", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_UPDATE_DONE_Q", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_UPDATE_NOTE_Q", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_LOBBY_3", NULL, 2, NULL, "", {NULL, NULL}},
	{"MW2COOP_REJOIN_Q", NULL, 2, NULL, "", {NULL, NULL}},
};
#define ALIAS_COUNT (int)(sizeof(aliases) / sizeof(aliases[0]))

// One stock PC hint uses the wrong command for the keyboard: the snowmobile is driven with forward, not attack.
// Keep this behavioral correction here; wording and translations still come exclusively from .str files.
static const struct {
	const char *name, *from, *to;
} command_fixes[] = {
	{"SCRIPT_PLATFORM_SNOWMOBILE_DRIVE", "[{+attack}]", "[{+forward}]"},
};
#define COMMAND_FIXES (int)(sizeof(command_fixes) / sizeof(command_fixes[0]))
static struct {
	LocalizeEntry entry;
	const char *made_from;
	char text[512];
} command_fixed[COMMAND_FIXES];

static unsigned str_hash(const char *name)
{
	unsigned hash = 2166136261u; // FNV-1a
	for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
		hash ^= *p;
		hash *= 16777619u;
	}
	return hash & (STR_BUCKETS - 1);
}

static StrText *str_find(const char *name)
{
	if (!name)
		return NULL;
	for (StrText *t = str_buckets[str_hash(name)]; t; t = t->next)
		if (strcmp(t->name, name) == 0)
			return t;
	return NULL;
}

static StrText *str_add(const char *name)
{
	StrText *t = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*t));
	if (!t)
		return NULL;
	size_t n = strlen(name) + 1;
	t->name = HeapAlloc(GetProcessHeap(), 0, n);
	if (!t->name) {
		HeapFree(GetProcessHeap(), 0, t);
		return NULL;
	}
	memcpy(t->name, name, n);
	t->entry.name = t->name;
	unsigned bucket = str_hash(name);
	t->next = str_buckets[bucket];
	str_buckets[bucket] = t;
	InterlockedIncrement(&str_text_count);
	return t;
}

// Convert one UTF-8 .str value to the code page used by the game's LocalizeEntry assets.
static char *utf8_to_game(const char *text)
{
	WCHAR *wide;
	char *out;
	int wn, bytes;
	if (!text)
		return NULL;
	wn = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
	if (wn <= 0 || !(wide = HeapAlloc(GetProcessHeap(), 0, (size_t)wn * sizeof(*wide))))
		return NULL;
	MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, wn);
	bytes = WideCharToMultiByte(1251, 0, wide, -1, NULL, 0, NULL, NULL);
	if (bytes <= 0 || !(out = HeapAlloc(GetProcessHeap(), 0, (size_t)bytes))) {
		HeapFree(GetProcessHeap(), 0, wide);
		return NULL;
	}
	WideCharToMultiByte(1251, 0, wide, -1, out, bytes, NULL, NULL);
	HeapFree(GetProcessHeap(), 0, wide);
	return out;
}

static void str_set_language(StrText *t, int russian_language, char *utf8)
{
	char *game = utf8_to_game(utf8);
	if (!game) {
		log_printf("localize: could not convert %s %s text to Windows-1251", t->name, russian_language ? "Russian" : "English");
		return;
	}
	if (russian_language) {
		t->ru_utf8 = utf8;
		t->ru_game = game;
	} else {
		t->en_utf8 = utf8;
		t->en_game = game;
	}
}

static const char *str_game_value(const StrText *t, int is_russian, int fallback_other)
{
	if (!t)
		return NULL;
	if (is_russian) {
		if (t->ru_game)
			return t->ru_game;
		return fallback_other ? t->en_game : NULL;
	}
	if (t->en_game)
		return t->en_game;
	return fallback_other ? t->ru_game : NULL;
}

// Console code consumes UTF-8 rather than the game's Windows-1251 LocalizeEntry values.
static const char *str_utf8_value(const char *name, int is_russian)
{
	StrText *t = str_find(name);
	if (!t)
		return NULL;
	if (is_russian)
		return t->ru_utf8 ? t->ru_utf8 : t->en_utf8;
	return t->en_utf8 ? t->en_utf8 : t->ru_utf8;
}

static LocalizeEntry *command_fix(int i, LocalizeEntry *stock)
{
	if (!stock || !stock->value)
		return stock;
	if (command_fixed[i].made_from != stock->value) {
		const char *at = strstr(stock->value, command_fixes[i].from);
		const size_t len = strlen(stock->value), from = strlen(command_fixes[i].from), to = strlen(command_fixes[i].to);
		if (!at || len - from + to >= sizeof(command_fixed[i].text))
			return stock;
		char *out = command_fixed[i].text;
		const size_t head = (size_t)(at - stock->value);
		memcpy(out, stock->value, head);
		memcpy(out + head, command_fixes[i].to, to);
		memcpy(out + head + to, at + from, len - head - from + 1);
		command_fixed[i].made_from = stock->value;
		log_printf("localize: %s names %s in place of %s (the console's command in the PC's text)", command_fixes[i].name, command_fixes[i].to, command_fixes[i].from);
	}
	command_fixed[i].entry.name = stock->name;
	command_fixed[i].entry.value = command_fixed[i].text;
	return &command_fixed[i].entry;
}

// Decode one quoted .str value. Text remains UTF-8 until it is converted for the game/console consumers.
static char *str_quoted(const char *p, const char *end)
{
	char *out;
	size_t cap = (size_t)(end - p) + 1, n = 0;
	while (p < end && (*p == ' ' || *p == '\t'))
		p++;
	if (p >= end || *p != '"')
		return NULL;
	p++;
	out = HeapAlloc(GetProcessHeap(), 0, cap);
	if (!out)
		return NULL;
	while (p < end && *p != '"') {
		if (*p == '\\' && p + 1 < end) {
			p++;
			out[n++] = *p == 'n' ? '\n' : *p;
		} else
			out[n++] = *p;
		p++;
	}
	if (p >= end) {
		HeapFree(GetProcessHeap(), 0, out);
		return NULL;
	}
	out[n] = 0; // empty strings are valid .str values
	return out;
}

// Any REFERENCE is accepted. Unknown names are not rejected or required to be listed in C first.
static int str_apply(const char *name, char *en, char *ru)
{
	StrText *t = str_find(name);
	if (!t)
		t = str_add(name);
	if (!t)
		return 0;
	if (en)
		str_set_language(t, 0, en);
	if (ru)
		str_set_language(t, 1, ru);
	return 1;
}

static int str_load_file(const char *path)
{
	HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return 0;
	DWORD size = GetFileSize(h, NULL), got = 0;
	char *buf = size && size < (1u << 20) ? HeapAlloc(GetProcessHeap(), 0, size + 1) : NULL;
	if (!buf || !ReadFile(h, buf, size, &got, NULL)) {
		if (buf)
			HeapFree(GetProcessHeap(), 0, buf);
		CloseHandle(h);
		return 0;
	}
	CloseHandle(h);
	buf[got] = 0;
	char name[128] = "";
	char *en = NULL, *ru = NULL;
	int texts = 0, registered = 0;
	const char *p = buf, *stop = buf + got;
	if (got >= 3 && (unsigned char)p[0] == 0xef && (unsigned char)p[1] == 0xbb && (unsigned char)p[2] == 0xbf)
		p += 3;
	while (p < stop) {
		const char *eol = p;
		while (eol < stop && *eol != '\n')
			eol++;
		const char *e = eol;
		while (e > p && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
			e--;
		const char *q = p;
		while (q < e && (*q == ' ' || *q == '\t'))
			q++;
		if (q < e && !(q[0] == '/' && q + 1 < e && q[1] == '/')) {
			const char *w = q;
			while (w < e && *w != ' ' && *w != '\t')
				w++;
			size_t wl = (size_t)(w - q);
			if (wl == 9 && !strncmp(q, "REFERENCE", 9)) {
				if (name[0])
					registered += str_apply(name, en, ru);
				name[0] = 0;
				en = ru = NULL;
				while (w < e && (*w == ' ' || *w == '\t'))
					w++;
				if (w < e && *w == '"')
					w++;
				size_t n = 0;
				while (w < e && *w != '"' && n < sizeof(name) - 1)
					name[n++] = *w++;
				name[n] = 0;
				if (name[0])
					texts++;
			} else if (name[0] && wl == 12 && !strncmp(q, "LANG_ENGLISH", 12)) {
				en = str_quoted(w, e);
			} else if (name[0] && wl == 12 && !strncmp(q, "LANG_RUSSIAN", 12)) {
				if (e - w >= 5 && !strncmp(e - 5, "#same", 5))
					ru = en;
				else
					ru = str_quoted(w, e);
			}
		}
		p = eol + 1;
	}
	if (name[0])
		registered += str_apply(name, en, ru);
	HeapFree(GetProcessHeap(), 0, buf);
	if (registered != texts)
		log_printf("localize: %s: %d references read, %d registered", strrchr(path, '\\') ? strrchr(path, '\\') + 1 : path, texts, registered);
	return registered;
}

static int filename_compare(const void *a, const void *b)
{
	return _stricmp((const char *)a, (const char *)b);
}

static void load_str_files(void)
{
	char dir[MAX_PATH], pattern[MAX_PATH], path[MAX_PATH];
	char files[64][MAX_PATH];
	int count = 0;
	DWORD length = GetModuleFileNameA(NULL, dir, sizeof(dir));
	char *slash = length && length < sizeof(dir) ? strrchr(dir, '\\') : NULL;
	if (!slash)
		return;
	slash[1] = 0;
	snprintf(pattern, sizeof(pattern), "%smw2coop\\localizedstrings\\*.str", dir);
	WIN32_FIND_DATAA fd;
	HANDLE find = FindFirstFileA(pattern, &fd);
	if (find == INVALID_HANDLE_VALUE) {
		log_printf("localize: no .str files found in mw2coop\\localizedstrings");
		return;
	}
	do {
		if (count < (int)(sizeof(files) / sizeof(files[0])))
			lstrcpynA(files[count++], fd.cFileName, MAX_PATH);
		else
			log_printf("localize: too many .str files; ignoring %s", fd.cFileName);
	} while (FindNextFileA(find, &fd));
	FindClose(find);
	qsort(files, count, sizeof(files[0]), filename_compare); // deterministic override order
	for (int i = 0; i < count; i++) {
		snprintf(path, sizeof(path), "%smw2coop\\localizedstrings\\%s", dir, files[i]);
		int texts = str_load_file(path);
		log_printf("localize: %s: %d references loaded (%ld total)", files[i], texts, (long)str_text_count);
	}
}

static int probe_game_language(int retry_negative)
{
	LONG state = __atomic_load_n(&russian, __ATOMIC_ACQUIRE);
	if (state == 1 || (state == 0 && !retry_negative))
		return state;
	DWORD now = GetTickCount();
	LONG last = __atomic_load_n(&russian_probe_tick, __ATOMIC_RELAXED);
	if ((DWORD)(now - (DWORD)last) < 1000)
		return state > 0;
	if (InterlockedCompareExchange(&russian_probe_tick, (LONG)now, last) != last)
		return state > 0;
	dvar_t *language = game_find_dvar("loc_language");
	if (!language || (language->type != DVAR_TYPE_INT && language->type != DVAR_TYPE_ENUM))
		return state > 0;
	int value = language->current.integer;
	int detected = value == 6;
	LONG previous = InterlockedExchange(&russian, detected);
	if (previous != detected)
		log_printf("localize: game language %s (loc_language=%d)%s", detected ? "Russian" : "not Russian", value,
			   detected ? "" : "; will recheck while assets load");
	return detected;
}

static int game_is_russian(void)
{
	return probe_game_language(0);
}

int localize_is_russian(void)
{
	return game_is_russian();
}

int localize_retry_language(void)
{
	return probe_game_language(1);
}

static Alias *alias_find(const char *name)
{
	for (int i = 0; name && i < ALIAS_COUNT; i++)
		if (strcmp(name, aliases[i].name) == 0)
			return &aliases[i];
	return NULL;
}

static LocalizeEntry *alias_entry(Alias *a)
{
	LONG mode = InterlockedCompareExchange(&a->mode, 0, 0);
	const char *value = NULL;
	if (mode == 2)
		value = a->text;
	else {
		const StrText *selected = mode == 1 ? a->selected : str_find(a->first);
		value = str_game_value(selected, game_is_russian(), 1);
		if (!value)
			value = "";
	}
	a->entry.name = a->name;
	a->entry.value = value;
	return &a->entry;
}

static void *find_header(int type, const char *name)
{
	if (type == ASSET_TYPE_LOCALIZE_ENTRY && name) {
		localize_retry_language();
		Alias *alias = alias_find(name);
		if (alias)
			return alias_entry(alias);

		StrText *text = str_find(name);
		if (text) {
			const int own = strncmp(name, "MW2COOP_", 8) == 0;
			const char *value = str_game_value(text, game_is_russian(), own);
			if (value) {
				text->entry.value = value;
				return &text->entry;
			}
			// A stock reference with no translation for the active language falls through to the game's original entry.
		}

		// QA: MW2COOP_LOCWATCH=<text> logs stock references whose current value contains <text>.
		static int watch = -1;
		static char watch_text[64], watched[16][64];
		if (watch < 0)
			watch = GetEnvironmentVariableA("MW2COOP_LOCWATCH", watch_text, sizeof(watch_text)) > 0;
		if (watch) {
			LocalizeEntry *e = original(type, name);
			if (e && e->value && strstr(e->value, watch_text)) {
				int seen = 0, free_slot = -1;
				for (int k = 0; k < 16 && !seen; k++) {
					seen = !strcmp(watched[k], name);
					if (!watched[k][0] && free_slot < 0)
						free_slot = k;
				}
				if (!seen && free_slot >= 0) {
					lstrcpynA(watched[free_slot], name, sizeof(watched[free_slot]));
					log_printf("localize: watch: %s = %s", name, e->value);
				}
			}
		}
		for (int i = 0; i < COMMAND_FIXES; i++)
			if (!strcmp(name, command_fixes[i].name))
				return command_fix(i, original(type, name));
	}
#ifndef _WIN64
	if (game_is_iw4x() && type == 0x24) { // IW4x reads our script override as a rawfile
		void *raw = scripts_raw_override(name);
		if (raw)
			return raw;
	}
#endif
	if (type == 4 && name && name[0] == 'm') {
		void *clone = transplant_clone(name, original);
		if (clone)
			return clone;
	}
	static signed char dblog = -1; // QA: MW2COOP_DBLOG=1 logs the first 700 asset lookups
	static volatile LONG dbn;
	if (dblog < 0)
		dblog = getenv("MW2COOP_DBLOG") != NULL;
	const LONG dbk = dblog ? InterlockedIncrement(&dbn) : 0;
	if (dblog && dbk <= 700)
		log_printf("dblog: %ld > type %d '%s'", (long)dbk, type, name ? name : "?");
	if (dblog && dbk <= 3) {
		void *bt[24];
		const USHORT nb = CaptureStackBackTrace(0, 24, bt, NULL);
		char line[400] = "";
		int ln = 0;
		const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
		for (USHORT k = 0; k < nb && ln < (int)sizeof(line) - 20; k++)
			if ((uintptr_t)bt[k] > base && (uintptr_t)bt[k] < base + 0x4900000)
				ln += snprintf(line + ln, sizeof(line) - ln, " exe+%llx", (unsigned long long)((uintptr_t)bt[k] - base));
		log_printf("dblog: %ld stack:%s", (long)dbk, line);
	}
	void *found = original(type, name);
	if (dblog && dbk <= 700)
		log_printf("dblog: %ld < %p", (long)dbk, found);
	// A non-MW2COOP custom REFERENCE may not exist in the stock game. If so, fall back to
	// whichever .str language is present; if the stock entry exists, missing-language overrides leave it intact.
	if (!found && type == ASSET_TYPE_LOCALIZE_ENTRY && name) {
		StrText *text = str_find(name);
		const char *value = str_game_value(text, game_is_russian(), 1);
		if (value) {
			text->entry.value = value;
			return &text->entry;
		}
	}
	localize_retry_language();
	if (type == ASSET_TYPE_FONT)
		fonts_seen(found, name, original);
	else
		fonts_retry_later(original);
	return found;
}

// The named text from any loaded .str file, in the game's language and code page, or NULL.
const char *localize_mod_text(const char *name)
{
	localize_retry_language();
	return str_game_value(str_find(name), game_is_russian(), 1);
}

void localize_select(const char *alias_name, const char *name)
{
	Alias *a = alias_find(alias_name);
	StrText *selected = str_find(name);
	if (!a || !selected)
		return;
	a->selected = selected;
	InterlockedExchange(&a->mode, 1);
}

void localize_set_text(const char *alias_name, const char *text)
{
	Alias *a = alias_find(alias_name);
	if (!a)
		return;
	lstrcpynA(a->text, text ? text : "", sizeof(a->text));
	InterlockedExchange(&a->mode, 2);
}

// Temporarily replace one game's text. NULL restores its value from the game or .str file.
#define OVERRIDES 8
static struct {
	LocalizeEntry *entry;
	const char *orig;
	char text[256];
} overrides[OVERRIDES];

void localize_override(const char *name, const char *text)
{
	if (!original)
		return;
	LocalizeEntry *e = find_header(ASSET_TYPE_LOCALIZE_ENTRY, name);
	if (!e || !e->value || !e->name || strcmp(e->name, name) != 0)
		return;
	int slot = -1, free_slot = -1;
	for (int i = 0; i < OVERRIDES; i++) {
		if (overrides[i].entry == e)
			slot = i;
		else if (!overrides[i].entry && free_slot < 0)
			free_slot = i;
	}
	if (text) {
		if (slot < 0) {
			if (free_slot < 0)
				return;
			slot = free_slot;
			overrides[slot].entry = e;
			overrides[slot].orig = e->value;
		}
		lstrcpynA(overrides[slot].text, text, sizeof(overrides[slot].text));
		e->value = overrides[slot].text;
	} else if (slot >= 0) {
		e->value = overrides[slot].orig;
		overrides[slot].entry = NULL;
	}
}

const char *localize_text(const char *name)
{
	if (!name)
		return NULL;
	if (!original)
		return str_game_value(str_find(name), game_is_russian(), strncmp(name, "MW2COOP_", 8) == 0);
	LocalizeEntry *e = find_header(ASSET_TYPE_LOCALIZE_ENTRY, name);
	return e && e->value && e->name && strcmp(e->name, name) == 0 ? e->value : NULL;
}

#ifdef _WIN64
static const uint8_t expected[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
#else
static uint8_t expected[] = {0x51, 0x53, 0x8b, 0x1d, 0x6c, 0x11, 0x69, 0x00};
#endif

void localize_install(void)
{
	// Load first: .str files are the only source for both game and C-side localized text.
	load_str_files();
	ctexts_set_lookup(str_utf8_value);
#ifndef _WIN64
	{
		uint32_t at = XV(0x69116c);
		memcpy(expected + 4, &at, 4);
	}
#endif
	uint8_t *target = (uint8_t *)GetModuleHandleA(NULL) + RVA_DB_FIND_HEADER;
	if (memcmp(target, expected, sizeof(expected)) != 0) {
		log_printf("localize: unexpected bytes at DB_FindXAssetHeader, game asset hook not installed");
		return;
	}
	if (!hook_function(target, expected, sizeof(expected), find_header, (void **)&original))
		return;
	log_printf("localize: DB_FindXAssetHeader hooked for arbitrary .str REFERENCEs and MW2COOP aliases");
}
