// The asset writers of the looks add-on's own zones (looks_zone.c): each writes an asset from memory as the game's Load_* functions read it, block by block
// (the layouts were read from the loaders of the retail 64-bit iw4sp.exe, 2026-12-15, and of the official 32-bit one, 2026-12-20). An asset the zone has already
// written is referred to by a stub: its struct with only the name ",<name>" (DB_AddXAsset looks such a name up instead of adding it).
// Fields the game fills at load (Direct3D objects, the techset's remap) are written as zero.
// LO(64, 32): a size or an offset in the 64-bit and in the 32-bit game. The order of the stream, the alignments and the blocks are the same in both; the comments
// give the 64-bit offsets and loaders (rva), the 32-bit ones stand in the code.
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "looks_zone.h"

#ifdef _WIN64
#define LO(a64, a32) (a64)
#else
#define LO(a64, a32) (a32)
#endif
#define PTR sizeof(void *)
enum { B_TEMP = 0, B_VIRTUAL = 3, B_VERTEX = 6, B_INDEX = 7 };
#define FOLLOWS ((uintptr_t)-1)

static const uint8_t *ptr(const uint8_t *p, size_t off)
{
	uintptr_t v;
	memcpy(&v, p + off, PTR);
	return (const uint8_t *)v;
}
static void set_ptr(uint8_t *p, size_t off, uintptr_t v)
{
	memcpy(p + off, &v, PTR);
}
// A pointer field of a struct copy: -1 when the data follows, 0 when there is none.
static void follows(uint8_t *s, size_t off)
{
	set_ptr(s, off, ptr(s, off) ? FOLLOWS : 0);
}

// ---- per type: the struct size Load_<T> reads, where the name is (an XString, or a C string for the image), the name itself.
static const struct {
	int size;
	int name_at;
} kind[43] = {
	[5] = {LO(0x78, 0x60), 0},  // material, Load_Material rva 0xe0910 (name: MaterialInfo +0)
	[6] = {LO(0x20, 0x10), 0},  // pixelshader rva 0xe0ed0
	[7] = {LO(0x20, 0x10), 0},  // vertexshader rva 0xe1500
	[8] = {LO(0xb0, 0x64), 0},  // vertexdecl rva 0xe1380
	[9] = {LO(0x198, 0xcc), 0}, // techset rva 0xe11a0
	[10] = {IMAGE_SIZE, IMAGE_NAME}, // image rva 0xde1c0 (name +0x20, read before the loadDef at +0)
	[0] = {LO(0x38, 0x2c), 0},     // physpreset rva 0xe1fa0
	[3] = {LO(0x30, 0x24), 0},     // xmodelsurfs rva 0xe72e0 (written inside its model only)
	[4] = {LO(0x198, 0x130), 0},    // xmodel rva 0xe6c80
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
	set_ptr(s, (size_t)kind[type].name_at, FOLLOWS);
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
	uint8_t s[IMAGE_SIZE];
	memcpy(s, orig, sizeof(s));
	set_ptr(s, 0, FOLLOWS);
	set_ptr(s, IMAGE_NAME, FOLLOWS);
	open_asset(z, s, sizeof(s));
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
	uint8_t s[LO(0x20, 0x10)];
	memcpy(s, h, sizeof(s));
	follows(s, 0);
	set_ptr(s, PTR, 0);
	follows(s, 2 * PTR);
	open_asset(z, s, sizeof(s));
	name_string(z, h, 0);
	const uint8_t *program = ptr(h, 2 * PTR);
	uint16_t words;
	memcpy(&words, h + 3 * PTR, 2);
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
	uint8_t s[LO(0xb0, 0x64)];
	memcpy(s, h, sizeof(s));
	follows(s, 0);
	memset(s + LO(0x30, 0x24), 0, 16 * PTR);
	open_asset(z, s, sizeof(s));
	name_string(z, h, 0);
	close_asset(z);
}

