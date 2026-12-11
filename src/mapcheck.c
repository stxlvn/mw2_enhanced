// Network co-op: are the two PCs' files of this mission the same?
//
// A player's report (2026-12-10, v1.7.5, iw4x-sp): S.S.D.D. went out of sync in the first frame, every time, on a good connection. The host's log had script errors at
// each load of the level: two gates of the Pit's course (the map entities gate_cqb_exit and gate_cqb_enter_main) were not in that PC's trainer.ff, the partner's
// had them. The lockstep's state hash takes each player's, vehicle's and actor's entity number (netwatch.c), and one entity fewer moves the numbers of all that
// come after it: the hashes part in the first frame, and the two worlds differ in fact. The mod's own files are compared at the join (modver.c), the game's were not:
// the mod loaded the common checkpoint over and over and told the players to restart the level, and neither can help.
//
// What is compared, for the map the game has loaded:
//  - its entity list, the text the game spawns the level's objects from (the MapEnts behind the collision map's asset): an FNV-1a hash, the objects, the bytes. The
//    64-bit and the 32-bit game's files hold the same text (trainer: 834 objects, 157123 bytes in both);
//  - the mission's own scripts (maps\<map>.gsc, <map>_code, _anim ...) as the game's files hold them, before the mod's patches.
// A whole zone file is not compared: each language has its own, and they differ in size with the same world in them.
//
// Both PCs send theirs while a level runs (netwatch_poll, "mw2coop_nw map"). A difference alone only goes to the log, with a list of the map's objects by name, so
// that two logs side by side name what one PC lacks. The players hear of it when the games also went apart (netwatch.c).
//
// QA: MW2COOP_QA_DROPENT=<targetname>[+<targetname>...][@<part of a folder's name>] takes the entities with that name out of the list before the game spawns them, in the copies
// whose folder has that part: the reported case. MW2COOP_QA_DROPQUIET=1: after the list has been compared (games that differ from the start, the files alike).
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "mapcheck.h"

typedef struct {
	char map[64];	    // "trainer"
	uint32_t ents;	    // the entity list's hash
	int count, bytes;   // its objects and its size
	uint32_t scripts;   // the mission's own scripts: the sum of their hashes
	int nscripts;	    // how many of them
} files_t;

static SRWLOCK lock = SRWLOCK_INIT;
static files_t own, partner; // (map "": none yet)
static char *own_text;	     // a copy of the entity list, for the log's list of objects
static int told = -1;	     // the difference() the log has been told of for these two maps (-1: none)
static int listed;	     // the log has this map's list of objects
static struct {
	char name[96];
	uint32_t hash;
} scripts[512];
static int nscripts;

static uint32_t fnv(uint32_t h, const char *p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		h = (h ^ (uint8_t)p[i]) * 16777619u;
	return h;
}
#define FNV_START 2166136261u

