// The flush half of the new back end on Direct3D 11 (see natdraw11.h).
#include "natfilm.h"
#include "natdraw11.h"

#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sm3.h"
#include "state11.h"

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ key -> object caches
typedef struct {
	uint32_t key[8];
	void *val;
	int used;
} kc_entry;
typedef struct {
	kc_entry *e;
	size_t cap, n;
} kc;

static size_t kc_hash(const uint32_t *k)
{
	uint64_t h = 1469598103934665603ull;
	for (int i = 0; i < 8; i++)
		h = (h ^ k[i]) * 1099511628211ull;
	return (size_t)(h ^ h >> 29);
}
static void *kc_get(kc *c, const uint32_t *key, int *found)
{
	*found = 0;
	if (!c->cap)
		return NULL;
	for (size_t i = kc_hash(key) & (c->cap - 1);; i = (i + 1) & (c->cap - 1)) {
		if (!c->e[i].used)
			return NULL;
		if (!memcmp(c->e[i].key, key, 32)) {
			*found = 1;
			return c->e[i].val;
		}
	}
}
static void kc_put(kc *c, const uint32_t *key, void *val)
{
	if (!c->cap || (c->n + 1) * 2 > c->cap) {
		kc_entry *old = c->e;
		const size_t oc = c->cap;
		c->cap = oc ? oc * 2 : 256;
		c->e = calloc(c->cap, sizeof(kc_entry));
		c->n = 0;
		for (size_t i = 0; i < oc; i++)
			if (old[i].used)
				kc_put(c, old[i].key, old[i].val);
		free(old);
	}
	for (size_t i = kc_hash(key) & (c->cap - 1);; i = (i + 1) & (c->cap - 1)) {
		if (!c->e[i].used) {
			memcpy(c->e[i].key, key, 32);
			c->e[i].val = val;
			c->e[i].used = 1;
			c->n++;
			return;
		}
	}
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ declarations and shaders
// Declarations and shaders start with the vtable pointer of a Direct3D 9 object: the engine's unload code (0x9180 and its siblings) calls Release (+0x10) on the pointer it kept.
static void *obj_vt[4];
static long obj_nop(void *self)
{
	(void)self;
	return 0;
}
static long decl_release(void *self);
static long shader_release(void *self);
static void *decl_vt[4], *shader_vt[4];
static void obj_vts_init(void)
{
	if (decl_vt[0])
		return;
	decl_vt[0] = decl_vt[1] = (void *)obj_nop;
	decl_vt[2] = (void *)decl_release;
	decl_vt[3] = (void *)obj_nop;
	shader_vt[0] = shader_vt[1] = (void *)obj_nop;
	shader_vt[2] = (void *)shader_release;
	shader_vt[3] = (void *)obj_nop;
	(void)obj_vt;
}

struct nd_decl {
	void **vt;
	nd_elem el[32];
	int n;
	sm3_int_input ints[32];
	int nints;
	unsigned sig;
};

nd_decl *nd_decl_create(const nd_elem *elems, int count)
{
	nd_decl *d = calloc(1, sizeof(*d));
	obj_vts_init();
	d->vt = decl_vt;
	d->n = count > 32 ? 32 : count;
	memcpy(d->el, elems, (size_t)d->n * sizeof(nd_elem));
	unsigned h = 17;
	for (int i = 0; i < d->n; i++) {
		const int t = d->el[i].type;
		if (t != 5 && t != 6 && t != 7) // UBYTE4, SHORT2, SHORT4
			continue;
		d->ints[d->nints].usage = d->el[i].usage;
		d->ints[d->nints].index = d->el[i].index;
		d->ints[d->nints].kind = t == 5 ? 1 : 2;
		h = h * 31 + (unsigned)(d->el[i].usage | d->el[i].index << 4 | d->ints[d->nints].kind << 8);
		d->nints++;
	}
	d->sig = d->nints ? h : 0;
	if (d->nints) // (the warm-up compiles the vertex shaders for these inputs too: natcache.h)
		nat_shader_note_ints(d->ints, d->nints, d->sig);
	return d;
}
void nd_decl_destroy(nd_decl *d)
{
	free(d);
}

float nd_hud_scale[2];
int nd_atoc = 1;
int nd_aniso_override; // [display] aniso: 0 = the game's own, 2..16 = forced for mipmapped textures
float nd_lod_bias;     // the texture LOD bias of the world pass with FSR 3 / DLSS (natfsr3.c sets it: AMD's log2(render / output) - 1); not applied to the 2D passes (they draw while nd_hud_scale is set)
unsigned nd_next_min_index, nd_next_num_vertices; // (natdraw11.h; only Direct3D 12 uses them)
unsigned nd_refuse_why[8]; // QA: the refused draws by reason (no vs, no declaration, no state words, shader variant, layout, no index buffer, no vertex stream, no render target), logged by natboot
int nd_clear_trace; // QA ([native] ndclearlog=1): every colour clear of the native device is recorded, written by nd_clear_flush
typedef struct {
	unsigned flags;
	float rgba[4];
	unsigned w, h;
	float vp[4];
	const char *target;
} nd_clear_rec;
static nd_clear_rec clear_recs[64];
static unsigned clear_n; // total clears since the last flush

void nd_clear_flush(void); // nat11.h (declared here too: d3d11.h does not pull it in)
void nd_clear_flush(void)
{
	for (unsigned i = 0; i < clear_n && i < 64; i++) {
		const nd_clear_rec *r = &clear_recs[i];
		if (nat_log_hook)
			nat_log_hook("native11: clear #%u flags %u rgba %.2f %.2f %.2f %.2f target %s %ux%u viewport %.0f %.0f %.0f %.0f", i + 1, r->flags, r->rgba[0], r->rgba[1], r->rgba[2], r->rgba[3],
				     r->target, r->w, r->h, r->vp[0], r->vp[1], r->vp[2], r->vp[3]);
	}
	if (clear_n > 64 && nat_log_hook)
		nat_log_hook("native11: clear #64..%u not kept (the buffer holds 64)", clear_n);
	clear_n = 0;
}

int nd_trace; // QA (MW2COOP_TRACEFRAME): while set, every draw / clear / stretch is logged with its target, textures and first constants

struct nd_shader {
	void **vt;
	nat_device *dev;
	uint32_t *code;
	size_t dwords;
	int is_vs;
	struct {
		unsigned sig;
		nat_shader *s;
	} var[32]; // the variants of one shader: a vertex shader per vertex declaration, a pixel shader per set of samplers that hold depth textures (hardware shadow maps)
	int nvar;
	int failed;
	unsigned hash; // FNV-1a of the code: the name of its MW2COOP_DUMPSHADERS file
};

nd_shader *nd_shader_create(nd *d, const uint32_t *code, size_t dwords)
{
	(void)d; // kept for the shared D3D11/D3D12 backend interface
	nat_shader_prewarm(code, dwords);
	nd_shader *s = calloc(1, sizeof(*s));
	obj_vts_init();
	s->vt = shader_vt;
	s->code = malloc(dwords * 4);
	memcpy(s->code, code, dwords * 4);
	s->dwords = dwords;
	s->is_vs = (code[0] >> 16) == 0xfffe;
	s->hash = 2166136261u;
	for (size_t i = 0; i < dwords * 4; i++)
		s->hash = (s->hash ^ ((const uint8_t *)code)[i]) * 16777619u;
	return s;
}
void nd_shader_destroy(nd_shader *s)
{
	if (!s)
		return;
	for (int i = 0; i < s->nvar; i++)
		nat_shader_destroy(s->var[i].s);
	free(s->code);
	free(s);
}
static long decl_release(void *self)
{
	nd_decl_destroy((nd_decl *)self);
	return 0;
}
static long shader_release(void *self)
{
	nd_shader_destroy((nd_shader *)self);
	return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the flush
struct nd {
	nat_device *dev;
	ID3D11Device *d3d;
	ID3D11DeviceContext *ctx;
	ID3D11DeviceContext1 *ctx1; // (Direct3D 11.1, for ClearView: asked once, NULL without it)
	int ctx1_asked;
	nd_ops ops;
	ID3D11Buffer *cb_vs, *cb_ps, *cb_ints, *cb_alpha;
	kc blend, depth, raster, sampler, layout;
	nat_image *rt, *ds;
	float vp[6];
	int scissor_on;
	int vs_was_mod; // the last draw uploaded a jittered matrix
	RECT scissor;
	unsigned stencil_ref, stencil_rmask, stencil_wmask;
	nat_buffer *vb[4];
	unsigned vb_off[4], vb_stride[4];
	nat_buffer *ib;
	int ib32;
	char err[128];
	unsigned n_states, n_layouts, n_shaders, n_uploads, n_draws, n_refused;
	ID3D11Buffer *vb_cur[4];
	int vp_dirty;
	int consts_init;
	nat_shader *blit_vs, *blit_ps;
	ID3D11Buffer *blit_cb;
	ID3D11SamplerState *blit_smp[2];
	ID3D11BlendState *blit_blend, *blit_blend_alpha;
	int blit_alpha; // nd_overlay: the blit blends by the source's alpha
	ID3D11RasterizerState *blit_rs;
	ID3D11DepthStencilState *blit_ds;
	nat_shader *grade_ps; // the cinematic look (nd_grade)
	ID3D11Buffer *grade_cb;
	int blit_grade;
	float grade_k[12];
	nat_image *grade_img;
	unsigned grade_w, grade_h;
	nat_shader *ssao_ps[2][2]; // SSAO: [the occlusion term, the blur and apply][MSAA]
	int ssao_failed;
	nat_image *ao_img;
	unsigned ao_w, ao_h;
	// What is bound on the context now (the draws set only what changed): valid while `epoch` equals nat11_state_epoch, which every other user of the context
	// (nd_stretch, the final passes, a device reset) moves on
	unsigned epoch;
	int b_valid;
	ID3D11RenderTargetView *b_rtv;
	ID3D11DepthStencilView *b_dsv;
	D3D11_VIEWPORT b_vp;
	RECT b_scr;
	ID3D11RasterizerState *b_rs;
	ID3D11BlendState *b_bs;
	ID3D11DepthStencilState *b_dss;
	unsigned b_sref;
	ID3D11InputLayout *b_layout;
	void *b_vs, *b_ps;
	ID3D11ShaderResourceView *b_srv[16];
	ID3D11SamplerState *b_smp[16];
	ID3D11Buffer *b_vb[4];
	UINT b_stride[4], b_off[4];
	ID3D11Buffer *b_ib;
	DXGI_FORMAT b_ibf;
	float b_alpha[4];
	int b_alpha_ok;
	unsigned n_binds, n_skipped; // QA: state calls made / left out (nd_bind_stats)
};

// The draws used to set the whole pipeline every time: the targets, viewport, scissor, three state objects, layout, two shaders, five constant buffers, 16 texture and 16
// sampler slots, four vertex streams and the index buffer, and to write the alpha test's constants with a Map DISCARD, for each of the frame's thousands of draws. The
// Direct3D 11 runtime and driver check and copy every one of those (Vlad, 2026-11-30: DirectX 11 at 39 fps with the GPU 11% busy where DirectX 9 ran 76 fps at 55% and the
// native DirectX 12 96 fps at 72%). Now a draw sets what differs from what is bound. Binding a target makes Direct3D 11 unbind the target's texture from the inputs, so a
// change of targets rebinds the textures too. QA: MW2COOP_ND11_NOCACHE=1 binds everything at every draw as before.
volatile unsigned nat11_state_epoch = 1;
static int nd_nocache = -1;
int nd_ab_off; // QA (MW2COOP_FRAMETIME_AB=1): natboot.c flips it at every 5 s window of its frame time log: the record of what is bound is off in every second window
void nd_bind_stats(const nd *d, unsigned *binds, unsigned *skipped)
{
	*binds = d->n_binds;
	*skipped = d->n_skipped;
}

static ID3D11Buffer *make_cb(nd *d, unsigned size)
{
	D3D11_BUFFER_DESC bd = {0};
	bd.ByteWidth = size;
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ID3D11Buffer *b = NULL;
	ID3D11Device_CreateBuffer(d->d3d, &bd, NULL, &b);
	return b;
}

static void put_cb(nd *d, ID3D11Buffer *b, const void *data, size_t size)
{
	D3D11_MAPPED_SUBRESOURCE m;
	if (b && SUCCEEDED(ID3D11DeviceContext_Map(d->ctx, (ID3D11Resource *)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		memcpy(m.pData, data, size);
		ID3D11DeviceContext_Unmap(d->ctx, (ID3D11Resource *)b, 0);
	}
}

nd *nd_create(nat_device *dev, const nd_ops *ops)
{
	nd *d = calloc(1, sizeof(*d));
	d->dev = dev;
	d->d3d = nat_d3d_device(dev);
	d->ctx = nat_d3d_context(dev);
	d->ops = *ops;
	d->cb_vs = make_cb(d, 4096);
	d->cb_ps = make_cb(d, 4096);
	d->cb_ints = make_cb(d, 384);
	d->cb_alpha = make_cb(d, 16);
	static const uint8_t zeros[384];
	put_cb(d, d->cb_ints, zeros, sizeof(zeros)); // integer / boolean constants: nothing in the pass lists sets them
	unsigned w, h;
	nat_get_size(dev, &w, &h);
	d->vp[2] = (float)w;
	d->vp[3] = (float)h;
	d->vp[5] = 1.0f;
	d->vp_dirty = 1;
	d->stencil_rmask = d->stencil_wmask = 0xff;
	return d;
}

void nd_destroy(nd *d)
{
	if (!d)
		return;
	if (d->ctx1)
		ID3D11DeviceContext1_Release(d->ctx1);
	kc *all[] = {&d->blend, &d->depth, &d->raster, &d->sampler, &d->layout};
	for (int k = 0; k < 5; k++) {
		for (size_t i = 0; i < all[k]->cap; i++)
			if (all[k]->e[i].used && all[k]->e[i].val && all[k]->e[i].val != (void *)1)
				IUnknown_Release((IUnknown *)all[k]->e[i].val);
		free(all[k]->e);
	}
	if (d->cb_vs)
		ID3D11Buffer_Release(d->cb_vs);
	if (d->cb_ps)
		ID3D11Buffer_Release(d->cb_ps);
	if (d->cb_ints)
		ID3D11Buffer_Release(d->cb_ints);
	if (d->cb_alpha)
		ID3D11Buffer_Release(d->cb_alpha);
	if (d->grade_img)
		nat_image_destroy(d->grade_img);
	if (d->ao_img)
		nat_image_destroy(d->ao_img);
	if (d->grade_cb)
		ID3D11Buffer_Release(d->grade_cb);
	free(d);
}

void nd_set_targets(nd *d, nat_image *color, nat_image *depth)
{
	d->rt = color;
	d->ds = depth;
}
void nd_get_targets(nd *d, nat_image **color, nat_image **depth)
{
	*color = d->rt;
	*depth = d->ds;
}
void nd_set_viewport(nd *d, float x, float y, float w, float h, float min_z, float max_z)
{
	d->vp[0] = x;
	d->vp[1] = y;
	d->vp[2] = w;
	d->vp[3] = h;
	d->vp[4] = min_z;
	d->vp[5] = max_z;
	d->vp_dirty = 1;
}
void nd_set_scissor(nd *d, int enable, int left, int top, int right, int bottom)
{
	d->scissor_on = enable;
	d->scissor.left = left;
	d->scissor.top = top;
	d->scissor.right = right;
	d->scissor.bottom = bottom;
}
void nd_set_scissor_rect(nd *d, int left, int top, int right, int bottom)
{
	d->scissor.left = left;
	d->scissor.top = top;
	d->scissor.right = right;
	d->scissor.bottom = bottom;
}
void nd_set_scissor_enable(nd *d, int enable)
{
	d->scissor_on = enable;
}
void nd_set_stencil(nd *d, unsigned ref, unsigned read_mask, unsigned write_mask)
{
	d->stencil_ref = ref;
	d->stencil_rmask = read_mask;
	d->stencil_wmask = write_mask;
}
void nd_set_stream(nd *d, unsigned slot, nat_buffer *vb, unsigned offset, unsigned stride)
{
	if (slot < 4) {
		d->vb[slot] = vb;
		d->vb_off[slot] = offset;
		d->vb_stride[slot] = stride;
	}
}
void nd_set_indices(nd *d, nat_buffer *ib, int is32)
{
	d->ib = ib;
	d->ib32 = is32;
}
const char *nd_last_error(const nd *d)
{
	return d->err;
}
void nd_stats(const nd *d, unsigned *states, unsigned *layouts, unsigned *shaders, unsigned *uploads, unsigned *draws, unsigned *refused)
{
	*states = d->n_states;
	*layouts = d->n_layouts;
	*shaders = d->n_shaders;
	*uploads = d->n_uploads;
	*draws = d->n_draws;
	*refused = d->n_refused;
}

static void trace_target(nd *d, char *out, size_t n);
static void get_views(nd *d, int srgb, ID3D11RenderTargetView **rtv, ID3D11DepthStencilView **dsv)
{
	*rtv = d->rt ? nat_image_rtv(d->rt, srgb) : (srgb ? nat_scene_rtv_srgb(d->dev) : nat_scene_rtv(d->dev));
	*dsv = d->ds == ND_NO_DEPTH ? NULL : d->ds ? nat_image_dsv(d->ds) : nat_scene_dsv(d->dev);
}

// a colour clear with its target and the viewport that is set at that moment (Direct3D 11 clears the whole view, not the viewport)
static void nd_clear_record(nd *d, unsigned flags, const float rgba[4])
{
	if (!(flags & 1)) // (depth-only clears are the shadow passes: many per frame, nothing to see)
		return;
	if (clear_n < 64) {
		nd_clear_rec *r = &clear_recs[clear_n];
		r->flags = flags;
		for (int i = 0; i < 4; i++)
			r->rgba[i] = rgba[i], r->vp[i] = d->vp[i];
		if (d->rt)
			nat_image_size(d->rt, &r->w, &r->h, NULL);
		else
			nat_get_size(d->dev, &r->w, &r->h);
		r->target = d->rt ? "image" : "scene";
	}
	clear_n++;
}

void nd_clear(nd *d, unsigned flags, const float rgba[4], float depth, unsigned stencil)
{
	if (nd_trace && nat_log_hook)
	{
		char t[160];
		trace_target(d, t, sizeof(t));
		nat_log_hook("trace: clear flags %u %.2f %.2f %.2f %.2f %s", flags, rgba[0], rgba[1], rgba[2], rgba[3], t);
	}
	ID3D11RenderTargetView *rtv;
	ID3D11DepthStencilView *dsv;
	get_views(d, 0, &rtv, &dsv);
	if (nd_clear_trace == 1) // QA: recorded (not logged) on the frame path, written by nd_clear_flush: a log call here changed the frame
		nd_clear_record(d, flags, rgba);
	if ((flags & 1) && rtv)
		ID3D11DeviceContext_ClearRenderTargetView(d->ctx, rtv, rgba);
	if ((flags & 6) && dsv)
		ID3D11DeviceContext_ClearDepthStencilView(d->ctx, dsv, ((flags & 2) ? D3D11_CLEAR_DEPTH : 0) | ((flags & 4) ? D3D11_CLEAR_STENCIL : 0), depth, (UINT8)stencil);
}

void nd_clear_rect(nd *d, unsigned flags, const float rgba[4], float depth, unsigned stencil, const long rect[4])
{
	if (nd_trace && nat_log_hook)
		nat_log_hook("trace: clear flags %u rect %ld %ld %ld %ld", flags, rect[0], rect[1], rect[2], rect[3]);
	ID3D11RenderTargetView *rtv;
	ID3D11DepthStencilView *dsv;
	get_views(d, 0, &rtv, &dsv);
	if (!d->ctx1_asked) {
		d->ctx1_asked = 1;
		if (FAILED(ID3D11DeviceContext_QueryInterface(d->ctx, &IID_ID3D11DeviceContext1, (void **)&d->ctx1)))
			d->ctx1 = NULL;
	}
	if ((flags & 1) && rtv) {
		const D3D11_RECT r = {rect[0], rect[1], rect[2], rect[3]};
		if (d->ctx1)
			ID3D11DeviceContext1_ClearView(d->ctx1, (ID3D11View *)rtv, rgba, &r, 1);
		// (no Direct3D 11.1: the colour is left as it is rather than cleared whole, which would wipe the other half of the split screen)
	}
	if ((flags & 6) && dsv)
		ID3D11DeviceContext_ClearDepthStencilView(d->ctx, dsv, ((flags & 2) ? D3D11_CLEAR_DEPTH : 0) | ((flags & 4) ? D3D11_CLEAR_STENCIL : 0), depth, (UINT8)stencil);
}

static DXGI_FORMAT decl_format(int type)
{
	switch (type) {
	case 0: return DXGI_FORMAT_R32_FLOAT;
	case 1: return DXGI_FORMAT_R32G32_FLOAT;
	case 2: return DXGI_FORMAT_R32G32B32_FLOAT;
	case 3: return DXGI_FORMAT_R32G32B32A32_FLOAT;
	case 4: return DXGI_FORMAT_B8G8R8A8_UNORM;     // D3DCOLOR
	case 5: return DXGI_FORMAT_R8G8B8A8_UINT;      // UBYTE4 (the shader converts, see sm3_int_input)
	case 6: return DXGI_FORMAT_R16G16_SINT;        // SHORT2
	case 7: return DXGI_FORMAT_R16G16B16A16_SINT;  // SHORT4
	case 8: return DXGI_FORMAT_R8G8B8A8_UNORM;     // UBYTE4N
	case 9: return DXGI_FORMAT_R16G16_SNORM;
	case 10: return DXGI_FORMAT_R16G16B16A16_SNORM;
	case 11: return DXGI_FORMAT_R16G16_UNORM;
	case 12: return DXGI_FORMAT_R16G16B16A16_UNORM;
	case 15: return DXGI_FORMAT_R16G16_FLOAT;
	case 16: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	}
	return DXGI_FORMAT_UNKNOWN;
}
static const char *const SEMANTICS[14] = {"POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL", "PSIZE", "TEXCOORD", "TANGENT", "BINORMAL", "TESSFACTOR", "POSITIONT", "COLOR", "FOG", "DEPTH", "SAMPLE"};

static nat_shader *variant(nd *d, nd_shader *s, const nd_decl *decl, unsigned shadow_mask)
{
	const unsigned sig = s->is_vs ? (decl ? decl->sig : 0) : shadow_mask;
	for (int i = 0; i < s->nvar; i++)
		if (s->var[i].sig == sig)
			return s->var[i].s;
	if (s->nvar >= 32 || s->failed) {
		if (!s->failed)
			snprintf(d->err, sizeof(d->err), "shader: more than 32 variants (depth sampler sets or vertex declarations)"); // (the limit was 8 and the refusal silent: owner's log 2026-11-13, 41595 refused draws, black and white picture)
		return NULL;
	}
	char err[160] = "";
	if (!s->is_vs && (shadow_mask & 0xffffu)) // (the warm-up compiles the pixel shaders queued from now on for this mask too: natcache.h)
		nat_shader_note_mask(shadow_mask);
	nat_shader *n = nat_shader_from_sm3(d->dev, s->code, s->dwords, 1 | (s->is_vs ? 0 : (int)((shadow_mask & 0xffffu) << 8)), s->is_vs && decl ? (const void *)decl->ints : NULL, s->is_vs && decl ? decl->nints : 0, err, sizeof(err));
	if (!n) {
		s->failed = 1;
		snprintf(d->err, sizeof(d->err), "shader: %.110s", err);
		{ // QA: each shader that fails is logged once, with the depth sampler set it was asked for (the refusals of the split screen's mode 11, 2026-11-17)
			static int logged;
			if (logged < 12 && nat_log_hook) {
				logged++;
				nat_log_hook("native11: shader variant failed (%s, %u dwords, depth samplers %04x, %d variants before): %.300s", s->is_vs ? "vs" : "ps", s->dwords, shadow_mask, s->nvar, err);
			}
		}
		return NULL;
	}
	s->var[s->nvar].sig = sig;
	s->var[s->nvar].s = n;
	s->nvar++;
	d->n_shaders++;
	return n;
}

static ID3D11InputLayout *layout_for(nd *d, const nd_decl *decl, nat_shader *vs)
{
	uint32_t key[8] = {0};
	memcpy(key, &decl, sizeof(decl));
	memcpy(key + 2, &vs, sizeof(vs));
	int found;
	ID3D11InputLayout *l = kc_get(&d->layout, key, &found);
	if (found)
		return l == (ID3D11InputLayout *)1 ? NULL : l;
	D3D11_INPUT_ELEMENT_DESC ed[32];
	int n = 0;
	for (int i = 0; i < decl->n; i++) {
		const DXGI_FORMAT f = decl_format(decl->el[i].type);
		if (f == DXGI_FORMAT_UNKNOWN || decl->el[i].usage >= 14)
			continue;
		ed[n].SemanticName = SEMANTICS[decl->el[i].usage];
		ed[n].SemanticIndex = decl->el[i].index;
		ed[n].Format = f;
		ed[n].InputSlot = decl->el[i].stream;
		ed[n].AlignedByteOffset = decl->el[i].offset;
		ed[n].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
		ed[n].InstanceDataStepRate = 0;
		n++;
	}
	size_t bsz = 0;
	void *blob = nat_shader_blob(vs, &bsz);
	if (FAILED(ID3D11Device_CreateInputLayout(d->d3d, ed, n, blob, bsz, &l))) {
		snprintf(d->err, sizeof(d->err), "input layout (%d elements)", n);
		kc_put(&d->layout, key, (void *)1);
		return NULL;
	}
	kc_put(&d->layout, key, l);
	d->n_layouts++;
	return l;
}

static D3D11_BLEND alpha_factor(int b)
{
	switch (b) { // the alpha channel takes no color factors in Direct3D 11
	case 3: return D3D11_BLEND_SRC_ALPHA;
	case 4: return D3D11_BLEND_INV_SRC_ALPHA;
	case 9: return D3D11_BLEND_DEST_ALPHA;
	case 10: return D3D11_BLEND_INV_DEST_ALPHA;
	}
	return (D3D11_BLEND)b;
}

static ID3D11BlendState *blend_state(nd *d, const state11_t *s)
{
	uint32_t key[8] = {(uint32_t)s->blend_enable | (uint32_t)(s->a2c != 0) << 8, (uint32_t)s->src, (uint32_t)s->dst, (uint32_t)s->op, (uint32_t)s->src_a, (uint32_t)s->dst_a, (uint32_t)s->op_a, (uint32_t)s->write_mask};
	int found;
	ID3D11BlendState *b = kc_get(&d->blend, key, &found);
	if (found)
		return b;
	D3D11_BLEND_DESC bd = {0};
	bd.AlphaToCoverageEnable = s->a2c != 0;
	bd.RenderTarget[0].BlendEnable = s->blend_enable != 0;
	bd.RenderTarget[0].SrcBlend = (D3D11_BLEND)s->src;
	bd.RenderTarget[0].DestBlend = (D3D11_BLEND)s->dst;
	bd.RenderTarget[0].BlendOp = (D3D11_BLEND_OP)s->op;
	bd.RenderTarget[0].SrcBlendAlpha = alpha_factor(s->src_a);
	bd.RenderTarget[0].DestBlendAlpha = alpha_factor(s->dst_a);
	bd.RenderTarget[0].BlendOpAlpha = (D3D11_BLEND_OP)s->op_a;
	bd.RenderTarget[0].RenderTargetWriteMask = (UINT8)s->write_mask;
	if (!s->blend_enable) { // a disabled blend still needs valid values
		bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
		bd.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
		bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
		bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
		bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	}
	if (FAILED(ID3D11Device_CreateBlendState(d->d3d, &bd, &b)))
		b = NULL;
	kc_put(&d->blend, key, b);
	d->n_states++;
	return b;
}

static void stencil_face(D3D11_DEPTH_STENCILOP_DESC *o, const state11_stencil_t *f)
{
	o->StencilFunc = (D3D11_COMPARISON_FUNC)(f->func >= 1 && f->func <= 8 ? f->func : 8);
	o->StencilPassOp = (D3D11_STENCIL_OP)(f->pass >= 1 && f->pass <= 8 ? f->pass : 1);
	o->StencilFailOp = (D3D11_STENCIL_OP)(f->fail >= 1 && f->fail <= 8 ? f->fail : 1);
	o->StencilDepthFailOp = (D3D11_STENCIL_OP)(f->zfail >= 1 && f->zfail <= 8 ? f->zfail : 1);
}

static ID3D11DepthStencilState *depth_state(nd *d, const state11_t *s)
{
	uint32_t key[8] = {(uint32_t)s->z_enable, (uint32_t)s->z_write, (uint32_t)s->z_func, (uint32_t)s->stencil_enable, (uint32_t)(s->front.func | s->front.pass << 4 | s->front.fail << 8 | s->front.zfail << 12),
					   (uint32_t)(s->back.func | s->back.pass << 4 | s->back.fail << 8 | s->back.zfail << 12), d->stencil_rmask | d->stencil_wmask << 8, 0};
	int found;
	ID3D11DepthStencilState *o = kc_get(&d->depth, key, &found);
	if (found)
		return o;
	D3D11_DEPTH_STENCIL_DESC dd = {0};
	dd.DepthEnable = s->z_enable != 0;
	dd.DepthWriteMask = s->z_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
	dd.DepthFunc = (D3D11_COMPARISON_FUNC)(s->z_func >= 1 && s->z_func <= 8 ? s->z_func : 8);
	dd.StencilEnable = s->stencil_enable != 0;
	dd.StencilReadMask = (UINT8)d->stencil_rmask;
	dd.StencilWriteMask = (UINT8)d->stencil_wmask;
	stencil_face(&dd.FrontFace, &s->front);
	stencil_face(&dd.BackFace, s->stencil_two_sided ? &s->back : &s->front);
	if (FAILED(ID3D11Device_CreateDepthStencilState(d->d3d, &dd, &o)))
		o = NULL;
	kc_put(&d->depth, key, o);
	d->n_states++;
	return o;
}

static ID3D11RasterizerState *raster_state(nd *d, const state11_t *s, int scissor, float bias, float slope)
{
	uint32_t key[8] = {(uint32_t)s->cull, (uint32_t)s->fill, (uint32_t)scissor, 0, 0, 0, 0, 0};
	memcpy(&key[3], &bias, 4);
	memcpy(&key[4], &slope, 4);
	int found;
	ID3D11RasterizerState *r = kc_get(&d->raster, key, &found);
	if (found)
		return r;
	D3D11_RASTERIZER_DESC rd = {0};
	rd.FillMode = s->fill == 2 ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
	rd.CullMode = s->cull == 1 ? D3D11_CULL_NONE : s->cull == 2 ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
	rd.DepthClipEnable = TRUE;
	rd.ScissorEnable = scissor != 0;
	rd.DepthBias = (INT)(bias * 16777215.0f);
	rd.SlopeScaledDepthBias = slope;
	if (FAILED(ID3D11Device_CreateRasterizerState(d->d3d, &rd, &r)))
		r = NULL;
	kc_put(&d->raster, key, r);
	d->n_states++;
	return r;
}

static ID3D11SamplerState *sampler_state(nd *d, uint32_t word, int compare)
{
	uint32_t key[8] = {word & ~0x4000000u, (uint32_t)compare, 0, 0, 0, 0, 0, 0}; // the sRGB bit belongs to the view, not the sampler
	int found;
	ID3D11SamplerState *o = kc_get(&d->sampler, key, &found);
	if (found)
		return o;
	state11_sampler_t sd;
	state11_sampler_decode(word, &sd);
	D3D11_SAMPLER_DESC desc = {0};
	if (sd.min == 3 || sd.mag == 3 || sd.mip == 3) // (the anisotropy level alone changes nothing in Direct3D 9: the filter must be anisotropic)
		desc.Filter = D3D11_FILTER_ANISOTROPIC;
	else
		desc.Filter = (D3D11_FILTER)((sd.min == 2 ? 0x10 : 0) | (sd.mag == 2 ? 4 : 0) | (sd.mip == 2 ? 1 : 0));
	desc.AddressU = (D3D11_TEXTURE_ADDRESS_MODE)(sd.addr_u >= 1 && sd.addr_u <= 4 ? sd.addr_u : 1);
	desc.AddressV = (D3D11_TEXTURE_ADDRESS_MODE)(sd.addr_v >= 1 && sd.addr_v <= 4 ? sd.addr_v : 1);
	desc.AddressW = (D3D11_TEXTURE_ADDRESS_MODE)(sd.addr_w >= 1 && sd.addr_w <= 4 ? sd.addr_w : 1);
	desc.MaxAnisotropy = sd.aniso >= 2 ? (UINT)(sd.aniso > 16 ? 16 : sd.aniso) : 1;
	desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
	if (nd_aniso_override >= 2 && !compare && sd.min >= 2 && sd.mag >= 2 && sd.mip >= 1) { // forced anisotropic filtering ([display] aniso): textures the game filters with mipmaps and linear / anisotropic min and mag
		desc.Filter = D3D11_FILTER_ANISOTROPIC;
		if ((UINT)nd_aniso_override > desc.MaxAnisotropy)
			desc.MaxAnisotropy = (UINT)nd_aniso_override;
	}
	if (compare) { // a hardware shadow map: depth <= stored, filtered bilinearly when the sampler's filter is (PCF); clamped to the edge
		desc.Filter = (D3D11_FILTER)(0x80 | (sd.min == 2 || sd.mag == 2 ? 0x15 : 0));
		desc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
		desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.MaxAnisotropy = 1;
	}
	desc.MaxLOD = sd.mip == 0 ? 0 : D3D11_FLOAT32_MAX;
	if (FAILED(ID3D11Device_CreateSamplerState(d->d3d, &desc, &o)))
		o = NULL;
	kc_put(&d->sampler, key, o);
	d->n_states++;
	return o;
}

static void trace_target(nd *d, char *out, size_t n)
{
	unsigned w, h, s;
	if (d->rt) {
		nat_image_size(d->rt, &w, &h, &s);
		snprintf(out, n, "rt %p %ux%u x%u", (void *)d->rt, w, h, s);
	} else {
		nat_get_size(d->dev, &w, &h);
		snprintf(out, n, "rt SCENE %ux%u", w, h);
	}
	size_t k = strlen(out); // the depth target with it
	if (d->ds == ND_NO_DEPTH)
		snprintf(out + k, n - k, " ds none");
	else if (d->ds) {
		nat_image_size(d->ds, &w, &h, &s);
		snprintf(out + k, n - k, " ds %p %ux%u x%u", (void *)d->ds, w, h, s);
	} else
		snprintf(out + k, n - k, " ds SCENE");
}

static int nd_draw_indexed_impl(nd *d, ng_state *g, int base_vertex, unsigned start_index, unsigned prim_count);

static int nd_draw_indexed_impl(nd *d, ng_state *g, int base_vertex, unsigned start_index, unsigned prim_count)
{
	d->err[0] = 0;
	if (nd_trace && nat_log_hook) {
		char t[160], tx[400] = "";
		trace_target(d, t, sizeof(t));
		for (int i = 0; i < 16; i++) {
			nat_image *im = g->tex[i] ? d->ops.image(g->tex[i]) : NULL;
			if (im) {
				unsigned w, h, s;
				nat_image_size(im, &w, &h, &s);
				snprintf(tx + strlen(tx), sizeof(tx) - strlen(tx), " t%d=%p(%ux%u%s)", i, (void *)im, w, h, im == d->rt ? " =RT" : "");
			}
		}
		unsigned hv = 0, hp = 0; // the shaders' FNV-1a hashes: the names of their MW2COOP_DUMPSHADERS files (vs_<hash>.bin, ps_<hash>.bin)
		for (int k = 0; k < 2; k++) {
			nd_shader *sh = (k ? g->ps : g->vs) ? d->ops.shader(k ? g->ps : g->vs) : NULL;
			if (!sh || !sh->code)
				continue;
			uint32_t h = 2166136261u;
			const uint8_t *b = (const uint8_t *)sh->code;
			for (size_t i = 0; i < sh->dwords * 4; i++)
				h = (h ^ b[i]) * 16777619u;
			*(k ? &hp : &hv) = h;
		}
		nat_log_hook("trace: draw %s vp %.0f,%.0f %.0fx%.0f prims %u vs_%08x ps_%08x%s | ps c0 %.3f %.3f %.3f %.3f c1 %.3f %.3f %.3f %.3f", t, d->vp[0], d->vp[1], d->vp[2], d->vp[3], prim_count, hv, hp, tx, g->ps_c[0][0], g->ps_c[0][1], g->ps_c[0][2], g->ps_c[0][3], g->ps_c[1][0], g->ps_c[1][1], g->ps_c[1][2], g->ps_c[1][3]);
	}
	{ // QA: MW2COOP_SKIPPS=<hash>[,<hash>..] (8 hex digits, the ps_<hash>.bin names): draws with one of these pixel shaders are not drawn
		static char list[512];
		static int read;
		if (!read) {
			const char *e = getenv("MW2COOP_SKIPPS");
			snprintf(list, sizeof(list), "%s", e ? e : "");
			read = 1;
		}
		nd_shader *psk = list[0] && g->ps ? d->ops.shader(g->ps) : NULL;
		if (psk) {
			char want[12];
			snprintf(want, sizeof(want), "%08x", psk->hash);
			if (strstr(list, want))
				return 1;
		}
	}
	{ // QA: MW2COOP_SKIPTEX=512x512[,1024x256..]: draws whose first texture has one of these sizes are not drawn (which draw makes a wrong detail)
		static char list[128];
		static int read;
		if (!read) {
			const char *e = getenv("MW2COOP_SKIPTEX");
			snprintf(list, sizeof(list), "%s", e ? e : "");
			read = 1;
		}
		if (list[0] && g->tex[0]) {
			nat_image *im0 = d->ops.image(g->tex[0]);
			if (im0) {
				unsigned w, h, sm;
				nat_image_size(im0, &w, &h, &sm);
				char want[24];
				snprintf(want, sizeof(want), "%ux%u", w, h);
				const char *q = strstr(list, want);
				if (q && (q == list || q[-1] == ',') && (q[strlen(want)] == 0 || q[strlen(want)] == ','))
					return 1;
			}
		}
	}
	if (nd_trace && getenv("MW2COOP_DUMPTEX")) { // QA: the first texture of each traced draw as mw2coop/native11/tex-<draw>.bmp (32-bit formats only)
		static unsigned n_dump;
		nat_image *im = g->tex[0] ? d->ops.image(g->tex[0]) : NULL;
		if (im && n_dump < 40) {
			unsigned w, h, sm;
			nat_image_size(im, &w, &h, &sm);
			void *px = NULL;
			unsigned pitch = 0, rows = 0;
			if (w >= 64 && sm <= 1 && nat_image_download(im, 0, &px, &pitch, &rows) && px) {
				char path[64];
				snprintf(path, sizeof(path), "mw2coop/native11/tex-%02u.bmp", n_dump);
				FILE *f = fopen(path, "wb");
				if (f && pitch >= w * 4) {
					uint8_t hdr[54] = {'B', 'M'};
					const uint32_t size = 54 + w * rows * 4, off = 54, dib = 40, pb = 1 | 32u << 16;
					const int32_t nh = -(int32_t)rows;
					memcpy(hdr + 2, &size, 4);
					memcpy(hdr + 10, &off, 4);
					memcpy(hdr + 14, &dib, 4);
					memcpy(hdr + 18, &w, 4);
					memcpy(hdr + 22, &nh, 4);
					memcpy(hdr + 26, &pb, 4);
					fwrite(hdr, 1, 54, f);
					for (unsigned y = 0; y < rows; y++)
						fwrite((uint8_t *)px + (size_t)y * pitch, 4, w, f);
				}
				if (f)
					fclose(f);
				if (nat_log_hook)
					nat_log_hook("trace: dumped tex-%02u: %ux%u d3d9 format %u pitch %u rows %u", n_dump, w, h, nat_image_d3d9_format(im), pitch, rows);
				n_dump++;
				free(px);
			}
		}
	}
	if (nd_trace && nat_log_hook && g->words_valid) { // the render state of the traced draw: blend, alpha test, write mask, depth, the first sampler's filter
		state11_t ts;
		state11_decode(g->word0, g->word1, &ts);
		state11_sampler_t sd;
		state11_sampler_decode(g->sampler_word[0], &sd);
		nat_log_hook("trace:   state blend %d (%d,%d op %d / a %d,%d op %d) atest %d func %d ref %d wmask %x z %d/%d cull %d srgbw %d | sampler0 min %d mag %d mip %d addr %d,%d aniso %d", ts.blend_enable, ts.src, ts.dst, ts.op, ts.src_a, ts.dst_a, ts.op_a, ts.alpha_test_enable, ts.alpha_func, ts.alpha_ref, ts.write_mask, ts.z_enable, ts.z_write, ts.cull, ts.srgb_write, sd.min, sd.mag, sd.mip, sd.addr_u, sd.addr_v, sd.aniso);
	}
	nd_shader *vsg = g->vs ? d->ops.shader(g->vs) : NULL, *psg = g->ps ? d->ops.shader(g->ps) : NULL;
	nd_decl *decl = g->decl ? d->ops.decl(g->decl) : NULL;
	if (!vsg || !decl || !g->words_valid) {
		snprintf(d->err, sizeof(d->err), "%s", !vsg ? "no vertex shader" : !decl ? "no vertex declaration" : "no state words");
		nd_refuse_why[!vsg ? 0 : !decl ? 1 : 2]++;
		d->n_refused++;
		return 0;
	}
	unsigned shadow_mask = 0; // the samplers that hold depth textures (hardware shadow maps)
	for (int i = 0; i < 16; i++) {
		nat_image *im = g->tex[i] ? d->ops.image(g->tex[i]) : NULL;
		if (im && im != d->rt && im != d->ds && nat_image_is_depth(im))
			shadow_mask |= 1u << i;
	}
	nat_shader *vs = variant(d, vsg, decl, 0), *ps = psg ? variant(d, psg, NULL, shadow_mask) : NULL;
	if (!vs || (psg && !ps)) {
		nd_refuse_why[3]++;
		{ // QA: which depth images are bound where the refused shader samples (mode 11, 2026-11-17: depth images on samplers 4 / 5 that the shader reads with tex2Dlod)
			static int logged;
			if (shadow_mask && logged < 16 && nat_log_hook) {
				logged++;
				for (int i = 0; i < 16; i++)
					if (shadow_mask >> i & 1) {
						nat_image *im = d->ops.image(g->tex[i]);
						unsigned w = 0, h = 0, smp = 0;
						nat_image_size(im, &w, &h, &smp);
						nat_log_hook("native11: refused draw: sampler %d holds depth image %p (game texture %p) %ux%u format %08x; target %p depth %p", i, (void *)im, g->tex[i], w, h, nat_image_d3d9_format(im), (void *)d->rt, (void *)d->ds);
					}
			}
		}
		d->n_refused++;
		return 0;
	}
	ID3D11InputLayout *layout = layout_for(d, decl, vs);
	if (!layout || !d->ib || !d->vb[0]) {
		if (!d->err[0])
			snprintf(d->err, sizeof(d->err), "%s", !d->ib ? "no index buffer" : "no vertex stream");
		nd_refuse_why[!layout ? 4 : !d->ib ? 5 : 6]++;
		d->n_refused++;
		return 0;
	}
	state11_t st;
	state11_decode(g->word0, g->word1, &st);
	st.a2c = 0;
	if (nd_atoc && st.alpha_test_enable) { // alpha to coverage on a multisampled target
		unsigned rw, rh, rs = 1;
		if (d->rt)
			nat_image_size(d->rt, &rw, &rh, &rs);
		else
			rs = nat_scene_samples(d->dev);
		st.a2c = rs > 1 && !st.blend_enable; // (a blended alpha test, such as the menu's smoke, keeps its blend: coverage masks would make it hard-edged with 2 samples)
	}
	ID3D11RenderTargetView *rtv;
	ID3D11DepthStencilView *dsv;
	get_views(d, st.srgb_write, &rtv, &dsv);
	if (!rtv && !dsv) {
		snprintf(d->err, sizeof(d->err), "no render target");
		nd_refuse_why[7]++;
		d->n_refused++;
		return 0;
	}
	// images: an image that is the current target is not bound as an input (the game unbinds it too)
	ID3D11ShaderResourceView *srv[16] = {0};
	ID3D11SamplerState *smp[16] = {0};
	for (int i = 0; i < 16; i++) {
		nat_image *im = g->tex[i] ? d->ops.image(g->tex[i]) : NULL;
		if (!im || im == d->rt || im == d->ds)
			continue;
		srv[i] = nat_image_srv(im, (g->sampler_word[i] >> 26) & 1);
		smp[i] = sampler_state(d, g->sampler_word[i], (shadow_mask >> i) & 1);
	}
	// constants
	int vs_dirty = 0, ps_dirty = 0;
	for (int i = 0; i < 8; i++) {
		vs_dirty |= g->vs_dirty[i] != 0;
		ps_dirty |= g->ps_dirty[i] != 0;
	}
	float vsj[256][4];
	int vs_mod = 0;
	if (ng_cam_wanted) // SSAO: the frame's world camera
		ng_cam_note(g->vs_c);
	if (ng_draw_hook) { // FSR 3: the world matrix of this draw is remembered and uploaded with its jitter
		memcpy(vsj, g->vs_c, sizeof(vsj));
		vs_mod = ng_draw_hook(g->vs_c, vsj);
	}
	if (vs_dirty || !d->consts_init || vs_mod || d->vs_was_mod) {
		put_cb(d, d->cb_vs, vs_mod ? (const void *)vsj : (const void *)g->vs_c, sizeof(g->vs_c));
		memset(g->vs_dirty, 0, sizeof(g->vs_dirty));
		d->n_uploads++;
	}
	d->vs_was_mod = vs_mod;
	if (ps_dirty || !d->consts_init) {
		put_cb(d, d->cb_ps, g->ps_c, sizeof(g->ps_c));
		memset(g->ps_dirty, 0, sizeof(g->ps_dirty));
		d->n_uploads++;
	}
	d->consts_init = 1;
	const float at[4] = {(float)st.alpha_func, (float)st.alpha_ref, st.alpha_test_enable && !st.a2c ? 1.0f : 0.0f, 0};
	if (nd_nocache < 0) {
		const char *e = getenv("MW2COOP_ND11_NOCACHE");
		nd_nocache = e && *e && *e != '0';
	}
	if (nd_nocache || nd_ab_off || d->epoch != nat11_state_epoch) { // something else used the context: nothing of the record holds
		d->b_valid = 0;
		d->epoch = nat11_state_epoch;
	}
	const int all = !d->b_valid;
	if (all || !d->b_alpha_ok || memcmp(at, d->b_alpha, sizeof(at))) { // (the alpha test's constants: their buffer keeps its contents, a change is written)
		put_cb(d, d->cb_alpha, at, sizeof(at));
		memcpy(d->b_alpha, at, sizeof(at));
		d->b_alpha_ok = 1;
		d->n_uploads++;
	}
	float bias = 0, slope = 0;
	if (st.polygon_offset && d->ops.poly_offset)
		d->ops.poly_offset(st.polygon_offset, &bias, &slope);
	ID3D11DeviceContext *c = d->ctx;
	unsigned binds = 0, kept = 0;
#define ND_SET(cond, call) do { if (all || (cond)) { call; binds++; } else kept++; } while (0)
	const int targets_changed = all || rtv != d->b_rtv || dsv != d->b_dsv;
	if (targets_changed) {
		ID3D11DeviceContext_OMSetRenderTargets(c, rtv ? 1 : 0, &rtv, dsv);
		d->b_rtv = rtv;
		d->b_dsv = dsv;
		binds++;
	} else
		kept++;
	// Direct3D 9 has its pixel centres on whole numbers, Direct3D 10+ at half: the game's 2D quads carry the usual -0.5 (the full-screen quad is -0.5 .. size - 0.5), which Direct3D 11 / 12 would not cover
	// in the last row and column (a line of the previous picture at the bottom and right edges). The viewport is moved half a pixel to give the Direct3D 9 coverage and texel alignment back.
	const float hx = nd_hud_scale[0] > 0 ? nd_hud_scale[0] : 1.0f, hy = nd_hud_scale[1] > 0 ? nd_hud_scale[1] : 1.0f;
	D3D11_VIEWPORT vp = {d->vp[0] * hx + 0.5f, d->vp[1] * hy + 0.5f, d->vp[2] * hx, d->vp[3] * hy, d->vp[4], d->vp[5]};
	ND_SET(memcmp(&vp, &d->b_vp, sizeof(vp)), (ID3D11DeviceContext_RSSetViewports(c, 1, &vp), d->b_vp = vp));
	RECT scr = {(LONG)(d->scissor.left * hx + 0.5f), (LONG)(d->scissor.top * hy + 0.5f), (LONG)(d->scissor.right * hx + 0.5f), (LONG)(d->scissor.bottom * hy + 0.5f)};
	if (hx == 1.0f && hy == 1.0f)
		scr = d->scissor;
	ND_SET(memcmp(&scr, &d->b_scr, sizeof(scr)), (ID3D11DeviceContext_RSSetScissorRects(c, 1, &scr), d->b_scr = scr));
	ID3D11RasterizerState *rs = raster_state(d, &st, d->scissor_on, bias, slope);
	ND_SET(rs != d->b_rs, (ID3D11DeviceContext_RSSetState(c, rs), d->b_rs = rs));
	ID3D11BlendState *bs = blend_state(d, &st);
	ND_SET(bs != d->b_bs, (ID3D11DeviceContext_OMSetBlendState(c, bs, NULL, 0xffffffffu), d->b_bs = bs));
	ID3D11DepthStencilState *dss = depth_state(d, &st);
	ND_SET(dss != d->b_dss || d->stencil_ref != d->b_sref, (ID3D11DeviceContext_OMSetDepthStencilState(c, dss, d->stencil_ref), d->b_dss = dss, d->b_sref = d->stencil_ref));
	ND_SET(layout != d->b_layout, (ID3D11DeviceContext_IASetInputLayout(c, layout), d->b_layout = layout));
	if (all) { // (the same for every draw: set again only after something else used the context)
		ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ID3D11Buffer *vcb[2] = {d->cb_vs, d->cb_ints}, *pcb[3] = {d->cb_ps, d->cb_ints, d->cb_alpha};
		ID3D11DeviceContext_VSSetConstantBuffers(c, 0, 2, vcb);
		ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 3, pcb);
		binds += 3;
	}
	void *vso = nat_shader_object(vs), *pso = ps ? nat_shader_object(ps) : NULL;
	ND_SET(vso != d->b_vs, (ID3D11DeviceContext_VSSetShader(c, vso, NULL, 0), d->b_vs = vso));
	ND_SET(pso != d->b_ps, (ID3D11DeviceContext_PSSetShader(c, pso, NULL, 0), d->b_ps = pso));
	{ // textures and samplers: the range of slots that differ (all textures after a change of targets, which unbinds a target's texture from the inputs)
		int lo = 16, hi = -1;
		for (int i = 0; i < 16; i++)
			if (targets_changed || srv[i] != d->b_srv[i]) {
				lo = i < lo ? i : lo;
				hi = i;
			}
		if (hi >= lo) {
			ID3D11DeviceContext_PSSetShaderResources(c, (UINT)lo, (UINT)(hi - lo + 1), srv + lo);
			memcpy(d->b_srv + lo, srv + lo, (size_t)(hi - lo + 1) * sizeof(srv[0]));
			binds++;
		} else
			kept++;
		lo = 16, hi = -1;
		for (int i = 0; i < 16; i++)
			if (all || smp[i] != d->b_smp[i]) {
				lo = i < lo ? i : lo;
				hi = i;
			}
		if (hi >= lo) {
			ID3D11DeviceContext_PSSetSamplers(c, (UINT)lo, (UINT)(hi - lo + 1), smp + lo);
			memcpy(d->b_smp + lo, smp + lo, (size_t)(hi - lo + 1) * sizeof(smp[0]));
			binds++;
		} else
			kept++;
	}
	ID3D11Buffer *vbs[4];
	UINT strides[4], offs[4];
	int vb_changed = all;
	for (int i = 0; i < 4; i++) {
		vbs[i] = d->vb[i] ? nat_buffer_resource(d->vb[i]) : NULL;
		strides[i] = d->vb_stride[i];
		offs[i] = d->vb_off[i];
		vb_changed |= vbs[i] != d->b_vb[i] || strides[i] != d->b_stride[i] || offs[i] != d->b_off[i];
	}
	ND_SET(vb_changed, (ID3D11DeviceContext_IASetVertexBuffers(c, 0, 4, vbs, strides, offs), memcpy(d->b_vb, vbs, sizeof(vbs)), memcpy(d->b_stride, strides, sizeof(strides)), memcpy(d->b_off, offs, sizeof(offs))));
	ID3D11Buffer *ibuf = nat_buffer_resource(d->ib);
	const DXGI_FORMAT ibf = d->ib32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
	ND_SET(ibuf != d->b_ib || ibf != d->b_ibf, (ID3D11DeviceContext_IASetIndexBuffer(c, ibuf, ibf, 0), d->b_ib = ibuf, d->b_ibf = ibf));
#undef ND_SET
	d->b_valid = 1;
	d->n_binds += binds;
	d->n_skipped += kept;
	ID3D11DeviceContext_DrawIndexed(c, prim_count * 3, start_index, base_vertex);
	d->n_draws++;
	return 1;
}

int nd_draw_indexed(nd *d, ng_state *g, int base_vertex, unsigned start_index, unsigned prim_count)
{
	{ // a Bink movie's draw on a screen of another shape: letterboxed / pillarboxed (natfilm.h)
		unsigned mw, mh;
		// (not a movie a level plays on things in the world, drawn with the depth test on: Just Like Old Times' control room TVs, see native.c bink_is_movie_quad)
		state11_t fs;
		int depth_on = 0;
		if (g->words_valid) {
			state11_decode(g->word0, g->word1, &fs);
			depth_on = fs.z_enable != 0;
		}
		if (!depth_on && native_nat_film_size(&mw, &mh) && mw && mh) {
			int luma = 0, chroma = 0;
			for (int i = 0; i < 16; i++) {
				nat_image *im = g->tex[i] ? d->ops.image(g->tex[i]) : NULL;
				if (!im)
					continue;
				unsigned w, h, s;
				nat_image_size(im, &w, &h, &s);
				luma |= w == mw && h == mh;
				chroma |= w == mw / 2 && h == mh / 2;
			}
			float fit[4] = {d->vp[0], d->vp[1], d->vp[2], d->vp[3]};
			if (luma && chroma && nf_fit(fit, mw, mh)) {
				float save[4] = {d->vp[0], d->vp[1], d->vp[2], d->vp[3]};
				memcpy(d->vp, fit, sizeof(fit));
				d->vp_dirty = 1;
				const int r = nd_draw_indexed_impl(d, g, base_vertex, start_index, prim_count);
				memcpy(d->vp, save, sizeof(save));
				d->vp_dirty = 1;
				return r;
			}
		}
	}
	return nd_draw_indexed_impl(d, g, base_vertex, start_index, prim_count);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ StretchRect
static const char *BLIT_VS = "cbuffer R : register(b0) { float4 src; float4 dst; }; float4 main(uint id : SV_VertexID, out float2 uv : TEXCOORD0) : SV_Position { float2 c = float2((id << 1) & 2, id & 2); uv = c; "
							 "return float4(c * float2(2, -2) + float2(-1, 1), 0, 1); }";
static const char *BLIT_PS = "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer R : register(b0) { float4 src; float4 dst; }; "
							 "float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t.Sample(s, src.xy + uv * src.zw); }";
// The cinematic look ([display] cinematic, src/cinema.c cinema_native_k): the view's picture through a grade, drawn back over itself before the 2D. k0: strength, the mix towards
// a smoothstep S-curve (contrast around mid grey), saturation, vignette; k1.rgb: added to the shadows (by (1 - luma)^2), k2.rgb: to the highlights (by luma^2). The vignette is
// elliptical over the view's rectangle (each half of a split screen has its own).
// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ SSAO
// Screen-space ambient occlusion ([display] ssao, src/native.c native_post_effects): the view's world picture is darkened where its own geometry closes it in (corners, under ledges,
// round the feet), before the 2D. Two passes over the view's rectangle: the occlusion term from the scene depth into an image of its own (12 samples on a spiral round the pixel,
// within `radius` world units, on the hemisphere of the normal the depth gives; the weapon's own depth range and the sky are left out, and the term fades out with distance), then
// the term blurred over 5 x 5 pixels of about the same depth and multiplied into a copy of the picture. Constants: k0 = (strength, radius, near plane, tan(vertical fov / 2)),
// k1 = (the world viewport's depth range min and max, fade start and end in world units), k2 = (the view rectangle: left, top, width, height in pixels).
int nd_ssao_debug; // QA ([display] ssao_debug, set by natboot.c)
static const char SSAO_HEAD[] =
	"cbuffer R : register(CB) { float4 src; float4 k0; float4 k1; float4 k2; };\n"
	"#if MS\n"
	"Texture2DMS<float> dz : register(t1);\n"
	"float D(int2 p) { return dz.Load(p, 0); }\n"
	"#else\n"
	"Texture2D<float> dz : register(t1);\n"
	"float D(int2 p) { return dz.Load(int3(p, 0)); }\n"
	"#endif\n"
	"float lin(float d) { float n = saturate((d - k1.x) / max(k1.y - k1.x, 1e-6)); return k0.z / max(1.0 - n, 1e-6); }\n"
	"float3 vpos(float2 px, float z) { float2 n = (px - k2.xy) / k2.zw * 2.0 - 1.0; return float3(n.x * k0.w * (k2.z / k2.w) * z, -n.y * k0.w * z, z); }\n"
	"int2 cl(int2 p) { return clamp(p, int2(k2.xy), int2(k2.xy + k2.zw) - 1); }\n"
	"bool skip(float d) { return d < k1.x + 1e-5 || d > 0.99999; }\n";
static const char SSAO_AO[] =
	"float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n" // (the blit vertex shader's outputs, as the grade takes them)
	"  int2 p = int2(pos.xy); float d = D(p);\n"
	"  if (skip(d)) return 1.0;\n"
	"  float z = lin(d); float3 P = vpos(pos.xy, z);\n"
	"  float3 Pr = vpos(pos.xy + float2(1, 0), lin(D(cl(p + int2(1, 0))))), Pl = vpos(pos.xy - float2(1, 0), lin(D(cl(p - int2(1, 0)))));\n"
	"  float3 Pd = vpos(pos.xy + float2(0, 1), lin(D(cl(p + int2(0, 1))))), Pu = vpos(pos.xy - float2(0, 1), lin(D(cl(p - int2(0, 1)))));\n"
	"  float3 dx = abs(Pr.z - z) < abs(z - Pl.z) ? Pr - P : P - Pl;\n"
	"  float3 dy = abs(Pd.z - z) < abs(z - Pu.z) ? Pd - P : P - Pu;\n"
	"  float3 N = normalize(cross(dx, dy)); if (dot(N, P) > 0.0) N = -N;\n"
	"  float rpx = clamp(k0.y * (0.5 * k2.w / k0.w) / z, 2.0, 96.0);\n"
	"  float nz = frac(52.9829189 * frac(dot(pos.xy, float2(0.06711056, 0.00583715))));\n"
	"  float occ = 0.0, r2 = k0.y * k0.y;\n"
	"  [unroll] for (int i = 0; i < 12; i++) {\n"
	"    float a = (i + nz) * 2.3999632;\n"
	"    float2 o = float2(cos(a), sin(a)) * rpx * sqrt((i + 0.5) / 12.0);\n"
	"    int2 q = cl(int2(pos.xy + o)); float dq = D(q);\n"
	"    if (skip(dq)) continue;\n"
	"    float3 v = vpos(float2(q) + 0.5, lin(dq)) - P; float vv = dot(v, v);\n"
	"    occ += saturate(dot(v, N) * rsqrt(vv + 1e-4) - 0.15) * saturate(1.0 - vv / r2);\n"
	"  }\n"
	"  float ao = 1.0 - k0.x * 1.6 * occ / 12.0;\n"
	"  ao = lerp(ao, 1.0, saturate((z - k1.z) / max(k1.w - k1.z, 1.0)));\n"
	"  return float4(saturate(ao).xxx, 1.0);\n"
	"}\n";
static const char SSAO_APPLY[] =
	"Texture2D t0 : register(t0);\n"
	"Texture2D t2 : register(t2);\n"
	"float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n" // (the blit vertex shader's outputs, as the grade takes them)
	"  int2 p = int2(pos.xy); float4 c = t0.Load(int3(p, 0)); float d0 = D(p);\n"
	"  if (src.x > 2.5) return float4(1, 0, 0, 1);\n"
	"  if (src.x > 1.5) return skip(d0) ? (d0 < k1.x ? float4(1, 0, 1, 1) : float4(0, 1, 1, 1)) : float4(frac(lin(d0) / 256.0).xxx, 1);\n" // (QA, MW2COOP_SSAO_DEBUG=2: the depth: magenta the weapon, cyan the sky or nothing, grey bands of 256 units)
	"  if (skip(d0)) return c;\n"
	"  float z0 = lin(d0), s = 0.0, w = 0.0;\n"
	"  [unroll] for (int y = -2; y <= 2; y++) [unroll] for (int x = -2; x <= 2; x++) {\n"
	"    int2 q = cl(p + int2(x, y)); float dq = D(q);\n"
	"    float wq = skip(dq) ? 0.0 : exp(-abs(lin(dq) - z0) / (0.03 * z0 + 1.0));\n"
	"    s += t2.Load(int3(q, 0)).r * wq; w += wq;\n"
	"  }\n"
	"  float ao = w > 1e-4 ? s / w : 1.0;\n"
	"  if (src.x > 0.5) return float4(ao.xxx, 1);\n" // (QA, MW2COOP_SSAO_DEBUG=1: the occlusion term itself)
	"  return float4(c.rgb * ao, c.a);\n"
	"}\n";

// an image of the given size for the post passes (made again when the size changes)
static int post_image(nd *d, nat_image **im, unsigned *w, unsigned *h, unsigned tw, unsigned th)
{
	if (*im && (*w != tw || *h != th)) {
		nat_image_destroy(*im);
		*im = NULL;
	}
	if (!*im) {
		nat_image_desc gd = {NAT_IMAGE_2D, tw, th, 1, 1, 21, NAT_RENDER_TARGET, 0};
		*im = nat_image_create(d->dev, &gd);
		*w = tw;
		*h = th;
	}
	return *im != NULL;
}

static const char *GRADE_PS = "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer R : register(b0) { float4 src; float4 k0; float4 k1; float4 k2; }; "
							 "float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { float4 c4 = t.Sample(s, src.xy + uv * src.zw); float3 c = c4.rgb; "
							 "float3 o = lerp(c, c * c * (3.0 - 2.0 * c), k0.y); float l = dot(o, float3(0.2126, 0.7152, 0.0722)); o = lerp(l.xxx, o, k0.z); "
							 "o += k1.rgb * (1.0 - l) * (1.0 - l) + k2.rgb * l * l; float r = length(uv - 0.5) * 1.41421; o *= 1.0 - k0.w * smoothstep(0.40, 1.05, r); "
							 "return float4(saturate(o), c4.a); }";

static DXGI_FORMAT unorm_of(DXGI_FORMAT f)
{
	return f == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : f == DXGI_FORMAT_B8G8R8X8_TYPELESS ? DXGI_FORMAT_B8G8R8X8_UNORM : f;
}

static int blit_init11(nd *d)
{
	if (!d->blit_vs) {
		d->blit_vs = nat_shader_from_hlsl(d->dev, BLIT_VS, 1, d->err, sizeof(d->err));
		d->blit_ps = nat_shader_from_hlsl(d->dev, BLIT_PS, 0, d->err, sizeof(d->err));
		d->blit_cb = make_cb(d, 32);
		for (int k = 0; k < 2; k++) {
			D3D11_SAMPLER_DESC sd = {0};
			sd.Filter = k ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
			sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			sd.MaxLOD = D3D11_FLOAT32_MAX;
			ID3D11Device_CreateSamplerState(d->d3d, &sd, &d->blit_smp[k]);
		}
		D3D11_BLEND_DESC bd = {0};
		bd.RenderTarget[0].RenderTargetWriteMask = 15;
		ID3D11Device_CreateBlendState(d->d3d, &bd, &d->blit_blend);
		bd.RenderTarget[0].BlendEnable = TRUE;
		bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
		bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
		bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
		bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		ID3D11Device_CreateBlendState(d->d3d, &bd, &d->blit_blend_alpha);
		D3D11_RASTERIZER_DESC rd = {0};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		rd.DepthClipEnable = TRUE;
		ID3D11Device_CreateRasterizerState(d->d3d, &rd, &d->blit_rs);
		D3D11_DEPTH_STENCIL_DESC dd = {0};
		ID3D11Device_CreateDepthStencilState(d->d3d, &dd, &d->blit_ds);
	}
	return d->blit_vs && d->blit_ps;
}

int nd_stretch(nd *d, nat_image *src, const nd_rect *sr, nat_image *dst, const nd_rect *dr, int linear)
{
	unsigned sw, sh, ss, dw, dh, ds;
	if (nd_trace && nat_log_hook)
		nat_log_hook("trace: stretch src %p -> dst %p linear %d", (void *)src, (void *)dst, linear);
	ID3D11Resource *sres, *dres;
	DXGI_FORMAT sfmt, dfmt;
	if (src) {
		nat_image_size(src, &sw, &sh, &ss);
		sres = nat_image_resource(src);
		sfmt = (DXGI_FORMAT)nat_image_dxgi_format(src);
	} else {
		nat_get_size(d->dev, &sw, &sh);
		ss = nat_scene_samples(d->dev);
		sres = nat_scene_resource(d->dev);
		sfmt = DXGI_FORMAT_B8G8R8A8_TYPELESS;
	}
	if (dst) {
		nat_image_size(dst, &dw, &dh, &ds);
		dres = nat_image_resource(dst);
		dfmt = (DXGI_FORMAT)nat_image_dxgi_format(dst);
	} else {
		nat_get_size(d->dev, &dw, &dh);
		ds = nat_scene_samples(d->dev);
		dres = nat_scene_resource(d->dev);
		dfmt = DXGI_FORMAT_B8G8R8A8_TYPELESS;
	}
	const nd_rect fs = {0, 0, (int)sw, (int)sh}, fd = {0, 0, (int)dw, (int)dh};
	if (!sr)
		sr = &fs;
	if (!dr)
		dr = &fd;
	const int same_rect = sr->right - sr->left == dr->right - dr->left && sr->bottom - sr->top == dr->bottom - dr->top;
	const int whole = sr->left == 0 && sr->top == 0 && sr->right == (int)sw && sr->bottom == (int)sh && dr->left == 0 && dr->top == 0 && dr->right == (int)dw && dr->bottom == (int)dh;
	if (same_rect && sfmt == dfmt && !d->blit_alpha && !d->blit_grade) {
		if (ss > 1 && ds == 1 && whole) {
			ID3D11DeviceContext_ResolveSubresource(d->ctx, dres, 0, sres, 0, unorm_of(sfmt));
			return 1;
		}
		if (ss == ds) {
			D3D11_BOX box = {(UINT)sr->left, (UINT)sr->top, 0, (UINT)sr->right, (UINT)sr->bottom, 1};
			ID3D11DeviceContext_CopySubresourceRegion(d->ctx, dres, 0, (UINT)dr->left, (UINT)dr->top, 0, sres, 0, whole ? NULL : &box);
			return 1;
		}
	}
	// a scaling (or format-converting) draw: the source image needs a view, the destination a render target view
	if (!src && ss > 1) { // the scene itself, multisampled: its resolved copy is the source
		nat_scene_resolve(d->dev);
		ss = 1;
	}
	ID3D11ShaderResourceView *srv = src ? nat_image_srv(src, 0) : nat_scene_srv(d->dev);
	ID3D11RenderTargetView *rtv = dst ? nat_image_rtv(dst, 0) : nat_scene_rtv(d->dev);
	if (ss > 1 || !srv || !rtv)
		return 0;
	blit_init11(d);
	if (!d->blit_vs || !d->blit_ps)
		return 0;
	if (d->blit_grade && !d->grade_ps) {
		d->grade_ps = nat_shader_from_hlsl(d->dev, GRADE_PS, 0, d->err, sizeof(d->err));
		d->grade_cb = make_cb(d, 64);
	}
	if (d->blit_grade && (!d->grade_ps || !d->grade_cb))
		return 0;
	// the full-screen triangle covers the destination viewport; the source window is mapped by offset and scale in uv space (the grade's constants after it)
	float c[16] = {(float)sr->left / (float)sw, (float)sr->top / (float)sh, (float)(sr->right - sr->left) / (float)sw, (float)(sr->bottom - sr->top) / (float)sh};
	if (d->blit_grade)
		memcpy(c + 4, d->grade_k, sizeof(d->grade_k));
	ID3D11Buffer *cb = d->blit_grade ? d->grade_cb : d->blit_cb;
	put_cb(d, cb, c, d->blit_grade ? sizeof(c) : 8 * sizeof(float));
	ID3D11DeviceContext *x = d->ctx;
	nat11_state_epoch++; // (the draws' record of what is bound is stale after this)
	ID3D11DeviceContext_OMSetRenderTargets(x, 1, &rtv, NULL);
	D3D11_VIEWPORT vp = {(float)dr->left, (float)dr->top, (float)(dr->right - dr->left), (float)(dr->bottom - dr->top), 0, 1};
	ID3D11DeviceContext_RSSetViewports(x, 1, &vp);
	ID3D11DeviceContext_RSSetState(x, d->blit_rs);
	ID3D11DeviceContext_OMSetBlendState(x, d->blit_alpha && d->blit_blend_alpha ? d->blit_blend_alpha : d->blit_blend, NULL, 0xffffffffu);
	ID3D11DeviceContext_OMSetDepthStencilState(x, d->blit_ds, 0);
	ID3D11DeviceContext_IASetInputLayout(x, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(x, nat_shader_object(d->blit_vs), NULL, 0);
	ID3D11DeviceContext_PSSetShader(x, nat_shader_object(d->blit_grade ? d->grade_ps : d->blit_ps), NULL, 0);
	ID3D11DeviceContext_VSSetConstantBuffers(x, 0, 1, &cb);
	ID3D11DeviceContext_PSSetConstantBuffers(x, 0, 1, &cb);
	ID3D11DeviceContext_PSSetShaderResources(x, 0, 1, &srv);
	ID3D11DeviceContext_PSSetSamplers(x, 0, 1, &d->blit_smp[linear ? 1 : 0]);
	ID3D11DeviceContext_Draw(x, 3, 0);
	ID3D11ShaderResourceView *none = NULL;
	ID3D11DeviceContext_PSSetShaderResources(x, 0, 1, &none);
	return 1;
}

int nd_overlay(nd *d, nat_image *src, nat_image *dst, const nd_rect *dst_rect)
{
	d->blit_alpha = 1;
	const int ok = nd_stretch(d, src, NULL, dst, dst_rect, 1);
	d->blit_alpha = 0;
	return ok;
}

static int blit_init11(nd *d);
// one pass of the SSAO over rectangle r into `rtv` with three images (t0, t1, t2; t1 is the scene depth)
static int ssao_pass11(nd *d, nat_shader *ps, ID3D11RenderTargetView *rtv, const nd_rect *r, ID3D11ShaderResourceView *s0, ID3D11ShaderResourceView *s1, ID3D11ShaderResourceView *s2, const float c[16])
{
	if (!ps || !rtv || !d->grade_cb)
		return 0;
	put_cb(d, d->grade_cb, c, 16 * sizeof(float));
	ID3D11DeviceContext *x = d->ctx;
	nat11_state_epoch++; // (the draws' record of what is bound is stale after this)
	ID3D11ShaderResourceView *none[3] = {NULL, NULL, NULL}, *srv[3] = {s0, s1, s2};
	ID3D11DeviceContext_PSSetShaderResources(x, 0, 3, none); // (the image the last pass read may be this pass's target)
	ID3D11DeviceContext_OMSetRenderTargets(x, 1, &rtv, NULL);
	D3D11_VIEWPORT vp = {(float)r->left, (float)r->top, (float)(r->right - r->left), (float)(r->bottom - r->top), 0, 1};
	ID3D11DeviceContext_RSSetViewports(x, 1, &vp);
	ID3D11DeviceContext_RSSetState(x, d->blit_rs);
	ID3D11DeviceContext_OMSetBlendState(x, d->blit_blend, NULL, 0xffffffffu);
	ID3D11DeviceContext_OMSetDepthStencilState(x, d->blit_ds, 0);
	ID3D11DeviceContext_IASetInputLayout(x, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(x, nat_shader_object(d->blit_vs), NULL, 0);
	ID3D11DeviceContext_PSSetShader(x, nat_shader_object(ps), NULL, 0);
	ID3D11DeviceContext_VSSetConstantBuffers(x, 0, 1, &d->grade_cb);
	ID3D11DeviceContext_PSSetConstantBuffers(x, 0, 1, &d->grade_cb);
	ID3D11DeviceContext_PSSetShaderResources(x, 0, 3, srv);
	ID3D11DeviceContext_PSSetSamplers(x, 0, 1, &d->blit_smp[0]);
	ID3D11DeviceContext_Draw(x, 3, 0);
	ID3D11DeviceContext_PSSetShaderResources(x, 0, 3, none);
	return 1;
}

// SSAO over rectangle r of the scene (k: strength, radius, near plane, tan(vfov / 2), depth min, max, fade start, end). 0 when it could not be done (not the scene itself:
// an upscaled picture; no readable depth; a shader that did not compile)
int nd_ssao(nd *d, const nd_rect *r, const float k[8])
{
	nat_image *rt, *ds;
	nd_get_targets(d, &rt, &ds);
	ID3D11ShaderResourceView *dsrv = (ID3D11ShaderResourceView *)nat_scene_depth_srv(d->dev);
	unsigned tw, th;
	nat_get_size(d->dev, &tw, &th);
	if (rt || !dsrv || d->ssao_failed || !tw || !th || r->left < 0 || r->top < 0 || r->right > (int)tw || r->bottom > (int)th || r->right <= r->left || r->bottom <= r->top)
		return 0;
	const int ms = nat_scene_samples(d->dev) > 1;
	if (!blit_init11(d))
		return 0;
	if (!d->grade_cb)
		d->grade_cb = make_cb(d, 64);
	for (int pass = 0; pass < 2; pass++)
		if (!d->ssao_ps[pass][ms]) {
			static char src[8192];
			snprintf(src, sizeof(src), "#define MS %d\n#define CB b0\n%s%s", ms, SSAO_HEAD, pass ? SSAO_APPLY : SSAO_AO);
			d->ssao_ps[pass][ms] = nat_shader_from_hlsl(d->dev, src, 0, d->err, sizeof(d->err));
			if (!d->ssao_ps[pass][ms]) {
				if (nat_log_hook)
					nat_log_hook("native11: the SSAO shader %d (MSAA %d) did not compile: %.400s", pass, ms, d->err);
				d->ssao_failed = 1;
				return 0;
			}
		}
	if (!post_image(d, &d->grade_img, &d->grade_w, &d->grade_h, tw, th) || !post_image(d, &d->ao_img, &d->ao_w, &d->ao_h, tw, th))
		return 0;
	if (!nd_stretch(d, NULL, r, d->grade_img, r, 0)) // the view's picture (resolved when multisampled)
		return 0;
	const int dbg = nd_ssao_debug; // QA: [display] ssao_debug=1 shows the occlusion term, 2 the depth, 3 a red picture (the pass draws)
	const float c[16] = {(float)dbg, 0, 1, 1, k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7], (float)r->left, (float)r->top, (float)(r->right - r->left), (float)(r->bottom - r->top)};
	if (!ssao_pass11(d, d->ssao_ps[0][ms], nat_image_rtv(d->ao_img, 0), r, NULL, dsrv, NULL, c))
		return 0;
	return ssao_pass11(d, d->ssao_ps[1][ms], nat_scene_rtv(d->dev), r, nat_image_srv(d->grade_img, 0), dsrv, nat_image_srv(d->ao_img, 0), c);
}

// The cinematic look over the rectangle `r` of the current target (NULL target = the scene): the rectangle is copied into an image of the target's size (resolved when the scene is
// multisampled) and drawn back through GRADE_PS. 0 when it could not be done (the picture is then as it was).
int nd_grade(nd *d, const nd_rect *r, const float k[12])
{
	nat_image *rt, *ds;
	nd_get_targets(d, &rt, &ds);
	unsigned tw, th, ts;
	if (rt)
		nat_image_size(rt, &tw, &th, &ts);
	else
		nat_get_size(d->dev, &tw, &th);
	if (!tw || !th || r->right <= r->left || r->bottom <= r->top || r->right > (int)tw || r->bottom > (int)th)
		return 0;
	if (d->grade_img && (d->grade_w != tw || d->grade_h != th)) {
		nat_image_destroy(d->grade_img);
		d->grade_img = NULL;
	}
	if (!d->grade_img) {
		nat_image_desc gd = {NAT_IMAGE_2D, tw, th, 1, 1, 21, NAT_RENDER_TARGET, 0};
		d->grade_img = nat_image_create(d->dev, &gd);
		if (!d->grade_img)
			return 0;
		d->grade_w = tw;
		d->grade_h = th;
	}
	if (!nd_stretch(d, rt, r, d->grade_img, r, 0))
		return 0;
	memcpy(d->grade_k, k, sizeof(d->grade_k));
	d->blit_grade = 1;
	const int ok = nd_stretch(d, d->grade_img, r, rt, r, 0);
	d->blit_grade = 0;
	return ok;
}

#else
nd *nd_create(nat_device *dev, const nd_ops *ops)
{
	(void)dev;
	(void)ops;
	return NULL;
}
#endif
