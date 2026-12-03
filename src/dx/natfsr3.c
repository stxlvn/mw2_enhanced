// FSR 3 (AMD FidelityFX upscaler) and DLSS on the native Direct3D 12 renderer ([display] fsr3=1 or dlss=1 with directx12=1; fsr3_dir / dlss_dir = the folder with the upscaler's DLLs).
//
// Each view the engine draws (one, or the split screen's two players) is upscaled on its own, the way AMD and NVIDIA mean their upscalers to be used: one FSR 3 context or DLSS feature
// per view, each with its own history, camera and jitter sequence (research 2026-12-01: FSR's dispatch has no input offsets and a context keeps one history; NVIDIA's Streamline runs one
// DLSS instance per viewport; OptiScaler copies a sub-rectangle to (0, 0) before FSR reads it). When a view's 2D list starts (native.c native_final2d_entry -> natboot.c hud_begin ->
// nat12.c nat_upscale_now) natfsr3_upscale records on the renderer's own command list, for that view:
//   1. its rectangle of the picture is copied into a texture of its own (one view: the picture itself is read);
//   2. the game's depth (multisampled, not readable) is copied and the view's rectangle converted to an R32_FLOAT texture, mapped to 0..1 over the world viewport's depth range;
//   3. the camera's motion vectors, from that depth and the matrix that takes this frame's clip space to the previous frame's (a compute pass), refined where things move by themselves;
//   4. FSR 3's or DLSS's evaluation with the colour, the depth, the vectors, the view's sub-pixel jitter and the frame time;
//   5. the output is copied into the view's rectangle of the image the 2D passes draw into (the HUD is drawn after, at the output size).
// The jitter is put into every 3D matrix the view's draws upload (ng_draw_hook in natdraw12.c: clip.xy += jitter * clip.w), in the view's own pixels. The game renders the world camera
// relative: its view-projection (c0..c3) has no translation and each object's matrix (c4..c7) is relative to the eye (QA dump 2026-12-01, the museum and the airport). The eye is taken
// from the world surfaces' matrices (no rotation, translation = -eye, as IW3's R_Set3D sets it: xoxor4d's iw3xo), and the eye's movement is folded into the previous frame's matrix
// (clip_prev = M_prev . T(eye - eye_prev) . M^-1 . clip, as Unity HDRP and the Luma framework do for camera-relative engines). A world-space view-projection (some effects upload one) is
// turned into the same form. Until then the matrix was only taken with a translation (c3.w != 0), so a camera-relative frame had no vectors and a history reset every frame, and the
// split screen's half-height viewports were never matched (no jitter, no camera).
#define COBJMACROS
#include "nat12x.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "natgfx.h"
#include "../log.h"
#include "../settings.h"
#include "ffx_api.h"
#include "sm6_gen.h" // (shader model 6 shaders, DXIL built by tools/gen_sm6.py)
#include "ffx_upscale.h"
#include "dx12/ffx_api_dx12.h"

#define NV 2 // the views: one, or the split screen's two players

typedef struct {
	UINT rx, ry, rw, rh;     // the view's rectangle of the game's picture (render pixels)
	UINT ox, oy, ow, oh;     // and of the output
	unsigned last_used;      // S.frame of its last upscale (draws are matched to the view while it is in use)
	int made;                // the context (FSR 3) and the textures exist for rw x rh -> ow x oh
	ffxContext ctx;
	int phase_count;
	ID3D12Resource *color, *out, *depth, *motion, *block, *motion2, *mv_final;
	ID3D12Resource *luma[2]; // the refinement's luminance of the picture (render size, half floats): this frame's and the previous frame's, in turn (luma_cur: this frame's)
	D3D12_RESOURCE_STATES color_state;
	int out_state, depth_state, motion_state, luma_state[2], luma_cur, prev_valid, block_ok, m2_ok;
	// what this frame's draws showed: a camera-relative view-projection and the votes for the eye, or a world-space view-projection
	float m_rel[16], m_abs[16];
	int rel_ok, abs_ok;
	float rel_minz, rel_maxz, abs_minz, abs_maxz;
	float eye_t[6][3];
	unsigned eye_n[6];
	// the camera of this frame and of the one before, camera relative (clip = m . (x - eye, 1)), without the jitter
	float m_new[16], m_prev[16];
	double eye_new[3], eye_prev[3];
	int new_ok, prev_ok, upscaled, rel_space;
	float minz, maxz;
	// the jitter in the view's render pixels: this frame's (jit_used: the view's draws got it) and the previous frame's
	float jx, jy, pjx, pjy;
	int jit_used;
	unsigned frame; // the view's own upscale count (its jitter sequence, its first frame)
	unsigned held_seen; // natfsr3_frames_held when the view was upscaled last
	LARGE_INTEGER last_tick;
	unsigned n_frames, n_mv, n_reset, n_rel;
	int eye_told, dl_ok;
	int fails; // the view could not be made for its sizes: after 3 tries it is stretched without trying again (each try waits for the GPU)
	// FSR 3's reactive mask (natfsr3_fx): the view's picture before the game's late 3D effects (a copy), the mask made from it and the picture after them
	ID3D12Resource *opaque, *reactive;
	D3D12_RESOURCE_STATES opaque_state, reactive_state;
	unsigned opaque_frame, mask_frame; // S.frame + 1 of the copy and of the mask (0: none)
	unsigned n_mask, masks_made; // (masks_made: the QA dumps count these)
	int seq_k; // QA (FSR3_SEQDUMP): this frame is the k-th of the sequence whose input and output its upscale writes (0: not one)
	int objn; // the moving objects drawn into S.objmv for this frame (natdraw12.c nd_object_motion): their pixels' vectors replace the camera's
} view_t;
static view_t V[NV];

static struct {
	int tried, ok;
	HMODULE dll;
	PfnFfxCreateContext create;
	PfnFfxDestroyContext destroy;
	PfnFfxDispatch dispatch;
	PfnFfxQuery query;
	ID3D12Device *dev;
	UINT iw, ih, w, h;     // the game's picture (render size), the output size
	ID3D12Resource *dcopy; // a readable copy of the game's depth (made again for each view: the second view's world is drawn after the first view's upscale)
	UINT dcopy_w, dcopy_h, dcopy_samples;
	DXGI_FORMAT dcopy_fmt;
	int dcopy_state;
	ID3D12RootSignature *rs, *rs_mv, *rs_rf;
	ID3D12PipelineState *pso_ms, *pso_1, *pso_mv, *pso_rfa, *pso_rfb, *pso_rfl;
	int refine;
	int sm6; // the camera vectors' pass is the shader model 6.2 one
	ID3D12PipelineState *pso_mv5; // (QA: its shader model 5 version, kept for MW2COOP_MVDUMP's A/B)
	nat_image *objmv; // the moving objects' velocity (the picture's size, R16G16 float, 32768 = none): natdraw12.c draws it, motion_pass takes it
	int objmv_on, objmv_ran[2]; // MW2COOP_NOOBJMV=1: off (an A/B); which views drew it this frame
	unsigned frame; // presents since the upscaler was made
	LARGE_INTEGER freq;
} S;

unsigned natfsr3_frames_held; // (natdraw12.c nd_pipelines_hold) frames not shown; a view's next upscale starts a new history (the frame left draws out)

static float g_cam_a, g_cam_bw;
extern float nd_lod_bias; // natdraw11.c: the world pass's texture LOD bias

// the depth of the view's rectangle (P.zw: its corner in the game's picture), mapped to 0..1 over the world viewport's range (P.x, P.y)
static const char depth_cs_ms[] =
	"cbuffer C : register(b0) { float4 P; };\n"
	"Texture2DMS<float> src : register(t0);\n"
	"RWTexture2D<float> dst : register(u0);\n"
	"[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"  uint w, h;\n"
	"  dst.GetDimensions(w, h);\n"
	"  if (id.x >= w || id.y >= h) return;\n"
	"  dst[id.xy] = saturate((src.Load(int2(id.xy) + int2(P.zw), 0) - P.x) * P.y);\n"
	"}\n";
static const char depth_cs_1[] =
	"cbuffer C : register(b0) { float4 P; };\n"
	"Texture2D<float> src : register(t0);\n"
	"RWTexture2D<float> dst : register(u0);\n"
	"[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"  uint w, h;\n"
	"  dst.GetDimensions(w, h);\n"
	"  if (id.x >= w || id.y >= h) return;\n"
	"  dst[id.xy] = saturate((src.Load(int3(int2(id.xy) + int2(P.zw), 0)) - P.x) * P.y);\n"
	"}\n";

