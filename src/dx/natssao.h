// The ambient occlusion's shaders ([display] ssao), the same text for both back ends (natdraw11.c, natdraw12.c nd_ssao).
//
// Ground truth ambient occlusion: for each pixel the horizon of the depth picture is searched along a few directions, and the part of the sky the surface still sees above it is
// summed up ("Practical Realtime Strategies for Accurate Indirect Occlusion", Jimenez, Wu, Pesce, Jarabo, Activision 2016). The horizon search, its falloff, the integral, the depth's
// smaller levels and the edge-aware normal follow XeGTAO, Intel's implementation (https://github.com/GameTechDev/XeGTAO), changed to three kinds of pixel shader passes over a rectangle
// of the picture, with one direction and eight steps each way for a pixel and a blur over the 4 x 4 pixels that share the directions (measured on six missions against a reference of 12
// directions and 14 steps, 2026-12-24: half the error of 3 directions and 3 steps, for less time). XeGTAO's license:
//
//   MIT License
//
//   Copyright (C) 2016-2021, Intel Corporation
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without
//   restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom
//   the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
//   PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
//   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// The passes:
//  0 .. SSAO_LEVELS - 1  SSAO_DEPTH: the view's distance from the camera (in world units) into one image, the full size at its left, the levels of half the size each in a column to the right
//                        (ssao_level_rect). A level takes the scene depth itself, not the level before: no pass reads the image it draws into. A far sample of the search reads a small
//                        level: neighbouring pixels then read neighbouring texels, which is what makes a wide radius cheap.
//  then SSAO_AO          the part of the sky each pixel sees (red) and its distance (green)
//  then SSAO_APPLY       that term averaged over 4 x 4 pixels of the same surface (one tile of the search's directions, so that no pattern is left) and multiplied into the picture
// Left out: the player's weapon (its own depth range) and the sky, both as pixels and as what stands in the way.
// Constants: src = (debug picture, level, the level's corner in the depth image), k0 = (strength, radius, near plane, tan(vertical fov / 2)), k1 = (the world viewport's depth range min and
// max, fade start and end in world units), k2 = (the view rectangle: left, top, width, height in pixels).
#pragma once
#include <stdio.h>

#define SSAO_LEVELS 5
enum { SSAO_PS_DEPTH, SSAO_PS_AO, SSAO_PS_APPLY, SSAO_PS_COUNT };
#define SSAO_DEPTH_W(w) ((w) + (w) / 2 + 2) // the depth image for a picture of w x h
#define SSAO_DEPTH_H(h) ((h) + 16)

// where level l of a w x h view lies in the depth image: left, top, right, bottom (the shaders' at() finds the same places)
static inline void ssao_level_rect(int w, int h, int l, int r[4])
{
	const int hm = (h + 15) & ~15;
	r[0] = l ? w : 0;
	r[1] = l ? hm - (hm >> (l - 1)) : 0;
	r[2] = r[0] + ((w + (1 << l) - 1) >> l);
	r[3] = r[1] + ((h + (1 << l) - 1) >> l);
}

static const char SSAO_HEAD[] =
	"cbuffer R : register(CB) { float4 src; float4 k0; float4 k1; float4 k2; };\n"
	"static const float WEAPON = 2e6, SKY = 1e6;\n"; // (distances no surface has)

static const char SSAO_DEPTH[] =
	"#if MS\n"
	"Texture2DMS<float> dz : register(t1);\n"
	"float D(int2 p) { return dz.Load(p, 0); }\n"
	"#else\n"
	"Texture2D<float> dz : register(t1);\n"
	"float D(int2 p) { return dz.Load(int3(p, 0)); }\n"
	"#endif\n"
	"float lin(float d) { return d < k1.x + 1e-5 ? WEAPON : d > 0.99999 ? SKY : k0.z / max(1.0 - saturate((d - k1.x) / max(k1.y - k1.x, 1e-6)), 1e-6); }\n"
	"float Z(int2 q) { return lin(D(int2(k2.xy) + min(q, int2(k2.zw) - 1))); }\n"
	"float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
	"  int2 p = int2(pos.xy) - int2(src.zw); int l = int(src.y);\n"
	"  if (l == 0) return Z(p);\n"
	// a smaller level: the block's far surfaces count, the near ones only when they are not much nearer (a thin thing in front does not become a wall). At most 4 x 4 of its pixels are read.
	"  int st = max(1, (1 << l) >> 2), n = min(4, 1 << l), x, y; p <<= l; float far = -1.0, s = 0.0, w = 0.0;\n"
	"  [loop] for (y = 0; y < n; y++) [loop] for (x = 0; x < n; x++) { float z = Z(p + int2(x, y) * st); if (z < SKY) far = max(far, z); }\n"
	"  if (far < 0.0) return SKY;\n"
	"  float range = 0.75 * k0.y;\n"
	"  [loop] for (y = 0; y < n; y++) [loop] for (x = 0; x < n; x++) {\n"
	"    float z = Z(p + int2(x, y) * st), wz = z < SKY ? saturate((far - z) * (-1.0 / (0.615 * range)) + 0.385 / 0.615 + 1.0) : 0.0;\n"
	"    s += z * wz; w += wz;\n"
	"  }\n"
	"  return s / w;\n"
	"}\n";

