// The flush half of the new back end on Direct3D 12 (the same API as natdraw11.c, see natdraw11.h): pipeline state objects made from the pass state words, one root signature, descriptor tables
// and constants from the device's per-frame rings, the draw. Needs nat12.c (nat12x.h).
#include "natfilm.h"
#include "natdraw11.h"

#ifdef _WIN32
#include "nat12x.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sm3.h"
#include "state11.h"

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ key -> object caches
#define KW 24
typedef struct {
	uint32_t key[KW];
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
	for (int i = 0; i < KW; i++)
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
		if (!memcmp(c->e[i].key, key, sizeof(c->e[i].key))) {
			*found = 1;
			return c->e[i].val;
		}
	}
}
static kc_entry *kc_find(kc *c, const uint32_t *key)
{
	if (!c->cap)
		return NULL;
	for (size_t i = kc_hash(key) & (c->cap - 1);; i = (i + 1) & (c->cap - 1)) {
		if (!c->e[i].used)
			return NULL;
		if (!memcmp(c->e[i].key, key, sizeof(c->e[i].key)))
			return &c->e[i];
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
			memcpy(c->e[i].key, key, sizeof(c->e[i].key));
			c->e[i].val = val;
			c->e[i].used = 1;
			c->n++;
			return;
		}
	}
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ declarations and shaders
// (they start with the vtable pointer of a Direct3D 9 object: the engine's unload code calls Release on the pointer it kept, see natdraw11.c)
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
	decl_vt[0] = decl_vt[1] = decl_vt[3] = (void *)obj_nop;
	decl_vt[2] = (void *)decl_release;
	shader_vt[0] = shader_vt[1] = shader_vt[3] = (void *)obj_nop;
	shader_vt[2] = (void *)shader_release;
}

struct nd_decl {
	void **vt;
	nd_elem el[32];
	int n;
	sm3_int_input ints[32];
	int nints;
	unsigned sig;
	uint64_t id; // unique for the run (nat12_new_id): the pipeline cache's key
};

// The pipelines are cached by the numbers of their shaders and declaration (nat12_new_id), not by the objects' addresses: the game frees shaders at a
// level change and a new one at a freed address got the old level's pipeline (audit 2026-11-18, DX F1). The numbers of destroyed objects are kept
// here; the render thread drops their pipelines from the cache in batches (sweep_dead) and releases them once the GPU is past them.
static SRWLOCK dead_lock = SRWLOCK_INIT;
static uint64_t *dead_ids;
static size_t dead_n, dead_cap;
static volatile LONG dead_count;
static void note_dead(uint64_t id)
{
	if (!id)
		return;
	AcquireSRWLockExclusive(&dead_lock);
	if (dead_n == dead_cap) {
		size_t cap = dead_cap ? dead_cap * 2 : 256;
		uint64_t *n = realloc(dead_ids, cap * sizeof(*n));
		if (n)
			dead_ids = n, dead_cap = cap;
	}
	if (dead_n < dead_cap) {
		dead_ids[dead_n++] = id;
		InterlockedIncrement(&dead_count);
	}
	ReleaseSRWLockExclusive(&dead_lock);
}

nd_decl *nd_decl_create(const nd_elem *elems, int count)
{
	nd_decl *d = calloc(1, sizeof(*d));
	obj_vts_init();
	d->id = nat12_new_id();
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
	if (d)
		note_dead(d->id);
	free(d);
}

struct nd_shader {
	void **vt;
	nat_device *dev;
	uint32_t *code;
	size_t dwords;
	int is_vs;
	struct {
		unsigned sig;
		nat_shader *s;
		int pending;	   // the warm-up's workers are compiling it (variant(): the frame's draws with it are left out and the frame is not shown)
		unsigned frame; // (the frame it was last looked for in, nd.frame_no)
	} var[32]; // the variants of one shader: a vertex shader per vertex declaration, a pixel shader per set of samplers that hold depth textures (hardware shadow maps)
	int nvar;
	int failed;
	struct {
		unsigned sig;
		nat_shader *s; // NULL while the warm-up's workers compile it (pending)
		int pending, tries;
		ULONGLONG retry; // (GetTickCount64: the disk cache is looked at again from then on)
	} vel[16]; // the moving objects' velocity variants (SM3_VELOCITY), one per vertex declaration (and per kind: bit 31 = SM3_VELOCITY_PREVPOS)
	int nvel, vel_failed;
};

nd_shader *nd_shader_create(nd *d, const uint32_t *code, size_t dwords)
{
	(void)d;
	nat_shader_prewarm(code, dwords);
	nd_shader *s = calloc(1, sizeof(*s));
	obj_vts_init();
	s->vt = shader_vt;
	s->code = malloc(dwords * 4);
	memcpy(s->code, code, dwords * 4);
	s->dwords = dwords;
	s->is_vs = (code[0] >> 16) == 0xfffe;
	return s;
}
void nd_shader_destroy(nd_shader *s)
{
	if (!s)
		return;
	for (int i = 0; i < s->nvar; i++) {
		note_dead(nat12_shader_id(s->var[i].s));
		nat_shader_destroy(s->var[i].s);
	}
	for (int i = 0; i < s->nvel; i++) {
		note_dead(nat12_shader_id(s->vel[i].s));
		nat_shader_destroy(s->vel[i].s);
	}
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
	ID3D12Device *d3d;
	ID3D12GraphicsCommandList *list;
	nd_ops ops;
	ID3D12RootSignature *root;
	kc pso, sampler;
	nat_image *rt, *ds;
	float vp[6];
	int scissor_on;
	int vs_was_mod; // the last draw uploaded a jittered matrix
	float vs_mod_last[4][4]; // its jittered c0..c3, as uploaded
	RECT scissor;
	unsigned stencil_ref, stencil_rmask, stencil_wmask;
	nat_buffer *vb[4];
	unsigned vb_off[4], vb_stride[4];
	nat_buffer *ib;
	int ib32;
	char err[128];
	unsigned n_states, n_layouts, n_shaders, n_uploads, n_draws, n_refused;
	// what is bound in the list being recorded (valid while list_gen is the device's)
	unsigned list_gen;
	D3D12_GPU_VIRTUAL_ADDRESS cb_vs_va, cb_ps_va, cb_ints_va, cb_alpha_va;
	unsigned cb_vs_n, cb_ps_n; // the bytes of the constant buffers uploaded (a shader reads only its first registers)
	float alpha_last[4];
	UINT64 srv_last[16];
	D3D12_GPU_DESCRIPTOR_HANDLE srv_table_last;
	int srv_table_valid;
	UINT64 smp_last_key;
	D3D12_CPU_DESCRIPTOR_HANDLE smp_default;
	int smp_default_ok;
	ID3D12PipelineState *pso_cur;
	// the last draw's lookups, reused by the next draw that asks the same (most draws in a row share them): its pipeline state by its key, each texture slot's sampler
	// descriptor by its sampler word, and the sampler table of the 16 (with the table generation it was got in)
	uint32_t pl_key[KW];
	ID3D12PipelineState *pl_pso;
	uint32_t sl_word[16];
	float sl_bias[16];
	unsigned char sl_cmp[16], sl_ok[16];
	SIZE_T sl_h[16];
	SIZE_T st_key[16];
	UINT64 st_gpu;
	unsigned st_gen;
	int st_ok;
	// what the draw path set on the list last (bind_cache_reset: a new list, check_list; a pass of this file that sets its own); the same again is not set (QA
	// MW2COOP_NOBINDCACHE=1: everything at every draw). Direct3D 12 has no runtime that leaves out a call that changes nothing, as Direct3D 11's does.
	int bc_valid;
	SIZE_T bc_rtv, bc_dsv;
	D3D12_VIEWPORT bc_vp;
	D3D12_RECT bc_sc;
	unsigned bc_sref;
	D3D12_VERTEX_BUFFER_VIEW bc_vbv[4];
	D3D12_INDEX_BUFFER_VIEW bc_ibv;
	long long pso_ticks_in_frame; // the time the frame's new pipelines took where they were needed (get_pso: while it is small they stay there)
	unsigned pso_new_in_frame, pso_queued_in_frame, pso_left_out; // (the frame's new pipelines, those of them the workers make, the draws left out for them: nd_pipelines_hold)
	unsigned shader_new_in_frame, shader_left_out, frame_no; // (the same for the shaders' variants: variant())
	const void *decls_seen[64]; // statistics: distinct vertex declarations drawn with
	unsigned ndecls;
	// blit
	nat_shader *blit_vs, *blit_ps;
	int blit_alpha;
	nat_shader *grade_ps; // the cinematic look (nd_grade)
	int blit_grade;
	float grade_k[12];
	nat_image *grade_img;
	unsigned grade_w, grade_h;
	nat_shader *ssao_ps[2][2]; // SSAO: [the occlusion term, the blur and apply][MSAA]
	int ssao_failed;
	nat_image *ao_img;
	unsigned ao_w, ao_h;
	D3D12_CPU_DESCRIPTOR_HANDLE blit_smp[2];
	int blit_smp_ok[2];
};

#define RS_VS_B0 0
#define RS_VS_B1 1
#define RS_PS_B3 2
#define RS_PS_B4 3
#define RS_PS_B5 4
#define RS_SRV 5
#define RS_SMP 6
#define RS_VS_B2 7 // the moving objects' velocity variants: the previous frame's first 16 vertex constants (nd_object_motion)
#define RS_VS_T15 8 // and the previous frame's vertices of a skinned model (a raw buffer)

static int make_root(nd *d)
{
	D3D12_DESCRIPTOR_RANGE rsrv = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 16, 0, 0, 0}, rsmp = {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 16, 0, 0, 0};
	D3D12_ROOT_PARAMETER p[9] = {0};
	const UINT regs[5] = {0, 1, 3, 4, 5};
	const D3D12_SHADER_VISIBILITY vis[5] = {D3D12_SHADER_VISIBILITY_VERTEX, D3D12_SHADER_VISIBILITY_VERTEX, D3D12_SHADER_VISIBILITY_PIXEL, D3D12_SHADER_VISIBILITY_PIXEL, D3D12_SHADER_VISIBILITY_PIXEL};
	for (int i = 0; i < 5; i++) {
		p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
		p[i].Descriptor.ShaderRegister = regs[i];
		p[i].Descriptor.RegisterSpace = 0;
		p[i].ShaderVisibility = vis[i];
	}
	p[RS_SRV].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	p[RS_SRV].DescriptorTable.NumDescriptorRanges = 1;
	p[RS_SRV].DescriptorTable.pDescriptorRanges = &rsrv;
	p[RS_SRV].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	p[RS_SMP].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	p[RS_SMP].DescriptorTable.NumDescriptorRanges = 1;
	p[RS_SMP].DescriptorTable.pDescriptorRanges = &rsmp;
	p[RS_SMP].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	p[RS_VS_B2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	p[RS_VS_B2].Descriptor.ShaderRegister = 2;
	p[RS_VS_B2].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
	p[RS_VS_T15].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
	p[RS_VS_T15].Descriptor.ShaderRegister = 15;
	p[RS_VS_T15].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
	D3D12_ROOT_SIGNATURE_DESC rd = {9, p, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
	ID3DBlob *blob = NULL, *errs = NULL;
	if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errs))) {
		if (errs)
			ID3D10Blob_Release(errs);
		return 0;
	}
	const HRESULT hr = ID3D12Device_CreateRootSignature(d->d3d, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&d->root);
	ID3D10Blob_Release(blob);
	return SUCCEEDED(hr);
}

static nd *g_nd; // the draw layer nd_object_motion works with (the renderer makes one)
#define PSO_PENDING ((void *)2) // (a pipeline in the cache that a worker is making: get_pso's workers, below)
static long long pso_wait_all(void);
static void pso_drain(nd *d);
static int pso_workers(void);
nd *nd_create(nat_device *dev, const nd_ops *ops)
{
	nd *d = calloc(1, sizeof(*d));
	g_nd = d;
	d->dev = dev;
	d->d3d = nat12_device(dev);
	d->list = nat12_list(dev);
	d->ops = *ops;
	if (!make_root(d)) {
		free(d);
		return NULL;
	}
	unsigned w, h;
	nat_get_size(dev, &w, &h);
	d->vp[2] = (float)w;
	d->vp[3] = (float)h;
	d->vp[5] = 1.0f;
	d->stencil_rmask = d->stencil_wmask = 0xff;
	return d;
}

