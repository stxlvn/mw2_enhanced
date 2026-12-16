// The asset writers of the looks add-on's own zones (looks_zone.c): each writes an asset from memory as the 64-bit game's Load_* functions read it, block by
// block (the layouts were read from the loaders of the retail 64-bit iw4sp.exe, 2026-12-15; the rva of each loader is given). An asset the zone has already
// written is referred to by a stub: its struct with only the name ",<name>" (DB_AddXAsset looks such a name up instead of adding it, rva 0xf0570).
// Fields the game fills at load (Direct3D objects, the techset's remap) are written as zero.
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "looks_zone.h"

#ifdef _WIN64
enum { B_TEMP = 0, B_VIRTUAL = 3, B_VERTEX = 6, B_INDEX = 7 };
#define FOLLOWS ((uint64_t)-1)

static uint64_t u64(const uint8_t *p, size_t off)
{
	uint64_t v;
	memcpy(&v, p + off, 8);
	return v;
}
static const uint8_t *ptr(const uint8_t *p, size_t off)
{
	return (const uint8_t *)(uintptr_t)u64(p, off);
}
static void set64(uint8_t *p, size_t off, uint64_t v)
{
	memcpy(p + off, &v, 8);
}
// A pointer field of a struct copy: -1 when the data follows, 0 when there is none.
static void follows(uint8_t *s, size_t off)
{
	set64(s, off, u64(s, off) ? FOLLOWS : 0);
}

// ---- per type: the struct size Load_<T> reads, where the name is (an XString, or a C string for the image), the name itself.
static const struct {
	int size;
	int name_at;
} kind[43] = {
	[5] = {0x78, 0},  // material, Load_Material rva 0xe0910 (name: MaterialInfo +0)
	[6] = {0x20, 0},  // pixelshader rva 0xe0ed0
	[7] = {0x20, 0},  // vertexshader rva 0xe1500
	[8] = {0xb0, 0},  // vertexdecl rva 0xe1380
	[9] = {0x198, 0}, // techset rva 0xe11a0
	[10] = {0x28, 0x20}, // image rva 0xde1c0 (name +0x20, read before the loadDef at +0)
	[0] = {0x38, 0},     // physpreset rva 0xe1fa0
	[3] = {0x30, 0},     // xmodelsurfs rva 0xe72e0 (written inside its model only)
	[4] = {0x198, 0},    // xmodel rva 0xe6c80
};

const char *looks_asset_name(int type, const uint8_t *h)
{
	if (type < 0 || type >= 43 || !kind[type].size || !h)
		return NULL;
	return (const char *)ptr(h, (size_t)kind[type].name_at);
}

int looks_asset_known(int type)
{
	return type >= 0 && type < 43 && kind[type].size;
}

// A reference to an asset written earlier in the zone, where a pointer to it is (Load_<T>Ptr: the pointer field is -1 in the parent; PUSH TEMP, ALLOC 4,
// the struct, its name in VIRTUAL; every other pointer 0, so nothing else is read; DB_AddXAsset resolves ",<name>").
static void stub(build_t *b, int type, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	const char *name = looks_asset_name(type, h);
	if (!name) {
		bd_fail(b, "an asset without a name or of an unknown type");
		return;
	}
	uint8_t s[0x198] = {0};
	set64(s, (size_t)kind[type].name_at, FOLLOWS);
	zw_push(z, B_TEMP);
	zw_align(z, 4);
	zw_bytes(z, s, (size_t)kind[type].size);
	zw_push(z, B_VIRTUAL);
	zw_align(z, 1);
	zw_bytes(z, ",", 1);
	zw_bytes(z, name, strlen(name) + 1);
	zw_pop(z);
	zw_pop(z);
}

// The start of an asset written in full: its struct copy `s` (pointer fields already -1 or 0) into TEMP, then VIRTUAL for what follows.
static void open_asset(zw_t *z, const uint8_t *s, size_t size)
{
	zw_push(z, B_TEMP);
	zw_align(z, 4);
	zw_bytes(z, s, size);
	zw_push(z, B_VIRTUAL);
}
static void close_asset(zw_t *z)
{
	zw_pop(z);
	zw_pop(z);
}
static void name_string(zw_t *z, const uint8_t *h, size_t at)
{
	const char *name = (const char *)ptr(h, at);
	if (name)
		zw_string(z, name);
}