#define SSAO_AT \
	"int2 at(int2 q, int l) { int hm = (int(k2.w) + 15) & ~15; return l == 0 ? q : int2(int(k2.z), hm - (hm >> (l - 1))) + (q >> l); }\n" \
	"float Z(int2 q) { return zt.Load(int3(clamp(q, 0, int2(k2.zw) - 1), 0)); }\n"

static const char SSAO_AO[] =
	"Texture2D<float> zt : register(t1);\n" SSAO_AT
	"static const float PI = 3.14159265;\n"
	"float acosf(float x) { float r = (-0.156583 * abs(x) + PI * 0.5) * sqrt(max(0.0, 1.0 - abs(x))); return x >= 0.0 ? r : PI - r; }\n"
	"float3 vpos(float2 px, float z) { float2 n = px / k2.zw * 2.0 - 1.0; return float3(n.x * k0.w * (k2.z / k2.w) * z, -n.y * k0.w * z, z); }\n"
	// how far up the horizon one sample lifts it: `low` (the horizon of the surface itself) for one outside the radius or the picture
	"float horizon(int2 p, float2 o, float3 P, float3 V, float low, float mul, float add) {\n"
	"  int l = int(clamp(log2(length(o)) - 4.3, 0.0, LEVELS - 1.0)); int2 q = p + int2(round(o));\n"
	"  if (any(q < 0) || any(q >= int2(k2.zw))) return low;\n"
	"  float z = zt.Load(int3(at(q, l), 0)); if (z >= SKY) return low;\n"
	"  float3 v = vpos((float2(q >> l) + 0.5) * float(1 << l), z) - P; float len = length(v);\n" // (the middle of the texel: where its distance is right on a slope)
	"  return lerp(low, dot(v / len, V), saturate(len * mul + add));\n"
	"}\n"
	"float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
	"  int2 p = int2(pos.xy) - int2(k2.xy); float z = Z(p);\n"
	"  if (z >= k1.w) return float4(1.0, min(z, 6e4), 0, 1);\n"
	// the surface's normal from the four neighbours: the ones over an edge count little
	"  float zl = Z(p - int2(1, 0)), zr = Z(p + int2(1, 0)), zt_ = Z(p - int2(0, 1)), zb = Z(p + int2(0, 1));\n"
	"  float4 e = float4(zl, zr, zt_, zb) - z; float2 sl = float2(e.y - e.x, e.w - e.z) * 0.5;\n"
	"  e = saturate(1.25 - min(abs(e), abs(e + float4(sl.x, -sl.x, sl.y, -sl.y))) / (z * 0.011));\n"
	"  float2 c = float2(p) + 0.5; float3 P = vpos(c, z);\n"
	"  float3 L = normalize(vpos(c - float2(1, 0), zl) - P), R = normalize(vpos(c + float2(1, 0), zr) - P), T = normalize(vpos(c - float2(0, 1), zt_) - P), B = normalize(vpos(c + float2(0, 1), zb) - P);\n"
	"  float4 a = saturate(float4(e.x * e.z, e.z * e.y, e.y * e.w, e.w * e.x) + 0.01);\n"
	"  float3 N = normalize(a.x * cross(L, T) + a.y * cross(T, R) + a.z * cross(R, B) + a.w * cross(B, L)); if (dot(N, P) > 0.0) N = -N;\n"
	"  P *= 0.9998; float3 V = normalize(-P);\n" // (a little towards the camera: the depth's own steps are no occluders)
	"  float ppu = 0.5 * k2.w / (k0.w * z), rpx = min(k0.y * ppu, 0.3 * k2.w), r = rpx / ppu;\n" // (pixels in a world unit here; the radius in pixels, at most a third of the picture)
	"  float mul = -1.0 / (0.615 * r), add = 0.385 / 0.615 + 1.0;\n"
	// one direction (both ways along it) for each pixel, a different one for each of a 4 x 4 tile, and four offsets of the steps along it; the blur brings the tile together
	"  float phi = (float((((p.x + p.y) & 3) << 2) | (p.x & 3)) + 0.5) / 16.0 * PI, off = (float((p.y - p.x) & 3) + 0.5) / 4.0; float2 cs = float2(cos(phi), sin(phi));\n"
	"  float3 dir = float3(cs, 0.0), od = dir - dot(dir, V) * V, ax = normalize(cross(od, V)), pn = N - ax * dot(N, ax);\n"
	"  float pl = length(pn), cn = saturate(dot(pn, V) / pl), n = sign(dot(od, pn)) * acosf(cn), low0 = cos(n + PI * 0.5), low1 = cos(n - PI * 0.5), h0 = low0, h1 = low1;\n"
	"  [unroll] for (int j = 0; j < STEPS; j++) {\n"
	"    float t = (j + off) / STEPS; float2 o = float2(cs.x, -cs.y) * (t * t * rpx + 1.3);\n"
	"    h0 = max(h0, horizon(p, o, P, V, low0, mul, add)); h1 = max(h1, horizon(p, -o, P, V, low1, mul, add));\n"
	"  }\n"
	"  float a0 = -acosf(h1), a1 = acosf(h0), vis = pl * ((cn + 2.0 * a0 * sin(n) - cos(2.0 * a0 - n)) + (cn + 2.0 * a1 * sin(n) - cos(2.0 * a1 - n))) / 4.0;\n"
	// (not cut off at 1 here: a direction by itself can give more than its part, only the average over the tile is the part of the sky)
	"  return float4(lerp(max(vis, 0.0), 1.0, saturate((z - k1.z) / max(k1.w - k1.z, 1.0))), min(z, 6e4), 0, 1);\n"
	"}\n";