// motion vectors of the camera (see src/fsr3.c): in render pixels, from the current pixel to where the same surface point was in the previous frame, without any jitter
static const char mv_cs[] =
	"cbuffer C : register(b0) { float4 T0; float4 T1; float4 T2; float4 T3; float4 P; float4 Q; };\n"
	"Texture2D<float> depth : register(t0);\n"
	"Texture2D<float2> obj : register(t1);\n" // the moving objects' (Q.w > 0.5; at the view's corner Q.yz of the picture)
	"RWTexture2D<float2> mv : register(u0);\n"
	"[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)\n"
	"{\n"
	"  uint w, h;\n"
	"  depth.GetDimensions(w, h);\n"
	"  if (id.x >= w || id.y >= h) return;\n"
	"  float z = (depth.Load(int3(id.xy, 0)) - P.x) * P.y;\n"
	"  float2 ndc = float2((id.x + 0.5) / w * 2.0 - 1.0, 1.0 - (id.y + 0.5) / h * 2.0);\n"
	"  ndc.x -= 2.0 * P.z / w;\n"
	"  ndc.y += 2.0 * P.w / h;\n"
	"  float4 v = float4(ndc, z, 1.0);\n"
	"  float4 pc = v.x * T0 + v.y * T1 + v.z * T2 + v.w * T3;\n"
	"  float2 r = float2(0.0, 0.0);\n"
	"  if (pc.w > 1e-6 && z > 0.0) {\n"
	"    float2 pn = pc.xy / pc.w;\n"
	"    r = float2((pn.x - ndc.x) * 0.5 * w, -(pn.y - ndc.y) * 0.5 * h);\n"
	"  }\n"
	"  if (Q.w > 0.5) {\n"
	"    float2 o = obj.Load(int3(int2(id.xy) + int2(Q.yz), 0));\n"
	"    if (o.x < 30000.0) r = o;\n"
	"  }\n"
	"  mv[id.xy] = r * Q.x;\n"
	"}\n";

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ motion refinement
// The same passes as src/fsr3.c (Direct3D 9 on 12; see the long comment there): the camera's vectors move every pixel as if it were the static world, so where the previous picture, moved by
// them, does not match the current one (a walking soldier, the weapon) a block search finds a vector of the object's own. Strict mode (settings fsr3_refine=1, the default) only takes
// one near the camera, clearly better than the camera's and at least 1.5 pixels away from it; 2 = classic (every block, quarter pixels); 0 = the camera's vectors only.
// Faster since 2026-12-02 (owner: "optimise FSR and DLSS for more fps"; the same search and choices): the picture's luminance is made once per frame into a half-float texture
// (it read the colour and worked out the luminance at every tap) and kept for the next frame in place of a copy of the colour picture; a block's 64 pixels are read once
// (they were read again for each of its 99 candidates); the previous picture's bilinear reads are one filtered fetch (four loads).
#define HLSL(...) #__VA_ARGS__
static const char rf_common[] = HLSL(
	cbuffer C : register(b0) { uint iw; uint ih; float jcx; float jcy; float jpx; float jpy; float thr; float pad; float dgate; float ratio; float absmax; float minmag; };
	Texture2D<float> cur : register(t0);
	Texture2D<float> prv : register(t1);
	Texture2D<float2> cam : register(t2);
	Texture2D<float> dep : register(t3);
	RWTexture2D<uint> blk : register(u0);
	RWTexture2D<float2> outmv : register(u1);
	SamplerState lin : register(s0);
	float nearest(int2 org)
	{
		float d = 2.0;
		for (int y = 0; y < 8; y += 4)
			for (int x = 0; x < 8; x += 4)
				d = min(d, dep.Load(int3(clamp(org + int2(x, y), int2(0, 0), int2(iw - 1, ih - 1)), 0)));
		return d;
	}
	float curL(int2 p) { p = clamp(p, int2(0, 0), int2(iw - 1, ih - 1)); return cur.Load(int3(p, 0)); }
	float prvL(int2 p) { p = clamp(p, int2(0, 0), int2(iw - 1, ih - 1)); return prv.Load(int3(p, 0)); }
	float prvB(float2 pos) { return prv.SampleLevel(lin, pos / float2(iw, ih), 0); }
);
static const char rf_a_main[] = HLSL(
	static float cb[64];
	void load_block(int2 org)
	{
		[unroll] for (int y = 0; y < 8; y++)
			[unroll] for (int x = 0; x < 8; x++)
				cb[y * 8 + x] = curL(org + int2(x, y));
	}
	float sad(int2 org, int2 off)
	{
		float s = 0.0;
		[unroll] for (int y = 0; y < 8; y++)
			[unroll] for (int x = 0; x < 8; x++)
				s += abs(cb[y * 8 + x] - prvL(org + int2(x, y) + off));
		return s / 64.0;
	}
	float sadb(int2 org, float2 mv)
	{
		float s = 0.0;
		[unroll] for (int y = 0; y < 8; y++)
			[unroll] for (int x = 0; x < 8; x++)
				s += abs(cb[y * 8 + x] - prvB(float2(org + int2(x, y)) + 0.5 + mv));
		return s / 64.0;
	}
	float sad4(int2 org, int2 off)
	{
		float s = 0.0;
		[unroll] for (int y = 0; y < 8; y += 2)
			[unroll] for (int x = 0; x < 8; x += 2)
				s += abs(cb[y * 8 + x] - prvL(org + int2(x, y) + off));
		return s / 16.0;
	}
	[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
	{
		uint bw = (iw + 7) / 8;
		uint bh = (ih + 7) / 8;
		if (id.x >= bw || id.y >= bh) return;
		int2 org = int2(id.xy) * 8;
		float2 jd = float2(jpx - jcx, jpy - jcy);
		float2 mvc = cam.Load(int3(min(org + 4, int2(iw - 1, ih - 1)), 0));
		int2 base = int2(round(mvc + jd));
		uint res = 0xFFFFFFFF;
		if (nearest(org) >= dgate) { blk[id.xy] = res; return; }
		load_block(org);
		float sad0 = sadb(org, mvc + jd);
		if (sad0 > thr) {
			float best = sad4(org, base);
			int2 bestr = int2(0, 0);
			for (int dy = -16; dy <= 16; dy += 4)
				for (int dx = -16; dx <= 16; dx += 4) {
					float c = sad4(org, base + int2(dx, dy)) + 0.0004 * (abs(dx) + abs(dy));
					if (c < best) { best = c; bestr = int2(dx, dy); }
				}
			best = sad(org, base + bestr);
			for (int st = 2; st >= 1; st--) {
				int2 c0 = bestr;
				for (int ey = -1; ey <= 1; ey++)
					for (int ex = -1; ex <= 1; ex++) {
						int2 r = c0 + int2(ex, ey) * st;
						float c = sad(org, base + r);
						if (c < best) { best = c; bestr = r; }
					}
			}
			if (best < ratio * sad0 && best < absmax) {
				float2 cand = float2(base + bestr) - jd;
				float2 dv = abs(cand - mvc);
				if (max(dv.x, dv.y) >= minmag)
					res = f32tof16(cand.x) | (f32tof16(cand.y) << 16);
			}
		}
		blk[id.xy] = res;
	}
);
static const char rf_l_main[] = HLSL(
	cbuffer C : register(b0) { uint iw; uint ih; float jcx; float jcy; float jpx; float jpy; float thr; float pad; float dgate; float ratio; float absmax; float minmag; };
	Texture2D<float4> col : register(t0);
	RWTexture2D<float> lo : register(u1);
	[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
	{
		if (id.x >= iw || id.y >= ih) return;
		lo[id.xy] = dot(col.Load(int3(id.xy, 0)).rgb, float3(0.299, 0.587, 0.114));
	}
);
static const char rf_b_main[] = HLSL(
	float err(int2 p, float2 mv, float2 jd)
	{
		float e = 0.0;
		for (int y = -1; y <= 1; y++)
			for (int x = -1; x <= 1; x++) {
				int2 q = p + int2(x, y);
				e += abs(curL(q) - prvB(float2(q) + 0.5 + mv + jd));
			}
		return e / 9.0;
	}
	[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
	{
		if (id.x >= iw || id.y >= ih) return;
		float2 jd = float2(jpx - jcx, jpy - jcy);
		float2 mvc = cam.Load(int3(id.xy, 0));
		float2 best = mvc;
		if (dep.Load(int3(id.xy, 0)) >= dgate) { outmv[id.xy] = mvc; return; }
		uint bw = (iw + 7) / 8;
		uint bh = (ih + 7) / 8;
		int2 b = int2(id.xy / 8);
		bool any = false;
		for (int qy = -1; qy <= 1; qy++)
			for (int qx = -1; qx <= 1; qx++)
				if (blk[clamp(b + int2(qx, qy), int2(0, 0), int2(bw - 1, bh - 1))] != 0xFFFFFFFF) any = true;
		if (!any) { outmv[id.xy] = mvc; return; }
		float be = err(int2(id.xy), mvc, jd);
		bool dyn = false;
		if (be > thr * 0.5) {
			for (int oy = -1; oy <= 1; oy++)
				for (int ox = -1; ox <= 1; ox++) {
					int2 bb = clamp(b + int2(ox, oy), int2(0, 0), int2(bw - 1, bh - 1));
					uint v = blk[bb];
					if (v != 0xFFFFFFFF) {
						float2 cand = float2(f16tof32(v & 0xFFFF), f16tof32(v >> 16));
						float e = err(int2(id.xy), cand, jd);
						if (e < be * 0.75 - 0.002 && e < absmax) { be = e; best = cand; dyn = true; }
					}
				}
			if (dyn && pad > 0.5) {
				float step = 0.5;
				for (int it = 0; it < 2; it++) {
					float2 c = best;
					for (int sy = -1; sy <= 1; sy++)
						for (int sx = -1; sx <= 1; sx++) {
							if (sx == 0 && sy == 0) continue;
							float2 cand = c + float2(sx, sy) * step;
							float e = err(int2(id.xy), cand, jd);
							if (e < be) { be = e; best = cand; }
						}
					step *= 0.5;
				}
			}
		}
		outmv[id.xy] = best;
	}
);

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ DLSS ([display] dlss=1)
// NVIDIA's DLSS Super Resolution through mw2coop_dlss.dll (src/dlss: the mod's bridge, built apart from NVIDIA's SDK): the same inputs as FSR 3's (color, depth mapped to 0..1, motion vectors in
// render pixels without jitter, the jitter) and the same output; everything before and after it is shared with FSR 3. The output is sharpened by RCAS (nat12.c) as src/fsr3.c does (natfsr3_dlss_sharpness).
typedef void (*dl_log_t)(const char *);
static struct {
	HMODULE dll;
	int (*init)(void *, const wchar_t *, const wchar_t *, dl_log_t);
	int (*create)(void *, unsigned, unsigned, unsigned, unsigned, unsigned);
	int (*eval)(void *, void *, void *, void *, void *, float, float, int, float);
	unsigned (*last)(void);
	void (*set_preset)(unsigned);
	int (*create_view)(int, void *, unsigned, unsigned, unsigned, unsigned, unsigned); // (a bridge from 2026-12-01 on: one feature per view)
	int (*eval_view)(int, void *, void *, void *, void *, void *, float, float, int, float);
} DL;

static void dl_log(const char *m)
{
	// (NGX's own lines end with a line break, and the bridge passes them on: a blank line after each one in the log; NGXLoadFromPath failing is NGX trying its places
	// for a DLSS file one by one, 34 lines at a tester's start, 2026-12-02: left out)
	if (strstr(m, "NGXLoadFromPath failed"))
		return;
	size_t n = strlen(m);
	while (n && (m[n - 1] == '\n' || m[n - 1] == '\r'))
		n--;
	log_printf("dlss: %.*s", (int)n, m);
}

static int dlss_setup(void)
{
	const char *dir = settings_dlss_dir();
	char path[MAX_PATH];
	snprintf(path, sizeof(path), "%s\\mw2coop_dlss.dll", dir);
	SetDllDirectoryA(dir);
	DL.dll = LoadLibraryA(path);
	SetDllDirectoryA(NULL);
	if (!DL.dll) {
		log_printf("dlss: %s could not be loaded (error %lu): set [display] dlss_dir to the folder with mw2coop_dlss.dll and NVIDIA's nvngx_dlss.dll (src/dlss/README.md)", path, GetLastError());
		return 0;
	}
	DL.init = (int (*)(void *, const wchar_t *, const wchar_t *, dl_log_t))(void *)GetProcAddress(DL.dll, "dlss_bridge_init");
	DL.create = (int (*)(void *, unsigned, unsigned, unsigned, unsigned, unsigned))(void *)GetProcAddress(DL.dll, "dlss_bridge_create");
	DL.eval = (int (*)(void *, void *, void *, void *, void *, float, float, int, float))(void *)GetProcAddress(DL.dll, "dlss_bridge_evaluate");
	DL.last = (unsigned (*)(void))(void *)GetProcAddress(DL.dll, "dlss_bridge_last_result");
	DL.set_preset = (void (*)(unsigned))(void *)GetProcAddress(DL.dll, "dlss_bridge_set_preset");
	DL.create_view = (int (*)(int, void *, unsigned, unsigned, unsigned, unsigned, unsigned))(void *)GetProcAddress(DL.dll, "dlss_bridge_create_view");
	DL.eval_view = (int (*)(int, void *, void *, void *, void *, void *, float, float, int, float))(void *)GetProcAddress(DL.dll, "dlss_bridge_evaluate_view");
	if (!DL.init || !DL.create || !DL.eval) {
		log_printf("dlss: %s lacks the bridge functions", path);
		return 0;
	}
	wchar_t wdir[MAX_PATH] = L"", wdata[MAX_PATH] = L"";
	MultiByteToWideChar(CP_ACP, 0, dir, -1, wdir, MAX_PATH);
	GetTempPathW(MAX_PATH, wdata);
	if (!DL.init(S.dev, wdir, wdata, dl_log)) {
		log_printf("dlss: NVIDIA's NGX could not be started or DLSS is not available on this GPU or driver (a GeForce RTX card and a current driver are needed); see the lines above");
		return 0;
	}
	log_printf("dlss: NGX is up (%s; %s)", path, DL.create_view ? "one DLSS feature per view" : "one DLSS feature: an older bridge, the split screen's second view is stretched");
	return 1;
}

// the view's DLSS evaluation (its own feature through dlss_bridge_create_view / _evaluate_view; an older bridge has one feature, view 0's)
static int dlss_dispatch(ID3D12GraphicsCommandList *l, int v, view_t *w, ID3D12Resource *color, float jx, float jy, int reset, float dt_ms)
{
	static int bad, told_old;
	if (!DL.create_view && v != 0) {
		if (!told_old++)
			log_printf("dlss: this mw2coop_dlss.dll has one DLSS feature (a bridge from before 2026-12-01): the split screen's second view is stretched instead; the bridge of this version has one per view");
		return 0;
	}
	if (!w->dl_ok) {
		const unsigned preset = settings_dlss_preset_number(settings_dlss_preset()); // (empty = K, "auto" = NVIDIA's choice for the size: settings.c)
		if (DL.set_preset)
			DL.set_preset(preset);
		const int made = DL.create_view ? DL.create_view(v, l, w->rw, w->rh, w->ow, w->oh, 0) : DL.create(l, w->rw, w->rh, w->ow, w->oh, 0);
		if (!made) {
			if (bad++ < 5)
				log_printf("dlss: the feature of view %d could not be created (NGX result 0x%08x)", v, DL.last ? DL.last() : 0u);
			return 0;
		}
		w->dl_ok = 1;
	}
	ID3D12Resource *mv = w->mv_final ? w->mv_final : w->motion;
	const int ok = DL.eval_view ? DL.eval_view(v, l, color, w->depth, mv, w->out, jx, jy, reset, dt_ms) : DL.eval(l, color, w->depth, mv, w->out, jx, jy, reset, dt_ms);
	if (!ok) {
		if (bad++ < 5)
			log_printf("dlss: evaluation of view %d failed (NGX result 0x%08x)", v, DL.last ? DL.last() : 0u);
		return 0;
	}
	return 1;
}

static void message(uint32_t type, const wchar_t *text)
{
	log_printf("natfsr3: ffx %s: %ls", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

static struct FfxApiResource ffx_res(ID3D12Resource *r, UINT w, UINT h, uint32_t format, uint32_t usage, uint32_t state)
{
	struct FfxApiResource x;
	memset(&x, 0, sizeof(x));
	x.resource = r;
	x.state = state;
	x.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
	x.description.format = format;
	x.description.width = w;
	x.description.height = h;
	x.description.depth = 1;
	x.description.mipCount = 1;
	x.description.flags = FFX_API_RESOURCE_FLAGS_NONE;
	x.description.usage = usage;
	return x;
}

static ID3D12Resource *make_texture(const D3D12_RESOURCE_DESC *rd)
{
	D3D12_HEAP_PROPERTIES hp;
	memset(&hp, 0, sizeof(hp));
	hp.Type = D3D12_HEAP_TYPE_DEFAULT;
	ID3D12Resource *res = NULL;
	HRESULT hr = ID3D12Device_CreateCommittedResource(S.dev, &hp, D3D12_HEAP_FLAG_NONE, rd, D3D12_RESOURCE_STATE_COMMON, NULL, &IID_ID3D12Resource, (void **)&res);
	if (FAILED(hr)) {
		static int told;
		if (told++ < 12)
			log_printf("natfsr3: texture %llux%u format %d: CreateCommittedResource hr %lx", (unsigned long long)rd->Width, rd->Height, (int)rd->Format, (unsigned long)hr);
	}
	return SUCCEEDED(hr) ? res : NULL;
}

static ID3D12Resource *make_simple(UINT w, UINT h, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags)
{
	D3D12_RESOURCE_DESC rd;
	memset(&rd, 0, sizeof(rd));
	rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	rd.Width = w;
	rd.Height = h;
	rd.DepthOrArraySize = 1;
	rd.MipLevels = 1;
	rd.Format = fmt;
	rd.SampleDesc.Count = 1;
	rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	rd.Flags = flags;
	return make_texture(&rd);
}

typedef HRESULT(WINAPI *compile_t)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, ID3DBlob **, ID3DBlob **);

static ID3D12PipelineState *make_compute_pso(compile_t compile, const char *src, ID3D12RootSignature *rs)
{
	ID3DBlob *code = NULL, *err = NULL;
	HRESULT hr = compile(src, strlen(src), NULL, NULL, NULL, "main", "cs_5_0", 0, 0, &code, &err);
	if (FAILED(hr) || !code) {
		log_printf("natfsr3: a compute shader did not compile (hr %lx): %.200s", (unsigned long)hr, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
		return NULL;
	}
	D3D12_COMPUTE_PIPELINE_STATE_DESC pd;
	memset(&pd, 0, sizeof(pd));
	pd.pRootSignature = rs;
	pd.CS.pShaderBytecode = ID3D10Blob_GetBufferPointer(code);
	pd.CS.BytecodeLength = ID3D10Blob_GetBufferSize(code);
	ID3D12PipelineState *pso = NULL;
	hr = ID3D12Device_CreateComputePipelineState(S.dev, &pd, &IID_ID3D12PipelineState, (void **)&pso);
	ID3D10Blob_Release(code);
	if (FAILED(hr))
		log_printf("natfsr3: CreateComputePipelineState hr %lx", (unsigned long)hr);
	return SUCCEEDED(hr) ? pso : NULL;
}

// constants, then a table of `nsrv` textures (t0..) and one storage image (u0)
static ID3D12RootSignature *make_rs_n(int nconst, int nsrv)
{
	D3D12_DESCRIPTOR_RANGE ranges[2];
	memset(ranges, 0, sizeof(ranges));
	ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[0].NumDescriptors = (UINT)nsrv;
	ranges[0].OffsetInDescriptorsFromTableStart = 0;
	ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	ranges[1].NumDescriptors = 1;
	ranges[1].OffsetInDescriptorsFromTableStart = (UINT)nsrv;
	D3D12_ROOT_PARAMETER p[2];
	memset(p, 0, sizeof(p));
	p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	p[0].Constants.Num32BitValues = nconst;
	p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	p[1].DescriptorTable.NumDescriptorRanges = 2;
	p[1].DescriptorTable.pDescriptorRanges = ranges;
	p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	D3D12_ROOT_SIGNATURE_DESC rd;
	memset(&rd, 0, sizeof(rd));
	rd.NumParameters = 2;
	rd.pParameters = p;
	ID3DBlob *blob = NULL, *err = NULL;
	if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err)) || !blob)
		return NULL;
	ID3D12RootSignature *rs = NULL;
	HRESULT hr = ID3D12Device_CreateRootSignature(S.dev, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&rs);
	ID3D10Blob_Release(blob);
	return SUCCEEDED(hr) ? rs : NULL;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the camera
static int invert4(const double *m, double *out)
{
	double a[4][8];
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++) {
			a[r][c] = m[r * 4 + c];
			a[r][4 + c] = r == c ? 1.0 : 0.0;
		}
	for (int col = 0; col < 4; col++) {
		int piv = col;
		for (int r = col + 1; r < 4; r++)
			if (fabs(a[r][col]) > fabs(a[piv][col]))
				piv = r;
		if (fabs(a[piv][col]) < 1e-30)
			return 0;
		if (piv != col)
			for (int c = 0; c < 8; c++) {
				double t = a[col][c];
				a[col][c] = a[piv][c];
				a[piv][c] = t;
			}
		const double inv = 1.0 / a[col][col];
		for (int c = 0; c < 8; c++)
			a[col][c] *= inv;
		for (int r = 0; r < 4; r++)
			if (r != col) {
				const double f = a[r][col];
				if (f != 0.0)
					for (int c = 0; c < 8; c++)
						a[r][c] -= f * a[col][c];
			}
	}
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			out[r * 4 + c] = a[r][4 + c];
	return 1;
}

// vertical field of view, near and far of a world view-projection matrix (see src/fsr3.c camera_from_matrix); 0 when it is not a perspective one
static int camera_from_matrix(const float *m, float *vfov, float *znear, float *zfar)
{
	const float *r1 = m + 4, *r2 = m + 8, *r3 = m + 12;
	const float l1 = sqrtf(r1[0] * r1[0] + r1[1] * r1[1] + r1[2] * r1[2]);
	const float l2 = sqrtf(r2[0] * r2[0] + r2[1] * r2[1] + r2[2] * r2[2]);
	const float l3 = sqrtf(r3[0] * r3[0] + r3[1] * r3[1] + r3[2] * r3[2]);
	if (l1 < 1e-6f || l2 < 1e-6f || l3 < 1e-6f)
		return 0;
	float a = l2 / l3;
	if (r2[0] * r3[0] + r2[1] * r3[1] + r2[2] * r3[2] < 0.0f)
		a = -a;
	const float bb = m[11] - a * m[15];
	g_cam_a = a;
	g_cam_bw = bb / l3;
	*vfov = 2.0f * atanf(l3 / l1);
	if (bb == 0.0f || a < 0.5f || a > 2.0f)
		return 0;
	*znear = -bb / (a * l3);
	*zfar = a > 1.00001f ? -bb / ((a - 1.0f) * l3) : 100000.0f;
	return *znear > 0.01f && *znear < 1000.0f && *zfar > *znear * 2.0f;
}

static int camera_pose(const float *m, double pos[3], double fwd[3])
{
	const float *r0 = m, *r1 = m + 4, *r3 = m + 12;
	const double a[3][3] = {{r0[0], r0[1], r0[2]}, {r1[0], r1[1], r1[2]}, {r3[0], r3[1], r3[2]}};
	const double b[3] = {-r0[3], -r1[3], -r3[3]};
	const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
	if (fabs(det) < 1e-12)
		return 0;
	for (int k = 0; k < 3; k++) {
		double c[3][3];
		memcpy(c, a, sizeof(c));
		for (int r = 0; r < 3; r++)
			c[r][k] = b[r];
		pos[k] = (c[0][0] * (c[1][1] * c[2][2] - c[1][2] * c[2][1]) - c[0][1] * (c[1][0] * c[2][2] - c[1][2] * c[2][0]) + c[0][2] * (c[1][0] * c[2][1] - c[1][1] * c[2][0])) / det;
	}
	const double l = sqrt((double)r3[0] * r3[0] + (double)r3[1] * r3[1] + (double)r3[2] * r3[2]);
	if (l < 1e-9)
		return 0;
	for (int k = 0; k < 3; k++)
		fwd[k] = r3[k] / l;
	return 1;
}

// a camera cut between the view's two frames: its history must not blend across it
static int camera_cut(const view_t *w, char *why, size_t why_size)
{
	const double dx = w->eye_new[0] - w->eye_prev[0], dy = w->eye_new[1] - w->eye_prev[1], dz = w->eye_new[2] - w->eye_prev[2];
	const double moved = sqrt(dx * dx + dy * dy + dz * dz);
	const float *f0 = w->m_prev + 12, *f1 = w->m_new + 12; // (the w row: the view direction)
	const double l0 = sqrt((double)f0[0] * f0[0] + (double)f0[1] * f0[1] + (double)f0[2] * f0[2]), l1 = sqrt((double)f1[0] * f1[0] + (double)f1[1] * f1[1] + (double)f1[2] * f1[2]);
	if (l0 < 1e-9 || l1 < 1e-9)
		return 0;
	double cosang = ((double)f0[0] * f1[0] + (double)f0[1] * f1[1] + (double)f0[2] * f1[2]) / (l0 * l1);
	cosang = cosang > 1.0 ? 1.0 : cosang < -1.0 ? -1.0 : cosang;
	const double turned = acos(cosang) * 57.29578;
	float v0 = 0, v1 = 0, n0, n1, z0, z1;
	const int fov_ok = camera_from_matrix(w->m_prev, &v0, &n0, &z0) && camera_from_matrix(w->m_new, &v1, &n1, &z1) && v0 > 0.0f && v1 > 0.0f;
	const double zoom = fov_ok ? (v1 > v0 ? v1 / v0 : v0 / v1) : 1.0;
	if (moved > 200.0 || turned > 45.0 || zoom > 1.25) {
		snprintf(why, why_size, "camera cut: moved %.0f units, turned %.0f degrees, field of view %.1f -> %.1f degrees", moved, turned, v0 * 57.29578f, v1 * 57.29578f);
		return 1;
	}
	return 0;
}

static float halton(unsigned index, unsigned base)
{
	float f = 1.0f, r = 0.0f;
	while (index) {
		f /= (float)base;
		r += f * (float)(index % base);
		index /= base;
	}
	return r;
}

// the view's jitter for its next frame: the next point of the upscaler's sequence for the view's render / output size
static void next_jitter(view_t *w)
{
	w->jx = w->jy = 0.0f;
	if (!S.ok || !w->made || w->phase_count <= 0)
		return;
	if (settings_dlss()) { // the Halton (2, 3) sequence, offsets in -0.5..0.5 render pixels, as FSR's
		const unsigned idx = w->frame % (unsigned)w->phase_count + 1;
		w->jx = halton(idx, 2) - 0.5f;
		w->jy = halton(idx, 3) - 0.5f;
		return;
	}
	if (!S.query || !w->ctx)
		return;
	float x = 0.0f, y = 0.0f;
	struct ffxQueryDescUpscaleGetJitterOffset q;
	memset(&q, 0, sizeof(q));
	q.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET;
	q.index = (int32_t)(w->frame % (unsigned)w->phase_count);
	q.phaseCount = w->phase_count;
	q.pOutX = &x;
	q.pOutY = &y;
	if (S.query(&w->ctx, &q.header) == FFX_API_RETURN_OK) {
		w->jx = x;
		w->jy = y;
	}
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the engine's matrix upload
static float g_vp_x, g_vp_y, g_vp_w, g_vp_h; // the current viewport of the engine (render pixels), noted by ng_vp_note
static float g_vp_min, g_vp_max;

static void vp_hook(float x, float y, float w, float h, float minz, float maxz)
{
	g_vp_x = x;
	g_vp_y = y;
	g_vp_w = w;
	g_vp_h = h;
	g_vp_min = minz;
	g_vp_max = maxz;
}

// the view whose rectangle the current viewport is (the world's and the weapon's passes use it), -1 for any other (shadow maps, the 2D, post passes of another size)
static int view_of_viewport(void)
{
	const int x = (int)(g_vp_x + 0.5f), y = (int)(g_vp_y + 0.5f), w = (int)(g_vp_w + 0.5f), h = (int)(g_vp_h + 0.5f);
	for (int v = 0; v < NV; v++)
		if (V[v].rw && S.frame - V[v].last_used <= 2 && x == (int)V[v].rx && y == (int)V[v].ry && w == (int)V[v].rw && h == (int)V[v].rh)
			return v;
	return -1;
}

// a vote for the eye: the translation of a world surface's matrix (c4..c7 with no rotation: the vertex is moved by it into camera-relative space, so it is minus the eye)
static void eye_vote(view_t *w, float tx, float ty, float tz)
{
	int lo = 0;
	for (int i = 0; i < 6; i++) {
		if (w->eye_n[i] && w->eye_t[i][0] == tx && w->eye_t[i][1] == ty && w->eye_t[i][2] == tz) {
			w->eye_n[i]++;
			return;
		}
		if (w->eye_n[i] < w->eye_n[lo])
			lo = i;
	}
	if (w->eye_n[lo] > 1) // (the table is full of repeated ones: a model's own matrix that votes once is not worth one of them)
		return;
	w->eye_t[lo][0] = tx;
	w->eye_t[lo][1] = ty;
	w->eye_t[lo][2] = tz;
	w->eye_n[lo] = 1;
}

static int is_unrotated(const float *o)
{
	return fabsf(o[0] - 1.0f) < 1e-5f && fabsf(o[1]) < 1e-5f && fabsf(o[2]) < 1e-5f && fabsf(o[4]) < 1e-5f && fabsf(o[5] - 1.0f) < 1e-5f && fabsf(o[6]) < 1e-5f &&
		   fabsf(o[8]) < 1e-5f && fabsf(o[9]) < 1e-5f && fabsf(o[10] - 1.0f) < 1e-5f && fabsf(o[12]) < 1e-5f && fabsf(o[13]) < 1e-5f && fabsf(o[14]) < 1e-5f && fabsf(o[15] - 1.0f) < 1e-5f &&
		   fabsf(o[3]) + fabsf(o[7]) + fabsf(o[11]) > 1e-3f;
}

// before every draw uploads its vertex constants: in a view's viewport, the world's view-projection (c0..c3, a perspective matrix uploaded while the viewport has the world's depth range)
// and the world surfaces' matrices (c4..c7) are remembered without the jitter, for the camera; every 3D matrix (the weapon's too) gets the view's jitter in the copy that is uploaded
static int draw_hook(const float (*in)[4], float (*out)[4])
{
	ng_draw_view = -1;
	if (!S.ok)
		return 0;
	const int v = view_of_viewport();
	const float *data = &in[0][0];
	{
		static unsigned calls, vp_ok, tr_ok;
		static int fsr3log = -1; // (read once: getenv on every draw was half of the render thread's time)
		if (fsr3log < 0)
			fsr3log = getenv("MW2COOP_FSR3LOG") != NULL;
		calls++;
		vp_ok += v >= 0;
		tr_ok += fabsf(data[12]) + fabsf(data[13]) + fabsf(data[14]) > 1e-3f;
		if (fsr3log && calls % 50000 == 0)
			log_printf("natfsr3: %u draws: in a view's viewport %u, matrix with a view direction %u (last viewport %.0f,%.0f %.0fx%.0f depth %.4f..%.4f)", calls, vp_ok, tr_ok, g_vp_x, g_vp_y, g_vp_w, g_vp_h, g_vp_min, g_vp_max);
	}
	if (v < 0)
		return 0;
	if (!(fabsf(data[12]) + fabsf(data[13]) + fabsf(data[14]) > 1e-3f))
		return 0; // (a 2D matrix)
	view_t *w = &V[v];
	if (g_vp_min > 0.01f) { // the world's depth range (the weapon's starts at 0: a projection of its own)
		float vf, zn, zf;
		static float last_m[16]; // (the view-projection of the draw before and whether it was a camera: most draws in a row share it; 2026-12-02)
		static int last_cam = -1;
		if (last_cam < 0 || memcmp(data, last_m, sizeof(last_m))) {
			memcpy(last_m, data, sizeof(last_m));
			last_cam = camera_from_matrix(data, &vf, &zn, &zf);
		}
		if (last_cam) {
			if (fabsf(data[15]) > 1e-3f) {
				memcpy(w->m_abs, data, 64);
				w->abs_ok = 1;
				w->abs_minz = g_vp_min;
				w->abs_maxz = g_vp_max;
			} else {
				memcpy(w->m_rel, data, 64);
				w->rel_ok = 1;
				w->rel_minz = g_vp_min;
				w->rel_maxz = g_vp_max;
				if (is_unrotated(data + 16))
					eye_vote(w, data[19], data[23], data[27]);
			}
		}
	}
	float *o = &out[0][0];
	const float kx = 2.0f * w->jx / (float)w->rw;
	const float ky = -2.0f * w->jy / (float)w->rh;
	for (int i = 0; i < 4; i++) {
		o[i] += kx * o[12 + i];
		o[4 + i] += ky * o[12 + i];
	}
	w->jit_used = 1;
	ng_draw_view = v; // (natdraw12.c records the draw: the moving objects' motion)
	return 1;
}

// the view's camera of this frame from what its draws showed: the camera-relative matrix with the eye most of the world surfaces voted for, else a world-space matrix turned camera
// relative (its eye solved from it: m_rel = m_abs . T(eye)). 1 when there is one.
static int view_camera(int v, view_t *w)
{
	w->new_ok = 0;
	int best = -1;
	unsigned votes = 0;
	for (int i = 0; i < 6; i++) {
		votes += w->eye_n[i];
		if (w->eye_n[i] && (best < 0 || w->eye_n[i] > w->eye_n[best]))
			best = i;
	}
	if (w->rel_ok && best >= 0 && w->eye_n[best] >= 3) { // (3 or more: the world surfaces, not one model's matrix that happens to be unrotated)
		memcpy(w->m_new, w->m_rel, 64);
		for (int k = 0; k < 3; k++)
			w->eye_new[k] = -(double)w->eye_t[best][k];
		w->minz = w->rel_minz;
		w->maxz = w->rel_maxz;
		w->new_ok = 1;
		w->rel_space = 1;
		if (!w->eye_told) {
			w->eye_told = 1;
			log_printf("natfsr3: view %d: the world is drawn camera relative; the eye (%.1f, %.1f, %.1f) comes from the world surfaces' matrices (%u of %u unrotated draws)", v, w->eye_new[0],
					   w->eye_new[1], w->eye_new[2], w->eye_n[best], votes);
		}
	} else if (w->abs_ok) {
		double pos[3], fwd[3];
		if (camera_pose(w->m_abs, pos, fwd)) {
			for (int r = 0; r < 4; r++) {
				const float *c = w->m_abs + 4 * r;
				w->m_new[4 * r + 0] = c[0];
				w->m_new[4 * r + 1] = c[1];
				w->m_new[4 * r + 2] = c[2];
				w->m_new[4 * r + 3] = (float)((double)c[3] + (double)c[0] * pos[0] + (double)c[1] * pos[1] + (double)c[2] * pos[2]);
			}
			memcpy(w->eye_new, pos, sizeof(pos));
			w->minz = w->abs_minz;
			w->maxz = w->abs_maxz;
			w->new_ok = 1;
			w->rel_space = 0;
		}
	}
	return w->new_ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ set-up
// the root signature and the two compute passes of the refinement (its textures are each view's)
static int build_refine(compile_t compile)
{
	D3D12_DESCRIPTOR_RANGE ranges[2];
	memset(ranges, 0, sizeof(ranges));
	ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[0].NumDescriptors = 4; // t0 this frame, t1 the previous frame, t2 the camera vectors, t3 the depth
	ranges[0].OffsetInDescriptorsFromTableStart = 0;
	ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	ranges[1].NumDescriptors = 2; // u0 the block vectors, u1 the refined vectors
	ranges[1].OffsetInDescriptorsFromTableStart = 4;
	D3D12_ROOT_PARAMETER rp[2];
	memset(rp, 0, sizeof(rp));
	rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	rp[0].Constants.Num32BitValues = 12;
	rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	rp[1].DescriptorTable.NumDescriptorRanges = 2;
	rp[1].DescriptorTable.pDescriptorRanges = ranges;
	rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	D3D12_STATIC_SAMPLER_DESC ss; // s0: bilinear, clamped (the previous picture's reads between pixels)
	memset(&ss, 0, sizeof(ss));
	ss.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	ss.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
	ss.MaxLOD = D3D12_FLOAT32_MAX;
	ss.ShaderRegister = 0;
	ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	D3D12_ROOT_SIGNATURE_DESC rd;
	memset(&rd, 0, sizeof(rd));
	rd.NumParameters = 2;
	rd.pParameters = rp;
	rd.NumStaticSamplers = 1;
	rd.pStaticSamplers = &ss;
	ID3DBlob *blob = NULL, *err = NULL;
	if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err)) || !blob)
		return 0;
	HRESULT hr = ID3D12Device_CreateRootSignature(S.dev, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&S.rs_rf);
	ID3D10Blob_Release(blob);
	if (FAILED(hr))
		return 0;
	static char src[16384];
	snprintf(src, sizeof(src), "%s\n%s", rf_common, rf_a_main);
	S.pso_rfa = make_compute_pso(compile, src, S.rs_rf);
	snprintf(src, sizeof(src), "%s\n%s", rf_common, rf_b_main);
	S.pso_rfb = make_compute_pso(compile, src, S.rs_rf);
	S.pso_rfl = make_compute_pso(compile, rf_l_main, S.rs_rf);
	log_printf("natfsr3: the motion refinement (%s) is %s", S.refine == 1 ? "strict" : "classic", S.pso_rfa && S.pso_rfb && S.pso_rfl ? "ready" : "FAILED");
	return S.pso_rfa && S.pso_rfb && S.pso_rfl;
}

// what all views share: the upscaler's DLL (or NGX), the compute passes, the texture LOD bias; view 0 starts as the whole picture
static int setup(nat_device *d, UINT iw, UINT ih, UINT w, UINT h)
{
	if (S.ok)
		return 1;
	if (S.tried)
		return 0;
	S.tried = 1;
	S.dev = nat12_device(d);
	S.iw = iw;
	S.ih = ih;
	S.w = w;
	S.h = h;
	if (settings_dlss()) { // NVIDIA's DLSS instead of AMD's FSR 3: no AMD DLL, no FSR contexts; the passes are shared
		if (!dlss_setup())
			return 0;
	} else {
		char path[MAX_PATH];
		const char *dir = settings_fsr3_dir();
		snprintf(path, sizeof(path), "%s\\amd_fidelityfx_loader_dx12.dll", dir);
		SetDllDirectoryA(dir);
		S.dll = LoadLibraryA(path);
		SetDllDirectoryA(NULL);
		if (!S.dll) {
			log_printf("natfsr3: %s could not be loaded (error %lu): set [display] fsr3_dir to the folder with AMD's FidelityFX DLLs", path, GetLastError());
			return 0;
		}
		S.create = (PfnFfxCreateContext)(void *)GetProcAddress(S.dll, "ffxCreateContext");
		S.destroy = (PfnFfxDestroyContext)(void *)GetProcAddress(S.dll, "ffxDestroyContext");
		S.dispatch = (PfnFfxDispatch)(void *)GetProcAddress(S.dll, "ffxDispatch");
		S.query = (PfnFfxQuery)(void *)GetProcAddress(S.dll, "ffxQuery");
		if (!S.create || !S.destroy || !S.dispatch) {
			log_printf("natfsr3: the loader DLL lacks the C API functions");
			return 0;
		}
	}
	HMODULE comp = LoadLibraryA("d3dcompiler_47.dll");
	compile_t compile = comp ? (compile_t)(void *)GetProcAddress(comp, "D3DCompile") : NULL;
	S.rs = make_rs_n(4, 1);
	S.rs_mv = make_rs_n(24, 2); // (t0 the depth, t1 the moving objects' velocity)
	S.objmv_on = getenv("MW2COOP_NOOBJMV") == NULL;
	{
		extern int nd_mv_on; // natdraw12.c: the views' draws are recorded
		nd_mv_on = S.objmv_on;
	}
	if (!compile || !S.rs || !S.rs_mv)
		return 0;
	S.pso_ms = make_compute_pso(compile, depth_cs_ms, S.rs);
	S.pso_1 = make_compute_pso(compile, depth_cs_1, S.rs);
	S.pso_mv = make_compute_pso(compile, mv_cs, S.rs_mv);
	if (!S.pso_ms || !S.pso_1 || !S.pso_mv)
		return 0;
	{ // shader model 6.2 (owner, 2026-12-02: "teach it"): d3dcompiler_47 stops at 5.1, so the shader model 6 shaders are DXIL that DXC built (src/dx/sm6, tools/gen_sm6.py,
	  // signed); the camera vectors' pass takes its 6.2 version when the GPU has shader model 6.2 and native 16-bit operations (MW2COOP_NOSM6=1: 5.0)
		D3D12_FEATURE_DATA_SHADER_MODEL sm = {D3D_SHADER_MODEL_6_2};
		D3D12_FEATURE_DATA_D3D12_OPTIONS4 o4;
		memset(&o4, 0, sizeof(o4));
		const int has62 = SUCCEEDED(ID3D12Device_CheckFeatureSupport(S.dev, D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))) && sm.HighestShaderModel >= D3D_SHADER_MODEL_6_2;
		const int has16 = SUCCEEDED(ID3D12Device_CheckFeatureSupport(S.dev, D3D12_FEATURE_D3D12_OPTIONS4, &o4, sizeof(o4))) && o4.Native16BitShaderOpsSupported;
		S.sm6 = 0;
		if (has62 && has16 && !getenv("MW2COOP_NOSM6")) {
			D3D12_COMPUTE_PIPELINE_STATE_DESC cd;
			memset(&cd, 0, sizeof(cd));
			cd.pRootSignature = S.rs_mv;
			cd.CS.pShaderBytecode = sm6_mv;
			cd.CS.BytecodeLength = sizeof(sm6_mv);
			ID3D12PipelineState *p = NULL;
			const HRESULT hr = ID3D12Device_CreateComputePipelineState(S.dev, &cd, &IID_ID3D12PipelineState, (void **)&p);
			if (SUCCEEDED(hr) && p) {
				S.pso_mv5 = S.pso_mv;
				S.pso_mv = p;
				S.sm6 = 1;
			} else
				log_printf("natfsr3: the shader model 6.2 pipeline could not be made (hr %08lx): shader model 5.0 stays", (unsigned long)hr);
		}
		log_printf("natfsr3: shader model: the GPU has %x.%x%s; the camera vectors' pass runs shader model %s", (unsigned)sm.HighestShaderModel >> 4,
			   (unsigned)sm.HighestShaderModel & 15, has16 ? " with native 16-bit operations" : " without native 16-bit operations", S.sm6 ? "6.2 (DXIL from DXC)" : "5.0");
	}
	S.refine = settings_fsr3_refine();
	if (getenv("FSR3_NOREFINE"))
		S.refine = 0;
	if (S.refine && !build_refine(compile))
		S.refine = 0;
	QueryPerformanceFrequency(&S.freq);
	S.ok = 1;
	{ // the textures of the world pass are sampled for the output size (AMD: log2(render / output) - 1; settings fsr3_lodbias overrides)
		float set_bias = 0.0f;
		nd_lod_bias = settings_fsr3_lodbias(&set_bias) ? set_bias : log2f((float)iw / (float)w) - 1.0f;
		if (iw == w)
			nd_lod_bias = 0.0f;
	}
	memset(V, 0, sizeof(V));
	V[0].rw = iw; // (the whole picture until the views say otherwise: its draws get no jitter before the view is made, the first upscale resets anyway)
	V[0].rh = ih;
	V[0].last_used = S.frame;
	ng_vp_hook = vp_hook;
	ng_draw_hook = draw_hook;
	log_printf("natfsr3: ready: render %ux%u -> output %ux%u (%s; the game's depth, camera motion vectors, one context and history per view, texture LOD bias %.2f)", iw, ih, w, h,
			   settings_dlss() ? "DLSS" : "FSR 3", nd_lod_bias);
	return 1;
}

