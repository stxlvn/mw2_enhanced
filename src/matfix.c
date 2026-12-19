// Model surfaces of the 64-bit game whose texture coordinates lie off their texture.
//
// The 64-bit game's zones were built again in 2026, and about every tenth model surface in them has texture coordinates a whole texture away from the 32-bit
// game's: u, v or both minus 1 (compared file against file, 2026-12-19: 48 zones). A material that repeats its texture looks the same there; one that clamps it
// draws the texture's edge on the whole surface:
// - the Black Hawk's turning rotors (mc/mtl_blackhawk_glass, surface 0 of every version of the helicopter) got the edge's alpha 0, so there were no blades, on
//   S.S.D.D., "Of Their Own Accord" and wherever it flies (Steam report https://steamcommunity.com/app/10180/discussions/0/738188080312285293/; owner,
//   2026-12-19). The Apache's and the Little Bird's rotor material repeats;
// - a lamp, a wall clock far away, a bathroom scale, a shower head, a hedge: the same shift, not looked at in the game;
// - a mark in two weapons' hands models (mc/mtl_weapon_red_dot2 in the TAR-21, mc/mtl_weapon_red_cross_small2 in the F2000): the same shift, but no difference
//   was seen (TAR-21 with the red dot: the dot is there either way; the F2000 aims over iron sights).
//
// As the database registers a model (DB_AddXAsset's call for type 4, rva 0xf3881, on the database thread), each surface with a clamping material that lies off the
// texture on a clamped axis is moved back by whole textures until its middle is on it. In the zones looked at that gives the 32-bit game's coordinates for every
// such surface. Surfaces of a model that came before are on the texture already and stay. Pictures only: nothing of the game's state.
//
// The vertices are there twice: in the zone's block 6, and in the vertex buffer that the rigid parts are drawn from (the rotors are such a part). The loader
// copies each piece of the block there as it leaves the block (rva 0xf3eb0: lockedVertexData + the place in the block), which for these vertices was before the
// model is registered; the buffer stays locked until the zone is loaded. So the moved coordinates are written to both.
//
// Layouts: transplant.c (XModel: name +0, materialHandles +0x58, lodInfo[4] +0x60; XSurface 0x58: vertCount +2, vertices +0x28), looks_assets.c (Material: name
// +0, textureCount +0x50, textureTable +0x60, 0x10 each: sampler state +6, its bits 5-7 clamp u, v, w). A vertex is 32 bytes, its coordinates two half floats at
// +20, v first. QA: MW2COOP_MATFIX=0 only logs the surfaces.
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "addr.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "matfix.h"

#ifdef _WIN64
#define REF_ADD_XMODEL_CALL 0xf3881 // call DB_AddXAsset(4, &model)
#define REF_STREAM_ZONE_MEM 0xb69818 // the loading zone's memory: blocks[8] of 0x10 (data +0, size +8), lockedVertexData +0x80
#define CLAMP_U 0x20
#define CLAMP_V 0x40

typedef void *(*add_t)(int type, void **header);
static add_t add_original;
static int only_log;

// n bytes at p that can be read and written
static int writable(const void *p, size_t n)
{
	MEMORY_BASIC_INFORMATION mbi;
	if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
	    !(mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)))
		return 0;
	return (const uint8_t *)p + n <= (const uint8_t *)mbi.BaseAddress + mbi.RegionSize;
}

static float from_half(uint16_t h)
{
	const int e = (h >> 10) & 31, f = h & 1023;
	const float v = e ? ldexpf((float)(f + 1024), e - 25) : ldexpf((float)f, -24);
	return h & 0x8000 ? -v : v;
}

static uint16_t to_half(float v) // (|v| stays far under the half float's 65504 here)
{
	const uint16_t sign = v < 0 ? 0x8000 : 0;
	int e;
	v = fabsf(v);
	if (v < ldexpf(1, -14)) // too small for a normal one
		return (uint16_t)(sign | (int)lrintf(ldexpf(v, 24)));
	frexpf(v, &e); // v = 0.5..1 * 2^e
	return (uint16_t)(sign + ((e + 13) << 10) + (int)lrintf(ldexpf(v, 11 - e))); // (the mantissa's 1024 adds the last 1 to the exponent, and rounding up may carry)
}