static const char SSAO_APPLY[] =
	"Texture2D t0 : register(t0); Texture2D<float> zt : register(t1); Texture2D<float2> t2 : register(t2);\n" SSAO_AT
	"float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
	"  int2 s = int2(pos.xy), p = s - int2(k2.xy); float4 c = t0.Load(int3(s, 0)); float z = Z(p);\n"
	"  if (src.x > 2.5) return float4(1, 0, 0, 1);\n"
	"  if (src.x > 1.5) return z >= WEAPON ? float4(1, 0, 1, 1) : z >= SKY ? float4(0, 1, 1, 1) : float4(frac(z / 256.0).xxx, 1);\n" // (QA, [display] ssao_debug=2)
	"  if (z >= SKY) return c;\n"
	// the plane through this pixel (the smaller of the two steps on each axis: not over an edge): a neighbour counts when it lies on it
	"  float2 g0 = float2(z - Z(p - int2(1, 0)), z - Z(p - int2(0, 1))), g1 = float2(Z(p + int2(1, 0)) - z, Z(p + int2(0, 1)) - z);\n"
	"  float2 g = clamp(abs(g0) < abs(g1) ? g0 : g1, -0.05 * z, 0.05 * z); float sum = 0.0, w = 0.0, tol = 1.0 / (0.012 * z + 0.3);\n"
	"  [unroll] for (int y = -2; y <= 2; y++) [unroll] for (int x = -2; x <= 2; x++) {\n"
	"    int2 q = p + int2(x, y); if (any(q < 0) || any(q >= int2(k2.zw))) continue;\n"
	"    float2 a = t2.Load(int3(q + int2(k2.xy), 0));\n"
	"    float k = (abs(x) == 2 ? 0.5 : 1.0) * (abs(y) == 2 ? 0.5 : 1.0) * saturate(1.5 - abs(a.y - z - dot(g, float2(x, y))) * tol);\n" // (the half weights at the border: 5 x 5 pixels hold each direction of the 4 x 4 tile once)
	"    sum += a.x * k; w += k;\n"
	"  }\n"
	"  float vis = w > 1e-4 ? saturate(sum / w) : 1.0;\n"
	// light that bounces between bright surfaces takes some of the darkness away again (the fit of the 2016 paper; the picture's own colour, made linear, stands in for the surface's).
	// The picture is in display values, so the term as it is darkens it as the 2.2nd power (XeGTAO's own) would darken light
	"  float3 al = saturate(c.rgb * c.rgb), v3 = max(vis.xxx, ((vis * (2.0404 * al - 0.3324) + (-4.7951 * al + 0.6417)) * vis + (2.7552 * al + 0.6903)) * vis);\n"
	"  v3 = lerp(1.0, v3, k0.x);\n"
	"  if (src.x > 0.5) return float4(v3, 1);\n" // (QA, ssao_debug=1: what the picture is multiplied with)
	"  return float4(c.rgb * v3, c.a);\n"
	"}\n";

// the source of a pass's shader (ms: the scene depth is multisampled; cb: the constant buffer's register in this back end)
static inline const char *ssao_source(int ps, int ms, const char *cb, char *out, size_t size)
{
	snprintf(out, size, "#define MS %d\n#define CB %s\n#define LEVELS %d\n#define STEPS 8\n%s%s", ms, cb, SSAO_LEVELS, SSAO_HEAD,
			 ps == SSAO_PS_DEPTH ? SSAO_DEPTH : ps == SSAO_PS_AO ? SSAO_AO : SSAO_APPLY);
	return out;
}