// ---- image (type 10): Load_GfxImage rva 0xde1c0. The struct as its zone had it (kept while the source zone loaded), the name, then the loadDef in TEMP
// (rva 0xde790: ALLOC 4, 16 bytes, then resourceSize bytes of pixels: none for an image from an .iwd).
// An image the source zone only referred to (",$identitynormalmap": the always loaded zones have it) has no kept struct: the zone refers to it the same way.
static void deps_image(build_t *b, const uint8_t *h)
{
	const uint8_t *orig;
	const char *name = looks_asset_name(10, h);
	if (name && looks_zone_loaddef(name, &orig))
		bd_dep(b, 10, h);
}
static void write_image(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	const char *name = looks_asset_name(10, h);
	const uint8_t *orig = NULL;
	const uint8_t *def = name ? looks_zone_loaddef(name, &orig) : NULL;
	if (!def) {
		bd_fail(b, "an image whose load definition was not kept");
		return;
	}
	uint32_t pixels;
	memcpy(&pixels, def + 0xc, 4);
	if (pixels) {
		bd_fail(b, "an image with its pixels in the zone (a level's own)");
		return;
	}
	uint8_t s[0x28];
	memcpy(s, orig, 0x28);
	set64(s, 0, FOLLOWS);
	set64(s, 0x20, FOLLOWS);
	open_asset(z, s, 0x28);
	zw_string(z, name);
	zw_push(z, B_TEMP);
	zw_align(z, 4);
	zw_bytes(z, def, 16);
	zw_pop(z);
	close_asset(z);
}

// ---- pixel and vertex shaders (6, 7): Load_MaterialPixelShader rva 0xe0ed0, Load_MaterialVertexShader rva 0xe1500. name +0, the D3D shader +8 (made at
// load), program +0x10 (ALLOC 4, programSize u16 +0x18 times 4 bytes), loadForRenderer +0x1a.
static void write_shader(build_t *b, int type, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[0x20];
	memcpy(s, h, 0x20);
	follows(s, 0);
	set64(s, 8, 0);
	follows(s, 0x10);
	open_asset(z, s, 0x20);
	name_string(z, h, 0);
	const uint8_t *program = ptr(h, 0x10);
	uint16_t words;
	memcpy(&words, h + 0x18, 2);
	if (program) {
		zw_align(z, 4);
		zw_bytes(z, program, (size_t)words * 4);
	}
	close_asset(z);
	(void)type;
}

// ---- vertex declaration (8): Load_MaterialVertexDeclaration rva 0xe1380. name +0, streamCount +8, routing +0x10 (13 source/dest pairs, then 16 D3D
// declarations +0x30..0xaf made at load).
static void write_vertexdecl(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[0xb0];
	memcpy(s, h, 0xb0);
	follows(s, 0);
	memset(s + 0x30, 0, 0x80);
	open_asset(z, s, 0xb0);
	name_string(z, h, 0);
	close_asset(z);
}