static void barrier(D3D12_RESOURCE_BARRIER *b, int *n, ID3D12Resource *r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
	b[*n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	b[*n].Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
	b[*n].Transition.pResource = r;
	b[*n].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	b[*n].Transition.StateBefore = before;
	b[*n].Transition.StateAfter = after;
	(*n)++;
}

// the view's colour input into a state: its own copy (a part of the picture), or the picture itself (the whole of it)
static int dump_texture(nat_device *d, ID3D12Resource *tex, UINT w, UINT h, int bpp, const char *path);
static void color_to(nat_device *d, view_t *w, nat_image *img, D3D12_RESOURCE_STATES st)
{
	if (!w->color) {
		nat12_image_transition(d, img, st);
		return;
	}
	if (w->color_state == st)
		return;
	D3D12_RESOURCE_BARRIER b[1];
	int n = 0;
	barrier(b, &n, w->color, w->color_state, st);
	ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), n, b);
	w->color_state = st;
}

// the view's textures and context are let go (the caller made sure the GPU is past them)
static void view_release(view_t *w)
{
	ID3D12Resource **r[] = {&w->color, &w->out, &w->depth, &w->motion, &w->luma[0], &w->luma[1], &w->block, &w->motion2, &w->opaque, &w->reactive};
	for (size_t i = 0; i < sizeof(r) / sizeof(r[0]); i++)
		if (*r[i]) {
			ID3D12Resource_Release(*r[i]);
			*r[i] = NULL;
		}
	if (w->ctx && S.destroy && !settings_dlss())
		S.destroy(&w->ctx, NULL);
	w->ctx = NULL;
	w->mv_final = NULL;
	w->color_state = w->opaque_state = w->reactive_state = D3D12_RESOURCE_STATE_COMMON;
	w->opaque_frame = w->mask_frame = 0;
	w->out_state = w->depth_state = w->motion_state = w->luma_state[0] = w->luma_state[1] = w->luma_cur = 0;
	w->prev_valid = w->block_ok = w->m2_ok = 0;
	w->made = w->dl_ok = 0;
	w->frame = 0;
	w->prev_ok = 0;
	w->jx = w->jy = w->pjx = w->pjy = 0.0f; // (its draws keep matching its viewport: a view that could not be made again kept its last offset, review 2026-12-01)
	w->jit_used = 0;
}

