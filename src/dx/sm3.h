#pragma once
// Direct3D 9 shader model 3 bytecode (vs_3_0 / ps_3_0) -> HLSL text for shader model 5 (docs/native-dx-plan.md). The C port of tools/sm3_to_hlsl.py, which is the reference: its output
// compiles to the same bytecode, and tools/sm3_semantic_check.py showed the translation computes what Direct3D 9 does on the shaders of nine levels.
#include <stddef.h>
#include <stdint.h>

// code: the shader's tokens (the version token first, up to the end token), count: their number. On success returns 1, *hlsl is a malloc'ed text (free it), *is_vs says which stage it is for
// (compile it with the entry point "main" and the target vs_5_0 or ps_5_0). On failure returns 0 and err holds the reason (a call / label subroutine, a predicated instruction, ...).
int sm3_translate(const uint32_t *code, size_t count, char **hlsl, int *is_vs, char *err, size_t err_size);

// The same with options. SM3_ALPHA_TEST: a pixel shader gets Direct3D 9's alpha test (the fixed-function state Direct3D 11 does not have): a constant buffer b2 holds {function (D3DCMP 1..8),
// reference (0..255), enable, 0}, and the shader discards the pixel when the 8-bit alpha of render target 0 fails the test.
#define SM3_ALPHA_TEST 1
// A pixel shader whose samplers in the mask hold depth textures (Direct3D 9's hardware shadow maps: tex2Dproj on a depth texture returns the comparison result): bits 8..23 of the flags, one per sampler;
// those samplers are declared Texture2D<float> / SamplerComparisonState and sampled with SampleCmpLevelZero (depth <= stored), the result in all four channels
// SM3_D3D12: the pixel shader's constant buffers are b3 (constants), b4 (integer / boolean) and b5 (alpha test) so that one root signature holds both stages' buffers (vertex shaders keep b0 / b1)
#define SM3_D3D12 2
// the number of constant registers (float4) the shader of the last sm3_translate_vs call on this thread reads, as it declared them (256 without SM3_D3D12)
int sm3_last_const_count(void);
// soft shadows ([display] softshadows): every comparison with a hardware shadow map becomes four, 0.75 texel apart (set before shaders are translated)
extern int sm3_soft_shadows;
#define SM3_SHADOW_MASK(m) (((unsigned)(m) & 0xffffu) << 8)
// SM3_VELOCITY: a vertex shader for the motion vectors of moving objects (src/dx/natdraw12.c, nd_object_motion; 2026-12-02, owner: "do as those mods do"): the shader's
// body runs twice, once with its constants (b0) and once with the previous frame's (the first 16 registers from b2, the others from b0), as RTX Remix keeps an object's
// previous transform; the outputs are SV_Position and TEXCOORD0 (this frame's clip position) and TEXCOORD1 (the previous frame's). Nothing else of the shader is kept.
#define SM3_VELOCITY 4
// SM3_VELOCITY_PREVPOS (with SM3_VELOCITY): the previous evaluation reads the position input from the previous frame's copy of the vertices (a model the CPU skins every frame):
// t15 is a raw buffer of them, cp[16] = {the draw's first vertex (base + minimum index), the stride (bit 31: four floats, else three), the position's offset, the copy's offset},
// the vertex found by SV_VertexID (the index + the base vertex)
#define SM3_VELOCITY_PREVPOS 8
int sm3_translate_ex(const uint32_t *code, size_t count, int flags, char **hlsl, int *is_vs, char *err, size_t err_size);

// Vertex inputs whose data is integer in Direct3D 11 (D3DDECLTYPE_UBYTE4 -> R8G8B8A8_UINT, SHORT2 / SHORT4 -> R16G16(B16A16)_SINT): Direct3D 9 delivers them as floats (UBYTE4 as 0..255), Direct3D 11 would
// reinterpret the bits, so the vertex shader declares such an input as uint4 / int4 and converts it. kind 1 = unsigned (uint4), 2 = signed (int4); usage / index are the D3DDECLUSAGE and its index.
typedef struct {
	unsigned char usage, index, kind;
} sm3_int_input;
int sm3_translate_vs(const uint32_t *code, size_t count, int flags, const sm3_int_input *ints, int nints, char **hlsl, int *is_vs, char *err, size_t err_size);