// ---- techset (9): Load_MaterialTechniqueSet rva 0xe11a0. name +0, hasBeenUploaded +9 and remappedTechniqueSet +0x10 (set at registration), techniques[48]
// +0x18. A technique (rva 0xe10c0): ALLOC 4, {name, flags u16, passCount u16 +0xa} 0x10 bytes, its passes right after (0x28 each), each pass's
// declaration, vertex shader, pixel shader, then its arguments (ALLOC 4, 0x10 each, as many as the counts +0x18..+0x1a; a literal of type 1 or 7 then has
// its 16 bytes, ALLOC 4), and the technique's name last. A technique two slots share is written twice (the loader takes -1 for each).
static void deps_techset(build_t *b, const uint8_t *h)
{
	for (int i = 0; i < 48; i++) {
		const uint8_t *t = ptr(h, 0x18 + (size_t)i * 8);
		if (!t)
			continue;
		uint16_t passes;
		memcpy(&passes, t + 0xa, 2);
		for (int p = 0; p < passes; p++) {
			const uint8_t *pass = t + 0x10 + (size_t)p * 0x28;
			if (ptr(pass, 0))
				bd_dep(b, 8, ptr(pass, 0));
			if (ptr(pass, 8))
				bd_dep(b, 7, ptr(pass, 8));
			if (ptr(pass, 0x10))
				bd_dep(b, 6, ptr(pass, 0x10));
		}
	}
	bd_dep(b, 9, h);
}
static void write_techset(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[0x198];
	memcpy(s, h, 0x198);
	follows(s, 0);
	s[9] = 0;
	set64(s, 0x10, 0);
	for (int i = 0; i < 48; i++)
		follows(s, 0x18 + (size_t)i * 8);
	open_asset(z, s, 0x198);
	name_string(z, h, 0);
	for (int i = 0; i < 48; i++) {
		const uint8_t *t = ptr(h, 0x18 + (size_t)i * 8);
		if (!t)
			continue;
		uint16_t passes;
		memcpy(&passes, t + 0xa, 2);
		uint8_t head[0x10];
		memcpy(head, t, 0x10);
		follows(head, 0);
		zw_align(z, 4);
		zw_bytes(z, head, 0x10);
		for (int p = 0; p < passes; p++) {
			uint8_t pass[0x28];
			memcpy(pass, t + 0x10 + (size_t)p * 0x28, 0x28);
			follows(pass, 0);
			follows(pass, 8);
			follows(pass, 0x10);
			follows(pass, 0x20);
			zw_bytes(z, pass, 0x28);
		}
		for (int p = 0; p < passes; p++) {
			const uint8_t *pass = t + 0x10 + (size_t)p * 0x28;
			if (ptr(pass, 0))
				stub(b, 8, ptr(pass, 0));
			if (ptr(pass, 8))
				stub(b, 7, ptr(pass, 8));
			if (ptr(pass, 0x10))
				stub(b, 6, ptr(pass, 0x10));
			const uint8_t *args = ptr(pass, 0x20);
			const int n = pass[0x18] + pass[0x19] + pass[0x1a];
			if (!args)
				continue;
			zw_align(z, 4);
			for (int a = 0; a < n; a++) {
				uint8_t arg[0x10];
				memcpy(arg, args + (size_t)a * 0x10, 0x10);
				uint16_t type;
				memcpy(&type, arg, 2);
				if (type == 1 || type == 7)
					follows(arg, 8);
				zw_bytes(z, arg, 0x10);
			}
			for (int a = 0; a < n; a++) {
				const uint8_t *arg = args + (size_t)a * 0x10;
				uint16_t type;
				memcpy(&type, arg, 2);
				if ((type == 1 || type == 7) && ptr(arg, 8)) {
					zw_align(z, 4);
					zw_bytes(z, ptr(arg, 8), 16);
				}
			}
		}
		name_string(z, t, 0);
	}
	close_asset(z);
}

