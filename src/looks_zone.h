#pragma once
#include <stddef.h>
#include <stdint.h>

// The looks add-on's own zones (looks_zone.c): written once from a source zone in memory, loaded from mw2coop\looks\cache.
#define LOOKS_ZONE_PREFIX "looks_"

// A GfxImage: its size, and where its name is.
#ifdef _WIN64
#define IMAGE_SIZE 0x28
#define IMAGE_NAME 0x20
#else
#define IMAGE_SIZE 0x20
#define IMAGE_NAME 0x1c
#endif

void looks_zone_install(void);                            // the zone folder for looks_* zones, and the images' loadDefs kept while source zones load
void looks_zone_capture(int on);                          // keep the loadDefs (while the source zones load)
void looks_zone_capture_reset(void);                      // forget the kept loadDefs
void looks_zone_textures(int on);                         // 0: the images of the zones loading now get no texture (a source zone nothing is drawn from; 32-bit)
const uint8_t *looks_zone_loaddef(const char *image_name, const uint8_t **image); // an image's 16-byte loadDef and IMAGE_SIZE-byte struct as its zone had them, or NULL

// The stream writer: the eight blocks' positions follow the game's loader (TEMP is given back at each POP from it).
typedef struct {
	uint8_t *buf;
	size_t len, cap;
	uint64_t pos[8], top[8];
	int block, depth, bad;
	struct {
		int block;
		uint64_t temp;
	} stack[32];
} zw_t;
void zw_init(zw_t *z);
void zw_free(zw_t *z);
void zw_bytes(zw_t *z, const void *p, size_t n); // p NULL: zeros
void zw_ptr(zw_t *z, int follows); // a pointer in the stream: -1 (its data follows) or 0
void zw_align(zw_t *z, unsigned a);
void zw_push(zw_t *z, int block);
void zw_pop(zw_t *z);
void zw_string(zw_t *z, const char *s);
long long zw_save(zw_t *z, const char *path); // the file size, or 0

// The build of one zone (looks_zone.c, the asset writers in looks_assets.c).
typedef struct build build_t;
const char *looks_sl_string(unsigned idx);           // a script string's text (NULL for 0)
void bd_dep(build_t *b, int type, const uint8_t *h); // add an asset (after what it needs), once
int bd_has(build_t *b, int type, const uint8_t *h);
uint16_t bd_str(build_t *b, unsigned idx);           // a game-wide script string as an index in the zone's list
zw_t *bd_z(build_t *b);
void bd_fail(build_t *b, const char *what);
long long looks_zone_build(int type, const char *name, const char *prefix, char *msg, size_t msgn);
int looks_zone_same(const char *prefix_a, const char *prefix_b, const char *name, char *msg, size_t msgn);

// looks_assets.c
const char *looks_asset_name(int type, const uint8_t *h);
int looks_asset_known(int type);
void looks_asset_deps(build_t *b, int type, const uint8_t *h);
void looks_asset_write(build_t *b, int type, const uint8_t *h);
void looks_asset_stub(build_t *b, int type, const uint8_t *h);

// looks.c
const uint8_t *looks_find_header(int type, const char *name); // a loaded asset's header, or NULL