// the view's textures (its sizes) and its FSR 3 context; cdesc: the picture's description (the copy of a part of it has its format)
static int view_make(int v, view_t *w, const D3D12_RESOURCE_DESC *cdesc)
{
	const int whole = w->rw == S.iw && w->rh == S.ih;
	if (!whole) {
		D3D12_RESOURCE_DESC cd = *cdesc;
		cd.Width = w->rw;
		cd.Height = w->rh;
		cd.DepthOrArraySize = 1;
		cd.MipLevels = 1;
		cd.SampleDesc.Count = 1;
		cd.SampleDesc.Quality = 0;
		cd.Flags = D3D12_RESOURCE_FLAG_NONE;
		w->color = make_texture(&cd);
		w->color_state = D3D12_RESOURCE_STATE_COMMON;
	}
	w->out = make_simple(w->ow, w->oh, DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	w->depth = make_simple(w->rw, w->rh, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	w->motion = make_simple(w->rw, w->rh, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	if (S.refine) {
		w->block = make_simple((w->rw + 7) / 8, (w->rh + 7) / 8, DXGI_FORMAT_R32_UINT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		w->motion2 = make_simple(w->rw, w->rh, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	}
	if (!w->out || !w->depth || !w->motion || (!whole && !w->color) || (S.refine && (!w->block || !w->motion2)))
		return 0;
	if (!settings_dlss() && settings_fsr3_reactive()) { // (the reactive mask: without its textures the view is upscaled without one)
		D3D12_RESOURCE_DESC od = *cdesc;
		od.Width = w->rw;
		od.Height = w->rh;
		od.DepthOrArraySize = 1;
		od.MipLevels = 1;
		od.SampleDesc.Count = 1;
		od.SampleDesc.Quality = 0;
		od.Flags = D3D12_RESOURCE_FLAG_NONE;
		w->opaque = make_texture(&od);
		w->reactive = make_simple(w->rw, w->rh, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
		if (!w->opaque || !w->reactive) {
			if (w->opaque)
				ID3D12Resource_Release(w->opaque);
			if (w->reactive)
				ID3D12Resource_Release(w->reactive);
			w->opaque = w->reactive = NULL;
			log_printf("natfsr3: view %d: no reactive mask (its textures could not be made)", v);
		}
		w->opaque_state = w->reactive_state = D3D12_RESOURCE_STATE_COMMON;
	}
	if (!settings_dlss()) {
		struct ffxCreateBackendDX12Desc backend;
		memset(&backend, 0, sizeof(backend));
		backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
		backend.device = S.dev;
		struct ffxCreateContextDescUpscale up;
		memset(&up, 0, sizeof(up));
		up.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
		up.header.pNext = &backend.header;
		up.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE | FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE | FFX_UPSCALE_ENABLE_DEPTH_INFINITE; // (MW2 projects to an infinite far plane)
		up.maxRenderSize.width = w->rw;
		up.maxRenderSize.height = w->rh;
		up.maxUpscaleSize.width = w->ow;
		up.maxUpscaleSize.height = w->oh;
		up.fpMessage = message;
		const ffxReturnCode_t rc = S.create(&w->ctx, &up.header, NULL);
		if (rc != FFX_API_RETURN_OK) {
			log_printf("natfsr3: view %d: ffxCreateContext (%ux%u to %ux%u) -> %u", v, w->rw, w->rh, w->ow, w->oh, (unsigned)rc);
			w->ctx = NULL;
			return 0;
		}
	}
	w->phase_count = 0;
	if (settings_dlss()) { // DLSS asks for 8 * (output / render)^2 jitter phases (AMD's formula for FSR too)
		const float sc = (float)w->ow / (float)w->rw;
		w->phase_count = (int)ceilf(8.0f * sc * sc);
	} else if (S.query) {
		int32_t count = 0;
		struct ffxQueryDescUpscaleGetJitterPhaseCount qp;
		memset(&qp, 0, sizeof(qp));
		qp.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT;
		qp.renderWidth = w->rw;
		qp.displayWidth = w->ow;
		qp.pOutPhaseCount = &count;
		if (S.query(&w->ctx, &qp.header) == FFX_API_RETURN_OK && count > 0)
			w->phase_count = count;
	}
	w->made = 1;
	w->frame = 0;
	w->prev_ok = 0;
	log_printf("natfsr3: view %d made: render %ux%u at %u,%u -> output %ux%u at %u,%u, jitter phases %d", v, w->rw, w->rh, w->rx, w->ry, w->ow, w->oh, w->ox, w->oy, w->phase_count);
	return 1;
}

// the game's depth of the view's rectangle into its R32_FLOAT texture: a copy (the engine's is not readable), then a compute pass that maps it to 0..1 over the viewport's depth range
static int depth_pass(nat_device *d, view_t *w, nat_image *depth_img)
{
	ID3D12GraphicsCommandList *l = nat12_list(d);
	ID3D12Resource *dsrc = nat12_image_res(depth_img);
	D3D12_RESOURCE_DESC drd = ID3D12Resource_GetDesc(dsrc);
	if (drd.Format != DXGI_FORMAT_D24_UNORM_S8_UINT && drd.Format != DXGI_FORMAT_R24G8_TYPELESS)
		return 0;
	if (!S.dcopy || S.dcopy_w != drd.Width || S.dcopy_h != drd.Height || S.dcopy_samples != drd.SampleDesc.Count || S.dcopy_fmt != drd.Format) {
		if (S.dcopy)
			ID3D12Resource_Release(S.dcopy);
		D3D12_RESOURCE_DESC cd = drd;
		cd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
		S.dcopy = make_texture(&cd);
		S.dcopy_w = (UINT)drd.Width;
		S.dcopy_h = drd.Height;
		S.dcopy_samples = drd.SampleDesc.Count;
		S.dcopy_fmt = drd.Format;
		S.dcopy_state = 0;
		log_printf("natfsr3: the game's depth: %llux%u, %u samples: a readable copy %s", (unsigned long long)drd.Width, drd.Height, drd.SampleDesc.Count, S.dcopy ? "made" : "FAILED");
	}
	if (!S.dcopy || w->rx + w->rw > S.dcopy_w || w->ry + w->rh > S.dcopy_h)
		return 0;
	// the descriptors first: a full ring returned after the barriers below and left the images in states the next frame did not expect (audit 2026-11-18, upscalers F7)
	D3D12_CPU_DESCRIPTOR_HANDLE cpu;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu;
	if (!nat12_srv_alloc(d, 4, &cpu, &gpu))
		return 0;
	D3D12_RESOURCE_BARRIER b[4];
	int n = 0;
	nat12_image_transition(d, depth_img, D3D12_RESOURCE_STATE_COPY_SOURCE);
	barrier(b, &n, S.dcopy, S.dcopy_state ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
	barrier(b, &n, w->depth, w->depth_state ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	ID3D12GraphicsCommandList_CopyResource(l, S.dcopy, dsrc);
	n = 0;
	barrier(b, &n, S.dcopy, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	S.dcopy_state = 1;
	nat12_set_heaps(d);
	const UINT inc = ID3D12Device_GetDescriptorHandleIncrementSize(S.dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_SHADER_RESOURCE_VIEW_DESC srv;
	memset(&srv, 0, sizeof(srv));
	srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	if (drd.SampleDesc.Count > 1) {
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
	} else {
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srv.Texture2D.MipLevels = 1;
	}
	ID3D12Device_CreateShaderResourceView(S.dev, S.dcopy, &srv, cpu);
	D3D12_UNORDERED_ACCESS_VIEW_DESC uav;
	memset(&uav, 0, sizeof(uav));
	uav.Format = DXGI_FORMAT_R32_FLOAT;
	uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
	D3D12_CPU_DESCRIPTOR_HANDLE c1 = {cpu.ptr + inc};
	ID3D12Device_CreateUnorderedAccessView(S.dev, w->depth, NULL, &uav, c1);
	ID3D12GraphicsCommandList_SetComputeRootSignature(l, S.rs);
	ID3D12GraphicsCommandList_SetPipelineState(l, drd.SampleDesc.Count > 1 ? S.pso_ms : S.pso_1);
	float dvals[4] = {0.0f, 1.0f, (float)w->rx, (float)w->ry};
	if (w->new_ok && w->maxz > w->minz) {
		dvals[0] = w->minz;
		dvals[1] = 1.0f / (w->maxz - w->minz);
	}
	ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(l, 0, 4, dvals, 0);
	ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(l, 1, gpu);
	ID3D12GraphicsCommandList_Dispatch(l, (w->rw + 7) / 8, (w->rh + 7) / 8, 1);
	n = 0;
	barrier(b, &n, w->depth, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	w->depth_state = 1;
	return 1;
}

// the camera's motion vectors of the view: from its depth and the matrix that takes this frame's clip space to the previous frame's, both camera relative with the eye's movement in between
// (clip_prev = M_prev . T(eye - eye_prev) . M^-1 . clip, in doubles: the eye is tens of thousands of units from the origin)
static int motion_pass(nat_device *d, view_t *w)
{
	if (!w->new_ok || !w->prev_ok || !(w->maxz > w->minz))
		return 0;
	double mc[16], mp[16], ic[16], bm[16], a[16];
	for (int i = 0; i < 16; i++) {
		mc[i] = w->m_new[i];
		mp[i] = w->m_prev[i];
	}
	if (!invert4(mc, ic))
		return 0;
	const double dl[3] = {w->eye_new[0] - w->eye_prev[0], w->eye_new[1] - w->eye_prev[1], w->eye_new[2] - w->eye_prev[2]};
	for (int r = 0; r < 4; r++) // bm = T(dl) . ic
		for (int c = 0; c < 4; c++)
			bm[r * 4 + c] = ic[r * 4 + c] + (r < 3 ? dl[r] * ic[12 + c] : 0.0);
	for (int r = 0; r < 4; r++) // a = mp . bm
		for (int c = 0; c < 4; c++) {
			double s = 0.0;
			for (int k = 0; k < 4; k++)
				s += mp[r * 4 + k] * bm[k * 4 + c];
			a[r * 4 + c] = s;
		}
	float vals[24] = {0};
	for (int k = 0; k < 4; k++) // (the shader sums v.k * T_k: T_k is column k of a)
		for (int j = 0; j < 4; j++)
			vals[k * 4 + j] = (float)a[j * 4 + k];
	vals[16] = 0.0f; // the depth texture is already mapped to 0..1
	vals[17] = 1.0f;
	vals[18] = w->jit_used ? w->jx : 0.0f;
	vals[19] = w->jit_used ? w->jy : 0.0f;
	vals[20] = 1.0f;
	vals[21] = (float)w->rx; // (the moving objects' image is the picture's size: the view's corner in it)
	vals[22] = (float)w->ry;
	vals[23] = w->objn > 0 && S.objmv ? 1.0f : 0.0f;
	D3D12_CPU_DESCRIPTOR_HANDLE cpu;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu;
	if (!nat12_srv_alloc(d, 3, &cpu, &gpu))
		return 0;
	if (vals[23] > 0.5f)
		nat12_image_transition(d, S.objmv, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	ID3D12GraphicsCommandList *l = nat12_list(d);
	D3D12_RESOURCE_BARRIER b[2];
	int n = 0;
	barrier(b, &n, w->motion, w->motion_state ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	const UINT inc = ID3D12Device_GetDescriptorHandleIncrementSize(S.dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_SHADER_RESOURCE_VIEW_DESC srv;
	memset(&srv, 0, sizeof(srv));
	srv.Format = DXGI_FORMAT_R32_FLOAT;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2D.MipLevels = 1;
	ID3D12Device_CreateShaderResourceView(S.dev, w->depth, &srv, cpu);
	srv.Format = DXGI_FORMAT_R16G16_FLOAT;
	D3D12_CPU_DESCRIPTOR_HANDLE c1 = {cpu.ptr + inc};
	ID3D12Device_CreateShaderResourceView(S.dev, vals[23] > 0.5f ? nat12_image_res(S.objmv) : NULL, &srv, c1); // (a null view when there is none: not read)
	D3D12_UNORDERED_ACCESS_VIEW_DESC uav;
	memset(&uav, 0, sizeof(uav));
	uav.Format = DXGI_FORMAT_R16G16_FLOAT;
	uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
	D3D12_CPU_DESCRIPTOR_HANDLE c2 = {cpu.ptr + 2 * inc};
	ID3D12Device_CreateUnorderedAccessView(S.dev, w->motion, NULL, &uav, c2);
	nat12_set_heaps(d); // (its table is in the frame's heaps: a list started since, by a dump's flush, has none set)
	ID3D12GraphicsCommandList_SetComputeRootSignature(l, S.rs_mv);
	ID3D12GraphicsCommandList_SetPipelineState(l, S.pso_mv);
	ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(l, 0, 24, vals, 0);
	ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(l, 1, gpu);
	ID3D12GraphicsCommandList_Dispatch(l, (w->rw + 7) / 8, (w->rh + 7) / 8, 1);
	n = 0;
	barrier(b, &n, w->motion, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	w->motion_state = 1;
	return 1;
}

// the refinement of the view's frame (see the comment above the shaders): the camera's vectors corrected where the previous picture does not match; w->mv_final is what the upscaler
// reads. The colour must be readable (NON_PIXEL_SHADER_RESOURCE). This frame's luminance is made first and kept for the next frame (w->luma, in turn). Returns 1 when w->motion2 holds
// the vectors.
static int refine_pass(nat_device *d, view_t *w, nat_image *color_img, ID3D12Resource *cres, int mv_done)
{
	(void)color_img;
	ID3D12GraphicsCommandList *l = nat12_list(d);
	int done = 0;
	D3D12_RESOURCE_BARRIER b[4];
	int n = 0;
	if (!w->luma[0] || !w->luma[1]) { // the luminance of this frame's picture and of the previous one (render size, half floats), used in turn
		D3D12_RESOURCE_DESC cd = ID3D12Resource_GetDesc(cres);
		cd.Format = DXGI_FORMAT_R16_FLOAT;
		cd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
		cd.MipLevels = 1;
		for (int i = 0; i < 2; i++)
			if (!w->luma[i]) {
				w->luma[i] = make_texture(&cd);
				w->luma_state[i] = 0;
			}
		w->luma_cur = 0;
		w->prev_valid = 0;
		if (!w->luma[0] || !w->luma[1])
			return 0;
	}
	const int c = w->luma_cur, p = c ^ 1;
	// the descriptors first: a full ring returned after the barriers below and left the images in states the next frame did not expect (audit 2026-11-18, upscalers F7).
	// Two tables: the luminance pass (t0 the colour, u1 this frame's luminance) and the refinement (t0 / t1 the luminance of this frame / the previous one).
	D3D12_CPU_DESCRIPTOR_HANDLE cpu;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu;
	if (!nat12_srv_alloc(d, 12, &cpu, &gpu)) {
		static int nfail;
		if (nfail++ < 5)
			log_printf("natfsr3: refine: no descriptors left in the frame's ring");
		return 0;
	}
	nat12_set_heaps(d);
	const UINT inc = ID3D12Device_GetDescriptorHandleIncrementSize(S.dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	for (int t = 0; t < 2; t++) {
		D3D12_CPU_DESCRIPTOR_HANDLE h = {cpu.ptr + (SIZE_T)(6 * t) * inc};
		D3D12_SHADER_RESOURCE_VIEW_DESC srv;
		memset(&srv, 0, sizeof(srv));
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Texture2D.MipLevels = 1;
		srv.Format = t ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
		ID3D12Device_CreateShaderResourceView(S.dev, t ? w->luma[c] : cres, &srv, h);
		h.ptr += inc;
		srv.Format = DXGI_FORMAT_R16_FLOAT;
		ID3D12Device_CreateShaderResourceView(S.dev, w->luma[p], &srv, h);
		h.ptr += inc;
		srv.Format = DXGI_FORMAT_R16G16_FLOAT;
		ID3D12Device_CreateShaderResourceView(S.dev, w->motion, &srv, h);
		h.ptr += inc;
		srv.Format = DXGI_FORMAT_R32_FLOAT;
		ID3D12Device_CreateShaderResourceView(S.dev, w->depth, &srv, h);
		D3D12_UNORDERED_ACCESS_VIEW_DESC uav;
		memset(&uav, 0, sizeof(uav));
		uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
		uav.Format = DXGI_FORMAT_R32_UINT;
		h.ptr += inc;
		ID3D12Device_CreateUnorderedAccessView(S.dev, w->block, NULL, &uav, h);
		uav.Format = t ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16_FLOAT;
		h.ptr += inc;
		ID3D12Device_CreateUnorderedAccessView(S.dev, t ? w->motion2 : w->luma[c], NULL, &uav, h);
	}
	const D3D12_GPU_DESCRIPTOR_HANDLE gpu2 = {gpu.ptr + (UINT64)(6 * inc)};
	// mode 2 (classic): every block may take a vector; mode 1 (strict): near, clearly better, good in itself, at least minmag pixels off the camera's (see rf_common)
	float dgate = 2.0f, ratio = 0.6f, absmax = 1e9f, minmag = 0.0f;
	if (S.refine == 1) {
		ratio = 0.4f;
		absmax = 0.045f;
		minmag = 1.5f;
		float vf, zn, zf;
		if (w->new_ok && w->maxz > w->minz && camera_from_matrix(w->m_new, &vf, &zn, &zf))
			dgate = (g_cam_a + g_cam_bw / 3000.0f - w->minz) / (w->maxz - w->minz); // 3000 game units (inches), ~75 m: the same mapping as the depth pass
	}
	const float cvals[12] = {0, 0, w->jx, w->jy, w->pjx, w->pjy, 0.03f, S.refine == 2 ? 1.0f : 0.0f, dgate, ratio, absmax, minmag};
	unsigned ci[12];
	memcpy(ci, cvals, sizeof(ci));
	ci[0] = w->rw;
	ci[1] = w->rh;
	ID3D12GraphicsCommandList_SetComputeRootSignature(l, S.rs_rf);
	ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(l, 0, 12, ci, 0);
	// this frame's luminance (the colour is readable: NON_PIXEL_SHADER_RESOURCE)
	barrier(b, &n, w->luma[c], w->luma_state[c] ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	n = 0;
	ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(l, 1, gpu);
	ID3D12GraphicsCommandList_SetPipelineState(l, S.pso_rfl);
	ID3D12GraphicsCommandList_Dispatch(l, (w->rw + 7) / 8, (w->rh + 7) / 8, 1);
	barrier(b, &n, w->luma[c], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	n = 0;
	w->luma_state[c] = 1;
	static int rf_switch = -1; // QA: FSR3_RFSWITCH=<frame>: no refinement before that frame (one run shows both)
	if (rf_switch < 0)
		rf_switch = getenv("FSR3_RFSWITCH") ? atoi(getenv("FSR3_RFSWITCH")) : 0;
	if (mv_done && w->prev_valid && w->luma_state[p] && (unsigned)rf_switch <= S.frame) {
		nat12_gpu_mark(d, "up: refinement, blocks");
		const UINT bw = (w->rw + 7) / 8, bh = (w->rh + 7) / 8;
		barrier(b, &n, w->motion2, w->m2_ok ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		if (!w->block_ok)
			barrier(b, &n, w->block, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
		n = 0;
		w->block_ok = 1;
		ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(l, 1, gpu2);
		ID3D12GraphicsCommandList_SetPipelineState(l, S.pso_rfa);
		ID3D12GraphicsCommandList_Dispatch(l, (bw + 7) / 8, (bh + 7) / 8, 1);
		D3D12_RESOURCE_BARRIER ub;
		memset(&ub, 0, sizeof(ub));
		ub.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		ub.UAV.pResource = w->block;
		ID3D12GraphicsCommandList_ResourceBarrier(l, 1, &ub);
		nat12_gpu_mark(d, "up: refinement, pixels");
		ID3D12GraphicsCommandList_SetPipelineState(l, S.pso_rfb);
		ID3D12GraphicsCommandList_Dispatch(l, (w->rw + 7) / 8, (w->rh + 7) / 8, 1);
		barrier(b, &n, w->motion2, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
		n = 0;
		w->m2_ok = 1;
		done = 1;
		static int told;
		if (!told++)
			log_printf("natfsr3: motion refinement on, %s (blocks %ux%u, jitter now %.3f,%.3f previous %.3f,%.3f, distance gate depth %.5f, ratio %.2f, absolute limit %.3f, minimum %.1f px)", S.refine == 1 ? "strict" : "classic", bw, bh, w->jx, w->jy, w->pjx, w->pjy, dgate, ratio, absmax, minmag);
	}
	// this frame's luminance is the next frame's previous one
	w->luma_cur = p;
	w->prev_valid = 1;
	return done;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the frame
int natfsr3_wanted(void)
{
	return settings_fsr3() && (settings_dlss() ? settings_dlss_dir() && settings_dlss_dir()[0] : settings_fsr3_dir() && settings_fsr3_dir()[0]);
}

int natfsr3_is_dlss(void)
{
	return settings_dlss() != 0;
}

// DLSS's sharpening (RCAS on its output, nat12.c): [display] fsr3_sharpness (0-100, the Settings > Enhanced slider: settings_set_fsr3_sharpness) mapped to RCAS's constant the way FSR 2 / 3
// and src/fsr3.c do, 2 ^ -(2 - 2 * sharpness); 0 = no sharpening. (Until 2026-11-18 this pass took FSR 1's upscale_sharpness, which was removed with FSR 1.)
float natfsr3_dlss_sharpness(void)
{
	const int pct = settings_fsr3_sharpness();
	const float con = pct > 0 ? powf(2.0f, -(2.0f - 2.0f * (float)pct / 100.0f)) : 0.0f;
	static int told;
	if (!told++)
		log_printf("dlss: the output is sharpened by RCAS: sharpness %d of 100 (constant %.3f; 0 = off), [display] fsr3_sharpness / Settings > Enhanced", pct, con);
	return con;
}

// The upscaler is made for one device and one pair of sizes. A resolution change in the menu (vid_restart) left FSR 3 / DLSS off for the rest of the
// session (each frame stretched instead), and a later change back to the first sizes would have used images of a device that is gone (audit
// 2026-11-18, U1). On the same device the old contexts and images are released once the GPU is past them; on a new device they are left as they are
// (the old device is not destroyed either) and only forgotten. Then setup() makes everything again for the new sizes.
static void forget_upscaler(nat_device *d, int same_device)
{
	ID3D12PipelineState **psos[] = {&S.pso_ms, &S.pso_1, &S.pso_mv, &S.pso_rfa, &S.pso_rfb, &S.pso_rfl, &S.pso_mv5};
	ID3D12RootSignature **rss[] = {&S.rs, &S.rs_mv, &S.rs_rf};
	if (same_device) {
		nat12_flush(d); // (it waits for the GPU)
		for (int v = 0; v < NV; v++)
			view_release(&V[v]);
		if (S.dcopy)
			ID3D12Resource_Release(S.dcopy);
		for (size_t i = 0; i < sizeof(psos) / sizeof(psos[0]); i++)
			if (*psos[i])
				ID3D12PipelineState_Release(*psos[i]);
		for (size_t i = 0; i < sizeof(rss) / sizeof(rss[0]); i++)
			if (*rss[i])
				ID3D12RootSignature_Release(*rss[i]);
	}
	if (S.objmv && same_device)
		nat_image_destroy(S.objmv);
	S.objmv = NULL;
	memset(V, 0, sizeof(V));
	S.dcopy = NULL;
	for (size_t i = 0; i < sizeof(psos) / sizeof(psos[0]); i++)
		*psos[i] = NULL;
	for (size_t i = 0; i < sizeof(rss) / sizeof(rss[0]); i++)
		*rss[i] = NULL;
	S.dcopy_state = 0;
	S.dcopy_w = S.dcopy_h = S.dcopy_samples = 0;
	S.frame = 0;
	S.ok = S.tried = 0;
	nd_lod_bias = 0.0f;
}

// the upscale of one view: `rect` is its rectangle of the game's picture (render pixels: left, top, right, bottom), `orect` of the output image `out_img`, which the 2D passes then draw
// into; 1 when the view's rectangle of `out_img` holds its upscaled picture
int natfsr3_upscale(nat_device *d, int view, const long rect[4], const long orect[4], nat_image *color_img, nat_image *depth_img, nat_image *out_img)
{
	unsigned iw, ih, s, ow, oh;
	nat_image_size(color_img, &iw, &ih, &s);
	nat_image_size(out_img, &ow, &oh, &s);
	if (S.ok && (S.dev != nat12_device(d) || iw != S.iw || ih != S.ih || ow != S.w || oh != S.h)) {
		log_printf("natfsr3: the sizes or the device changed (%ux%u -> %ux%u, was %ux%u -> %ux%u%s): the upscaler is made again", iw, ih, ow, oh, S.iw, S.ih,
				   S.w, S.h, S.dev != nat12_device(d) ? ", a new device" : "");
		forget_upscaler(d, S.dev == nat12_device(d));
	}
	if (!setup(d, iw, ih, ow, oh) || iw != S.iw || ih != S.ih || ow != S.w || oh != S.h)
		return 0;
	if (view < 0 || view >= NV || !depth_img || rect[0] < 0 || rect[1] < 0 || rect[2] > (long)iw || rect[3] > (long)ih || rect[2] <= rect[0] || rect[3] <= rect[1] ||
		orect[0] < 0 || orect[1] < 0 || orect[2] > (long)ow || orect[3] > (long)oh || orect[2] <= orect[0] || orect[3] <= orect[1])
		return 0;
	if (view != 0 && settings_dlss() && !DL.create_view) // (an older bridge has one DLSS feature: the second view is stretched, unjittered, with none of the passes; review 2026-12-01)
		return 0;
	view_t *w = &V[view];
	const UINT rx = (UINT)rect[0], ry = (UINT)rect[1], rw = (UINT)(rect[2] - rect[0]), rh = (UINT)(rect[3] - rect[1]);
	const UINT ox = (UINT)orect[0], oy = (UINT)orect[1], vow = (UINT)(orect[2] - orect[0]), voh = (UINT)(orect[3] - orect[1]);
	if (w->rw != rw || w->rh != rh || w->ow != vow || w->oh != voh) { // new sizes (the split screen started or ended): the view's history starts again
		if (w->made) {
			nat12_flush(d);
			view_release(w);
		}
		w->fails = 0;
	}
	w->rx = rx;
	w->ry = ry;
	w->rw = rw;
	w->rh = rh;
	w->ox = ox;
	w->oy = oy;
	w->ow = vow;
	w->oh = voh;
	w->last_used = S.frame;
	if (!w->made) {
		if (w->fails >= 3)
			return 0;
		const D3D12_RESOURCE_DESC cd = ID3D12Resource_GetDesc(nat12_image_res(color_img));
		if (!view_make(view, w, &cd)) {
			nat12_flush(d);
			view_release(w);
			if (++w->fails >= 3)
				log_printf("natfsr3: view %d could not be made for %ux%u -> %ux%u three times: it is stretched instead", view, rw, rh, vow, voh);
			return 0;
		}
	}
	nat12_gpu_mark(d, "up: view copy + depth"); // (QA, MW2COOP_GPUTIME=1: each step of the upscale its own GPU time)
	ID3D12GraphicsCommandList *l = nat12_list(d);
	D3D12_RESOURCE_BARRIER b[4];
	int n = 0;
	ID3D12Resource *cres = w->color ? w->color : nat12_image_res(color_img);
	if (w->color) { // the view's rectangle of the picture to (0, 0) of its own texture: the upscalers read their inputs from the corner
		color_to(d, w, color_img, D3D12_RESOURCE_STATE_COPY_DEST);
		nat12_image_transition(d, color_img, D3D12_RESOURCE_STATE_COPY_SOURCE);
		D3D12_TEXTURE_COPY_LOCATION dst, src;
		memset(&dst, 0, sizeof(dst));
		memset(&src, 0, sizeof(src));
		dst.pResource = w->color;
		dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		src.pResource = nat12_image_res(color_img);
		src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		const D3D12_BOX box = {rx, ry, 0, rx + rw, ry + rh, 1};
		ID3D12GraphicsCommandList_CopyTextureRegion(l, &dst, 0, 0, 0, &src, &box);
	}
	view_camera(view, w);
	if (!depth_pass(d, w, depth_img))
		return 0;
	// the moving objects' own motion (natdraw12.c: their draws again, with the previous frame's constants), which motion_pass puts in place of the camera's
	w->objn = 0;
	if (S.objmv_on && w->new_ok && w->prev_ok) {
		if (!S.objmv) {
			nat_image_desc od = {NAT_IMAGE_2D, iw, ih, 1, 1, 112, NAT_RENDER_TARGET, 0}; // (112: D3DFMT_G16R16F)
			S.objmv = nat_image_create(d, &od);
			log_printf("natfsr3: the moving objects' velocity image (%ux%u) %s", iw, ih, S.objmv ? "made" : "could not be made: they keep the camera's vectors");
			if (!S.objmv)
				S.objmv_on = 0;
		}
		if (S.objmv) {
			extern int nd_object_motion(nat_device *, int, const long *, const double *, float, float, unsigned, unsigned, nat_image *);
			nat12_gpu_mark(d, "up: moving objects");
			w->objn = nd_object_motion(d, view, rect, w->eye_new, w->jit_used ? w->jx : 0.0f, w->jit_used ? w->jy : 0.0f, w->rw, w->rh, S.objmv);
			S.objmv_ran[view] = 1;
		}
	}
	nat12_gpu_mark(d, "up: motion vectors");
	const int mv_done = motion_pass(d, w);
	{ // QA (MW2COOP_MVDUMP=<from>[,<count>]): view 0's motion vectors (with the moving objects') from its upscale <from> on, <count> frames (default 3): mvdump-<k>.bmp holds
	  // the raw R16G16 float pairs as a BMP's pixels, mvcol-<k>.bmp the picture (each waits for the GPU)
		static int read;
		static unsigned from, count, every, k;
		if (!read) {
			read = 1;
			const char *e = getenv("MW2COOP_MVDUMP"), *c = e ? strchr(e, ',') : NULL;
			from = e ? (unsigned)atoi(e) : 0;
			count = e ? (c ? (unsigned)atoi(c + 1) : 3) : 0;
			const char *c2 = c ? strchr(c + 1, ',') : NULL; // (a third number: one dump every that many upscales)
			every = c2 ? (unsigned)atoi(c2 + 1) : 1;
			if (!every)
				every = 1;
		}
		if (view == 0 && k < count && w->frame >= from && (w->frame - from) % every == 0 && mv_done) {
			k++;
			char path[64];
			D3D12_RESOURCE_BARRIER qb[1];
			int qn = 0;
			barrier(qb, &qn, w->motion, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
			ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), qn, qb);
			snprintf(path, sizeof(path), "mw2coop/native11/mvdump-%u.bmp", k);
			dump_texture(d, w->motion, w->rw, w->rh, 4, path);
			qn = 0;
			barrier(qb, &qn, w->motion, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
			ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), qn, qb);
			if (S.sm6 && S.pso_mv5) { // the same frame's vectors from the shader model 5 pass too (mvdump5-<k>.bmp): the two compared
				ID3D12PipelineState *keep = S.pso_mv;
				S.pso_mv = S.pso_mv5;
				motion_pass(d, w);
				S.pso_mv = keep;
				qn = 0;
				barrier(qb, &qn, w->motion, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
				ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), qn, qb);
				snprintf(path, sizeof(path), "mw2coop/native11/mvdump5-%u.bmp", k);
				dump_texture(d, w->motion, w->rw, w->rh, 4, path);
				qn = 0;
				barrier(qb, &qn, w->motion, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
				ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), qn, qb);
			}
			color_to(d, w, color_img, D3D12_RESOURCE_STATE_COPY_SOURCE);
			snprintf(path, sizeof(path), "mw2coop/native11/mvcol-%u.bmp", k);
			dump_texture(d, cres, w->rw, w->rh, 4, path);
			color_to(d, w, color_img, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
			log_printf("natfsr3: QA: motion vectors %u written (view 0, its upscale %u): %d moving objects drawn", k, w->frame, w->objn);
		}
	}
	l = nat12_list(d);
	if (!mv_done && !w->motion_state) { // no vectors yet: the texture of zeros is read as it is
		barrier(b, &n, w->motion, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		w->motion_state = 1;
	}
	if (!w->out_state) {
		barrier(b, &n, w->out, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		w->out_state = 1;
	}
	if (n)
		ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	n = 0;
	color_to(d, w, color_img, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	w->mv_final = w->motion;
	nat12_gpu_mark(d, "up: refinement, luminance");
	if (S.refine && refine_pass(d, w, color_img, cres, mv_done))
		w->mv_final = w->motion2;
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	const float dt_ms = w->last_tick.QuadPart ? (float)((now.QuadPart - w->last_tick.QuadPart) * 1000.0 / (double)S.freq.QuadPart) : 16.6f;
	w->last_tick = now;
	const float jx = w->jit_used ? w->jx : 0.0f, jy = w->jit_used ? w->jy : 0.0f; // (what the view's draws got)
	int reset = 0;
	{
		char why[160] = "the view's first frame";
		static int force = -1; // QA (FSR3_FORCERESET=1): a history reset in every frame, as camera-relative frames had until 2026-12-01 (an A/B in one build)
		if (force < 0)
			force = getenv("FSR3_FORCERESET") != NULL;
		if (w->frame == 0)
			reset = 1;
		else if (force) {
			reset = 1;
			snprintf(why, sizeof(why), "FSR3_FORCERESET");
		}
		else if (!w->prev_ok) {
			reset = 1;
			snprintf(why, sizeof(why), "no 3D view of this player in the frame before (menu, loading screen, film)");
		} else if (w->held_seen != natfsr3_frames_held) {
			reset = 1;
			snprintf(why, sizeof(why), "the frame before was not shown: draws were left out while their shaders or pipeline states were made");
		} else if (!w->new_ok || !mv_done) {
			reset = 1;
			snprintf(why, sizeof(why), "no camera in this frame%s", w->rel_ok && !w->abs_ok ? " (a camera-relative matrix without the world surfaces' eye)" : "");
		} else if (!w->jit_used) {
			reset = 1;
			snprintf(why, sizeof(why), "the view's draws were not jittered");
		} else if (camera_cut(w, why, sizeof(why)))
			reset = 1;
		static unsigned resets;
		if (reset && w->frame && (++resets <= 20 || resets % 100 == 0))
			log_printf("natfsr3: view %d: history reset %u at its frame %u: %s", view, resets, w->frame, why);
		w->held_seen = natfsr3_frames_held;
	}
	float vfov = 1.0f, zn = 4.0f, zf = 40000.0f;
	if (w->new_ok) {
		float a, b2, c;
		if (camera_from_matrix(w->m_new, &a, &b2, &c)) {
			vfov = a;
			zn = b2;
			zf = c;
		}
	}
	ffxReturnCode_t rc;
	nat12_gpu_mark(d, settings_dlss() ? "up: DLSS" : "up: FSR 3");
	if (settings_dlss())
		rc = dlss_dispatch(l, view, w, cres, jx, jy, reset, dt_ms) ? FFX_API_RETURN_OK : FFX_API_RETURN_ERROR;
	else {
		struct ffxDispatchDescUpscale dd;
		memset(&dd, 0, sizeof(dd));
		dd.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
		dd.commandList = l;
		dd.color = ffx_res(cres, w->rw, w->rh, FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
		dd.depth = ffx_res(w->depth, w->rw, w->rh, FFX_API_SURFACE_FORMAT_R32_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
		static int nouse = -1; // QA (FSR3_MASKNOUSE=1): the mask is made (and dumped) but not given to FSR 3, an A/B of what it does in one build
		if (nouse < 0)
			nouse = getenv("FSR3_MASKNOUSE") != NULL;
		if (w->reactive && w->mask_frame == S.frame + 1 && !nouse) { // (this frame's: natfsr3_fx made it around the late 3D effects)
			dd.reactive = ffx_res(w->reactive, w->rw, w->rh, FFX_API_SURFACE_FORMAT_R8_UNORM, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
			w->n_mask++;
		}
		dd.motionVectors = ffx_res(w->mv_final, w->rw, w->rh, FFX_API_SURFACE_FORMAT_R16G16_FLOAT, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
		dd.output = ffx_res(w->out, w->ow, w->oh, FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM, FFX_API_RESOURCE_USAGE_UAV, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
		dd.jitterOffset.x = jx;
		dd.jitterOffset.y = jy;
		dd.motionVectorScale.x = 1.0f;
		dd.motionVectorScale.y = 1.0f;
		dd.renderSize.width = w->rw;
		dd.renderSize.height = w->rh;
		dd.upscaleSize.width = w->ow;
		dd.upscaleSize.height = w->oh;
		const int sh = settings_fsr3_sharpness();
		dd.enableSharpening = sh > 0;
		dd.sharpness = (float)sh / 100.0f;
		dd.frameTimeDelta = dt_ms;
		dd.preExposure = 1.0f;
		dd.reset = reset;
		dd.cameraNear = zn;
		dd.cameraFar = zf;
		dd.cameraFovAngleVertical = vfov;
		dd.viewSpaceToMetersFactor = 0.0254f; // the game's units are inches
		dd.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
		rc = S.dispatch(&w->ctx, &dd.header);
	}
	static int dlog, dfail;
	// (a failure that lasts was written every frame, a synchronous write on the render thread: the first 20, then one in 600, audit 2026-11-18, upscalers F3)
	if (dlog++ < 3 || (rc != FFX_API_RETURN_OK && (dfail++ < 20 || dfail % 600 == 0)))
		log_printf("natfsr3: view %d: %s -> %u (0 = OK), frame time %.1f ms, vectors %d, jitter %.3f,%.3f", view, settings_dlss() ? "DLSS evaluate" : "ffxDispatch", (unsigned)rc, dt_ms, mv_done, jx, jy);
	w->n_frames++;
	w->n_mv += mv_done;
	w->n_reset += reset;
	w->n_rel += w->new_ok && w->rel_space;
	if (w->n_frames % 600 == 0) // a status line now and then: how many of the view's frames had vectors, how many of those cameras were camera relative, resets
		log_printf("natfsr3: view %d: %u upscaled frames, %u with camera vectors, %u with a camera-relative camera, %u history resets, %u with a reactive mask; jitter %.3f,%.3f", view,
				   w->n_frames, w->n_mv, w->n_rel, w->n_reset, w->n_mask, jx, jy);
	nat12_invalidate_state(d); // (FFX / NGX set their own descriptor heaps and root signatures on the list)
	// the view's next jitter (its draws of the next frame get it)
	w->pjx = jx;
	w->pjy = jy;
	w->jit_used = 0;
	w->frame++;
	next_jitter(w);
	if (rc != FFX_API_RETURN_OK)
		return 0;
	w->upscaled = 1; // (only now: a frame whose depth pass or dispatch failed does not continue the history chain, review 2026-12-01)
	// the output into the view's rectangle of the image the 2D passes draw into
	nat12_gpu_mark(d, "up: output copy");
	l = nat12_list(d);
	barrier(b, &n, w->out, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	n = 0;
	nat12_image_transition(d, out_img, D3D12_RESOURCE_STATE_COPY_DEST);
	if (ox == 0 && oy == 0 && w->ow == ow && w->oh == oh)
		ID3D12GraphicsCommandList_CopyResource(l, nat12_image_res(out_img), w->out);
	else {
		D3D12_TEXTURE_COPY_LOCATION dst, src;
		memset(&dst, 0, sizeof(dst));
		memset(&src, 0, sizeof(src));
		dst.pResource = nat12_image_res(out_img);
		dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		src.pResource = w->out;
		src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		const D3D12_BOX box = {0, 0, 0, w->ow, w->oh, 1};
		ID3D12GraphicsCommandList_CopyTextureRegion(l, &dst, ox, oy, 0, &src, &box);
	}
	if (w->seq_k && w->mask_frame == S.frame + 1) { // QA (FSR3_SEQDUMP): FSR 3's input and output of this frame of the sequence (its mask was written by natfsr3_fx)
		char path[64];
		snprintf(path, sizeof(path), "mw2coop/native11/seq-out-%d.bmp", w->seq_k);
		dump_texture(d, w->out, w->ow, w->oh, 4, path);
		color_to(d, w, color_img, D3D12_RESOURCE_STATE_COPY_SOURCE);
		snprintf(path, sizeof(path), "mw2coop/native11/seq-in-%d.bmp", w->seq_k);
		dump_texture(d, cres, w->rw, w->rh, 4, path);
		l = nat12_list(d);
	}
	w->seq_k = 0;
	barrier(b, &n, w->out, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	return 1;
}

// FSR 3's reactive mask. The game draws its late 3D effects (dust, smoke, sparks, muzzle flashes: rva 0x63680, the scene's last pass, depth test on, no motion of their own) over the
// lit world, then its post passes (the glow) and the frame's 2D. FSR 3 takes them for surfaces of the world and keeps them from its history, so they smear when the view moves.
// AMD's answer is a reactive mask made from the picture with and without them (FSR's own generator, ffxDispatchDescUpscaleGenerateReactiveMask), with its sample's binary
// values (0.9 where the largest channel's difference is 0.2 or more, else 0) but without its tonemap, which is for an HDR picture: on MW2's LDR one nothing reached the cut
// off through it (QA 2026-12-01, the airport: the largest tonemapped difference 0.17, the mask empty in all seven dumps). A graded mask (the plain difference) was tried too: a
// muzzle flash then marked 11% of the view at 0.3 or more, but the airport's faint haze gave 0.02-0.15 over 30-77% of it, which would only let the jitter shimmer through there.
// The copy without them must be taken where they start, not at the upscale: the post passes in
// between change the whole picture (the 2026-12-01 note in CHANGELOG.md). after = 0: the view's rectangle of the scene `img` (render pixels) is copied before the pass; after = 1: the
// mask is made from that copy and the scene now; the view's upscale of this frame passes it to FSR 3. 1 when done.
// QA (FSR3_MASKDUMP=<n>[,<n>..]): at those masks of view 0 (counted from its first one) the reactive mask and the picture with the effects it was made from are written to
// mw2coop/native11/mask-<n>.pgm and pre-<n>.bmp (each waits for the GPU). `tex` is in COPY_SOURCE; bpp 1 (R8) or 4 (BGRA). Returns how many of an R8 texture's pixels are
// not 0 (-1: the read failed); `path` NULL: only that, no file.
static int mask_dump_wanted(unsigned n)
{
	const char *e = getenv("FSR3_MASKDUMP");
	if (!e)
		return 0;
	while (*e) {
		if ((unsigned)strtoul(e, (char **)&e, 10) == n)
			return 1;
		while (*e && (*e < '0' || *e > '9'))
			e++;
	}
	return 0;
}
static int dump_texture(nat_device *d, ID3D12Resource *tex, UINT w, UINT h, int bpp, const char *path)
{
	D3D12_RESOURCE_DESC td = ID3D12Resource_GetDesc(tex);
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
	UINT rows = 0;
	UINT64 rowsz = 0, total = 0;
	ID3D12Device_GetCopyableFootprints(S.dev, &td, 0, 1, 0, &fp, &rows, &rowsz, &total);
	D3D12_HEAP_PROPERTIES hp;
	memset(&hp, 0, sizeof(hp));
	hp.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC bd;
	memset(&bd, 0, sizeof(bd));
	bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	bd.Width = total;
	bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
	bd.SampleDesc.Count = 1;
	bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	ID3D12Resource *rb = NULL;
	if (FAILED(ID3D12Device_CreateCommittedResource(S.dev, &hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&rb)))
		return -1;
	int nz = -1;
	D3D12_TEXTURE_COPY_LOCATION dst, src;
	memset(&dst, 0, sizeof(dst));
	memset(&src, 0, sizeof(src));
	dst.pResource = rb;
	dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	dst.PlacedFootprint = fp;
	src.pResource = tex;
	src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	ID3D12GraphicsCommandList_CopyTextureRegion(nat12_list(d), &dst, 0, 0, 0, &src, NULL);
	nat12_flush(d);
	uint8_t *p = NULL;
	D3D12_RANGE rr = {0, (SIZE_T)total};
	if (SUCCEEDED(ID3D12Resource_Map(rb, 0, &rr, (void **)&p)) && p) {
		if (bpp == 1) {
			nz = 0;
			for (UINT y = 0; y < h; y++)
				for (UINT x = 0; x < w; x++)
					nz += p[(size_t)y * fp.Footprint.RowPitch + x] != 0;
		}
		FILE *f = path ? fopen(path, "wb") : NULL;
		if (f) {
			if (bpp == 1) {
				fprintf(f, "P5\n%u %u\n255\n", w, h);
				for (UINT y = 0; y < h; y++)
					fwrite(p + (size_t)y * fp.Footprint.RowPitch, 1, w, f);
			} else {
				uint8_t hd[54];
				memset(hd, 0, sizeof(hd));
				const uint32_t img = w * h * 4, fsz = 54 + img;
				hd[0] = 'B', hd[1] = 'M';
				memcpy(hd + 2, &fsz, 4);
				hd[10] = 54;
				hd[14] = 40;
				const int32_t bw = (int32_t)w, bh = -(int32_t)h;
				memcpy(hd + 18, &bw, 4);
				memcpy(hd + 22, &bh, 4);
				hd[26] = 1;
				hd[28] = 32;
				memcpy(hd + 34, &img, 4);
				fwrite(hd, 1, 54, f);
				for (UINT y = 0; y < h; y++)
					fwrite(p + (size_t)y * fp.Footprint.RowPitch, 1, (size_t)w * 4, f);
			}
			fclose(f);
			log_printf("natfsr3: QA: wrote %s", path);
		}
		D3D12_RANGE none = {0, 0};
		ID3D12Resource_Unmap(rb, 0, &none);
	}
	ID3D12Resource_Release(rb);
	return nz;
}

int natfsr3_fx(nat_device *d, int view, const long rect[4], nat_image *img, int after)
{
	if (!S.ok || settings_dlss() || !settings_fsr3_reactive() || view < 0 || view >= NV || !img)
		return 0;
	view_t *w = &V[view];
	unsigned iw, ih, s;
	nat_image_size(img, &iw, &ih, &s);
	if (!w->made || !w->opaque || !w->reactive || !w->ctx || iw != S.iw || ih != S.ih || s > 1 || rect[0] != (long)w->rx || rect[1] != (long)w->ry ||
		rect[2] - rect[0] != (long)w->rw || rect[3] - rect[1] != (long)w->rh)
		return 0; // (not made yet, or its rectangle changed: the next upscale makes it again)
	ID3D12GraphicsCommandList *l = nat12_list(d);
	D3D12_RESOURCE_BARRIER b[3];
	int n = 0;
	D3D12_TEXTURE_COPY_LOCATION dst, src;
	memset(&dst, 0, sizeof(dst));
	memset(&src, 0, sizeof(src));
	dst.Type = src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	src.pResource = nat12_image_res(img);
	const D3D12_BOX box = {w->rx, w->ry, 0, w->rx + w->rw, w->ry + w->rh, 1};
	if (!after) {
		nat12_image_transition(d, img, D3D12_RESOURCE_STATE_COPY_SOURCE);
		if (w->opaque_state != D3D12_RESOURCE_STATE_COPY_DEST) {
			barrier(b, &n, w->opaque, w->opaque_state, D3D12_RESOURCE_STATE_COPY_DEST);
			ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
			w->opaque_state = D3D12_RESOURCE_STATE_COPY_DEST;
		}
		dst.pResource = w->opaque;
		ID3D12GraphicsCommandList_CopyTextureRegion(l, &dst, 0, 0, 0, &src, &box);
		w->opaque_frame = S.frame + 1;
		return 1;
	}
	if (w->opaque_frame != S.frame + 1 || !S.dispatch)
		return 0;
	nat12_gpu_mark(d, "fx: reactive mask");
	// the picture with the effects at (0, 0) of a view-sized texture: the view's own color copy (the split screen; its upscale copies it again), or the scene itself
	ID3D12Resource *pre = nat12_image_res(img);
	if (w->color) {
		color_to(d, w, img, D3D12_RESOURCE_STATE_COPY_DEST);
		nat12_image_transition(d, img, D3D12_RESOURCE_STATE_COPY_SOURCE);
		dst.pResource = w->color;
		ID3D12GraphicsCommandList_CopyTextureRegion(l, &dst, 0, 0, 0, &src, &box);
		pre = w->color;
	}
	color_to(d, w, img, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	n = 0;
	if (w->opaque_state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
		barrier(b, &n, w->opaque, w->opaque_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		w->opaque_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	}
	if (w->reactive_state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
		barrier(b, &n, w->reactive, w->reactive_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		w->reactive_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	}
	if (n)
		ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	struct ffxDispatchDescUpscaleGenerateReactiveMask g;
	memset(&g, 0, sizeof(g));
	g.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE_GENERATEREACTIVEMASK;
	g.commandList = l;
	g.colorOpaqueOnly = ffx_res(w->opaque, w->rw, w->rh, FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	g.colorPreUpscale = ffx_res(pre, w->rw, w->rh, FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
	g.outReactive = ffx_res(w->reactive, w->rw, w->rh, FFX_API_SURFACE_FORMAT_R8_UNORM, FFX_API_RESOURCE_USAGE_UAV, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
	g.renderSize.width = w->rw;
	g.renderSize.height = w->rh;
	g.scale = 1.0f; // (see above: AMD's binary values, no tonemap)
	g.cutoffThreshold = 0.2f;
	g.binaryValue = 0.9f;
	g.flags = FFX_UPSCALE_AUTOREACTIVEFLAGS_APPLY_THRESHOLD | FFX_UPSCALE_AUTOREACTIVEFLAGS_USE_COMPONENTS_MAX;
	const ffxReturnCode_t rc = S.dispatch(&w->ctx, &g.header);
	nat12_invalidate_state(d); // (FFX sets its own descriptor heaps and root signature on the list)
	if (rc != FFX_API_RETURN_OK) {
		static int told;
		if (told++ < 5)
			log_printf("natfsr3: view %d: the reactive mask -> %u (0 = OK)", view, (unsigned)rc);
		return 0;
	}
	l = nat12_list(d);
	n = 0;
	barrier(b, &n, w->reactive, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	ID3D12GraphicsCommandList_ResourceBarrier(l, n, b);
	w->reactive_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	w->mask_frame = S.frame + 1;
	if (view == 0 && mask_dump_wanted(++w->masks_made)) { // (QA)
		char path[64];
		n = 0;
		barrier(b, &n, w->reactive, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
		ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), n, b);
		snprintf(path, sizeof(path), "mw2coop/native11/mask-%u.pgm", w->masks_made);
		dump_texture(d, w->reactive, w->rw, w->rh, 1, path);
		n = 0;
		barrier(b, &n, w->reactive, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), n, b);
		if (!w->color) {
			nat12_image_transition(d, img, D3D12_RESOURCE_STATE_COPY_SOURCE);
			snprintf(path, sizeof(path), "mw2coop/native11/pre-%u.bmp", w->masks_made);
			dump_texture(d, nat12_image_res(img), w->rw, w->rh, 4, path);
		}
		n = 0;
		barrier(b, &n, w->opaque, w->opaque_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
		ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), n, b);
		snprintf(path, sizeof(path), "mw2coop/native11/opaque-%u.bmp", w->masks_made);
		dump_texture(d, w->opaque, w->rw, w->rh, 4, path);
		n = 0;
		barrier(b, &n, w->opaque, D3D12_RESOURCE_STATE_COPY_SOURCE, w->opaque_state);
		ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), n, b);
	}
	// QA (FSR3_SEQDUMP=<from>[,<count>]): from view 0's mask <from> on, the first mask that marks 0.5% or more of the view starts <count> (default 60) frames in a row whose
	// mask, FSR 3 input and output are written: seq-mask-<k>.pgm here, seq-in-<k>.bmp and seq-out-<k>.bmp at the upscale (each waits for the GPU). Measures what the mask does
	// to effects (with FSR3_MASKNOUSE=1 the same frames without it; scratch qa: masksmear.py).
	static struct {
		int read, from, count, k;
	} sq;
	if (!sq.read) {
		sq.read = 1;
		const char *e = getenv("FSR3_SEQDUMP"), *c = e ? strchr(e, ',') : NULL;
		sq.from = e ? atoi(e) : 0;
		sq.count = e ? (c ? atoi(c + 1) : 60) : 0;
	}
	if (view == 0 && sq.k < sq.count && (int)w->masks_made >= sq.from) {
		n = 0;
		barrier(b, &n, w->reactive, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
		ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), n, b);
		if (sq.k > 0 || dump_texture(d, w->reactive, w->rw, w->rh, 1, NULL) * 200 >= (int)(w->rw * w->rh)) {
			char path[64];
			if (!sq.k)
				log_printf("natfsr3: QA: the sequence starts at view 0's mask %u", w->masks_made);
			w->seq_k = ++sq.k;
			snprintf(path, sizeof(path), "mw2coop/native11/seq-mask-%d.pgm", sq.k);
			dump_texture(d, w->reactive, w->rw, w->rh, 1, path);
		}
		n = 0;
		barrier(b, &n, w->reactive, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(d), n, b);
	}
	static int told_ok;
	if (!told_ok++)
		log_printf("natfsr3: view %d: the first reactive mask (%ux%u) was made around the late 3D effects", view, w->rw, w->rh);
	return 1;
}

// the end of the frame (the present): each view's camera of this frame is its next frame's previous one; a view without a 3D picture breaks its chain
void natfsr3_frame_end(void)
{
	if (!S.ok)
		return;
	if (S.objmv_on) { // (a view that drew no moving objects' pass this frame forgets its records)
		extern void nd_object_motion_frame_end(int ran0, int ran1);
		nd_object_motion_frame_end(S.objmv_ran[0], S.objmv_ran[1]);
		S.objmv_ran[0] = S.objmv_ran[1] = 0;
	}
	for (int v = 0; v < NV; v++) {
		view_t *w = &V[v];
		if (w->upscaled && w->new_ok) {
			memcpy(w->m_prev, w->m_new, sizeof(w->m_prev));
			memcpy(w->eye_prev, w->eye_new, sizeof(w->eye_prev));
			w->prev_ok = 1;
		} else {
			w->prev_ok = 0;
			w->prev_valid = 0; // (no 3D picture of this view: its next frame has nothing to compare with)
		}
		w->upscaled = 0;
		w->rel_ok = w->abs_ok = w->new_ok = 0;
		memset(w->eye_n, 0, sizeof(w->eye_n));
	}
	S.frame++;
}