// Where the loading zone's vertex buffer has these bytes of its block 6; NULL when the zone has no locked buffer or the bytes are not its own.
static uint8_t *video_copy(const uint8_t *verts, size_t n)
{
	const uint8_t *mem = *(const uint8_t *const *)((uint8_t *)GetModuleHandleA(NULL) + XR(REF_STREAM_ZONE_MEM));
	if (!mem)
		return NULL;
	const uint8_t *block = *(const uint8_t *const *)(mem + 0x60);
	const size_t size = *(const uint32_t *)(mem + 0x68);
	uint8_t *locked = *(uint8_t *const *)(mem + 0x80);
	if (!block || !locked || verts < block || n > size || (size_t)(verts - block) > size - n)
		return NULL;
	uint8_t *at = locked + (verts - block);
	return writable(at, n) ? at : NULL;
}

// The whole textures to add to an axis: 0 unless the surface lies off the texture but for its rim.
static float back(float lo, float hi)
{
	return hi < 0.1f || lo > 0.9f ? -floorf((lo + hi) * 0.5f) : 0;
}

static void surface(const char *model, int lod, int index, uint8_t *s, const uint8_t *material)
{
	const uint8_t *table = *(const uint8_t *const *)(material + 0x60);
	uint8_t *verts = *(uint8_t **)(s + 0x28);
	const int count = *(const uint16_t *)(s + 2);
	int clamp = 0;
	for (int k = 0; table && k < material[0x50]; k++)
		clamp |= table[(size_t)k * 0x10 + 6] & (CLAMP_U | CLAMP_V);
	if (!clamp || !count || !writable(verts, (size_t)count * 32))
		return;
	float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f}; // v, u
	for (int i = 0; i < count; i++) {
		const uint32_t both = *(const uint32_t *)(verts + (size_t)i * 32 + 20);
		for (int a = 0; a < 2; a++) {
			const float x = from_half((uint16_t)(both >> (16 * a)));
			lo[a] = x < lo[a] ? x : lo[a], hi[a] = x > hi[a] ? x : hi[a];
		}
	}
	const float dv = clamp & CLAMP_V ? back(lo[0], hi[0]) : 0, du = clamp & CLAMP_U ? back(lo[1], hi[1]) : 0;
	if ((!du && !dv) || fabsf(du) > 8 || fabsf(dv) > 8)
		return;
	log_printf("matfix: %s lod %d surface %d (%s) lies off its texture, u %.3f..%.3f v %.3f..%.3f: %s by %+g %+g", model, lod, index, *(const char *const *)material,
		   lo[1], hi[1], lo[0], hi[0], only_log ? "left, would move" : "moved", du, dv);
	if (only_log)
		return;
	uint8_t *drawn = video_copy(verts, (size_t)count * 32);
	if (!drawn)
		log_printf("matfix: %s lod %d surface %d: no vertex buffer of the loading zone has it, only the copy in memory is moved", model, lod, index);
	for (int i = 0; i < count; i++) {
		const size_t at = (size_t)i * 32 + 20;
		const uint32_t both = *(const uint32_t *)(verts + at);
		const uint32_t moved = (uint32_t)to_half(from_half((uint16_t)both) + dv) | (uint32_t)to_half(from_half((uint16_t)(both >> 16)) + du) << 16;
		*(uint32_t *)(verts + at) = moved;
		if (drawn)
			*(volatile uint32_t *)(drawn + at) = moved;
	}
}

static void *add_xmodel(int type, void **header)
{
	const uint8_t *m = header ? *header : NULL;
	const char *name = m ? *(const char *const *)m : NULL;
	uint8_t *const *materials = m ? *(uint8_t *const *const *)(m + 0x58) : NULL;
	if (name && name[0] != ',' && materials) // (",<name>" is a reference to a model of another zone)
		for (int lod = 0; lod < 4; lod++) {
			const uint8_t *l = m + 0x60 + (size_t)lod * 0x38;
			const int n = *(const uint16_t *)(l + 4), first = *(const uint16_t *)(l + 6);
			uint8_t *surfs = *(uint8_t *const *)(l + 0x28);
			for (int i = 0; surfs && i < n; i++)
				if (materials[first + i])
					surface(name, lod, i, surfs + (size_t)i * 0x58, materials[first + i]);
		}
	return add_original(type, header);
}

void matfix_install(void)
{
	const char *qa = getenv("MW2COOP_MATFIX");
	only_log = qa && qa[0] == '0';
	if (!addr_resolved(REF_ADD_XMODEL_CALL) || !addr_resolved(REF_STREAM_ZONE_MEM) || !hook_call((uint8_t *)GetModuleHandleA(NULL) + XR(REF_ADD_XMODEL_CALL), (void *)add_xmodel, (void **)&add_original))
		log_printf("matfix: the database's model call is not as expected: the Black Hawk's rotors stay as the game has them");
}
#else
void matfix_install(void) {}
#endif