// ---- material (5): Load_Material rva 0xe0910. MaterialInfo (name +0) 0x20, stateBitsEntry[48], textureCount +0x50, constantCount +0x51, stateBitsCount
// +0x52, techniqueSet +0x58, textureTable +0x60 (ALLOC 4, 0x10 each: semantic +7, the image +8, or for semantic 11 a water_t: ALLOC 4, 0x60 bytes, three
// float arrays +8/+0x10/+0x18 of M*N (+0x20, +0x24) each ALLOC 4, its image +0x58), constantTable +0x68 (ALLOC 16, 0x20 each), stateBitsTable +0x70 (ALLOC
// 4, 8 each).
static void deps_material(build_t *b, const uint8_t *h)
{
	if (ptr(h, 0x58))
		deps_techset(b, ptr(h, 0x58));
	const uint8_t *tex = ptr(h, 0x60);
	for (int i = 0; tex && i < h[0x50]; i++) {
		const uint8_t *d = tex + (size_t)i * 0x10;
		const uint8_t *u = ptr(d, 8);
		if (!u)
			continue;
		if (d[7] == 11) {
			if (ptr(u, 0x58))
				deps_image(b, ptr(u, 0x58));
		} else
			deps_image(b, u);
	}
	bd_dep(b, 5, h);
}
static void write_material(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[0x78];
	memcpy(s, h, 0x78);
	follows(s, 0);
	follows(s, 0x58);
	follows(s, 0x60);
	follows(s, 0x68);
	follows(s, 0x70);
	open_asset(z, s, 0x78);
	name_string(z, h, 0);
	if (ptr(h, 0x58))
		stub(b, 9, ptr(h, 0x58));
	const uint8_t *tex = ptr(h, 0x60);
	if (tex) {
		zw_align(z, 4);
		for (int i = 0; i < h[0x50]; i++) {
			uint8_t d[0x10];
			memcpy(d, tex + (size_t)i * 0x10, 0x10);
			follows(d, 8);
			zw_bytes(z, d, 0x10);
		}
		for (int i = 0; i < h[0x50]; i++) {
			const uint8_t *d = tex + (size_t)i * 0x10;
			const uint8_t *u = ptr(d, 8);
			if (!u)
				continue;
			if (d[7] != 11) {
				stub(b, 10, u);
				continue;
			}
			uint8_t w[0x60];
			memcpy(w, u, 0x60);
			follows(w, 8);
			follows(w, 0x10);
			follows(w, 0x18);
			follows(w, 0x58);
			zw_align(z, 4);
			zw_bytes(z, w, 0x60);
			int32_t m, n;
			memcpy(&m, u + 0x20, 4);
			memcpy(&n, u + 0x24, 4);
			for (int a = 0; a < 3; a++)
				if (ptr(u, 8 + (size_t)a * 8)) {
					zw_align(z, 4);
					zw_bytes(z, ptr(u, 8 + (size_t)a * 8), (size_t)m * (size_t)n * 4);
				}
			if (ptr(u, 0x58))
				stub(b, 10, ptr(u, 0x58));
		}
	}
	if (ptr(h, 0x68)) {
		zw_align(z, 16);
		zw_bytes(z, ptr(h, 0x68), (size_t)h[0x51] * 0x20);
	}
	if (ptr(h, 0x70)) {
		zw_align(z, 4);
		zw_bytes(z, ptr(h, 0x70), (size_t)h[0x52] * 8);
	}
	close_asset(z);
}

// ---- physpreset (0): Load_PhysPreset rva 0xe1fa0. name +0, sndAliasPrefix +0x20, the rest numbers.
static void write_physpreset(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[0x38];
	memcpy(s, h, 0x38);
	follows(s, 0);
	follows(s, 0x20);
	open_asset(z, s, 0x38);
	name_string(z, h, 0);
	name_string(z, h, 0x20);
	close_asset(z);
}