static int readable(const void *p, size_t n)
{
	MEMORY_BASIC_INFORMATION m;
	const uint8_t *at = p, *end = at + n;
	if (!p || end < at)
		return 0;
	while (at < end) {
		if (!VirtualQuery(at, &m, sizeof(m)) || m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
			return 0;
		at = (const uint8_t *)m.BaseAddress + m.RegionSize;
	}
	return 1;
}

// "maps/trainer.d3dbsp" -> "trainer"
static void map_of(const char *name, char *out, size_t size)
{
	const char *b = name;
	for (const char *p = name; *p; p++)
		if (*p == '/' || *p == '\\')
			b = p + 1;
	size_t n = 0;
	while (b[n] && b[n] != '.' && n + 1 < size)
		out[n] = (char)(b[n] >= 'A' && b[n] <= 'Z' ? b[n] + 32 : b[n]), n++;
	out[n] = 0;
}

// The collision map's MapEnts {name, entity string, its length}: its place in the collision map differs between the builds, so it is found by what it holds
static char *entity_string(const char *name, const void *clipmap, int *len)
{
	for (size_t at = 0; at + sizeof(void *) <= 0x200; at += sizeof(void *)) {
		const uint8_t *field = (const uint8_t *)clipmap + at;
		if (!readable(field, sizeof(void *)))
			break;
		const uint8_t *ents = *(const uint8_t *const *)field;
		if (((uintptr_t)ents & (sizeof(void *) - 1)) || !readable(ents, 2 * sizeof(void *) + 4))
			continue;
		const char *n = *(const char *const *)ents;
		char *text = *(char *const *)(ents + sizeof(void *));
		const int size = *(const int *)(ents + 2 * sizeof(void *));
		const size_t want = strlen(name) + 1;
		if (size < 32 || size > 0x400000 || !readable(n, want) || memcmp(n, name, want) != 0 || !readable(text, (size_t)size))
			continue;
		const size_t k = strnlen(text, (size_t)size);
		if (k < 32 || text[0] != '{')
			continue;
		*len = (int)k;
		return text;
	}
	return NULL;
}

// One object's block: from *at on; *end is past its '}'. 0: no more
static int next_block(const char *text, const char *from, const char **start, const char **end)
{
	const char *s = strchr(from, '{');
	const char *e = s ? strchr(s, '}') : NULL; // (no value of a map's has a brace)
	(void)text;
	if (!e)
		return 0;
	*start = s, *end = e + 1;
	return 1;
}

static void value_of(const char *start, const char *end, const char *key, char *out, size_t size)
{
	char quoted[40];
	const int k = snprintf(quoted, sizeof(quoted), "\"%s\" \"", key);
	out[0] = 0;
	for (const char *p = start; p + k < end; p++) {
		if (*p != '"' || memcmp(p, quoted, (size_t)k) != 0)
			continue;
		size_t n = 0;
		for (p += k; p < end && *p != '"' && n + 1 < size; p++)
			out[n++] = *p;
		out[n] = 0;
		return;
	}
}

static void qa_drop(char *text)
{
	char name[128], v[128], dir[MAX_PATH] = "";
	const DWORD w = GetEnvironmentVariableA("MW2COOP_QA_DROPENT", name, sizeof(name));
	if (!w || w >= sizeof(name))
		return;
	char *where = strchr(name, '@');
	if (where) {
		*where++ = 0;
		GetModuleFileNameA(NULL, dir, sizeof(dir));
		if (!strstr(dir, where))
			return;
	}
	int dropped = 0;
	const char *s, *e;
	for (const char *at = text; next_block(text, at, &s, &e); at = e) {
		value_of(s, e, "targetname", v, sizeof(v));
		int named = 0;
		for (const char *p = name; v[0] && *p && !named; p += strcspn(p, "+"), p += *p == '+')
			named = strcspn(p, "+") == strlen(v) && !strncmp(p, v, strlen(v));
		if (!named)
			continue;
		memset((char *)s, ' ', (size_t)(e - s));
		dropped++;
	}
	log_printf("mapcheck: QA: %d objects named %s taken out of this PC's map", dropped, name);
}

void mapcheck_clipmap(const char *name, const void *clipmap)
{
	const size_t n = name ? strlen(name) : 0;
	if (n < 8 || n > 80 || !clipmap || _stricmp(name + n - 7, ".d3dbsp") != 0)
		return;
	int len = 0;
	char *text = entity_string(name, clipmap, &len);
	if (!text) {
		static int said;
		if (said++ < 3)
			log_printf("mapcheck: %s: its list of objects was not found: the two PCs' files of it are not compared", name);
		return;
	}
	const int quiet = GetEnvironmentVariableA("MW2COOP_QA_DROPQUIET", NULL, 0) != 0;
	if (!quiet)
		qa_drop(text);
	files_t f;
	memset(&f, 0, sizeof(f));
	map_of(name, f.map, sizeof(f.map));
	f.ents = fnv(FNV_START, text, (size_t)len);
	f.bytes = len;
	const char *s, *e;
	for (const char *at = text; next_block(text, at, &s, &e); at = e)
		f.count++;
	char *copy = malloc((size_t)len + 1), *old = NULL;
	if (copy) {
		memcpy(copy, text, (size_t)len);
		copy[len] = 0;
	}
	if (quiet)
		qa_drop(text);
	AcquireSRWLockExclusive(&lock);
	const int changed = strcmp(own.map, f.map) != 0 || own.ents != f.ents;
	own = f;
	old = own_text, own_text = copy;
	if (changed)
		told = -1, listed = 0;
	ReleaseSRWLockExclusive(&lock);
	free(old);
	if (changed)
		log_printf("mapcheck: %s: %d objects, %d bytes, hash %08x", f.map, f.count, f.bytes, (unsigned)f.ents);
}

void mapcheck_zone_script(const char *name, const char *text, int len)
{
	if (!name || !text || len <= 0 || strlen(name) >= sizeof(scripts[0].name))
		return;
	uint32_t h = FNV_START;
	for (int i = 0; i < len && text[i]; i++)
		if (text[i] != '\r')
			h = (h ^ (uint8_t)text[i]) * 16777619u;
	AcquireSRWLockExclusive(&lock);
	int i = 0;
	while (i < nscripts && strcmp(scripts[i].name, name) != 0)
		i++;
	if (i < (int)(sizeof(scripts) / sizeof(scripts[0]))) {
		if (i == nscripts) {
			lstrcpynA(scripts[i].name, name, sizeof(scripts[i].name));
			nscripts++;
		}
		scripts[i].hash = h;
	}
	ReleaseSRWLockExclusive(&lock);
}

// The mission's own scripts by their exact names (a name that only begins alike may be another mission's: favela, favela_escape). With the lock held.
static void sum_scripts(files_t *f)
{
	static const char *const tail[] = {"", "_code", "_anim", "_fx", "_precache", "_aud", "_util", "_lighting", "_amb", "_dialogue", "_vo"};
	f->scripts = 0, f->nscripts = 0;
	for (size_t t = 0; t < sizeof(tail) / sizeof(tail[0]); t++) {
		char want[96];
		snprintf(want, sizeof(want), "maps/%s%s.gsc", f->map, tail[t]);
		for (int i = 0; i < nscripts; i++) {
			if (_stricmp(scripts[i].name, want) != 0)
				continue;
			f->scripts += scripts[i].hash, f->nscripts++;
			break;
		}
	}
}

// With the lock held: -1 not known, 0 the same, 1 the map's objects differ, 2 the mission's scripts differ, 3 both
static int difference(void)
{
	if (!own.map[0] || strcmp(own.map, partner.map) != 0)
		return -1;
	sum_scripts(&own);
	const int ents = own.ents != partner.ents || own.count != partner.count || own.bytes != partner.bytes;
	const int scr = own.nscripts > 0 && own.nscripts == partner.nscripts && own.scripts != partner.scripts; // (another number of them: not loaded yet)
	return ents + 2 * scr;
}

int mapcheck_differs(void)
{
	AcquireSRWLockExclusive(&lock);
	const int d = difference();
	ReleaseSRWLockExclusive(&lock);
	return d < 0 ? -1 : d > 0;
}

int mapcheck_packet(char *out, int size)
{
	AcquireSRWLockExclusive(&lock);
	int n = 0;
	if (own.map[0]) {
		sum_scripts(&own);
		n = snprintf(out, (size_t)size, "mw2coop_nw map %s %08x %d %d %08x %d", own.map, (unsigned)own.ents, own.count, own.bytes, (unsigned)own.scripts, own.nscripts);
	}
	ReleaseSRWLockExclusive(&lock);
	return n > 0 && n < size ? n : 0;
}

// The map's objects in the log, "class name *how many", in the order of their names: the two PCs' logs side by side name what one of them lacks
static int by_text(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}
static void log_objects(const char *map, const char *text)
{
	char **item = NULL;
	int n = 0, cap = 0;
	const char *s, *e;
	for (const char *at = text; next_block(text, at, &s, &e); at = e) {
		char cls[64], name[64], line[140];
		value_of(s, e, "classname", cls, sizeof(cls));
		value_of(s, e, "targetname", name, sizeof(name));
		if (!strncmp(name, "pf", 2) && strstr(name, "_auto")) // (the map compiler's own names)
			lstrcpynA(name, "auto", sizeof(name));
		snprintf(line, sizeof(line), "%s %s", cls, name[0] ? name : "-");
		if (n == cap) {
			char **more = realloc(item, (size_t)(cap = cap ? cap * 2 : 256) * sizeof(*item));
			if (!more)
				break;
			item = more;
		}
		if (!(item[n] = _strdup(line)))
			break;
		n++;
	}
	if (n)
		qsort(item, (size_t)n, sizeof(*item), by_text);
	char out[900] = "";
	int lines = 0;
	for (int i = 0; i < n;) {
		int k = i;
		while (k < n && !strcmp(item[k], item[i]))
			k++;
		char one[160];
		snprintf(one, sizeof(one), "%s%s *%d", out[0] ? ", " : "", item[i], k - i);
		if (strlen(out) + strlen(one) + 1 > sizeof(out)) {
			log_printf("mapcheck: %s objects %d: %s", map, ++lines, out);
			out[0] = 0;
			snprintf(one, sizeof(one), "%s *%d", item[i], k - i);
		}
		strcat(out, one);
		i = k;
	}
	if (out[0])
		log_printf("mapcheck: %s objects %d: %s", map, ++lines, out);
	for (int i = 0; i < n; i++)
		free(item[i]);
	free(item);
}

void mapcheck_on_packet(const char *args)
{
	files_t f;
	unsigned ents = 0, scr = 0;
	memset(&f, 0, sizeof(f));
	if (sscanf(args, "%63s %x %d %d %x %d", f.map, &ents, &f.count, &f.bytes, &scr, &f.nscripts) != 6)
		return;
	f.ents = ents, f.scripts = scr;
	char *text = NULL;
	AcquireSRWLockExclusive(&lock);
	if (strcmp(partner.map, f.map) != 0 || partner.ents != f.ents)
		told = -1;
	partner = f;
	const int d = difference(), news = d >= 0 && d != told && (d > 0 || own.nscripts == f.nscripts); // (the same: said once both know the scripts too)
	if (news)
		told = d;
	const files_t mine = own;
	if (news && (d & 1) && own_text && !listed) {
		listed = 1;
		text = _strdup(own_text);
	}
	ReleaseSRWLockExclusive(&lock);
	if (news && !d)
		log_printf("mapcheck: %s: the partner's files of this mission are the same (%d objects, %d scripts)", mine.map, mine.count, mine.nscripts);
	else if (news) {
		log_printf("mapcheck: %s: the two PCs' files of this mission DIFFER (%s): here %d objects, %d bytes, hash %08x, scripts %08x (%d); the partner's %d objects, %d bytes, hash %08x, scripts %08x (%d)",
			   mine.map, d == 1 ? "the map's objects" : d == 2 ? "the mission's scripts" : "the map's objects and the mission's scripts", mine.count, mine.bytes, (unsigned)mine.ents,
			   (unsigned)mine.scripts, mine.nscripts, f.count, f.bytes, (unsigned)f.ents, (unsigned)f.scripts, f.nscripts);
		if (text)
			log_objects(mine.map, text);
	}
	free(text);
}