// ---- techset (9): Load_MaterialTechniqueSet rva 0xe11a0. name +0, hasBeenUploaded +9 and remappedTechniqueSet +0x10 (set at registration), techniques[48]
// +0x18. A technique (rva 0xe10c0): ALLOC 4, {name, flags u16, passCount u16 +0xa} 0x10 bytes, its passes right after (0x28 each), each pass's
// declaration, vertex shader, pixel shader, then its arguments (ALLOC 4, 0x10 each, as many as the counts +0x18..+0x1a; a literal of type 1 or 7 then has
// its 16 bytes, ALLOC 4), and the technique's name last. A technique two slots share is written twice (the loader takes -1 for each).
#define TS_SIZE LO(0x198, 0xcc)
#define TS_UPLOADED LO(9, 5)
#define TS_REMAPPED LO(0x10, 8)
#define TS_TECHNIQUES LO(0x18, 0xc)
#define TQ_HEAD LO(0x10, 8)
#define TQ_PASSES LO(0xa, 6)
#define PASS_SIZE LO(0x28, 0x14)
#define PASS_COUNTS LO(0x18, 0xc)
#define PASS_ARGS LO(0x20, 0x10)
#define ARG_SIZE (2 * PTR)
static void deps_techset(build_t *b, const uint8_t *h)
{
	for (int i = 0; i < 48; i++) {
		const uint8_t *t = ptr(h, TS_TECHNIQUES + (size_t)i * PTR);
		if (!t)
			continue;
		uint16_t passes;
		memcpy(&passes, t + TQ_PASSES, 2);
		for (int p = 0; p < passes; p++) {
			const uint8_t *pass = t + TQ_HEAD + (size_t)p * PASS_SIZE;
			if (ptr(pass, 0))
				bd_dep(b, 8, ptr(pass, 0));
			if (ptr(pass, PTR))
				bd_dep(b, 7, ptr(pass, PTR));
			if (ptr(pass, 2 * PTR))
				bd_dep(b, 6, ptr(pass, 2 * PTR));
		}
	}
	bd_dep(b, 9, h);
}
static void write_techset(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[TS_SIZE];
	memcpy(s, h, sizeof(s));
	follows(s, 0);
	s[TS_UPLOADED] = 0;
	set_ptr(s, TS_REMAPPED, 0);
	for (int i = 0; i < 48; i++)
		follows(s, TS_TECHNIQUES + (size_t)i * PTR);
	open_asset(z, s, sizeof(s));
	name_string(z, h, 0);
	for (int i = 0; i < 48; i++) {
		const uint8_t *t = ptr(h, TS_TECHNIQUES + (size_t)i * PTR);
		if (!t)
			continue;
		uint16_t passes;
		memcpy(&passes, t + TQ_PASSES, 2);
		uint8_t head[TQ_HEAD];
		memcpy(head, t, sizeof(head));
		follows(head, 0);
		zw_align(z, 4);
		zw_bytes(z, head, sizeof(head));
		for (int p = 0; p < passes; p++) {
			uint8_t pass[PASS_SIZE];
			memcpy(pass, t + TQ_HEAD + (size_t)p * PASS_SIZE, PASS_SIZE);
			follows(pass, 0);
			follows(pass, PTR);
			follows(pass, 2 * PTR);
			follows(pass, PASS_ARGS);
			zw_bytes(z, pass, PASS_SIZE);
		}
		for (int p = 0; p < passes; p++) {
			const uint8_t *pass = t + TQ_HEAD + (size_t)p * PASS_SIZE;
			if (ptr(pass, 0))
				stub(b, 8, ptr(pass, 0));
			if (ptr(pass, PTR))
				stub(b, 7, ptr(pass, PTR));
			if (ptr(pass, 2 * PTR))
				stub(b, 6, ptr(pass, 2 * PTR));
			const uint8_t *args = ptr(pass, PASS_ARGS);
			const int n = pass[PASS_COUNTS] + pass[PASS_COUNTS + 1] + pass[PASS_COUNTS + 2];
			if (!args)
				continue;
			zw_align(z, 4);
			for (int a = 0; a < n; a++) {
				uint8_t arg[ARG_SIZE];
				memcpy(arg, args + (size_t)a * ARG_SIZE, ARG_SIZE);
				uint16_t type;
				memcpy(&type, arg, 2);
				if (type == 1 || type == 7)
					follows(arg, PTR);
				zw_bytes(z, arg, ARG_SIZE);
			}
			for (int a = 0; a < n; a++) {
				const uint8_t *arg = args + (size_t)a * ARG_SIZE;
				uint16_t type;
				memcpy(&type, arg, 2);
				if ((type == 1 || type == 7) && ptr(arg, PTR)) {
					zw_align(z, 4);
					zw_bytes(z, ptr(arg, PTR), 16);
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
#define MT_SIZE LO(0x78, 0x60)
#define MT_COUNTS LO(0x50, 0x48) // textures, constants, state bits: a byte each
#define MT_TECHSET LO(0x58, 0x50)
#define MT_TEXTURES (MT_TECHSET + PTR)
#define MT_CONSTANTS (MT_TECHSET + 2 * PTR)
#define MT_STATEBITS (MT_TECHSET + 3 * PTR)
#define TEX_SIZE LO(0x10, 0xc)
#define W_SIZE LO(0x60, 0x44) // water_t; its arrays: 64 bits three of M*N floats, 32 bits H0 of M*N complex numbers and wTerm of M*N floats
#define W_M LO(0x20, 0xc)
#define W_IMAGE LO(0x58, 0x40)
#define W_ARRAYS LO(3, 2)
#define W_FIRST LO(8, 4) // the first array's pointer, the others after it
static const uint8_t water_elem[3] = {LO(4, 8), 4, 4};
static void deps_material(build_t *b, const uint8_t *h)
{
	if (ptr(h, MT_TECHSET))
		deps_techset(b, ptr(h, MT_TECHSET));
	const uint8_t *tex = ptr(h, MT_TEXTURES);
	for (int i = 0; tex && i < h[MT_COUNTS]; i++) {
		const uint8_t *d = tex + (size_t)i * TEX_SIZE;
		const uint8_t *u = ptr(d, 8);
		if (!u)
			continue;
		if (d[7] == 11) {
			if (ptr(u, W_IMAGE))
				deps_image(b, ptr(u, W_IMAGE));
		} else
			deps_image(b, u);
	}
	bd_dep(b, 5, h);
}
static void write_material(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[MT_SIZE];
	memcpy(s, h, sizeof(s));
	follows(s, 0);
	follows(s, MT_TECHSET);
	follows(s, MT_TEXTURES);
	follows(s, MT_CONSTANTS);
	follows(s, MT_STATEBITS);
	open_asset(z, s, sizeof(s));
	name_string(z, h, 0);
	if (ptr(h, MT_TECHSET))
		stub(b, 9, ptr(h, MT_TECHSET));
	const uint8_t *tex = ptr(h, MT_TEXTURES);
	if (tex) {
		zw_align(z, 4);
		for (int i = 0; i < h[MT_COUNTS]; i++) {
			uint8_t d[TEX_SIZE];
			memcpy(d, tex + (size_t)i * TEX_SIZE, TEX_SIZE);
			follows(d, 8);
			zw_bytes(z, d, TEX_SIZE);
		}
		for (int i = 0; i < h[MT_COUNTS]; i++) {
			const uint8_t *d = tex + (size_t)i * TEX_SIZE;
			const uint8_t *u = ptr(d, 8);
			if (!u)
				continue;
			if (d[7] != 11) {
				stub(b, 10, u);
				continue;
			}
			uint8_t w[W_SIZE];
			memcpy(w, u, sizeof(w));
			for (size_t a = 0; a < W_ARRAYS; a++)
				follows(w, W_FIRST + a * PTR);
			follows(w, W_IMAGE);
			zw_align(z, 4);
			zw_bytes(z, w, sizeof(w));
			int32_t m, n;
			memcpy(&m, u + W_M, 4);
			memcpy(&n, u + W_M + 4, 4);
			for (size_t a = 0; a < W_ARRAYS; a++)
				if (ptr(u, W_FIRST + a * PTR)) {
					zw_align(z, 4);
					zw_bytes(z, ptr(u, W_FIRST + a * PTR), (size_t)m * (size_t)n * water_elem[a]);
				}
			if (ptr(u, W_IMAGE))
				stub(b, 10, ptr(u, W_IMAGE));
		}
	}
	if (ptr(h, MT_CONSTANTS)) {
		zw_align(z, 16);
		zw_bytes(z, ptr(h, MT_CONSTANTS), (size_t)h[MT_COUNTS + 1] * 0x20);
	}
	if (ptr(h, MT_STATEBITS)) {
		zw_align(z, 4);
		zw_bytes(z, ptr(h, MT_STATEBITS), (size_t)h[MT_COUNTS + 2] * 8);
	}
	close_asset(z);
}

// ---- physpreset (0): Load_PhysPreset rva 0xe1fa0. name +0, sndAliasPrefix +0x20, the rest numbers.
static void write_physpreset(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	enum { SND_PREFIX = LO(0x20, 0x1c) };
	uint8_t s[LO(0x38, 0x2c)];
	memcpy(s, h, sizeof(s));
	follows(s, 0);
	follows(s, SND_PREFIX);
	open_asset(z, s, sizeof(s));
	name_string(z, h, 0);
	name_string(z, h, SND_PREFIX);
	close_asset(z);
}

// ---- a model's surfaces (XModelSurfs, 0x30: name +0, surfs +8, numsurfs u16 +0x10, partBits +0x14), written inside the model's lodInfo (rva 0xe72e0: the
// loader counts the surfaces with the lodInfo being loaded, so it is never a list entry of its own). A surface (0x58, rva 0xe75d0): triCount +4,
// vertCount +2, zoneHandle +6 (set at load), triIndices +0x10, vertInfo +0x18 (vertCount[4] s16, vertsBlend +0x20), verts0 +0x28, vertListCount +0x30,
// vertList +0x38, partBits +0x40; in the stream its blend weights (ALLOC 2), vertices (VERTEX, ALLOC 16, 0x20 each), rigid lists (ALLOC 4, 0x10 each, each
// with a collision tree: ALLOC 4, 0x38, nodes ALLOC 16 0x10 each, leafs ALLOC 2 2 each), triangles (INDEX, ALLOC 16, 6 each).
#define XS_SIZE LO(0x58, 0x40)
#define XS_TRIS LO(0x10, 0xc)
#define XS_COUNTS LO(0x18, 0x10)
#define XS_BLEND LO(0x20, 0x18)
#define XS_VERTS LO(0x28, 0x1c)
#define XS_NLISTS LO(0x30, 0x20)
#define XS_LISTS LO(0x38, 0x24)
#define VL_SIZE LO(0x10, 0xc) // a rigid list, its collision tree at +8
#define CT_SIZE LO(0x38, 0x28)
#define CT_NODES LO(0x20, 0x1c) // (their count at +0x18)
#define CT_NLEAFS LO(0x28, 0x20)
#define CT_LEAFS LO(0x30, 0x24)
static void write_surfs(build_t *b, const uint8_t *ms, int count)
{
	zw_t *z = bd_z(b);
	uint8_t s[LO(0x30, 0x24)];
	memcpy(s, ms, sizeof(s));
	follows(s, 0);
	follows(s, PTR);
	open_asset(z, s, sizeof(s));
	name_string(z, ms, 0);
	const uint8_t *surf = ptr(ms, PTR);
	if (surf) {
		zw_align(z, 4);
		for (int i = 0; i < count; i++) {
			uint8_t x[XS_SIZE];
			memcpy(x, surf + (size_t)i * XS_SIZE, XS_SIZE);
			x[6] = 0;		   // zoneHandle
			memset(x + 8, 0, 4); // baseTriIndex, baseVertIndex (0 in the game's zones)
			follows(x, XS_TRIS);
			follows(x, XS_BLEND);
			follows(x, XS_VERTS);
			follows(x, XS_LISTS);
			zw_bytes(z, x, XS_SIZE);
		}
		for (int i = 0; i < count; i++) {
			const uint8_t *x = surf + (size_t)i * XS_SIZE;
			int16_t vc[4];
			memcpy(vc, x + XS_COUNTS, 8);
			uint16_t verts, tris;
			memcpy(&verts, x + 2, 2);
			memcpy(&tris, x + 4, 2);
			if (ptr(x, XS_BLEND)) {
				zw_align(z, 2);
				zw_bytes(z, ptr(x, XS_BLEND), 2 * (size_t)(vc[0] + 3 * vc[1] + 5 * vc[2] + 7 * vc[3]));
			}
			if (ptr(x, XS_VERTS)) {
				zw_push(z, B_VERTEX);
				zw_align(z, 16);
				zw_bytes(z, ptr(x, XS_VERTS), (size_t)verts * 0x20);
				zw_pop(z);
			}
			int32_t lists;
			memcpy(&lists, x + XS_NLISTS, 4);
			const uint8_t *vl = ptr(x, XS_LISTS);
			if (vl) {
				zw_align(z, 4);
				for (int l = 0; l < lists; l++) {
					uint8_t r[VL_SIZE];
					memcpy(r, vl + (size_t)l * VL_SIZE, VL_SIZE);
					follows(r, 8);
					zw_bytes(z, r, VL_SIZE);
				}
				for (int l = 0; l < lists; l++) {
					const uint8_t *tree = ptr(vl + (size_t)l * VL_SIZE, 8);
					if (!tree)
						continue;
					uint8_t t[CT_SIZE];
					memcpy(t, tree, CT_SIZE);
					follows(t, CT_NODES);
					follows(t, CT_LEAFS);
					zw_align(z, 4);
					zw_bytes(z, t, CT_SIZE);
					uint32_t nodes, leafs;
					memcpy(&nodes, tree + 0x18, 4);
					memcpy(&leafs, tree + CT_NLEAFS, 4);
					if (ptr(tree, CT_NODES)) {
						zw_align(z, 16);
						zw_bytes(z, ptr(tree, CT_NODES), (size_t)nodes * 0x10);
					}
					if (ptr(tree, CT_LEAFS)) {
						zw_align(z, 2);
						zw_bytes(z, ptr(tree, CT_LEAFS), (size_t)leafs * 2);
					}
				}
			}
			if (ptr(x, XS_TRIS)) {
				zw_push(z, B_INDEX);
				zw_align(z, 16);
				zw_bytes(z, ptr(x, XS_TRIS), (size_t)tris * 6);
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
#define M_SIZE LO(0x198, 0x130)
#define M_BONES LO(8, 4)
#define M_ROOTS LO(9, 5)
#define M_SURFS LO(0xa, 6)
#define M_NAMES LO(0x28, 0x24)
#define M_PARENTS LO(0x30, 0x28)
#define M_QUATS LO(0x38, 0x2c)
#define M_TRANS LO(0x40, 0x30)
#define M_PARTCLASS LO(0x48, 0x34)
#define M_BASEMAT LO(0x50, 0x38)
#define M_MATERIALS LO(0x58, 0x3c)
#define M_LODS LO(0x60, 0x40)
#define LOD_SIZE LO(0x38, 0x2c)
#define LOD_PARTBITS LO(0x10, 0xc)
#define LOD_SURFS LO(0x28, 0x24)
#define LOD_SMC LO(0x31, 0x29)
#define M_COLL LO(0x148, 0xf4)
#define M_NCOLL LO(0x150, 0xf8)
#define COLL_SIZE LO(0x30, 0x2c)
#define M_BONEINFO LO(0x158, 0x100)
#define M_PHYSPRESET LO(0x188, 0x128)
#define M_PHYSCOLLMAP LO(0x190, 0x12c)
static void deps_xmodel(build_t *b, const uint8_t *h)
{
	const uint8_t *const *mats = (const uint8_t *const *)ptr(h, M_MATERIALS);
	for (int i = 0; mats && i < h[M_SURFS]; i++)
		if (mats[i])
			deps_material(b, mats[i]);
	if (ptr(h, M_PHYSPRESET))
		bd_dep(b, 0, ptr(h, M_PHYSPRESET));
	if (ptr(h, M_PHYSCOLLMAP))
		bd_fail(b, "a model with a collision map (phys_collmap): not written yet");
	const uint16_t *bones = (const uint16_t *)ptr(h, M_NAMES);
	for (int i = 0; bones && i < h[M_BONES]; i++)
		bd_str(b, bones[i]);
	bd_dep(b, 4, h);
}
static void write_xmodel(build_t *b, const uint8_t *h)
{
	zw_t *z = bd_z(b);
	uint8_t s[M_SIZE];
	memcpy(s, h, sizeof(s));
	follows(s, 0);
	for (size_t at = M_NAMES; at <= M_MATERIALS; at += PTR)
		follows(s, at);
	for (int l = 0; l < 4; l++) {
		uint8_t *lod = s + M_LODS + l * LOD_SIZE;
		follows(lod, 8);
		memset(lod + LOD_PARTBITS, 0, 24);
		set_ptr(lod, LOD_SURFS, 0);
		memset(lod + LOD_SMC, 0, 3);
	}
	follows(s, M_COLL);
	follows(s, M_BONEINFO);
	follows(s, M_PHYSPRESET);
	set_ptr(s, M_PHYSCOLLMAP, 0);
	open_asset(z, s, sizeof(s));
	name_string(z, h, 0);
	const int bones = h[M_BONES], roots = h[M_ROOTS], moving = bones - roots > 0 ? bones - roots : 0;
	const uint16_t *names = (const uint16_t *)ptr(h, M_NAMES);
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
	} arrays[] = {{M_PARENTS, 1, 1, 0}, {M_QUATS, 2, 8, 0}, {M_TRANS, 4, 12, 0}, {M_PARTCLASS, 1, 1, 1}, {M_BASEMAT, 4, 0x20, 1}};
	for (size_t a = 0; a < sizeof(arrays) / sizeof(arrays[0]); a++)
		if (ptr(h, arrays[a].at)) {
			zw_align(z, arrays[a].align);
			zw_bytes(z, ptr(h, arrays[a].at), (size_t)(arrays[a].all ? bones : moving) * arrays[a].per);
		}
	const uint8_t *const *mats = (const uint8_t *const *)ptr(h, M_MATERIALS);
	if (mats) {
		zw_align(z, 4);
		for (int i = 0; i < h[M_SURFS]; i++)
			zw_ptr(z, mats[i] != NULL);
		for (int i = 0; i < h[M_SURFS]; i++)
			if (mats[i])
				stub(b, 5, mats[i]);
	}
	for (int l = 0; l < 4; l++) {
		const uint8_t *lod = h + M_LODS + l * LOD_SIZE;
		uint16_t n;
		memcpy(&n, lod + 4, 2);
		if (ptr(lod, 8))
			write_surfs(b, ptr(lod, 8), n);
	}
	const uint8_t *coll = ptr(h, M_COLL);
	if (coll) {
		int32_t ncoll;
		memcpy(&ncoll, h + M_NCOLL, 4);
		zw_align(z, 4);
		for (int i = 0; i < ncoll; i++) {
			uint8_t c[COLL_SIZE];
			memcpy(c, coll + (size_t)i * COLL_SIZE, COLL_SIZE);
			follows(c, 0);
			zw_bytes(z, c, COLL_SIZE);
		}
		for (int i = 0; i < ncoll; i++) {
			const uint8_t *c = coll + (size_t)i * COLL_SIZE;
			int32_t tris;
			memcpy(&tris, c + PTR, 4);
			if (ptr(c, 0)) {
				zw_align(z, 4);
				zw_bytes(z, ptr(c, 0), (size_t)tris * 0x30);
			}
		}
	}
	if (ptr(h, M_BONEINFO)) {
		zw_align(z, 4);
		zw_bytes(z, ptr(h, M_BONEINFO), (size_t)bones * 0x1c);
	}
	if (ptr(h, M_PHYSPRESET))
		stub(b, 0, ptr(h, M_PHYSPRESET));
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