// ---- a model's surfaces (XModelSurfs, 0x30: name +0, surfs +8, numsurfs u16 +0x10, partBits +0x14), written inside the model's lodInfo (rva 0xe72e0: the
// loader counts the surfaces with the lodInfo being loaded, so it is never a list entry of its own). A surface (0x58, rva 0xe75d0): triCount +4,
// vertCount +2, zoneHandle +6 (set at load), triIndices +0x10, vertInfo +0x18 (vertCount[4] s16, vertsBlend +0x20), verts0 +0x28, vertListCount +0x30,
// vertList +0x38, partBits +0x40; in the stream its blend weights (ALLOC 2), vertices (VERTEX, ALLOC 16, 0x20 each), rigid lists (ALLOC 4, 0x10 each, each
// with a collision tree: ALLOC 4, 0x38, nodes ALLOC 16 0x10 each, leafs ALLOC 2 2 each), triangles (INDEX, ALLOC 16, 6 each).
static void write_surfs(build_t *b, const uint8_t *ms, int count)
{
	zw_t *z = bd_z(b);
	uint8_t s[0x30];
	memcpy(s, ms, 0x30);
	follows(s, 0);
	follows(s, 8);
	open_asset(z, s, 0x30);
	name_string(z, ms, 0);
	const uint8_t *surf = ptr(ms, 8);
	if (surf) {
		zw_align(z, 4);
		for (int i = 0; i < count; i++) {
			uint8_t x[0x58];
			memcpy(x, surf + (size_t)i * 0x58, 0x58);
			x[6] = 0;		   // zoneHandle
			memset(x + 8, 0, 4); // baseTriIndex, baseVertIndex (0 in the game's zones)
			follows(x, 0x10);
			follows(x, 0x20);
			follows(x, 0x28);
			follows(x, 0x38);
			zw_bytes(z, x, 0x58);
		}
		for (int i = 0; i < count; i++) {
			const uint8_t *x = surf + (size_t)i * 0x58;
			int16_t vc[4];
			memcpy(vc, x + 0x18, 8);
			uint16_t verts, tris;
			memcpy(&verts, x + 2, 2);
			memcpy(&tris, x + 4, 2);
			if (ptr(x, 0x20)) {
				zw_align(z, 2);
				zw_bytes(z, ptr(x, 0x20), 2 * (size_t)(vc[0] + 3 * vc[1] + 5 * vc[2] + 7 * vc[3]));
			}
			if (ptr(x, 0x28)) {
				zw_push(z, B_VERTEX);
				zw_align(z, 16);
				zw_bytes(z, ptr(x, 0x28), (size_t)verts * 0x20);
				zw_pop(z);
			}
			int32_t lists;
			memcpy(&lists, x + 0x30, 4);
			const uint8_t *vl = ptr(x, 0x38);
			if (vl) {
				zw_align(z, 4);
				for (int l = 0; l < lists; l++) {
					uint8_t r[0x10];
					memcpy(r, vl + (size_t)l * 0x10, 0x10);
					follows(r, 8);
					zw_bytes(z, r, 0x10);
				}
				for (int l = 0; l < lists; l++) {
					const uint8_t *tree = ptr(vl + (size_t)l * 0x10, 8);
					if (!tree)
						continue;
					uint8_t t[0x38];
					memcpy(t, tree, 0x38);
					follows(t, 0x20);
					follows(t, 0x30);
					zw_align(z, 4);
					zw_bytes(z, t, 0x38);
					uint32_t nodes, leafs;
					memcpy(&nodes, tree + 0x18, 4);
					memcpy(&leafs, tree + 0x28, 4);
					if (ptr(tree, 0x20)) {
						zw_align(z, 16);
						zw_bytes(z, ptr(tree, 0x20), (size_t)nodes * 0x10);
					}
					if (ptr(tree, 0x30)) {
						zw_align(z, 2);
						zw_bytes(z, ptr(tree, 0x30), (size_t)leafs * 2);
					}
				}
			}
			if (ptr(x, 0x10)) {
				zw_push(z, B_INDEX);
				zw_align(z, 16);
				zw_bytes(z, ptr(x, 0x10), (size_t)tris * 6);
				zw_pop(z);
			}
		}
	}
	close_asset(z);
}