void nd_destroy(nd *d)
{
	if (!d)
		return;
	pso_wait_all(); // (the workers' pipelines are of this device)
	pso_drain(d);
	for (size_t i = 0; i < d->pso.cap; i++)
		if (d->pso.e[i].used && d->pso.e[i].val && d->pso.e[i].val != (void *)1 && d->pso.e[i].val != PSO_PENDING)
			ID3D12PipelineState_Release((ID3D12PipelineState *)d->pso.e[i].val);
	if (g_nd == d)
		g_nd = NULL;
	free(d->pso.e);
	free(d->sampler.e);
	if (d->root)
		ID3D12RootSignature_Release(d->root);
	if (d->grade_img)
		nat_image_destroy(d->grade_img);
	if (d->ao_img)
		nat_image_destroy(d->ao_img);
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
void nd_set_scissor_enable(nd *d, int enable) { d->scissor_on = enable; }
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
const char *nd_last_error(const nd *d) { return d->err; }
int nd_ab_off; // (Direct3D 11 only: natboot.c sets it; nothing reads it here)
void nd_bind_stats(const nd *d, unsigned *binds, unsigned *skipped) // (Direct3D 11 only: the command list records what a draw needs)
{
	(void)d;
	*binds = *skipped = 0;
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

// the list got reset (a new frame or a flush): the descriptor heaps and the root bindings are gone
static void bind_cache_reset(nd *d) { d->bc_valid = 0; }
static int bind_cache_on(void)
{
	static int on = -1;
	if (on < 0)
		on = getenv("MW2COOP_NOBINDCACHE") == NULL;
	return on;
}

static void check_list(nd *d)
{
	const unsigned gen = nat12_list_generation(d->dev);
	d->list = nat12_list(d->dev);
	if (d->list_gen == gen)
		return;
	d->list_gen = gen;
	bind_cache_reset(d);
	d->cb_vs_va = d->cb_ps_va = d->cb_ints_va = d->cb_alpha_va = 0;
	d->cb_vs_n = d->cb_ps_n = 0;
	d->srv_table_valid = 0;
	d->smp_last_key = 0;
	d->pso_cur = NULL;
	memset(d->alpha_last, 0xff, sizeof(d->alpha_last));
	nat12_set_heaps(d->dev);
	ID3D12GraphicsCommandList_SetGraphicsRootSignature(d->list, d->root);
}

static nat_image *rt_image(nd *d) { return d->rt ? d->rt : nat12_scene_image(d->dev); }
static nat_image *ds_image(nd *d) { return d->ds == ND_NO_DEPTH ? NULL : d->ds ? d->ds : nat12_scene_depth_image(d->dev); }

static void set_targets(nd *d, nat_image *rt, nat_image *ds, int srgb)
{
	{ // QA (MW2COOP_GPUTIME=1): a new segment when the target changes
		static nat_image *last_rt;
		static unsigned last_gen;
		if (nat12_gpu_active(d->dev) && (rt != last_rt || last_gen != nat12_list_generation(d->dev))) {
			unsigned w = 0, h = 0, s = 0;
			char key[40] = "(no target)";
			if (rt) {
				nat_image_size(rt, &w, &h, &s);
				snprintf(key, sizeof(key), "%ux%u s%u", w, h, s);
			}
			nat12_gpu_mark(d->dev, key);
			last_rt = rt;
			last_gen = nat12_list_generation(d->dev);
		}
	}
	D3D12_CPU_DESCRIPTOR_HANDLE rtv = {0}, dsv = {0};
	if (rt && nat12_image_has_rtv(rt)) {
		nat12_image_transition(d->dev, rt, D3D12_RESOURCE_STATE_RENDER_TARGET);
		rtv = nat12_image_rtv(rt, srgb);
	}
	if (ds && nat12_image_has_dsv(ds)) {
		nat12_image_transition(d->dev, ds, D3D12_RESOURCE_STATE_DEPTH_WRITE);
		dsv = nat12_image_dsv(ds);
	}
	if (d->bc_valid && d->bc_rtv == rtv.ptr && d->bc_dsv == dsv.ptr)
		return;
	ID3D12GraphicsCommandList_OMSetRenderTargets(d->list, rtv.ptr ? 1 : 0, rtv.ptr ? &rtv : NULL, FALSE, dsv.ptr ? &dsv : NULL);
	if (!d->bc_valid && bind_cache_on()) { // (the first draw of a list, or after a pass of its own: everything below is set once again)
		memset(&d->bc_vp, 0xff, sizeof(d->bc_vp));
		memset(&d->bc_sc, 0xff, sizeof(d->bc_sc));
		d->bc_sref = ~0u;
		memset(d->bc_vbv, 0xff, sizeof(d->bc_vbv));
		memset(&d->bc_ibv, 0xff, sizeof(d->bc_ibv));
		d->bc_valid = 2; // (2: the targets are set, the rest is not: set on this draw)
	}
	d->bc_rtv = rtv.ptr;
	d->bc_dsv = dsv.ptr;
}

void nd_clear(nd *d, unsigned flags, const float rgba[4], float depth, unsigned stencil)
{
	check_list(d);
	nat12_note_commands(d->dev);
	nat_image *rt = rt_image(d), *ds = ds_image(d);
	if ((flags & 1) && rt && nat12_image_has_rtv(rt)) {
		nat12_image_transition(d->dev, rt, D3D12_RESOURCE_STATE_RENDER_TARGET);
		ID3D12GraphicsCommandList_ClearRenderTargetView(d->list, nat12_image_rtv(rt, 0), rgba, 0, NULL);
	}
	if ((flags & 6) && ds && nat12_image_has_dsv(ds)) {
		nat12_image_transition(d->dev, ds, D3D12_RESOURCE_STATE_DEPTH_WRITE);
		ID3D12GraphicsCommandList_ClearDepthStencilView(d->list, nat12_image_dsv(ds), (D3D12_CLEAR_FLAGS)(((flags & 2) ? D3D12_CLEAR_FLAG_DEPTH : 0) | ((flags & 4) ? D3D12_CLEAR_FLAG_STENCIL : 0)), depth, (UINT8)stencil, 0, NULL);
	}
}

void nd_clear_rect(nd *d, unsigned flags, const float rgba[4], float depth, unsigned stencil, const long rect[4])
{
	check_list(d);
	nat12_note_commands(d->dev);
	nat_image *rt = rt_image(d), *ds = ds_image(d);
	const D3D12_RECT r = {rect[0], rect[1], rect[2], rect[3]};
	if ((flags & 1) && rt && nat12_image_has_rtv(rt)) {
		nat12_image_transition(d->dev, rt, D3D12_RESOURCE_STATE_RENDER_TARGET);
		ID3D12GraphicsCommandList_ClearRenderTargetView(d->list, nat12_image_rtv(rt, 0), rgba, 1, &r);
	}
	if ((flags & 6) && ds && nat12_image_has_dsv(ds)) {
		nat12_image_transition(d->dev, ds, D3D12_RESOURCE_STATE_DEPTH_WRITE);
		ID3D12GraphicsCommandList_ClearDepthStencilView(d->list, nat12_image_dsv(ds), (D3D12_CLEAR_FLAGS)(((flags & 2) ? D3D12_CLEAR_FLAG_DEPTH : 0) | ((flags & 4) ? D3D12_CLEAR_FLAG_STENCIL : 0)), depth, (UINT8)stencil, 1, &r);
	}
}

static DXGI_FORMAT decl_format(int type)
{
	switch (type) {
	case 0: return DXGI_FORMAT_R32_FLOAT;
	case 1: return DXGI_FORMAT_R32G32_FLOAT;
	case 2: return DXGI_FORMAT_R32G32B32_FLOAT;
	case 3: return DXGI_FORMAT_R32G32B32A32_FLOAT;
	case 4: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case 5: return DXGI_FORMAT_R8G8B8A8_UINT;
	case 6: return DXGI_FORMAT_R16G16_SINT;
	case 7: return DXGI_FORMAT_R16G16B16A16_SINT;
	case 8: return DXGI_FORMAT_R8G8B8A8_UNORM;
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

// A variant not in the disk cache yet (a first run whose warm-up has not reached it: a level without a film before it loads in some 8 s, QA 2026-12-03 'ending': 52 shaders
// compiled at the first frames, 1.2 s): the frame's first one is compiled here, as before, the others go to the front of the warm-up's queue, where its workers compile them side by
// side; their draws are left out and the frame is not shown (nd_pipelines_hold waits for the workers), and the next frame takes them from the cache.
static nat_shader *variant(nd *d, nd_shader *s, const nd_decl *decl, unsigned shadow_mask)
{
	const unsigned sig = s->is_vs ? (decl ? decl->sig : 0) : shadow_mask;
	int i = 0;
	while (i < s->nvar && s->var[i].sig != sig)
		i++;
	if (i < s->nvar) {
		if (s->var[i].s || !s->var[i].pending)
			return s->var[i].s;
		if (s->var[i].frame == d->frame_no) { // (queued in this frame: the workers are at it)
			d->shader_left_out++;
			return NULL;
		}
	} else {
		if (s->nvar >= 32 || s->failed) {
			if (!s->failed)
				snprintf(d->err, sizeof(d->err), "shader: more than 32 variants (depth sampler sets or vertex declarations)"); // (the limit was 8 and the refusal silent: owner's log 2026-11-13, 41595 refused draws, black and white picture)
			return NULL;
		}
		memset(&s->var[i], 0, sizeof(s->var[i]));
		s->var[i].sig = sig;
	}
	char err[160] = "";
	if (!s->is_vs && (shadow_mask & 0xffffu)) // (the warm-up compiles the pixel shaders queued from now on for this mask too: natcache.h)
		nat_shader_note_mask(shadow_mask);
	const int alpha = 1 | (s->is_vs ? 0 : (int)((shadow_mask & 0xffffu) << 8));
	const void *ints = s->is_vs && decl ? (const void *)decl->ints : NULL;
	const int nints = s->is_vs && decl ? decl->nints : 0;
	nat_shader *n;
	if (s->var[i].pending) { // (queued in an earlier frame, whose present waited for the workers: in the cache now, or compiled here with its error if they could not make it)
		int pending = 1;
		n = nat_shader_from_sm3_ready(d->dev, s->code, s->dwords, alpha, ints, nints, &pending, err, sizeof(err));
		if (!n && pending)
			n = nat_shader_from_sm3(d->dev, s->code, s->dwords, alpha, ints, nints, err, sizeof(err));
		s->var[i].pending = 0;
	} else if (d->shader_new_in_frame++ == 0 || !pso_workers())
		n = nat_shader_from_sm3(d->dev, s->code, s->dwords, alpha, ints, nints, err, sizeof(err));
	else {
		int pending = 0;
		n = nat_shader_from_sm3_ready(d->dev, s->code, s->dwords, alpha, ints, nints, &pending, err, sizeof(err));
		if (!n && pending) {
			if (i == s->nvar)
				s->nvar++;
			s->var[i].pending = 1;
			s->var[i].frame = d->frame_no;
			d->shader_left_out++;
			return NULL;
		}
	}
	if (!n) {
		s->failed = 1;
		snprintf(d->err, sizeof(d->err), "shader: %.110s", err);
		return NULL;
	}
	if (i == s->nvar)
		s->nvar++;
	s->var[i].s = n;
	d->n_shaders++;
	return n;
}

static D3D12_BLEND alpha_factor(int b)
{
	switch (b) { // the alpha channel takes no color factors
	case 3: return D3D12_BLEND_SRC_ALPHA;
	case 4: return D3D12_BLEND_INV_SRC_ALPHA;
	case 9: return D3D12_BLEND_DEST_ALPHA;
	case 10: return D3D12_BLEND_INV_DEST_ALPHA;
	}
	return (D3D12_BLEND)b;
}

static void stencil_face(D3D12_DEPTH_STENCILOP_DESC *o, const state11_stencil_t *f)
{
	o->StencilFunc = (D3D12_COMPARISON_FUNC)(f->func >= 1 && f->func <= 8 ? f->func : 8);
	o->StencilPassOp = (D3D12_STENCIL_OP)(f->pass >= 1 && f->pass <= 8 ? f->pass : 1);
	o->StencilFailOp = (D3D12_STENCIL_OP)(f->fail >= 1 && f->fail <= 8 ? f->fail : 1);
	o->StencilDepthFailOp = (D3D12_STENCIL_OP)(f->zfail >= 1 && f->zfail <= 8 ? f->zfail : 1);
}

static int cmp_u64(const void *a, const void *b)
{
	const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

static int is_dead(const uint64_t *ids, size_t n, uint64_t id)
{
	return id && bsearch(&id, ids, n, sizeof(*ids), cmp_u64) != NULL;
}

// (render thread) the pipelines of destroyed shaders and declarations leave the cache and are released once the GPU is past them
static void sweep_dead(nd *d)
{
	AcquireSRWLockExclusive(&dead_lock);
	uint64_t *ids = dead_ids;
	size_t n = dead_n;
	dead_ids = NULL;
	dead_n = dead_cap = 0;
	InterlockedExchange(&dead_count, 0);
	ReleaseSRWLockExclusive(&dead_lock);
	if (!ids)
		return;
	qsort(ids, n, sizeof(*ids), cmp_u64);
	d->pl_pso = NULL; // (it may be one of those released)
	kc old = d->pso;
	memset(&d->pso, 0, sizeof(d->pso));
	unsigned dropped = 0;
	for (size_t i = 0; i < old.cap; i++) {
		if (!old.e[i].used)
			continue;
		uint64_t a, b, c;
		memcpy(&a, old.e[i].key + 0, 8);
		memcpy(&b, old.e[i].key + 2, 8);
		memcpy(&c, old.e[i].key + 4, 8);
		if (is_dead(ids, n, a) || is_dead(ids, n, b) || is_dead(ids, n, c)) {
			if (old.e[i].val && old.e[i].val != (void *)1 && old.e[i].val != PSO_PENDING) // (a pending one is released when its worker is done: pso_drain)
				nat12_release_later(d->dev, old.e[i].val);
			dropped++;
		} else
			kc_put(&d->pso, old.e[i].key, old.e[i].val);
	}
	free(old.e);
	free(ids);
	static unsigned logged;
	if (dropped && logged++ < 20 && nat_log_hook)
		nat_log_hook("natdraw12: %u pipelines of destroyed shaders released (%u kept)", dropped, (unsigned)d->pso.n);
}

// QA (MW2COOP_HITCHLOG): what a new pipeline state costs in the driver by what of it was in an earlier one: its shaders, the pair of them, the pair with its vertex declaration
// (a driver that keeps the compile of a pair across pipelines with other blend or depth states makes those cheap, and the pairs could be made ahead): a line every 64 pipelines.
// (2026-12-03: each shader in a throwaway pipeline of its own did not make the real ones cheaper, 20 ms each still: the driver does not keep single shaders)
static int qa_seen(uint64_t *set, uint64_t id)
{
	if (!id)
		return 1;
	unsigned h = (unsigned)(id * 0x9e3779b97f4a7c15ull >> 51); // (13 bits)
	for (unsigned t = 0; t < 8192; t++, h = (h + 1) & 8191) {
		if (set[h] == id)
			return 1;
		if (!set[h]) {
			set[h] = id;
			return 0;
		}
	}
	return 0;
}
static void qa_pso_note(uint64_t vs, uint64_t ps, uint64_t decl, long long ticks)
{
	static uint64_t shaders[8192], pairs[8192], pair_decls[8192];
	static unsigned n[6], total;
	static long long sum[6], worst[6];
	const uint64_t pair = (vs * 0x9e3779b97f4a7c15ull) ^ (ps + 0x632be59bd9b4e019ull) ^ 1;
	const uint64_t pair_decl = (pair * 0xff51afd7ed558ccdull) ^ (decl + 0xc4ceb9fe1a85ec53ull) ^ 1;
	const int vs_known = qa_seen(shaders, vs), ps_known = qa_seen(shaders, ps), pair_known = qa_seen(pairs, pair), pd_known = qa_seen(pair_decls, pair_decl);
	const int cat = pd_known ? 5 : pair_known ? 4 : vs_known && ps_known ? 3 : ps_known ? 2 : vs_known ? 1 : 0;
	n[cat]++;
	sum[cat] += ticks;
	if (ticks > worst[cat])
		worst[cat] = ticks;
	if (++total % 64 || !nat_log_hook)
		return;
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	const double ms = 1000.0 / (double)f.QuadPart;
	static const char *const names[6] = {"both shaders new", "the vertex shader seen", "the pixel shader seen", "both seen, a new pair", "the pair seen with another declaration",
					     "the pair and declaration seen (other states)"};
	char line[768];
	int at = snprintf(line, sizeof(line), "natdraw12: QA: %u pipelines made:", total);
	for (int c = 0; c < 6 && at < (int)sizeof(line); c++)
		at += snprintf(line + at, sizeof(line) - (size_t)at, " %s %u (%.1f ms each, worst %.1f)%s", names[c], n[c], n[c] ? (double)sum[c] * ms / n[c] : 0.0, (double)worst[c] * ms, c < 5 ? ";" : "");
	nat_log_hook("%s", line);
}

// ---- pipeline states made by worker threads ----
// On a player's first run the driver has none of the mod's shaders compiled, and each new pipeline state took it 10 to 46 ms on the render thread (QA 2026-12-03 with
// MW2COOP_QA_NODRVCACHE, the airport: 246 of them at the level's first frames, 3.4 s, then a 20-57 ms frame for each new one for some 20 s: the owner's tester's "lag spikes
// down to 15-35 fps" with DLAA). Now the first new pipeline of a frame is still made where it is needed (a frame with one new pipeline is as before), and the others go to worker
// threads, which make them side by side; their draws are left out of the frame, and the frame is not shown: its present waits for the workers and keeps the picture before it on
// the screen (nd_pipelines_hold, nat_present), so a picture with a draw missing never reaches the screen. MW2COOP_PSOSYNC=1: every pipeline on the render thread as before.
typedef struct pso_job {
	struct pso_job *next;
	ID3D12Device *d3d;
	uint32_t key[KW];
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pd;
	D3D12_INPUT_ELEMENT_DESC ed[32];
	void *code[2]; // copies of the shaders' bytecode (a shader can be destroyed while its pipeline is being made)
	uint64_t vs, ps, decl;
	ID3D12PipelineState *o;
	HRESULT hr;
	long long ticks;
	int warm; // a recipe's pipeline, made before a level's first picture (nd_pipelines_prewarm): kept for the draw that asks for it
	unsigned recipe;
} pso_job;
static void recipe_made(unsigned recipe, ID3D12PipelineState *o);
static struct {
	CRITICAL_SECTION lock;
	CONDITION_VARIABLE work, done;
	pso_job *todo, *todo_tail, *finished;
	LONG queued; // queued or being made
	LONG warm_queued; // those of them that are recipes' (nd_pipelines_prewarm): a held frame does not wait for them
	int threads;
} PJ;

static DWORD WINAPI pso_thread(void *unused)
{
	(void)unused;
	for (;;) {
		EnterCriticalSection(&PJ.lock);
		while (!PJ.todo)
			SleepConditionVariableCS(&PJ.work, &PJ.lock, INFINITE);
		pso_job *j = PJ.todo;
		PJ.todo = j->next;
		if (!PJ.todo)
			PJ.todo_tail = NULL;
		LeaveCriticalSection(&PJ.lock);
		LARGE_INTEGER t0, t1;
		QueryPerformanceCounter(&t0);
		j->hr = ID3D12Device_CreateGraphicsPipelineState(j->d3d, &j->pd, &IID_ID3D12PipelineState, (void **)&j->o);
		QueryPerformanceCounter(&t1);
		j->ticks = t1.QuadPart - t0.QuadPart;
		EnterCriticalSection(&PJ.lock);
		j->next = PJ.finished;
		PJ.finished = j;
		PJ.queued--;
		if (j->warm)
			PJ.warm_queued--;
		LeaveCriticalSection(&PJ.lock);
		WakeAllConditionVariable(&PJ.done);
	}
	return 0;
}

// (render thread) whether new pipelines may go to the workers (started at the first call: as many as the processor leaves free, 2 to 8)
static int pso_workers(void)
{
	static int on = -1;
	if (on < 0) {
		on = 0;
		if (!getenv("MW2COOP_PSOSYNC")) {
			InitializeCriticalSection(&PJ.lock);
			InitializeConditionVariable(&PJ.work);
			InitializeConditionVariable(&PJ.done);
			SYSTEM_INFO si;
			GetSystemInfo(&si);
			int n = (int)si.dwNumberOfProcessors - 2;
			n = n < 2 ? 2 : n > 8 ? 8 : n;
			for (int i = 0; i < n; i++) {
				HANDLE h = CreateThread(NULL, 0, pso_thread, NULL, 0, NULL);
				if (h) {
					CloseHandle(h);
					PJ.threads++;
				}
			}
			on = PJ.threads > 0;
			if (nat_log_hook)
				nat_log_hook("natdraw12: %d threads make the new pipeline states of a frame side by side (MW2COOP_PSOSYNC=1: one by one where they are needed)", PJ.threads);
		}
	}
	return on;
}

// (render thread) the pipelines the workers have made go into the cache
static void pso_drain(nd *d)
{
	if (!PJ.threads || !*(pso_job *volatile *)&PJ.finished)
		return;
	EnterCriticalSection(&PJ.lock);
	pso_job *j = PJ.finished;
	PJ.finished = NULL;
	LeaveCriticalSection(&PJ.lock);
	while (j) {
		pso_job *next = j->next;
		if (j->warm) {
			if (SUCCEEDED(j->hr) && j->o)
				recipe_made(j->recipe, j->o);
			free(j->code[0]);
			free(j->code[1]);
			free(j);
			j = next;
			continue;
		}
		kc_entry *e = kc_find(&d->pso, j->key);
		if (FAILED(j->hr) || !j->o) {
			if (e && e->val == PSO_PENDING)
				e->val = (void *)1;
			snprintf(d->err, sizeof(d->err), "pipeline state (%u elements, a worker's)", j->pd.InputLayout.NumElements);
		} else if (e && e->val == PSO_PENDING) {
			e->val = j->o;
			d->n_states++;
		} else
			nat12_release_later(d->dev, j->o); // (its shaders were destroyed meanwhile, and sweep_dead dropped the key)
		if (nat12_qa_hitch_on())
			qa_pso_note(j->vs, j->ps, j->decl, j->ticks);
		free(j->code[0]);
		free(j->code[1]);
		free(j);
		j = next;
	}
}

// (render thread) waits until the workers have made every pipeline queued; the QueryPerformanceCounter ticks it waited
static long long pso_wait_all(void)
{
	if (!PJ.threads)
		return 0;
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	EnterCriticalSection(&PJ.lock);
	while (PJ.queued - PJ.warm_queued > 0)
		SleepConditionVariableCS(&PJ.done, &PJ.lock, INFINITE);
	LeaveCriticalSection(&PJ.lock);
	QueryPerformanceCounter(&t1);
	return t1.QuadPart - t0.QuadPart;
}

// (render thread) the pipeline described by pd goes to the workers; 0 when it could not be queued (made here then)
static int pso_queue(nd *d, const uint32_t *key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *pd, uint64_t vs, uint64_t ps, uint64_t decl)
{
	pso_job *j = calloc(1, sizeof(*j));
	if (!j)
		return 0;
	memcpy(j->key, key, sizeof(j->key));
	j->pd = *pd;
	if (pd->InputLayout.NumElements)
		memcpy(j->ed, pd->InputLayout.pInputElementDescs, pd->InputLayout.NumElements * sizeof(j->ed[0]));
	j->pd.InputLayout.pInputElementDescs = j->ed;
	const D3D12_SHADER_BYTECODE *bc[2] = {&pd->VS, &pd->PS};
	D3D12_SHADER_BYTECODE *to[2] = {&j->pd.VS, &j->pd.PS};
	for (int k = 0; k < 2; k++) {
		if (!bc[k]->pShaderBytecode || !bc[k]->BytecodeLength)
			continue;
		if (!(j->code[k] = malloc(bc[k]->BytecodeLength))) {
			free(j->code[0]);
			free(j);
			return 0;
		}
		memcpy(j->code[k], bc[k]->pShaderBytecode, bc[k]->BytecodeLength);
		to[k]->pShaderBytecode = j->code[k];
	}
	j->d3d = d->d3d;
	j->vs = vs;
	j->ps = ps;
	j->decl = decl;
	kc_put(&d->pso, key, PSO_PENDING);
	EnterCriticalSection(&PJ.lock);
	if (PJ.warm_queued > 0) { // (a frame waits for this one: ahead of the recipes still queued)
		j->next = PJ.todo;
		PJ.todo = j;
		if (!PJ.todo_tail)
			PJ.todo_tail = j;
	} else {
		if (PJ.todo_tail)
			PJ.todo_tail->next = j;
		else
			PJ.todo = j;
		PJ.todo_tail = j;
	}
	PJ.queued++;
	LeaveCriticalSection(&PJ.lock);
	WakeConditionVariable(&PJ.work);
	return 1;
}

// ---- pipeline recipes ----
// The driver links a pipeline state when it is first made, 10 to 46 ms each when it has not met its shaders (a level's first run on a PC, or after a driver update),
// and a level meets them one by one as the player looks around (QA 2026-12-03, the airport's split screen with both players turning, the mod's shader cache full and
// the driver's off: 19 to 29 frames over 25 ms in a minute, every one a new pipeline). A recipe is what a pipeline was made of, in a form that is the same in every
// run: the two shaders' disk cache keys, the vertex layout and the state. Each new pipeline's recipe goes to mw2coop\shadercache\pipelines.bin; before a level's
// first picture (after the shader warm-up: natcache.h nc_before_scene) the workers make the recipes whose shaders this run has met, one of them at least in the
// load that has just ended, and the pipelines are kept: the draw that asks for one takes it (get_pso), with no creation in play at all. (Made and released at
// once, the first try, they helped only where the driver keeps its own cache on disk: with that off it linked each one again, 10 ms.) What no draw took is
// released before the next level's are made.
typedef struct {
	uint64_t vs_key, ps_key;
	uint32_t nel, sample_mask, topology, nrt, samples;
	struct {
		uint8_t usage, index, slot, pad;
		uint32_t format, offset;
	} el[32];
	D3D12_BLEND_DESC blend;
	D3D12_RASTERIZER_DESC raster;
	D3D12_DEPTH_STENCIL_DESC depth;
	uint32_t rtv[8], dsv;
} pso_recipe;
#define RECIPE_MAGIC 0x3152504eu // "NPR1"
#define RECIPE_MAX 24000
static struct {
	pso_recipe *r;
	ID3D12PipelineState **obj; // made before the first picture and not asked for yet
	unsigned *mark; // the generation (nat12_cache_gen) a draw last asked for it in: its pipeline is in the cache then
	uint64_t *hash;
	unsigned n;
	int loaded;
} RC;
static uint64_t recipe_hash(const pso_recipe *r)
{
	uint64_t h = 0xcbf29ce484222325ull;
	const uint8_t *p = (const uint8_t *)r;
	for (size_t i = 0; i < sizeof(*r); i++)
		h = (h ^ p[i]) * 0x100000001b3ull;
	return h ? h : 1;
}
static void recipes_load(void)
{
	if (RC.loaded)
		return;
	RC.loaded = 1;
	RC.r = calloc(RECIPE_MAX, sizeof(*RC.r));
	RC.obj = calloc(RECIPE_MAX, sizeof(*RC.obj));
	RC.hash = calloc(RECIPE_MAX, sizeof(*RC.hash));
	RC.mark = calloc(RECIPE_MAX, sizeof(*RC.mark));
	if (!RC.r || !RC.obj || !RC.hash || !RC.mark)
		return;
	FILE *f = fopen("mw2coop\\shadercache\\pipelines.bin", "rb");
	if (!f)
		return;
	uint32_t head[2] = {0, 0};
	if (fread(head, sizeof(head), 1, f) == 1 && head[0] == RECIPE_MAGIC && head[1] == sizeof(pso_recipe))
		while (RC.n < RECIPE_MAX && fread(&RC.r[RC.n], sizeof(pso_recipe), 1, f) == 1) {
			RC.hash[RC.n] = recipe_hash(&RC.r[RC.n]);
			RC.n++;
		}
	fclose(f);
}
static void recipe_made(unsigned recipe, ID3D12PipelineState *o) // (render thread, pso_drain)
{
	if (recipe < RC.n && RC.obj && !RC.obj[recipe])
		RC.obj[recipe] = o;
	else
		ID3D12PipelineState_Release(o);
}
// (render thread, get_pso) a pipeline that is new in this run: its recipe is kept, and when it was made before the first picture that pipeline is the answer
static ID3D12PipelineState *recipe_note(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *pd, nat_shader *vs, nat_shader *ps)
{
	recipes_load();
	if (!RC.r || !RC.obj || !RC.hash || !RC.mark || !vs || !nat12_shader_cache_key(vs) || (ps && !nat12_shader_cache_key(ps)) || pd->InputLayout.NumElements > 32)
		return NULL;
	pso_recipe r;
	memset(&r, 0, sizeof(r));
	r.vs_key = nat12_shader_cache_key(vs);
	r.ps_key = ps ? nat12_shader_cache_key(ps) : 0;
	r.nel = pd->InputLayout.NumElements;
	for (unsigned i = 0; i < r.nel; i++) {
		const D3D12_INPUT_ELEMENT_DESC *e = &pd->InputLayout.pInputElementDescs[i];
		unsigned u = 0;
		while (u < 14 && SEMANTICS[u] != e->SemanticName)
			u++;
		if (u == 14)
			return NULL;
		r.el[i].usage = (uint8_t)u;
		r.el[i].index = (uint8_t)e->SemanticIndex;
		r.el[i].slot = (uint8_t)e->InputSlot;
		r.el[i].format = (uint32_t)e->Format;
		r.el[i].offset = e->AlignedByteOffset;
	}
	r.blend = pd->BlendState;
	r.sample_mask = pd->SampleMask;
	r.raster = pd->RasterizerState;
	r.depth = pd->DepthStencilState;
	r.topology = (uint32_t)pd->PrimitiveTopologyType;
	r.nrt = pd->NumRenderTargets;
	for (int i = 0; i < 8; i++)
		r.rtv[i] = (uint32_t)pd->RTVFormats[i];
	r.dsv = (uint32_t)pd->DSVFormat;
	r.samples = pd->SampleDesc.Count;
	const uint64_t h = recipe_hash(&r);
	for (unsigned i = 0; i < RC.n; i++)
		if (RC.hash[i] == h) {
			ID3D12PipelineState *o = RC.obj[i];
			RC.obj[i] = NULL;
			RC.mark[i] = nat12_cache_gen(0);
			return o;
		}
	if (RC.n >= RECIPE_MAX)
		return NULL;
	RC.r[RC.n] = r;
	RC.hash[RC.n] = h;
	RC.mark[RC.n] = nat12_cache_gen(0);
	RC.n++;
	FILE *f = fopen("mw2coop\\shadercache\\pipelines.bin", "ab");
	if (f) {
		fseek(f, 0, SEEK_END);
		if (_ftelli64(f) == 0) {
			const uint32_t head[2] = {RECIPE_MAGIC, (uint32_t)sizeof(pso_recipe)};
			fwrite(head, sizeof(head), 1, f);
		}
		fwrite(&r, sizeof(r), 1, f);
		fclose(f);
	}
	return NULL;
}
// wait 1: before a level's first picture (render thread, natcache.h nc_before_scene); 0: while the level's load waits (render thread, nc_frame_tick): queued only,
// the load waits for nd_pipelines_warm_left and the frames of the loading screen take the finished ones in (pso_drain)
static void pipelines_prewarm(int wait)
{
	nd *d = g_nd;
	if (!d || getenv("MW2COOP_NORECIPES") || !pso_workers())
		return;
	recipes_load();
	if (!RC.r || !RC.obj || !RC.mark)
		return;
	LARGE_INTEGER t0, t1, f;
	QueryPerformanceCounter(&t0);
	const unsigned gen = nat12_cache_gen(0);
	unsigned queued = 0, dropped = 0;
	for (unsigned i = 0; i < RC.n; i++) {
		const pso_recipe *r = &RC.r[i];
		const unsigned a = nat12_cache_key_seen(r->vs_key), b = r->ps_key ? nat12_cache_key_seen(r->ps_key) : gen;
		const int fresh = a && b && (a == gen || (r->ps_key && b == gen)); // (one of its shaders came with the load that has just ended)
		if (RC.obj[i]) { // made before an earlier picture and never asked for
			if (fresh || gen - RC.mark[i] < 2)
				continue; // (still good: the same shaders, or made for the level before this one: kept one level more)
			nat12_release_later(d->dev, RC.obj[i]);
			RC.obj[i] = NULL;
			dropped++;
			continue;
		}
		// (not fresh but never made in this run: its shaders stay loaded from level to level, and a pipeline made of them stays in the cache, so it is made here
		// once in a run. RC.mark == gen: a draw of this generation made it already, a menu's or the loading screen's pipeline.)
		if ((!fresh && !(a && b && !RC.mark[i])) || RC.mark[i] == gen)
			continue;
		RC.mark[i] = gen;
		pso_job *j = calloc(1, sizeof(*j));
		if (!j)
			break;
		size_t vsz = 0, psz = 0;
		j->code[0] = nat12_cache_blob(r->vs_key, &vsz);
		j->code[1] = r->ps_key ? nat12_cache_blob(r->ps_key, &psz) : NULL;
		if (!j->code[0] || (r->ps_key && !j->code[1]) || r->nel > 32) {
			free(j->code[0]);
			free(j->code[1]);
			free(j);
			continue;
		}
		j->warm = 1;
		j->recipe = i;
		j->d3d = d->d3d;
		j->pd.pRootSignature = d->root;
		j->pd.VS.pShaderBytecode = j->code[0];
		j->pd.VS.BytecodeLength = vsz;
		if (j->code[1]) {
			j->pd.PS.pShaderBytecode = j->code[1];
			j->pd.PS.BytecodeLength = psz;
		}
		for (unsigned k = 0; k < r->nel; k++) {
			j->ed[k].SemanticName = SEMANTICS[r->el[k].usage < 14 ? r->el[k].usage : 0];
			j->ed[k].SemanticIndex = r->el[k].index;
			j->ed[k].Format = (DXGI_FORMAT)r->el[k].format;
			j->ed[k].InputSlot = r->el[k].slot;
			j->ed[k].AlignedByteOffset = r->el[k].offset;
			j->ed[k].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
		}
		j->pd.InputLayout.pInputElementDescs = j->ed;
		j->pd.InputLayout.NumElements = r->nel;
		j->pd.BlendState = r->blend;
		j->pd.SampleMask = r->sample_mask;
		j->pd.RasterizerState = r->raster;
		j->pd.DepthStencilState = r->depth;
		j->pd.PrimitiveTopologyType = (D3D12_PRIMITIVE_TOPOLOGY_TYPE)r->topology;
		j->pd.NumRenderTargets = r->nrt;
		for (int k = 0; k < 8; k++)
			j->pd.RTVFormats[k] = (DXGI_FORMAT)r->rtv[k];
		j->pd.DSVFormat = (DXGI_FORMAT)r->dsv;
		j->pd.SampleDesc.Count = r->samples ? r->samples : 1;
		EnterCriticalSection(&PJ.lock);
		if (PJ.todo_tail)
			PJ.todo_tail->next = j;
		else
			PJ.todo = j;
		PJ.todo_tail = j;
		PJ.queued++;
		PJ.warm_queued++;
		LeaveCriticalSection(&PJ.lock);
		WakeConditionVariable(&PJ.work);
		queued++;
	}
	nat12_cache_gen(1); // (the shaders met from now on belong to the next load)
	if (!queued)
		return;
	if (!wait) {
		if (nat_log_hook)
			nat_log_hook("natdraw12: %u pipeline states of earlier runs queued while the level's load waits (%u recipes known, %u of the load before dropped)", queued, RC.n, dropped);
		return;
	}
	const DWORD limit = nat12_hold_limit_ms() < 60000 ? nat12_hold_limit_ms() : 60000; // (what the workers have not made by then comes in when it is done: pso_drain)
	const ULONGLONG end = GetTickCount64() + limit;
	EnterCriticalSection(&PJ.lock);
	while (PJ.queued > 0) {
		const ULONGLONG now = GetTickCount64();
		if (now >= end || !SleepConditionVariableCS(&PJ.done, &PJ.lock, (DWORD)(end - now)))
			break;
	}
	LeaveCriticalSection(&PJ.lock);
	pso_drain(d);
	QueryPerformanceCounter(&t1);
	QueryPerformanceFrequency(&f);
	if (nat_log_hook)
		nat_log_hook("natdraw12: %u pipeline states of earlier runs made before the level's first picture, %.2f s (%u recipes known, %u of the load before dropped)", queued,
			     (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart, RC.n, dropped);
}
void nd_pipelines_prewarm(void) { pipelines_prewarm(1); }
void nd_pipelines_prewarm_queue(void) { pipelines_prewarm(0); }
long nd_pipelines_warm_left(void) { return PJ.threads ? (long)PJ.warm_queued : 0; } // (any thread: a count only)

// (nat_present, render thread) 1 when the frame left out draws whose pipelines the workers were making: they are waited for (so the next frame has them) and the frame is not shown
int nd_pipelines_hold(void)
{
	nd *d = g_nd;
	if (!d)
		return 0;
	d->pso_new_in_frame = d->shader_new_in_frame = 0;
	d->pso_ticks_in_frame = 0;
	d->frame_no++;
	if (!d->pso_left_out && !d->shader_left_out)
		return 0;
	const long long waited = nat_shader_wait_queued() + pso_wait_all();
	const unsigned made = d->pso_queued_in_frame;
	pso_drain(d);
	nat12_qa_hitch_wait(made, waited);
	natfsr3_frames_held++;
	d->pso_left_out = d->shader_left_out = 0;
	d->pso_queued_in_frame = 0;
	return 1;
}

// the pipeline state for the shaders, the vertex declaration, the pass state and the target formats
static ID3D12PipelineState *get_pso(nd *d, nat_shader *vs, nat_shader *ps, const nd_decl *decl, const state11_t *s, float bias, float slope, DXGI_FORMAT rtvf, DXGI_FORMAT dsvf, unsigned samples)
{
	if (InterlockedCompareExchange(&dead_count, 0, 0) >= 64)
		sweep_dead(d);
	uint32_t key[KW] = {0};
	uint64_t a = nat12_shader_id(vs), b = nat12_shader_id(ps), c = decl ? decl->id : 0;
	memcpy(key + 0, &a, 8);
	memcpy(key + 2, &b, 8);
	memcpy(key + 4, &c, 8);
	key[6] = (uint32_t)s->src | (uint32_t)s->dst << 8 | (uint32_t)s->op << 16 | (uint32_t)(s->blend_enable != 0) << 24;
	key[7] = (uint32_t)s->src_a | (uint32_t)s->dst_a << 8 | (uint32_t)s->op_a << 16 | (uint32_t)s->write_mask << 24;
	key[8] = (uint32_t)(s->z_enable != 0) | (uint32_t)(s->z_write != 0) << 1 | (uint32_t)s->z_func << 2 | (uint32_t)(s->stencil_enable != 0) << 8 | (uint32_t)(s->stencil_two_sided != 0) << 9;
	key[9] = (uint32_t)(s->front.func | s->front.pass << 4 | s->front.fail << 8 | s->front.zfail << 12);
	key[10] = (uint32_t)(s->back.func | s->back.pass << 4 | s->back.fail << 8 | s->back.zfail << 12);
	key[11] = d->stencil_rmask | d->stencil_wmask << 8;
	key[12] = (uint32_t)s->cull | (uint32_t)s->fill << 4 | (uint32_t)(s->a2c != 0) << 8;
	memcpy(&key[13], &bias, 4);
	memcpy(&key[14], &slope, 4);
	key[15] = (uint32_t)rtvf;
	key[16] = (uint32_t)dsvf;
	key[17] = samples;
	int found;
	pso_drain(d);
	if (d->pl_pso && !memcmp(key, d->pl_key, sizeof(key)))
		return d->pl_pso;
	ID3D12PipelineState *o = kc_get(&d->pso, key, &found);
	if (found && o != PSO_PENDING && o != (ID3D12PipelineState *)1) {
		memcpy(d->pl_key, key, sizeof(key));
		d->pl_pso = o;
	}
	if (found) {
		if (o == PSO_PENDING) { // (a worker is making it: this draw is left out, and the frame is not shown)
			d->pso_left_out++;
			return NULL;
		}
		return o == (ID3D12PipelineState *)1 ? NULL : o;
	}
	D3D12_INPUT_ELEMENT_DESC ed[32];
	int n = 0;
	for (int i = 0; decl && i < decl->n; i++) {
		const DXGI_FORMAT f = decl_format(decl->el[i].type);
		if (f == DXGI_FORMAT_UNKNOWN || decl->el[i].usage >= 14)
			continue;
		ed[n].SemanticName = SEMANTICS[decl->el[i].usage];
		ed[n].SemanticIndex = decl->el[i].index;
		ed[n].Format = f;
		ed[n].InputSlot = decl->el[i].stream;
		ed[n].AlignedByteOffset = decl->el[i].offset;
		ed[n].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
		ed[n].InstanceDataStepRate = 0;
		n++;
	}
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {0};
	pd.pRootSignature = d->root;
	size_t vsz = 0, psz = 0;
	pd.VS.pShaderBytecode = nat12_shader_blob(vs, &vsz);
	pd.VS.BytecodeLength = vsz;
	if (ps) {
		pd.PS.pShaderBytecode = nat12_shader_blob(ps, &psz);
		pd.PS.BytecodeLength = psz;
	}
	pd.BlendState.AlphaToCoverageEnable = s->a2c != 0;
	D3D12_RENDER_TARGET_BLEND_DESC *rb = &pd.BlendState.RenderTarget[0];
	rb->BlendEnable = s->blend_enable != 0;
	rb->SrcBlend = (D3D12_BLEND)s->src;
	rb->DestBlend = (D3D12_BLEND)s->dst;
	rb->BlendOp = (D3D12_BLEND_OP)s->op;
	rb->SrcBlendAlpha = alpha_factor(s->src_a);
	rb->DestBlendAlpha = alpha_factor(s->dst_a);
	rb->BlendOpAlpha = (D3D12_BLEND_OP)s->op_a;
	rb->LogicOp = D3D12_LOGIC_OP_NOOP;
	rb->RenderTargetWriteMask = (UINT8)s->write_mask;
	if (!s->blend_enable) {
		rb->SrcBlend = D3D12_BLEND_ONE;
		rb->DestBlend = D3D12_BLEND_ZERO;
		rb->BlendOp = D3D12_BLEND_OP_ADD;
		rb->SrcBlendAlpha = D3D12_BLEND_ONE;
		rb->DestBlendAlpha = D3D12_BLEND_ZERO;
		rb->BlendOpAlpha = D3D12_BLEND_OP_ADD;
	}
	pd.SampleMask = 0xffffffffu;
	pd.RasterizerState.FillMode = s->fill == 2 ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
	pd.RasterizerState.CullMode = s->cull == 1 ? D3D12_CULL_MODE_NONE : s->cull == 2 ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK;
	pd.RasterizerState.DepthBias = (INT)(bias * 16777215.0f);
	pd.RasterizerState.SlopeScaledDepthBias = slope;
	pd.RasterizerState.DepthClipEnable = TRUE;
	pd.DepthStencilState.DepthEnable = s->z_enable != 0;
	pd.DepthStencilState.DepthWriteMask = s->z_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
	pd.DepthStencilState.DepthFunc = (D3D12_COMPARISON_FUNC)(s->z_func >= 1 && s->z_func <= 8 ? s->z_func : 8);
	pd.DepthStencilState.StencilEnable = s->stencil_enable != 0;
	pd.DepthStencilState.StencilReadMask = (UINT8)d->stencil_rmask;
	pd.DepthStencilState.StencilWriteMask = (UINT8)d->stencil_wmask;
	stencil_face(&pd.DepthStencilState.FrontFace, &s->front);
	stencil_face(&pd.DepthStencilState.BackFace, s->stencil_two_sided ? &s->back : &s->front);
	pd.InputLayout.pInputElementDescs = ed;
	pd.InputLayout.NumElements = (UINT)n;
	pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pd.NumRenderTargets = rtvf != DXGI_FORMAT_UNKNOWN ? 1 : 0;
	pd.RTVFormats[0] = rtvf;
	pd.DSVFormat = dsvf;
	pd.SampleDesc.Count = samples ? samples : 1;
	{
		unsigned k = 0;
		while (k < d->ndecls && d->decls_seen[k] != decl)
			k++;
		if (k == d->ndecls && d->ndecls < 64)
			d->decls_seen[d->ndecls++] = decl;
		d->n_layouts = d->ndecls;
	}
	// The frame's first new pipeline is made here, and so are the next ones while the frame has spent little on them: a pipeline whose shaders the driver has in its
	// cache (any run after a level's first on this PC) takes it 0.1 ms, and sending those to the workers held a frame for each of them. Once the frame's pipelines
	// have taken 2 ms (the driver compiles: a first run), the others go to the workers and the frame is held, as before.
	static long long budget;
	if (!budget) {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		budget = f.QuadPart / 500;
	}
	{
		ID3D12PipelineState *made = recipe_note(&pd, vs, ps); // (made before the level's first picture: nd_pipelines_prewarm)
		if (made) {
			kc_put(&d->pso, key, made);
			d->n_states++;
			return made;
		}
	}
	if (d->pso_new_in_frame++ > 0 && d->pso_ticks_in_frame > budget && pso_workers() && pso_queue(d, key, &pd, a, b, c)) {
		d->pso_queued_in_frame++;
		d->pso_left_out++;
		return NULL;
	}
	LARGE_INTEGER qa_t0, qa_t1;
	QueryPerformanceCounter(&qa_t0);
	if (FAILED(ID3D12Device_CreateGraphicsPipelineState(d->d3d, &pd, &IID_ID3D12PipelineState, (void **)&o))) {
		snprintf(d->err, sizeof(d->err), "pipeline state (%d elements)", n);
		kc_put(&d->pso, key, (void *)1);
		return NULL;
	}
	QueryPerformanceCounter(&qa_t1);
	d->pso_ticks_in_frame += qa_t1.QuadPart - qa_t0.QuadPart;
	if (nat12_qa_hitch_on()) {
		nat12_qa_hitch_add(0, qa_t1.QuadPart - qa_t0.QuadPart);
		qa_pso_note(a, b, c, qa_t1.QuadPart - qa_t0.QuadPart);
	}
	kc_put(&d->pso, key, o);
	d->n_states++;
	return o;
}

static int sampler_cpu(nd *d, uint32_t word, int compare, D3D12_CPU_DESCRIPTOR_HANDLE *out);
// the same for texture slot i, reused while the slot's sampler word stays (the samplers are never released: a descriptor got once stays good)
static int sampler_cpu_slot(nd *d, int i, uint32_t word, int compare, D3D12_CPU_DESCRIPTOR_HANDLE *out)
{
	const float bias = (nd_lod_bias != 0.0f && !(nd_hud_scale[0] > 0) && !compare) ? nd_lod_bias : 0.0f; // (as sampler_cpu's)
	if (d->sl_ok[i] && d->sl_word[i] == word && d->sl_cmp[i] == (unsigned char)compare && d->sl_bias[i] == bias) {
		out->ptr = d->sl_h[i];
		return 1;
	}
	if (!sampler_cpu(d, word, compare, out))
		return 0;
	d->sl_ok[i] = 1;
	d->sl_word[i] = word;
	d->sl_cmp[i] = (unsigned char)compare;
	d->sl_bias[i] = bias;
	d->sl_h[i] = out->ptr;
	return 1;
}

// the CPU sampler descriptor of a sampler word (cached)
static int sampler_cpu(nd *d, uint32_t word, int compare, D3D12_CPU_DESCRIPTOR_HANDLE *out)
{
	uint32_t key[KW] = {0};
	key[0] = word & ~0x4000000u; // the sRGB bit belongs to the view, not the sampler
	key[1] = (uint32_t)compare;
	const float bias = (nd_lod_bias != 0.0f && !(nd_hud_scale[0] > 0) && !compare) ? nd_lod_bias : 0.0f; // the world pass only: the textures are sampled for the output size, as upscalers ask
	memcpy(&key[2], &bias, sizeof(bias));
	int found;
	void *o = kc_get(&d->sampler, key, &found);
	if (found) {
		out->ptr = (SIZE_T)o;
		return o != NULL;
	}
	state11_sampler_t sd;
	state11_sampler_decode(word, &sd);
	D3D12_SAMPLER_DESC desc = {0};
	if (sd.min == 3 || sd.mag == 3 || sd.mip == 3)
		desc.Filter = D3D12_FILTER_ANISOTROPIC;
	else
		desc.Filter = (D3D12_FILTER)((sd.min == 2 ? 0x10 : 0) | (sd.mag == 2 ? 4 : 0) | (sd.mip == 2 ? 1 : 0));
	desc.AddressU = (D3D12_TEXTURE_ADDRESS_MODE)(sd.addr_u >= 1 && sd.addr_u <= 5 ? sd.addr_u : 1);
	desc.AddressV = (D3D12_TEXTURE_ADDRESS_MODE)(sd.addr_v >= 1 && sd.addr_v <= 5 ? sd.addr_v : 1);
	desc.AddressW = (D3D12_TEXTURE_ADDRESS_MODE)(sd.addr_w >= 1 && sd.addr_w <= 5 ? sd.addr_w : 1);
	desc.MaxAnisotropy = sd.aniso >= 2 ? (UINT)(sd.aniso > 16 ? 16 : sd.aniso) : 1;
	desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
	if (nd_aniso_override >= 2 && !compare && sd.min >= 2 && sd.mag >= 2 && sd.mip >= 1) { // forced anisotropic filtering ([display] aniso): textures the game filters with mipmaps and linear / anisotropic min and mag
		desc.Filter = D3D12_FILTER_ANISOTROPIC;
		if ((UINT)nd_aniso_override > desc.MaxAnisotropy)
			desc.MaxAnisotropy = (UINT)nd_aniso_override;
	}
	if (compare) {
		desc.Filter = (D3D12_FILTER)(0x80 | (sd.min == 2 || sd.mag == 2 ? 0x15 : 0));
		desc.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
		desc.AddressU = desc.AddressV = desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		desc.MaxAnisotropy = 1;
	}
	desc.MaxLOD = sd.mip == 0 ? 0 : D3D12_FLOAT32_MAX;
	if (sd.mip >= 1)
		desc.MipLODBias = bias;
	D3D12_CPU_DESCRIPTOR_HANDLE h;
	if (!nat12_sampler_create(d->dev, &desc, &h)) {
		kc_put(&d->sampler, key, NULL);
		return 0;
	}
	kc_put(&d->sampler, key, (void *)h.ptr);
	d->n_states++;
	*out = h;
	return 1;
}

static void default_sampler(nd *d)
{
	if (d->smp_default_ok)
		return;
	D3D12_SAMPLER_DESC desc = {0};
	desc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
	desc.AddressU = desc.AddressV = desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	desc.MaxAnisotropy = 1;
	desc.MaxLOD = D3D12_FLOAT32_MAX;
	d->smp_default_ok = nat12_sampler_create(d->dev, &desc, &d->smp_default);
}

// constants from the frame's ring (a full ring: finish the frame's commands, then everything must be bound again)
static void *alloc_const(nd *d, unsigned size, D3D12_GPU_VIRTUAL_ADDRESS *va)
{
	void *p = nat12_upload_alloc(d->dev, size, va);
	if (p)
		return p;
	nat12_flush(d->dev);
	check_list(d);
	return nat12_upload_alloc(d->dev, size, va);
}

static void mv_record(nd *d, const ng_state *g, nd_shader *vsg, const nd_decl *decl, const D3D12_VERTEX_BUFFER_VIEW vbv[4], const D3D12_INDEX_BUFFER_VIEW *ibv, int base_vertex,
		      unsigned start_index, unsigned prim_count, const D3D12_VIEWPORT *vp, const state11_t *st);
unsigned nd_next_min_index, nd_next_num_vertices; // (natdraw11.h: natboot.c sets them around a draw)
int nd_mv_on; // natfsr3.c: the moving objects' motion vectors are wanted (the draws of the views are recorded)
static int nd_draw_indexed_impl(nd *d, ng_state *g, int base_vertex, unsigned start_index, unsigned prim_count)
{
	d->err[0] = 0;
	nat12_kick_if_wanted(d->dev); // (the main thread waits for an event in the commands so far)
	nd_shader *vsg = g->vs ? d->ops.shader(g->vs) : NULL, *psg = g->ps ? d->ops.shader(g->ps) : NULL;
	nd_decl *decl = g->decl ? d->ops.decl(g->decl) : NULL;
	if (!vsg || !decl || !g->words_valid) {
		snprintf(d->err, sizeof(d->err), "%s", !vsg ? "no vertex shader" : !decl ? "no vertex declaration" : "no state words");
		d->n_refused++;
		return 0;
	}
	unsigned shadow_mask = 0;
	for (int i = 0; i < 16; i++) {
		nat_image *im = g->tex[i] ? d->ops.image(g->tex[i]) : NULL;
		if (im && im != d->rt && im != d->ds && nat_image_is_depth(im))
			shadow_mask |= 1u << i;
	}
	nat_shader *vs = variant(d, vsg, decl, 0), *ps = psg ? variant(d, psg, NULL, shadow_mask) : NULL;
	if (!vs || (psg && !ps)) {
		d->n_refused++;
		return 0;
	}
	if (!d->ib || !d->vb[0]) {
		snprintf(d->err, sizeof(d->err), "%s", !d->ib ? "no index buffer" : "no vertex stream");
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
	nat_image *rt = rt_image(d), *ds = ds_image(d);
	if ((!rt || !nat12_image_has_rtv(rt)) && (!ds || !nat12_image_has_dsv(ds))) {
		snprintf(d->err, sizeof(d->err), "no render target");
		d->n_refused++;
		return 0;
	}
	check_list(d);
	nat12_note_commands(d->dev);
	float bias = 0, slope = 0;
	if (st.polygon_offset && d->ops.poly_offset)
		d->ops.poly_offset(st.polygon_offset, &bias, &slope);
	const DXGI_FORMAT rtvf = rt && nat12_image_has_rtv(rt) ? nat12_image_rtv_format(rt, st.srgb_write) : DXGI_FORMAT_UNKNOWN;
	const DXGI_FORMAT dsvf = ds && nat12_image_has_dsv(ds) ? nat12_image_dsv_format(ds) : DXGI_FORMAT_UNKNOWN;
	unsigned rw, rh, samples = 1;
	if (rt)
		nat_image_size(rt, &rw, &rh, &samples);
	else
		samples = 1;
	ID3D12PipelineState *pso = get_pso(d, vs, ps, decl, &st, bias, slope, rtvf, dsvf, samples);
	if (!pso) {
		d->n_refused++;
		return 0;
	}
	// targets first: an image that is both a target and a source of the draw is not bound as a source (the game unbinds it too)
	set_targets(d, rt, ds, st.srgb_write);
	// images and samplers
	D3D12_CPU_DESCRIPTOR_HANDLE src_h[16], smp_h[16];
	UINT64 key[16];
	default_sampler(d);
	for (int i = 0; i < 16; i++) {
		nat_image *im = g->tex[i] ? d->ops.image(g->tex[i]) : NULL;
		if (im && im != rt && im != ds && nat12_image_has_srv(im)) {
			nat12_image_transition(d->dev, im, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
			src_h[i] = nat12_image_srv(im, (g->sampler_word[i] >> 26) & 1);
			if (!sampler_cpu_slot(d, i, g->sampler_word[i], (shadow_mask >> i) & 1, &smp_h[i]))
				smp_h[i] = d->smp_default;
		} else {
			src_h[i] = nat12_null_srv(d->dev);
			smp_h[i] = d->smp_default;
		}
		key[i] = src_h[i].ptr;
	}
	D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu = d->srv_table_last;
	if (!d->srv_table_valid || memcmp(key, d->srv_last, sizeof(key))) {
		D3D12_CPU_DESCRIPTOR_HANDLE cpu;
		if (!nat12_srv_alloc(d->dev, 16, &cpu, &srv_gpu)) {
			nat12_flush(d->dev);
			check_list(d);
			set_targets(d, rt, ds, st.srgb_write);
			nat12_srv_alloc(d->dev, 16, &cpu, &srv_gpu);
		}
		const UINT inc = ID3D12Device_GetDescriptorHandleIncrementSize(d->d3d, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		for (int i = 0; i < 16; i++) {
			D3D12_CPU_DESCRIPTOR_HANDLE one = {cpu.ptr + (SIZE_T)i * inc};
			ID3D12Device_CopyDescriptorsSimple(d->d3d, 1, one, src_h[i], D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
		}
		memcpy(d->srv_last, key, sizeof(key));
		d->srv_table_last = srv_gpu;
		d->srv_table_valid = 1;
		ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, RS_SRV, srv_gpu);
	}
	{
		D3D12_GPU_DESCRIPTOR_HANDLE smp_gpu;
		int same = d->st_ok && d->st_gen == nat12_sampler_generation(d->dev);
		for (int i = 0; same && i < 16; i++)
			same = smp_h[i].ptr == d->st_key[i];
		if (same)
			smp_gpu.ptr = d->st_gpu;
		else if (!nat12_sampler_table(d->dev, smp_h, &smp_gpu)) { // the table cache is full: the next sampler heap, draw again
			nat12_sampler_full(d->dev);
			d->st_ok = 0;
			return nd_draw_indexed(d, g, base_vertex, start_index, prim_count);
		} else {
			for (int i = 0; i < 16; i++)
				d->st_key[i] = smp_h[i].ptr;
			d->st_gpu = smp_gpu.ptr;
			d->st_gen = nat12_sampler_generation(d->dev);
			d->st_ok = 1;
		}
		if (smp_gpu.ptr != d->smp_last_key) {
			ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, RS_SMP, smp_gpu);
			d->smp_last_key = smp_gpu.ptr;
		}
	}
	// constants (a full constants segment flushes the list: what this draw bound so far is then in the old list, see the restart below)
	const unsigned list_gen_before = nat12_list_generation(d->dev);
	int vs_dirty = 0, ps_dirty = 0;
	for (int i = 0; i < 8; i++) {
		vs_dirty |= g->vs_dirty[i] != 0;
		ps_dirty |= g->ps_dirty[i] != 0;
	}
	const unsigned vs_need = nat12_shader_nconst(vs) * 16, ps_need = ps ? nat12_shader_nconst(ps) * 16 : 16;
	// FSR 3 / DLSS: the hook remembers the world matrix of this draw and jitters c0..c3, the only registers it changes, in a copy of those four (until 2026-12-02 all 256
	// registers were copied for every draw, and every jittered draw uploaded its constants again even when neither they nor the jitter had changed)
	float vsj[4][4];
	int vs_mod = 0;
	if (ng_cam_wanted) // SSAO: the frame's world camera
		ng_cam_note(g->vs_c);
	LARGE_INTEGER qa0;
	const int qa = ng_draw_hook && nat12_qa_cpu_on();
	if (qa)
		QueryPerformanceCounter(&qa0);
	if (ng_draw_hook) {
		memcpy(vsj, g->vs_c, sizeof(vsj));
		vs_mod = ng_draw_hook(g->vs_c, vsj);
	}
	const int same_mod = vs_mod && d->vs_was_mod && !memcmp(vsj, d->vs_mod_last, sizeof(vsj)); // (the last upload has these jittered rows)
	if (vs_dirty || !d->cb_vs_va || vs_need > d->cb_vs_n || (vs_mod && !same_mod) || (!vs_mod && d->vs_was_mod)) {
		void *p = alloc_const(d, vs_need, &d->cb_vs_va);
		if (p) {
			memcpy(p, g->vs_c, vs_need < sizeof(g->vs_c) ? vs_need : sizeof(g->vs_c));
			if (vs_mod)
				memcpy(p, vsj, vs_need < sizeof(vsj) ? vs_need : sizeof(vsj));
		}
		d->cb_vs_n = vs_need;
		memset(g->vs_dirty, 0, sizeof(g->vs_dirty));
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_VS_B0, d->cb_vs_va);
		d->n_uploads++;
	}
	if (vs_mod)
		memcpy(d->vs_mod_last, vsj, sizeof(vsj));
	d->vs_was_mod = vs_mod;
	if (qa) {
		LARGE_INTEGER qa1;
		QueryPerformanceCounter(&qa1);
		nat12_qa_cpu_add(2, qa1.QuadPart - qa0.QuadPart);
	}
	if (ps_dirty || !d->cb_ps_va || ps_need > d->cb_ps_n) {
		void *p = alloc_const(d, ps_need, &d->cb_ps_va);
		if (p)
			memcpy(p, g->ps_c, ps_need < sizeof(g->ps_c) ? ps_need : sizeof(g->ps_c));
		d->cb_ps_n = ps_need;
		memset(g->ps_dirty, 0, sizeof(g->ps_dirty));
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_PS_B3, d->cb_ps_va);
		d->n_uploads++;
	}
	if (!d->cb_ints_va) { // integer / boolean constants: nothing in the pass lists sets them
		void *p = alloc_const(d, 384, &d->cb_ints_va);
		if (p)
			memset(p, 0, 384);
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_VS_B1, d->cb_ints_va);
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_PS_B4, d->cb_ints_va);
	}
	const float at[4] = {(float)st.alpha_func, (float)st.alpha_ref, st.alpha_test_enable && !st.a2c ? 1.0f : 0.0f, 0};
	if (!d->cb_alpha_va || memcmp(at, d->alpha_last, sizeof(at))) {
		void *p = alloc_const(d, 16, &d->cb_alpha_va);
		if (p)
			memcpy(p, at, sizeof(at));
		memcpy(d->alpha_last, at, sizeof(at));
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_PS_B5, d->cb_alpha_va);
	}
	if (nat12_list_generation(d->dev) != list_gen_before) {
		// the constants segment was full and the list was flushed: the targets, tables and root parameters bound above are in the old list. The draw
		// starts again on the new one, whose segment has room (audit 2026-11-18, DX F2; the viewport as it is now: a movie's fit is already in it)
		return nd_draw_indexed_impl(d, g, base_vertex, start_index, prim_count);
	}
	// state
	if (pso != d->pso_cur) {
		ID3D12GraphicsCommandList_SetPipelineState(d->list, pso);
		d->pso_cur = pso;
	}
	// Direct3D 9 has its pixel centres on whole numbers, Direct3D 10+ at half: the game's 2D quads carry the usual -0.5 (the full-screen quad is -0.5 .. size - 0.5), which Direct3D 11 / 12 would not cover
	// in the last row and column (a line of the previous picture at the bottom and right edges). The viewport is moved half a pixel to give the Direct3D 9 coverage and texel alignment back.
	const float hx = nd_hud_scale[0] > 0 ? nd_hud_scale[0] : 1.0f, hy = nd_hud_scale[1] > 0 ? nd_hud_scale[1] : 1.0f;
	D3D12_VIEWPORT vp = {d->vp[0] * hx + 0.5f, d->vp[1] * hy + 0.5f, d->vp[2] * hx, d->vp[3] * hy, d->vp[4], d->vp[5]};
	const int bc = d->bc_valid != 0;
	if (!bc || memcmp(&vp, &d->bc_vp, sizeof(vp))) {
		ID3D12GraphicsCommandList_RSSetViewports(d->list, 1, &vp);
		d->bc_vp = vp;
	}
	unsigned tw, th, ts;
	nat_image *size_img = rt ? rt : ds;
	nat_image_size(size_img, &tw, &th, &ts);
	D3D12_RECT sc = {0, 0, (LONG)tw, (LONG)th};
	if (d->scissor_on) {
		const LONG l = (LONG)(d->scissor.left * hx + 0.5f), t = (LONG)(d->scissor.top * hy + 0.5f), r = (LONG)(d->scissor.right * hx + 0.5f), b = (LONG)(d->scissor.bottom * hy + 0.5f);
		sc.left = l < 0 ? 0 : l;
		sc.top = t < 0 ? 0 : t;
		sc.right = r > (LONG)tw ? (LONG)tw : r;
		sc.bottom = b > (LONG)th ? (LONG)th : b;
	}
	if (!bc || memcmp(&sc, &d->bc_sc, sizeof(sc))) {
		ID3D12GraphicsCommandList_RSSetScissorRects(d->list, 1, &sc);
		d->bc_sc = sc;
	}
	if (!bc || d->stencil_ref != d->bc_sref) {
		ID3D12GraphicsCommandList_OMSetStencilRef(d->list, d->stencil_ref);
		d->bc_sref = d->stencil_ref;
	}
	if (d->bc_valid != 1) // (the same for every draw: set once a list, and after a pass of its own)
		ID3D12GraphicsCommandList_IASetPrimitiveTopology(d->list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	D3D12_VERTEX_BUFFER_VIEW vbv[4];
	for (int i = 0; i < 4; i++) {
		memset(&vbv[i], 0, sizeof(vbv[i]));
		if (d->vb[i]) {
			const unsigned size = nat12_buffer_size(d->vb[i]);
			if (d->vb_off[i] < size) {
				vbv[i].BufferLocation = nat12_buffer_address(d->vb[i]) + d->vb_off[i];
				vbv[i].SizeInBytes = size - d->vb_off[i];
				vbv[i].StrideInBytes = d->vb_stride[i];
			}
			nat12_buffer_used(d->dev, d->vb[i]);
		}
	}
	if (!bc || memcmp(vbv, d->bc_vbv, sizeof(vbv))) {
		ID3D12GraphicsCommandList_IASetVertexBuffers(d->list, 0, 4, vbv);
		memcpy(d->bc_vbv, vbv, sizeof(vbv));
	}
	D3D12_INDEX_BUFFER_VIEW ibv = {nat12_buffer_address(d->ib), nat12_buffer_size(d->ib), d->ib32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT};
	if (!bc || memcmp(&ibv, &d->bc_ibv, sizeof(ibv))) {
		ID3D12GraphicsCommandList_IASetIndexBuffer(d->list, &ibv);
		d->bc_ibv = ibv;
	}
	nat12_buffer_used(d->dev, d->ib);
	if (bind_cache_on())
		d->bc_valid = 1;
	// (alpha tested ones too: near, the escalators' steps are, with their grooves cut out; the velocity pass covers the cut-outs as well, where what shows is mostly the same object)
	if (nd_mv_on && ng_draw_view >= 0 && vs_mod && !st.blend_enable && st.z_enable && ts <= 1 && rt == nat12_scene_image(d->dev) &&
	    ds == nat12_scene_depth_image(d->dev))
		mv_record(d, g, vsg, decl, vbv, &ibv, base_vertex, start_index, prim_count, &vp, &st);
	ID3D12GraphicsCommandList_DrawIndexedInstanced(d->list, prim_count * 3, 1, start_index, base_vertex, 0);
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
				const int r = nd_draw_indexed_impl(d, g, base_vertex, start_index, prim_count);
				memcpy(d->vp, save, sizeof(save));
				return r;
			}
		}
	}
	return nd_draw_indexed_impl(d, g, base_vertex, start_index, prim_count);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ StretchRect and the overlay
static const char *BLIT_VS = "cbuffer R : register(b0) { float4 src; float4 dst; }; float4 main(uint id : SV_VertexID, out float2 uv : TEXCOORD0) : SV_Position { float2 c = float2((id << 1) & 2, id & 2); uv = c; "
							 "return float4(c * float2(2, -2) + float2(-1, 1), 0, 1); }";
static const char *BLIT_PS = "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer R : register(b3) { float4 src; float4 dst; }; "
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

static const char *GRADE_PS = "Texture2D t : register(t0); SamplerState s : register(s0); cbuffer R : register(b3) { float4 src; float4 k0; float4 k1; float4 k2; }; "
							 "float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { float4 c4 = t.Sample(s, src.xy + uv * src.zw); float3 c = c4.rgb; "
							 "float3 o = lerp(c, c * c * (3.0 - 2.0 * c), k0.y); float l = dot(o, float3(0.2126, 0.7152, 0.0722)); o = lerp(l.xxx, o, k0.z); "
							 "o += k1.rgb * (1.0 - l) * (1.0 - l) + k2.rgb * l * l; float r = length(uv - 0.5) * 1.41421; o *= 1.0 - k0.w * smoothstep(0.40, 1.05, r); "
							 "return float4(saturate(o), c4.a); }";

static DXGI_FORMAT unorm_of(DXGI_FORMAT f)
{
	return f == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : f == DXGI_FORMAT_B8G8R8X8_TYPELESS ? DXGI_FORMAT_B8G8R8X8_UNORM : f;
}

static ID3D12PipelineState *blit_pso(nd *d, DXGI_FORMAT rtvf, unsigned samples, int alpha, int grade)
{
	uint32_t key[KW] = {0};
	key[0] = 0xb11700;
	key[1] = (uint32_t)rtvf;
	key[2] = samples;
	key[3] = (uint32_t)alpha;
	key[4] = (uint32_t)grade;
	int found;
	ID3D12PipelineState *o = kc_get(&d->pso, key, &found);
	if (found)
		return o == (ID3D12PipelineState *)1 ? NULL : o;
	if (!d->blit_vs) {
		d->blit_vs = nat_shader_from_hlsl(d->dev, BLIT_VS, 1, d->err, sizeof(d->err));
		d->blit_ps = nat_shader_from_hlsl(d->dev, BLIT_PS, 0, d->err, sizeof(d->err));
	}
	if (grade && !d->grade_ps)
		d->grade_ps = nat_shader_from_hlsl(d->dev, GRADE_PS, 0, d->err, sizeof(d->err));
	if (!d->blit_vs || !d->blit_ps || (grade && !d->grade_ps))
		return NULL;
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {0};
	pd.pRootSignature = d->root;
	size_t sz = 0;
	pd.VS.pShaderBytecode = nat12_shader_blob(d->blit_vs, &sz);
	pd.VS.BytecodeLength = sz;
	pd.PS.pShaderBytecode = nat12_shader_blob(grade ? d->grade_ps : d->blit_ps, &sz);
	pd.PS.BytecodeLength = sz;
	D3D12_RENDER_TARGET_BLEND_DESC *rb = &pd.BlendState.RenderTarget[0];
	rb->RenderTargetWriteMask = 15;
	rb->LogicOp = D3D12_LOGIC_OP_NOOP;
	rb->SrcBlend = alpha == 1 ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_ONE;
	rb->DestBlend = alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ZERO;
	rb->BlendOp = D3D12_BLEND_OP_ADD;
	rb->SrcBlendAlpha = D3D12_BLEND_ONE;
	rb->DestBlendAlpha = alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ZERO;
	rb->BlendOpAlpha = D3D12_BLEND_OP_ADD;
	rb->BlendEnable = alpha != 0;
	pd.SampleMask = 0xffffffffu;
	pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	pd.RasterizerState.DepthClipEnable = TRUE;
	pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pd.NumRenderTargets = 1;
	pd.RTVFormats[0] = rtvf;
	pd.SampleDesc.Count = samples ? samples : 1;
	if (FAILED(ID3D12Device_CreateGraphicsPipelineState(d->d3d, &pd, &IID_ID3D12PipelineState, (void **)&o))) {
		kc_put(&d->pso, key, (void *)1);
		return NULL;
	}
	kc_put(&d->pso, key, o);
	return o;
}

static void barrier_cur(nd *d, nat_image *i, D3D12_RESOURCE_STATES s) { nat12_image_transition(d->dev, i, s); }

int nd_stretch(nd *d, nat_image *src, const nd_rect *sr, nat_image *dst, const nd_rect *dr, int linear)
{
	check_list(d);
	nat12_note_commands(d->dev);
	nat_image *s_img = src ? src : nat12_scene_image(d->dev), *d_img = dst ? dst : nat12_scene_image(d->dev);
	unsigned sw, sh, ss, dw, dh, ds;
	nat_image_size(s_img, &sw, &sh, &ss);
	nat_image_size(d_img, &dw, &dh, &ds);
	const DXGI_FORMAT sfmt = nat12_image_resource_format(s_img), dfmt = nat12_image_resource_format(d_img);
	const nd_rect fs = {0, 0, (int)sw, (int)sh}, fd = {0, 0, (int)dw, (int)dh};
	if (!sr)
		sr = &fs;
	if (!dr)
		dr = &fd;
	const int same_rect = sr->right - sr->left == dr->right - dr->left && sr->bottom - sr->top == dr->bottom - dr->top;
	const int whole = sr->left == 0 && sr->top == 0 && sr->right == (int)sw && sr->bottom == (int)sh && dr->left == 0 && dr->top == 0 && dr->right == (int)dw && dr->bottom == (int)dh;
	if (same_rect && sfmt == dfmt && !d->blit_alpha && !d->blit_grade) {
		if (ss > 1 && ds == 1 && whole) {
			barrier_cur(d, s_img, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
			barrier_cur(d, d_img, D3D12_RESOURCE_STATE_RESOLVE_DEST);
			ID3D12GraphicsCommandList_ResolveSubresource(d->list, nat12_image_res(d_img), 0, nat12_image_res(s_img), 0, unorm_of(sfmt));
			return 1;
		}
		if (ss == ds) {
			barrier_cur(d, s_img, D3D12_RESOURCE_STATE_COPY_SOURCE);
			barrier_cur(d, d_img, D3D12_RESOURCE_STATE_COPY_DEST);
			D3D12_TEXTURE_COPY_LOCATION a = {0}, b = {0};
			a.pResource = nat12_image_res(d_img);
			a.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			b.pResource = nat12_image_res(s_img);
			b.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			D3D12_BOX box = {(UINT)sr->left, (UINT)sr->top, 0, (UINT)sr->right, (UINT)sr->bottom, 1};
			ID3D12GraphicsCommandList_CopyTextureRegion(d->list, &a, (UINT)dr->left, (UINT)dr->top, 0, &b, whole ? NULL : &box);
			return 1;
		}
	}
	// a scaling (or format-converting) draw: the source needs a view of one sample, the destination a render target view
	if (ss > 1) {
		if (s_img != nat12_scene_image(d->dev) || !nat12_scene_resolved_image(d->dev))
			return 0;
		nat_scene_resolve(d->dev);
		s_img = nat12_scene_resolved_image(d->dev);
	}
	if (!nat12_image_has_srv(s_img) || !nat12_image_has_rtv(d_img))
		return 0;
	ID3D12PipelineState *pso = blit_pso(d, nat12_image_rtv_format(d_img, 0), ds, d->blit_alpha, d->blit_grade);
	if (!pso)
		return 0;
	// the constants first: a full segment flushes the list, and the target bound before it was then in the old one (audit 2026-11-18, DX F2)
	float c[16] = {(float)sr->left / (float)sw, (float)sr->top / (float)sh, (float)(sr->right - sr->left) / (float)sw, (float)(sr->bottom - sr->top) / (float)sh}; // (the grade's constants after the source window)
	if (d->blit_grade)
		memcpy(c + 4, d->grade_k, sizeof(d->grade_k));
	D3D12_GPU_VIRTUAL_ADDRESS va;
	void *p = alloc_const(d, sizeof(c), &va);
	if (!p)
		return 0;
	memcpy(p, c, sizeof(c));
	barrier_cur(d, s_img, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	barrier_cur(d, d_img, D3D12_RESOURCE_STATE_RENDER_TARGET);
	D3D12_CPU_DESCRIPTOR_HANDLE rtv = nat12_image_rtv(d_img, 0);
	ID3D12GraphicsCommandList_OMSetRenderTargets(d->list, 1, &rtv, FALSE, NULL);
	ID3D12GraphicsCommandList_SetPipelineState(d->list, pso);
	d->pso_cur = pso;
	ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_VS_B0, va);
	ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_PS_B3, va);
	d->cb_vs_va = d->cb_ps_va = 0; // the draw path binds its own constants again
	d->cb_vs_n = d->cb_ps_n = 0;
	D3D12_CPU_DESCRIPTOR_HANDLE cpu;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu;
	if (!nat12_srv_alloc(d->dev, 16, &cpu, &gpu))
		return 0;
	const UINT inc = ID3D12Device_GetDescriptorHandleIncrementSize(d->d3d, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	for (int i = 0; i < 16; i++) {
		D3D12_CPU_DESCRIPTOR_HANDLE one = {cpu.ptr + (SIZE_T)i * inc};
		ID3D12Device_CopyDescriptorsSimple(d->d3d, 1, one, i == 0 ? nat12_image_srv(s_img, 0) : nat12_null_srv(d->dev), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	}
	d->srv_table_valid = 0;
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, RS_SRV, gpu);
	const int lk = linear ? 1 : 0;
	if (!d->blit_smp_ok[lk]) {
		D3D12_SAMPLER_DESC sd = {0};
		sd.Filter = linear ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		sd.MaxAnisotropy = 1;
		sd.MaxLOD = D3D12_FLOAT32_MAX;
		d->blit_smp_ok[lk] = nat12_sampler_create(d->dev, &sd, &d->blit_smp[lk]);
		if (!d->blit_smp_ok[lk])
			return 0;
	}
	D3D12_CPU_DESCRIPTOR_HANDLE smp_h[16];
	for (int i = 0; i < 16; i++)
		smp_h[i] = d->blit_smp[lk];
	D3D12_GPU_DESCRIPTOR_HANDLE sg;
	if (!nat12_sampler_table(d->dev, smp_h, &sg)) {
		nat12_sampler_full(d->dev);
		return nd_stretch(d, src, sr, dst, dr, linear);
	}
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, RS_SMP, sg);
	d->smp_last_key = 0;
	D3D12_VIEWPORT vp = {(float)dr->left, (float)dr->top, (float)(dr->right - dr->left), (float)(dr->bottom - dr->top), 0, 1};
	D3D12_RECT sc = {0, 0, (LONG)dw, (LONG)dh};
	ID3D12GraphicsCommandList_RSSetViewports(d->list, 1, &vp);
	ID3D12GraphicsCommandList_RSSetScissorRects(d->list, 1, &sc);
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(d->list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D12GraphicsCommandList_DrawInstanced(d->list, 3, 1, 0, 0);
	bind_cache_reset(d);
	return 1;
}

int nd_overlay(nd *d, nat_image *src, nat_image *dst, const nd_rect *dst_rect)
{
	d->blit_alpha = 1;
	const int ok = nd_stretch(d, src, NULL, dst, dst_rect, 1);
	d->blit_alpha = 0;
	return ok;
}

// the SSAO's pipelines: [pass][MSAA] for a target format and sample count (the draw root signature: constants at b0 / b3, the image table t0.., the sampler table)
static ID3D12PipelineState *ssao_pso(nd *d, int pass, int ms, DXGI_FORMAT rtvf, unsigned samples)
{
	uint32_t key[KW] = {0};
	key[0] = 0x55a000u + (uint32_t)(pass * 2 + ms);
	key[1] = (uint32_t)rtvf;
	key[2] = samples;
	int found;
	ID3D12PipelineState *o = kc_get(&d->pso, key, &found);
	if (found)
		return o == (ID3D12PipelineState *)1 ? NULL : o;
	if (!d->blit_vs)
		d->blit_vs = nat_shader_from_hlsl(d->dev, BLIT_VS, 1, d->err, sizeof(d->err));
	if (!d->ssao_ps[pass][ms]) {
		static char src[8192];
		snprintf(src, sizeof(src), "#define MS %d\n#define CB b3\n%s%s", ms, SSAO_HEAD, pass ? SSAO_APPLY : SSAO_AO);
		d->ssao_ps[pass][ms] = nat_shader_from_hlsl(d->dev, src, 0, d->err, sizeof(d->err));
		if (!d->ssao_ps[pass][ms] && nat_log_hook)
			nat_log_hook("native12: the SSAO shader %d (MSAA %d) did not compile: %.400s", pass, ms, d->err);
	}
	if (!d->blit_vs || !d->ssao_ps[pass][ms]) {
		d->ssao_failed = 1;
		return NULL;
	}
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {0};
	pd.pRootSignature = d->root;
	size_t sz = 0;
	pd.VS.pShaderBytecode = nat12_shader_blob(d->blit_vs, &sz);
	pd.VS.BytecodeLength = sz;
	pd.PS.pShaderBytecode = nat12_shader_blob(d->ssao_ps[pass][ms], &sz);
	pd.PS.BytecodeLength = sz;
	// (the blend fields as the blits have them, though blending is off: left at 0 they are not valid D3D12_BLEND values)
	D3D12_RENDER_TARGET_BLEND_DESC *rb = &pd.BlendState.RenderTarget[0];
	rb->RenderTargetWriteMask = 15;
	rb->LogicOp = D3D12_LOGIC_OP_NOOP;
	rb->SrcBlend = rb->SrcBlendAlpha = D3D12_BLEND_ONE;
	rb->DestBlend = rb->DestBlendAlpha = D3D12_BLEND_ZERO;
	rb->BlendOp = rb->BlendOpAlpha = D3D12_BLEND_OP_ADD;
	pd.SampleMask = 0xffffffffu;
	pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	pd.RasterizerState.DepthClipEnable = TRUE;
	pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pd.NumRenderTargets = 1;
	pd.RTVFormats[0] = rtvf;
	pd.SampleDesc.Count = samples ? samples : 1;
	if (FAILED(ID3D12Device_CreateGraphicsPipelineState(d->d3d, &pd, &IID_ID3D12PipelineState, (void **)&o))) {
		kc_put(&d->pso, key, (void *)1);
		return NULL;
	}
	kc_put(&d->pso, key, o);
	return o;
}

// a step of the SSAO that failed, logged once for each kind (0 pipeline, 1 constants, 2 image table, 3 sampler, 4 sampler table, 5 the view's copy, 6 the images, 7 the target)
static int ssao_fail(int why)
{
	static int told[8];
	if (why >= 0 && why < 8 && !told[why]++ && nat_log_hook)
		nat_log_hook("native12: SSAO not drawn: step %d failed", why);
	return 0;
}

// one pass of the SSAO over rectangle r into `target` with three images (t0, t1, t2; t1 is the scene depth)
static int ssao_pass12(nd *d, int pass, int ms, nat_image *target, const nd_rect *r, nat_image *s0, nat_image *s1, nat_image *s2, const float c[16])
{
	unsigned tw, th, ts;
	nat_image_size(target, &tw, &th, &ts);
	ID3D12PipelineState *pso = ssao_pso(d, pass, ms, nat12_image_rtv_format(target, 0), ts);
	if (!pso)
		return ssao_fail(0);
	// the constants and the image table; any of the allocations below can flush the list (a full constants segment, the frame's image tables used up, the sampler
	// tables full), and a flush starts the ring and the tables again: what was allocated before it belongs to the old list. So all of it is allocated again when the
	// list changed on the way (review 2026-12-01: the constants' address from before a flush was bound in the new list).
	D3D12_GPU_VIRTUAL_ADDRESS va;
	D3D12_CPU_DESCRIPTOR_HANDLE cpu;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu;
	D3D12_GPU_DESCRIPTOR_HANDLE sg;
	D3D12_CPU_DESCRIPTOR_HANDLE smp_h[16];
	for (int attempt = 0;; attempt++) {
		check_list(d);
		const unsigned gen = nat12_list_generation(d->dev);
		void *p = alloc_const(d, 16 * sizeof(float), &va);
		if (!p)
			return ssao_fail(1);
		memcpy(p, c, 16 * sizeof(float));
		if (!nat12_srv_alloc(d->dev, 16, &cpu, &gpu)) { // the frame's part of the image tables is used up: finish the commands and go on in a new list
			if (attempt >= 2)
				return ssao_fail(2);
			nat12_flush(d->dev);
			continue;
		}
		if (!d->blit_smp_ok[0]) {
			D3D12_SAMPLER_DESC sd = {0};
			sd.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
			sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
			sd.MaxAnisotropy = 1;
			sd.MaxLOD = D3D12_FLOAT32_MAX;
			d->blit_smp_ok[0] = nat12_sampler_create(d->dev, &sd, &d->blit_smp[0]);
			if (!d->blit_smp_ok[0])
				return ssao_fail(3);
		}
		for (int i = 0; i < 16; i++)
			smp_h[i] = d->blit_smp[0];
		if (!nat12_sampler_table(d->dev, smp_h, &sg)) { // the sampler tables are full: the next sampler heap
			nat12_sampler_full(d->dev);
			if (attempt >= 2)
				return ssao_fail(4);
			continue;
		}
		if (nat12_list_generation(d->dev) == gen)
			break;
		if (attempt >= 2)
			return ssao_fail(2);
	}
	nat_image *src[3] = {s0, s1, s2};
	for (int i = 0; i < 3; i++)
		if (src[i])
			barrier_cur(d, src[i], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	barrier_cur(d, target, D3D12_RESOURCE_STATE_RENDER_TARGET);
	const UINT inc = ID3D12Device_GetDescriptorHandleIncrementSize(d->d3d, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	for (int i = 0; i < 16; i++) {
		D3D12_CPU_DESCRIPTOR_HANDLE one = {cpu.ptr + (SIZE_T)i * inc};
		ID3D12Device_CopyDescriptorsSimple(d->d3d, 1, one, i < 3 && src[i] ? nat12_image_srv(src[i], 0) : nat12_null_srv(d->dev), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	}
	D3D12_CPU_DESCRIPTOR_HANDLE rtv = nat12_image_rtv(target, 0);
	ID3D12GraphicsCommandList_OMSetRenderTargets(d->list, 1, &rtv, FALSE, NULL);
	ID3D12GraphicsCommandList_SetPipelineState(d->list, pso);
	d->pso_cur = pso;
	ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_VS_B0, va);
	ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_PS_B3, va);
	d->cb_vs_va = d->cb_ps_va = 0; // the draw path binds its own constants again
	d->cb_vs_n = d->cb_ps_n = 0;
	d->srv_table_valid = 0;
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, RS_SRV, gpu);
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, RS_SMP, sg);
	d->smp_last_key = 0;
	D3D12_VIEWPORT vp = {(float)r->left, (float)r->top, (float)(r->right - r->left), (float)(r->bottom - r->top), 0, 1};
	D3D12_RECT sc = {0, 0, (LONG)tw, (LONG)th};
	ID3D12GraphicsCommandList_RSSetViewports(d->list, 1, &vp);
	ID3D12GraphicsCommandList_RSSetScissorRects(d->list, 1, &sc);
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(d->list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D12GraphicsCommandList_DrawInstanced(d->list, 3, 1, 0, 0);
	bind_cache_reset(d);
	return 1;
}

// SSAO over rectangle r of the scene (k: strength, radius, near plane, tan(vfov / 2), depth min, max, fade start, end). 0 when it could not be done (not the scene itself:
// an upscaled picture; no readable depth; a shader that did not compile)
int nd_ssao(nd *d, const nd_rect *r, const float k[8])
{
	check_list(d);
	nat12_note_commands(d->dev);
	nat_image *rt, *ds;
	nd_get_targets(d, &rt, &ds);
	nat_image *scene = nat12_scene_image(d->dev), *depth = nat12_scene_depth_image(d->dev);
	unsigned tw, th, ts;
	if ((rt && rt != scene) || !scene || !depth || !nat12_image_has_srv(depth) || d->ssao_failed)
		return ssao_fail(7);
	nat_image_size(scene, &tw, &th, &ts);
	if (r->left < 0 || r->top < 0 || r->right > (int)tw || r->bottom > (int)th || r->right <= r->left || r->bottom <= r->top)
		return 0;
	const int ms = ts > 1;
	if (!post_image(d, &d->grade_img, &d->grade_w, &d->grade_h, tw, th) || !post_image(d, &d->ao_img, &d->ao_w, &d->ao_h, tw, th))
		return ssao_fail(6);
	// the view's picture as a texture: multisampled, the scene's own resolved copy (a half-screen nd_stretch of the multisampled scene failed here in the split screen, QA
	// 2026-12-01); single-sampled, a copy of the rectangle
	nat_image *color = d->grade_img;
	if (ms) {
		nat_scene_resolve(d->dev);
		color = nat12_scene_resolved_image(d->dev);
		if (!color)
			return ssao_fail(5);
	} else if (!nd_stretch(d, NULL, r, d->grade_img, r, 0))
		return ssao_fail(5);
	const int dbg = nd_ssao_debug; // QA: [display] ssao_debug=1 shows the occlusion term, 2 the depth, 3 a red picture (the pass draws)
	const float c[16] = {(float)dbg, 0, 1, 1, k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7], (float)r->left, (float)r->top, (float)(r->right - r->left), (float)(r->bottom - r->top)};
	if (!ssao_pass12(d, 0, ms, d->ao_img, r, NULL, depth, NULL, c))
		return 0;
	return ssao_pass12(d, 1, ms, scene, r, color, depth, d->ao_img, c);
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
#endif


// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the moving objects' motion
// (2026-12-02, owner: "study the mods that add DLSS / FSR to games without motion vectors, and do as they do"). The upscalers get the camera's motion vectors (natfsr3.c), exact for
// the still world; what moves by itself (the escalators' steps, doors, vehicles, the weapon in the hands) had only them and the image-based refinement, whose block search found false
// matches on repeating patterns (the steps: squares of 8 x 8 pixels, owner 2026-12-02: "the escalators look bad"). As RTX Remix does (rtx_instance_manager.cpp: an instance's
// previous object-to-world transform, an instance matched to the previous frame's by its geometry and the nearest transform), every 3D draw of a view is recorded with its
// geometry and its first vertex constants (c0..c3 the view-projection, c4..c7 the object's matrix, camera relative); at the view's upscale each one is matched to the previous
// frame's draw of the same geometry nearest to it in the world, and the ones that moved are drawn again into a velocity image with their vertex shader's velocity variant
// (sm3.c SM3_VELOCITY: the shader run with this frame's constants and with the previous frame's), depth tested against the scene. natfsr3.c's camera vectors take those pixels.
// Models the CPU skins every frame (the soldiers, the arms in view: their vertices are written into a dynamic buffer) are matched by their index range and their origin, and
// their vertices of each frame are copied for the next (as Remix keeps a skinned mesh's previous positions); their velocity variant reads the previous position from that copy.
#define HIST_SIZE (12u << 20) // the copies of one view and one frame
#define MV_MAX 4096
typedef struct {
	uint64_t key; // the geometry: its buffers' places, the index range, the declaration
	float c[16][4]; // c0..c15 as the engine set them (no jitter): the matching, and the next frame's "previous" constants
	double t[3]; // the object's place in the world (set at the pass: the camera-relative translation + the eye)
	D3D12_GPU_VIRTUAL_ADDRESS cb_vs, cb_ints; // the draw's uploaded vertex constants (with the jitter) and its integer constants
	unsigned epoch; // the constant ring's epoch of cb_vs (nat12_ring_epoch)
	D3D12_VERTEX_BUFFER_VIEW vbv[4];
	D3D12_INDEX_BUFFER_VIEW ibv;
	int base_vertex;
	unsigned start_index, prim_count;
	nd_shader *vsg;
	const nd_decl *decl;
	D3D12_VIEWPORT vp;
	int cull, zfunc;
	int dyn, hist_ok; // a dynamic buffer's draw (a skinned model); its vertices were copied
	unsigned first, stride, posoff, f4; // its vertex range's first vertex (base + minimum index), the position stream's stride, the position's offset, four floats (else three)
	UINT64 hist_off; // where the copy is in the frame's vertex history
	float tv[3]; // a skinned model's first vertex (its place for the matching)
	float sig[3][3]; // its first, middle and last vertices: the same as the previous frame's (and the same object matrix) = it did not move (a body on the floor)
	int qa_dyn; // (QA: the buffer's contents change between frames, the D3D9 vertex range)
	unsigned qa_min, qa_num;
} mv_rec;
typedef struct {
	uint64_t key;
	int i;
} mv_pair;
static struct {
	mv_rec rec[2][2][MV_MAX]; // [view][this frame's / the previous frame's (by cur)][...]
	int n[2][2];
	mv_pair sorted[2][MV_MAX]; // the previous frame's records of each view, by key
	int nsorted[2];
	int cur[2]; // which half is this frame's
	unsigned dropped, drawn, matched, still, new_ones, passes, stale, skinned, hist_full;
	nat_shader *ps;
	int ps_failed;
	ID3D12Resource *hist[2][2]; // [view][half, as rec]: the skinned models' vertices of a frame
	D3D12_RESOURCE_STATES hist_state[2][2];
	UINT64 hist_used[2][2];
} MV;

static uint64_t mv_hash(uint64_t h, uint64_t v)
{
	h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
	return h * 0x100000001b3ull;
}

static void mv_record(nd *d, const ng_state *g, nd_shader *vsg, const nd_decl *decl, const D3D12_VERTEX_BUFFER_VIEW vbv[4], const D3D12_INDEX_BUFFER_VIEW *ibv, int base_vertex,
		      unsigned start_index, unsigned prim_count, const D3D12_VIEWPORT *vp, const state11_t *st)
{
	const int v = ng_draw_view;
	if (v < 0 || v > 1)
		return;
	const int h = MV.cur[v];
	if (MV.n[v][h] >= MV_MAX) {
		MV.dropped++;
		return;
	}
	mv_rec *r = &MV.rec[v][h][MV.n[v][h]++];
	int pst = -1, poff = 0, ptype = -1; // the position element
	for (int i = 0; decl && i < decl->n; i++)
		if (decl->el[i].usage == 0 && decl->el[i].index == 0) {
			pst = decl->el[i].stream;
			poff = decl->el[i].offset;
			ptype = decl->el[i].type;
		}
	int dyn = 0;
	UINT64 voff = 0;
	const uint8_t *vcpu = NULL;
	ID3D12Resource *vres = pst >= 0 && pst < 4 && d->vb[pst] ? nat12_buffer_version(d->vb[pst], &voff, &dyn, &vcpu) : NULL;
	uint64_t k = 0xcbf29ce484222325ull;
	for (int i = 0; i < 4; i++)
		if (vbv[i].SizeInBytes)
			k = mv_hash(mv_hash(k, dyn ? 0 : vbv[i].BufferLocation), vbv[i].StrideInBytes);
	k = mv_hash(mv_hash(mv_hash(k, ibv->BufferLocation), start_index), prim_count);
	k = dyn ? mv_hash(mv_hash(mv_hash(k, 1), nd_next_num_vertices), nd_next_min_index) : mv_hash(k, (uint64_t)(int64_t)base_vertex); // (a dynamic buffer's place changes every frame)
	r->key = mv_hash(k, decl ? decl->id : 0);
	r->dyn = dyn && vres && (ptype == 2 || ptype == 3) && nd_next_num_vertices && vbv[pst].StrideInBytes && vbv[pst].StrideInBytes < 0x10000u && base_vertex >= 0;
	r->hist_ok = 0;
	r->qa_dyn = dyn;
	r->qa_min = nd_next_min_index;
	r->qa_num = nd_next_num_vertices;
	if (r->dyn) { // this frame's vertices of the range, for the next frame's velocity
		const unsigned stride = vbv[pst].StrideInBytes;
		const UINT64 bytes = (UINT64)nd_next_num_vertices * stride;
		const UINT64 src = voff + d->vb_off[pst] + (UINT64)((unsigned)base_vertex + nd_next_min_index) * stride;
		const UINT64 at = (MV.hist_used[v][h] + 15) & ~(UINT64)15;
		if (!MV.hist[v][h]) {
			D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
			D3D12_RESOURCE_DESC bd = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, HIST_SIZE, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
			if (FAILED(ID3D12Device_CreateCommittedResource(d->d3d, &hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&MV.hist[v][h])))
				MV.hist[v][h] = NULL;
			MV.hist_state[v][h] = D3D12_RESOURCE_STATE_COPY_DEST;
		}
		const D3D12_RESOURCE_DESC sd = ID3D12Resource_GetDesc(vres);
		if (MV.hist[v][h] && at + bytes <= HIST_SIZE && src + bytes <= sd.Width) {
			if (MV.hist_state[v][h] != D3D12_RESOURCE_STATE_COPY_DEST) {
				D3D12_RESOURCE_BARRIER b;
				memset(&b, 0, sizeof(b));
				b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
				b.Transition.pResource = MV.hist[v][h];
				b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
				b.Transition.StateBefore = MV.hist_state[v][h];
				b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
				ID3D12GraphicsCommandList_ResourceBarrier(d->list, 1, &b);
				MV.hist_state[v][h] = D3D12_RESOURCE_STATE_COPY_DEST;
			}
			ID3D12GraphicsCommandList_CopyBufferRegion(d->list, MV.hist[v][h], at, vres, src, bytes);
			MV.hist_used[v][h] = at + bytes;
			r->hist_off = at;
			r->hist_ok = 1;
			r->first = (unsigned)base_vertex + nd_next_min_index;
			r->stride = stride;
			r->posoff = (unsigned)poff;
			r->f4 = ptype == 3;
			if (vcpu) { // (the instance's place: its first vertex, as the CPU skinned it; every skinned draw has the same object matrix)
				const uint8_t *p0 = vcpu + d->vb_off[pst] + (size_t)r->first * stride + (size_t)poff;
				memcpy(r->tv, p0, sizeof(r->tv));
				memcpy(r->sig[0], p0, sizeof(r->sig[0]));
				memcpy(r->sig[1], p0 + (size_t)(nd_next_num_vertices / 2) * stride, sizeof(r->sig[1]));
				memcpy(r->sig[2], p0 + (size_t)(nd_next_num_vertices - 1) * stride, sizeof(r->sig[2]));
			} else {
				r->tv[0] = r->tv[1] = r->tv[2] = 0.0f;
				memset(r->sig, 0xff, sizeof(r->sig));
			}
		} else
			MV.hist_full++;
	}
	memcpy(r->c, g->vs_c, sizeof(r->c));
	r->cb_vs = d->cb_vs_va;
	r->cb_ints = d->cb_ints_va;
	r->epoch = nat12_ring_epoch(d->dev);
	memcpy(r->vbv, vbv, sizeof(r->vbv));
	r->ibv = *ibv;
	r->base_vertex = base_vertex;
	r->start_index = start_index;
	r->prim_count = prim_count;
	r->vsg = vsg;
	r->decl = decl;
	r->vp = *vp;
	r->cull = st->cull;
	r->zfunc = st->z_func;
}

static int mv_pair_cmp(const void *a, const void *b)
{
	const uint64_t x = ((const mv_pair *)a)->key, y = ((const mv_pair *)b)->key;
	return x < y ? -1 : x > y ? 1 : ((const mv_pair *)a)->i - ((const mv_pair *)b)->i;
}

// The velocity variant of a vertex shader, or NULL while it is not ready: it is never compiled in the frame (2026-12-03: each one stalled the frame 25-60 ms on a player's first run, the
// owner's tester's "lag spikes down to 15-35 fps" with DLSS / DLAA), but taken from the disk cache, or queued for the warm-up's workers and looked for again every 250 ms; until then the
// object keeps the camera's motion vectors. After 240 looks (a minute) without it, it is given up.
static nat_shader *vel_variant(nd *d, nd_shader *s, const nd_decl *decl, int prevpos)
{
	const unsigned sig = (decl ? decl->sig : 0) | (prevpos ? 0x80000000u : 0);
	int i = 0;
	while (i < s->nvel && s->vel[i].sig != sig)
		i++;
	if (i < s->nvel && (s->vel[i].s || !s->vel[i].pending || GetTickCount64() < s->vel[i].retry))
		return s->vel[i].s;
	if (i == s->nvel) {
		if (s->nvel >= 16 || s->vel_failed)
			return NULL;
		memset(&s->vel[i], 0, sizeof(s->vel[i]));
		s->vel[i].sig = sig;
		s->nvel++;
	}
	char err[160] = "";
	int pending = s->vel[i].pending;
	nat_shader *n = nat_shader_from_sm3_ready(d->dev, s->code, s->dwords, 0x1000000 | (prevpos ? 0x2000000 : 0), decl ? (const void *)decl->ints : NULL, decl ? decl->nints : 0, &pending,
						    err, sizeof(err));
	s->vel[i].pending = pending;
	if (n) {
		s->vel[i].s = n;
		return n;
	}
	if (pending && ++s->vel[i].tries < 240) {
		s->vel[i].retry = GetTickCount64() + 250;
		return NULL;
	}
	s->vel[i].pending = 0; // (s stays NULL: given up)
	if (!pending)
		s->vel_failed = 1;
	static int told;
	if (told++ < 5 && nat_log_hook)
		nat_log_hook("native12: the velocity variant of a vertex shader could not be made: %s", pending ? "the warm-up did not compile it in a minute" : err);
	return NULL;
}

// the velocity of a pixel of a moving object: from its clip position now (jittered, as drawn) to the previous frame's, in the view's render pixels, without the jitter (natfsr3.c's
// convention: the camera's vectors, mv_cs)
static const char VEL_PS[] =
	"cbuffer V : register(b3) { float4 vp; };\n" // the view's width and height (render pixels), this frame's jitter (render pixels)
	"float2 main(float4 pos : SV_Position, float4 cur : TEXCOORD0, float4 prv : TEXCOORD1) : SV_Target0\n"
	"{\n"
	"  if (prv.w < 1e-6 || cur.w < 1e-6) return float2(0.0, 0.0);\n"
	"  float2 nc = cur.xy / cur.w;\n"
	"  nc.x -= 2.0 * vp.z / vp.x;\n"
	"  nc.y += 2.0 * vp.w / vp.y;\n"
	"  float2 np = prv.xy / prv.w;\n"
	"  return float2((np.x - nc.x) * 0.5 * vp.x, -(np.y - nc.y) * 0.5 * vp.y);\n"
	"}\n";

// a view's moving objects into `objmv` (the picture's size, R16G16 float: the view's rectangle is cleared to 32768 first, "no object"); called at the view's upscale (natfsr3.c), when its
// draws are all recorded; `eye` is the view's camera this frame (world units), jx / jy its jitter. Returns how many objects were drawn (0: the image was not touched). The previous
// frame's records of the view become this frame's.
int nd_object_motion(nat_device *dev, int view, const long rect[4], const double eye[3], float jx, float jy, unsigned rw, unsigned rh, nat_image *objmv)
{
	nd *d = g_nd;
	if (!d || d->dev != dev || view < 0 || view > 1)
		return 0;
	const int hc = MV.cur[view], hp = hc ^ 1;
	mv_rec *cur = MV.rec[view][hc], *prv = MV.rec[view][hp];
	const int nc = MV.n[view][hc];
	static mv_pair order[MV_MAX];
	for (int i = 0; i < nc; i++) {
		for (int k = 0; k < 3; k++)
			cur[i].t[k] = cur[i].dyn && cur[i].hist_ok ? (double)cur[i].tv[k] : (double)cur[i].c[4 + k][3] + eye[k];
		order[i].key = cur[i].key;
		order[i].i = i;
	}
	qsort(order, (size_t)nc, sizeof(order[0]), mv_pair_cmp);
	const mv_pair *ps = MV.sorted[view];
	const int nps = MV.nsorted[view];
	const unsigned epoch = nat12_ring_epoch(dev);
	int drawn = 0, ok = 1;
	unsigned gen = 0;
	DXGI_FORMAT dsvf = DXGI_FORMAT_UNKNOWN;
	nat_image *ds = nat12_scene_depth_image(dev);
	if (!MV.ps && !MV.ps_failed) {
		char err[160] = "";
		MV.ps = nat_shader_from_hlsl(dev, VEL_PS, 0, err, sizeof(err));
		if (!MV.ps) {
			MV.ps_failed = 1;
			if (nat_log_hook)
				nat_log_hook("native12: the velocity pixel shader could not be made: %s", err);
		}
	}
	if (!MV.ps || !objmv || !ds || !nat12_image_has_dsv(ds) || !nat12_image_has_rtv(objmv))
		ok = 0;
	int lo = 0; // (the previous frame's pairs are searched from here: both lists are in key order)
	for (int j = 0; ok && j < nc; j++) {
		const mv_rec *r = &cur[order[j].i];
		if (j > 0 && order[j - 1].key == r->key && !memcmp(cur[order[j - 1].i].c[4], r->c[4], 3 * sizeof(r->c[4]))) // (the same object drawn again: another pass)
			continue;
		while (lo < nps && ps[lo].key < r->key)
			lo++;
		const mv_rec *best = NULL;
		double bd = 64.0 * 64.0;
		for (int q = lo; q < nps && ps[q].key == r->key; q++) {
			const mv_rec *p = &prv[ps[q].i];
			const double dx = r->t[0] - p->t[0], dy = r->t[1] - p->t[1], dz = r->t[2] - p->t[2], dd = dx * dx + dy * dy + dz * dz;
			if (dd < bd) {
				bd = dd;
				best = p;
			}
		}
		if (!best) {
			MV.new_ones++;
			continue;
		}
		MV.matched++;
		const int skinned = r->dyn && best->dyn && best->hist_ok && best->stride == r->stride && best->posoff == r->posoff;
		if (r->dyn && !skinned) { // (no copy of its previous vertices)
			MV.new_ones++;
			continue;
		}
		int still = skinned ? !memcmp(r->sig, best->sig, sizeof(r->sig)) && !memcmp(r->c[4], best->c[4], 3 * sizeof(r->c[4])) : bd < 0.05 * 0.05;
		for (int row = 4; still && !skinned && row < 7; row++)
			for (int col = 0; col < 3; col++)
				if (fabsf(r->c[row][col] - best->c[row][col]) > 1e-4f)
					still = 0;
		if (still) {
			MV.still++;
			continue;
		}
		if (r->epoch != epoch || !r->cb_vs || !r->cb_ints) { // (its constants may have been written over since)
			MV.stale++;
			continue;
		}
		nat_shader *vs = vel_variant(d, r->vsg, r->decl, skinned);
		if (!vs)
			continue;
		if (skinned && MV.hist_state[view][hp] != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) { // the previous frame's copies are read
			D3D12_RESOURCE_BARRIER b;
			memset(&b, 0, sizeof(b));
			b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b.Transition.pResource = MV.hist[view][hp];
			b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			b.Transition.StateBefore = MV.hist_state[view][hp];
			b.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(dev), 1, &b);
			MV.hist_state[view][hp] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
		}
		if (!drawn || gen != nat12_list_generation(dev)) { // the targets, the root signature and the pass's own constants (again after a list change)
			D3D12_GPU_VIRTUAL_ADDRESS pva = 0;
			float *pp = alloc_const(d, 16, &pva); // (first: a full ring flushes the list, and what is bound below must be in the list that draws)
			if (!pp) {
				ok = 0;
				break;
			}
			pp[0] = (float)rw;
			pp[1] = (float)rh;
			pp[2] = jx;
			pp[3] = jy;
			check_list(d);
			nat12_note_commands(dev);
			nat12_image_transition(dev, objmv, D3D12_RESOURCE_STATE_RENDER_TARGET);
			nat12_image_transition(dev, ds, D3D12_RESOURCE_STATE_DEPTH_WRITE);
			const D3D12_CPU_DESCRIPTOR_HANDLE rtv = nat12_image_rtv(objmv, 0), dsv = nat12_image_dsv(ds);
			if (!drawn) {
				static const float none[4] = {32768.0f, 32768.0f, 0.0f, 0.0f};
				const D3D12_RECT cr = {rect[0], rect[1], rect[2], rect[3]};
				ID3D12GraphicsCommandList_ClearRenderTargetView(d->list, rtv, none, 1, &cr);
			}
			ID3D12GraphicsCommandList_OMSetRenderTargets(d->list, 1, &rtv, FALSE, &dsv);
			dsvf = nat12_image_dsv_format(ds);
			ID3D12GraphicsCommandList_SetGraphicsRootSignature(d->list, d->root);
			ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_PS_B3, pva);
			ID3D12GraphicsCommandList_IASetPrimitiveTopology(d->list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			const D3D12_RECT sc = {rect[0], rect[1], rect[2], rect[3]};
			ID3D12GraphicsCommandList_RSSetScissorRects(d->list, 1, &sc);
			gen = nat12_list_generation(dev);
		}
		state11_t vst;
		memset(&vst, 0, sizeof(vst));
		vst.cull = r->cull;
		vst.fill = 3;
		vst.write_mask = 3;
		vst.z_enable = 1;
		vst.z_write = 0;
		const int greater = r->zfunc == 5 || r->zfunc == 7;
		vst.z_func = greater ? 7 : 4; // (the draw's own direction, its "equal" pass too: the redrawn surface is a hair nearer, see the bias)
		const float bias = greater ? 5e-7f : -5e-7f, slope = greater ? 0.25f : -0.25f;
		ID3D12PipelineState *pso = get_pso(d, vs, MV.ps, r->decl, &vst, bias, slope, DXGI_FORMAT_R16G16_FLOAT, dsvf, 1);
		if (!pso)
			continue;
		D3D12_GPU_VIRTUAL_ADDRESS cva = 0;
		float *cp = alloc_const(d, sizeof(best->c) + 16, &cva); // (cp[16]: the skinned model's copy, see SM3_VELOCITY_PREVPOS)
		if (!cp || gen != nat12_list_generation(dev)) { // (a flush: the state above is in the old list; this object waits for the next frame)
			ok = 0;
			break;
		}
		memcpy(cp, best->c, sizeof(best->c));
		{
			const unsigned hv[4] = {r->first, best->stride | (best->f4 ? 0x80000000u : 0), best->posoff, (unsigned)best->hist_off};
			memcpy(cp + 64, hv, sizeof(hv));
		}
		ID3D12GraphicsCommandList_SetPipelineState(d->list, pso);
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_VS_B0, r->cb_vs);
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_VS_B1, r->cb_ints);
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, RS_VS_B2, cva);
		if (skinned) {
			ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(d->list, RS_VS_T15, ID3D12Resource_GetGPUVirtualAddress(MV.hist[view][hp]));
			MV.skinned++;
		}
		ID3D12GraphicsCommandList_RSSetViewports(d->list, 1, &r->vp);
		ID3D12GraphicsCommandList_IASetVertexBuffers(d->list, 0, 4, r->vbv);
		ID3D12GraphicsCommandList_IASetIndexBuffer(d->list, &r->ibv);
		ID3D12GraphicsCommandList_DrawIndexedInstanced(d->list, r->prim_count * 3, 1, r->start_index, r->base_vertex, 0);
		drawn++;
	}
	if (drawn) {
		nat12_invalidate_state(dev); // (the draws after it bind their own targets, root signature and state again)
		d->pso_cur = NULL;
	}
	bind_cache_reset(d);
	MV.drawn += (unsigned)drawn;
	{ // QA (MW2COOP_OBJMVLOG=<n>): every n-th pass of view 0, its draws by geometry: how many of each, what became of them (moved, still, no earlier draw of that geometry, too far)
		static int every = -1;
		static unsigned pass;
		if (every < 0)
			every = getenv("MW2COOP_OBJMVLOG") ? atoi(getenv("MW2COOP_OBJMVLOG")) : 0;
		if (every > 0 && view == 0 && ++pass % (unsigned)every == 0 && nat_log_hook) {
			int shown = 0;
			for (int j = 0; j < nc && shown < 14;) {
				int e = j;
				while (e < nc && order[e].key == order[j].key)
					e++;
				const int cnt = e - j;
				int pl = 0, pc = 0;
				while (pl < nps && ps[pl].key < order[j].key)
					pl++;
				while (pl + pc < nps && ps[pl + pc].key == order[j].key)
					pc++;
				double mind = -1.0, maxd = 0.0;
				for (int a = j; a < e && pc; a++) {
					double bd2 = 1e30;
					for (int q = pl; q < pl + pc; q++) {
						const mv_rec *p = &prv[ps[q].i], *r = &cur[order[a].i];
						const double dx = r->t[0] - p->t[0], dy = r->t[1] - p->t[1], dz = r->t[2] - p->t[2];
						if (dx * dx + dy * dy + dz * dz < bd2)
							bd2 = dx * dx + dy * dy + dz * dz;
					}
					const double dd = sqrt(bd2);
					if (mind < 0 || dd < mind)
						mind = dd;
					if (dd > maxd)
						maxd = dd;
				}
				if (pc == 0 && cur[order[j].i].prim_count > 100) { // (QA: the unmatched big ones: the soldiers)
					const mv_rec *r = &cur[order[j].i];
					nat_log_hook("native12: objmv: geometry %08x: %d draws (%u triangles, vb %llx+%u, ib %llx start %u base %d, buffer dynamic %d, range %u+%u, copied %d), %d last frame, "
						     "nearest to last frame's %.3f..%.3f units, at %.0f %.0f %.0f",
						     (unsigned)r->key, cnt, r->prim_count, (unsigned long long)r->vbv[0].BufferLocation, r->vbv[0].StrideInBytes, (unsigned long long)r->ibv.BufferLocation,
						     r->start_index, r->base_vertex, r->qa_dyn, r->qa_min, r->qa_num, r->hist_ok, pc, mind, maxd, r->t[0], r->t[1], r->t[2]);
					shown++;
				}
				j = e;
			}
			nat_log_hook("native12: objmv: view 0 pass %u: %d draws recorded, %d last frame, %d drawn as moving", pass, nc, nps, drawn);
		}
	}
	if (++MV.passes % 1200 == 0 && nat_log_hook)
		nat_log_hook("native12: moving objects' motion, view %d: of the last 1200 passes' draws %u matched (%u still, %u moved and drawn, %u of them skinned), %u new, %u with stale "
			     "constants; %u not recorded (full), %u skinned not copied (history full)",
			   view, MV.matched, MV.still, MV.drawn, MV.skinned, MV.new_ones, MV.stale, MV.dropped, MV.hist_full);
	if (MV.passes % 1200 == 0)
		MV.matched = MV.still = MV.drawn = MV.new_ones = MV.stale = MV.dropped = MV.skinned = MV.hist_full = 0;
	// this frame's records become the previous frame's (by key)
	for (int i = 0; i < nc; i++)
		MV.sorted[view][i] = order[i];
	MV.nsorted[view] = nc;
	for (int hh = 0; hh < 2; hh++) { // this frame's copies are read next frame; the copies just read take the next frame's
		const D3D12_RESOURCE_STATES want = hh == hc ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_DEST;
		if (MV.hist[view][hh] && MV.hist_state[view][hh] != want) {
			D3D12_RESOURCE_BARRIER b;
			memset(&b, 0, sizeof(b));
			b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			b.Transition.pResource = MV.hist[view][hh];
			b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			b.Transition.StateBefore = MV.hist_state[view][hh];
			b.Transition.StateAfter = want;
			ID3D12GraphicsCommandList_ResourceBarrier(nat12_list(dev), 1, &b);
			MV.hist_state[view][hh] = want;
		}
	}
	MV.cur[view] = hp;
	MV.n[view][hp] = 0;
	MV.hist_used[view][hp] = 0;
	return drawn;
}

// natfsr3.c at the end of a frame: a view whose upscale did not run this frame (a menu, a loading screen) forgets its records; it starts again with nothing to match
void nd_object_motion_frame_end(int ran0, int ran1)
{
	const int ran[2] = {ran0, ran1};
	for (int v = 0; v < 2; v++)
		if (!ran[v]) {
			MV.n[v][MV.cur[v]] = 0;
			MV.nsorted[v] = 0;
			MV.hist_used[v][MV.cur[v]] = 0;
		}
}