// ---- model (4): Load_XModel rva 0xe6c80 (0x198). name +0, numBones +8, numRootBones +9, numsurfs +0xa, boneNames +0x28 (script strings: u16 indices of
// the zone's list), parentList +0x30, quats +0x38, trans +0x40, partClassification +0x48, baseMat +0x50, materialHandles +0x58, lodInfo[4] +0x60 (0x38 each:
// numsurfs u16 +4, modelSurfs +8, partBits +0x10 and surfs +0x28 set at load, smc bytes +0x31..+0x33), numLods +0x141, collSurfs +0x148 (numCollSurfs
// +0x150, 0x30 each, collTris +0 of numCollTris +8, 0x30 each), boneInfo +0x158 (0x1c a bone), physPreset +0x188, physCollmap +0x190.
static void deps_xmodel(build_t *b, const uint8_t *h)
{
	const uint8_t *const *mats = (const uint8_t *const *)ptr(h, 0x58);
	for (int i = 0; mats && i < h[0xa]; i++)
		if (mats[i])
			deps_material(b, mats[i]);
	if (ptr(h, 0x188))
		bd_dep(b, 0, ptr(h, 0x188));
	if (ptr(h, 0x190))
		bd_fail(b, "a model with a collision map (phys_collmap): not written yet");
	const uint16_t *bones = (const uint16_t *)ptr(h, 0x28);
	for (int i = 0; bones && i < h[8]; i++)
		bd_str(b, bones[i]);
	bd_dep(b, 4, h);
}
static void write_xmodel(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[0x198];
	memcpy(s, h, 0x198);
	follows(s, 0);
	for (size_t at = 0x28; at <= 0x58; at += 8)
		follows(s, at);
	for (int l = 0; l < 4; l++) {
		uint8_t *lod = s + 0x60 + l * 0x38;
		follows(lod, 8);
		memset(lod + 0x10, 0, 24); // partBits
		set64(lod, 0x28, 0);	   // surfs
		memset(lod + 0x31, 0, 3);  // smc
	}
	follows(s, 0x148);
	follows(s, 0x158);
	follows(s, 0x188);
	set64(s, 0x190, 0);
	open_asset(z, s, 0x198);
	name_string(z, h, 0);
	const int bones = h[8], roots = h[9], moving = bones - roots > 0 ? bones - roots : 0;
	const uint16_t *names = (const uint16_t *)ptr(h, 0x28);
	if (names) {
		zw_align(z, 2);
		for (int i = 0; i < bones; i++) {
			const uint16_t idx = bd_str(b, names[i]);
			zw_bytes(z, &idx, 2);
		}
	}
	static const struct {
		uint8_t at, align, per;
		uint8_t all; // counted per bone (1) or per moving bone (0)
	} arrays[] = {{0x30, 1, 1, 0}, {0x38, 2, 8, 0}, {0x40, 4, 12, 0}, {0x48, 1, 1, 1}, {0x50, 4, 0x20, 1}};
	for (size_t a = 0; a < sizeof(arrays) / sizeof(arrays[0]); a++)
		if (ptr(h, arrays[a].at)) {
			zw_align(z, arrays[a].align);
			zw_bytes(z, ptr(h, arrays[a].at), (size_t)(arrays[a].all ? bones : moving) * arrays[a].per);
		}
	const uint8_t *const *mats = (const uint8_t *const *)ptr(h, 0x58);
	if (mats) {
		zw_align(z, 4);
		for (int i = 0; i < h[0xa]; i++)
			zw_u64(z, mats[i] ? FOLLOWS : 0);
		for (int i = 0; i < h[0xa]; i++)
			if (mats[i])
				stub(b, 5, mats[i]);
	}
	for (int l = 0; l < 4; l++) {
		const uint8_t *lod = h + 0x60 + l * 0x38;
		uint16_t n;
		memcpy(&n, lod + 4, 2);
		if (ptr(lod, 8))
			write_surfs(b, ptr(lod, 8), n);
	}
	const uint8_t *coll = ptr(h, 0x148);
	if (coll) {
		int32_t ncoll;
		memcpy(&ncoll, h + 0x150, 4);
		zw_align(z, 4);
		for (int i = 0; i < ncoll; i++) {
			uint8_t c[0x30];
			memcpy(c, coll + (size_t)i * 0x30, 0x30);
			follows(c, 0);
			zw_bytes(z, c, 0x30);
		}
		for (int i = 0; i < ncoll; i++) {
			const uint8_t *c = coll + (size_t)i * 0x30;
			int32_t tris;
			memcpy(&tris, c + 8, 4);
			if (ptr(c, 0)) {
				zw_align(z, 4);
				zw_bytes(z, ptr(c, 0), (size_t)tris * 0x30);
			}
		}
	}
	if (ptr(h, 0x158)) {
		zw_align(z, 4);
		zw_bytes(z, ptr(h, 0x158), (size_t)bones * 0x1c);
	}
	if (ptr(h, 0x188))
		stub(b, 0, ptr(h, 0x188));
	close_asset(z);
}

// ---- the entry points: what an asset needs (added to the build first, then the asset), and the asset written in full.
void looks_asset_deps(build_t *b, int type, const uint8_t *h)
{
	switch (type) {
	case 5:
		deps_material(b, h);
		break;
	case 9:
		deps_techset(b, h);
		break;
	case 10:
		deps_image(b, h);
		break;
	case 4:
		deps_xmodel(b, h);
		break;
	case 0:
	case 6:
	case 7:
	case 8:
		bd_dep(b, type, h);
		break;
	default:
		bd_fail(b, "an asset type the writer does not know");
	}
}

void looks_asset_write(build_t *b, int type, const uint8_t *h)
{
	switch (type) {
	case 5:
		write_material(b, h);
		break;
	case 6:
	case 7:
		write_shader(b, type, h);
		break;
	case 8:
		write_vertexdecl(b, h);
		break;
	case 9:
		write_techset(b, h);
		break;
	case 10:
		write_image(b, h);
		break;
	case 4:
		write_xmodel(b, h);
		break;
	case 0:
		write_physpreset(b, h);
		break;
	default:
		bd_fail(b, "an asset type the writer does not know");
	}
}

void looks_asset_stub(build_t *b, int type, const uint8_t *h)
{
	stub(b, type, h);
}
#endif
