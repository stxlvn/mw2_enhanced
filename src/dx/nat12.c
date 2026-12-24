// The native Direct3D 12 device layer (the same API as nat11.c, see nat11.h; the private interface to natdraw12.c is nat12x.h). No Direct3D 9 or 11 object. Windows, 64 bit.
// Design: one direct queue and one command list recorded on the render thread; images stay in COMMON (plain textures: promoted implicitly by the first read) except render targets and depth
// images, whose states are tracked; uploads to textures go through a copy queue, synchronously, from whatever thread asks (the asset loader); buffers live in upload heaps (persistently mapped,
// versions rotate on DISCARD); constants, descriptors and samplers are allocated from per-frame rings.
#include "nat11.h"

#ifdef _WIN32
#include "nat12x.h"
#include "nat12q.h"
#include "../log.h"
#include "../fpslog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sm3.h"
#include "natcache.h"
#include "natswap.h"
#include <dxgi1_6.h>
#define BW(d) ((d)->p.out_width ? (d)->p.out_width : (d)->p.width)
#define BH(d) ((d)->p.out_height ? (d)->p.out_height : (d)->p.height)

#ifndef D3DCOMPILE_ENABLE_STRICTNESS
#define D3DCOMPILE_ENABLE_STRICTNESS (1 << 11)
#endif

#define REL(x) \
	do { \
		if (x) { \
			IUnknown_Release((IUnknown *)(x)); \
			(x) = NULL; \
		} \
	} while (0)

typedef struct ID3DBlob ID3DBlob_;

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the compiler
typedef struct ID3D10Blob_s ID3D10Blob_s;
static HMODULE h_compiler;
static HRESULT(WINAPI *p_compile)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, IUnknown **, IUnknown **);
// ID3DBlob has the vtable of IUnknown plus GetBufferPointer / GetBufferSize
typedef struct {
	const struct {
		HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, REFIID, void **);
		ULONG(STDMETHODCALLTYPE *AddRef)(void *);
		ULONG(STDMETHODCALLTYPE *Release)(void *);
		void *(STDMETHODCALLTYPE *GetBufferPointer)(void *);
		SIZE_T(STDMETHODCALLTYPE *GetBufferSize)(void *);
	} *vt;
} blob_t;
static void *blob_ptr(IUnknown *b) { return ((blob_t *)b)->vt->GetBufferPointer(b); }
static SIZE_T blob_size(IUnknown *b) { return ((blob_t *)b)->vt->GetBufferSize(b); }

static int load_compiler(void)
{
	if (p_compile)
		return 1;
	h_compiler = LoadLibraryA("d3dcompiler_47.dll");
	if (h_compiler)
		p_compile = (void *)GetProcAddress(h_compiler, "D3DCompile");
	return p_compile != NULL;
}

static void set_err(char *err, size_t n, const char *fmt, unsigned long a)
{
	if (err && n)
		snprintf(err, n, fmt, a);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ descriptor heaps
#define NAT12_SMP_HEAPS 4
typedef struct {
	ID3D12DescriptorHeap *heap;
	D3D12_CPU_DESCRIPTOR_HANDLE base;
	D3D12_GPU_DESCRIPTOR_HANDLE gbase;
	UINT inc, cap, next, nfree;
	UINT *freel;
} dheap;

static int dheap_init(ID3D12Device *dev, dheap *h, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT cap, int visible)
{
	D3D12_DESCRIPTOR_HEAP_DESC dd = {type, cap, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
	if (FAILED(ID3D12Device_CreateDescriptorHeap(dev, &dd, &IID_ID3D12DescriptorHeap, (void **)&h->heap)))
		return 0;
	h->base = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(h->heap);
	if (visible)
		h->gbase = ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(h->heap);
	h->inc = ID3D12Device_GetDescriptorHandleIncrementSize(dev, type);
	h->cap = cap;
	h->freel = calloc(cap, sizeof(UINT));
	return h->freel != NULL;
}
static UINT dheap_alloc(dheap *h) // index + 1, 0 = full
{
	if (h->nfree)
		return h->freel[--h->nfree] + 1;
	if (h->next < h->cap)
		return ++h->next;
	return 0;
}
static void dheap_free(dheap *h, UINT idx1)
{
	if (idx1)
		h->freel[h->nfree++] = idx1 - 1;
}
static D3D12_CPU_DESCRIPTOR_HANDLE dheap_cpu(const dheap *h, UINT idx1)
{
	D3D12_CPU_DESCRIPTOR_HANDLE c = {h->base.ptr + (SIZE_T)(idx1 - 1) * h->inc};
	return c;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the device
typedef struct {
	ID3D12Resource *res;
	UINT64 value;
} garbage_t;

// static vertex / index buffers are cut from big buffers (a committed buffer costs a 64 KB heap each, and a level has tens of thousands of them): in video memory
// (buffer_to_vram), or in upload heaps where video memory refused one; dynamic buffers and the constants ring are in upload heaps
typedef struct chunk {
	ID3D12Resource *res;
	D3D12_GPU_VIRTUAL_ADDRESS va;
	uint8_t *map;
	UINT64 size, used;
	int live, full;
} chunk_t;

struct nat_device {
	ID3D12Device *dev;
	ID3D12CommandQueue *queue, *cqueue;
	ID3D12Fence *fence, *cfence;
	HANDLE fevent, cevent;
	UINT64 pending; // the value the next submission signals
	UINT64 cvalue;
	IDXGIFactory4 *factory;
	IDXGISwapChain3 *swap;
	ID3D12Resource *back[NAT12_FRAMES];
	UINT nback;
	HWND hwnd;
	nat_params p;
	nat_caps caps;
	unsigned samples;
	int fullscreen_set;
	int tearing; // the swap chain allows tearing
	HANDLE waitable; // the frame latency waitable object
	int hdr_on, hdr_failed, up_on; // HDR: scRGB swap chain, the present is a conversion pass; up_on: FSR 3 / DLSS from the scene size to the swap chain's
	ID3D12RootSignature *hdr_rs;
	struct {
		int kind;
		DXGI_FORMAT fmt;
		ID3D12PipelineState *pso;
	} pso[8];
	int npso;
	nat_shader *pass_vs, *pass_ps[4];
	unsigned up_done; // the views (bit 0, bit 1) whose upscale nat_upscale_now did this frame (up_img[1] is the picture the 2D passes draw into)
	int up_global; // this frame's whole picture was upscaled for the frame's global 2D list (the menus: no view's 2D list started), not for a view's
	long up_rect[2][4]; // each split screen view's last rectangle (render pixels)
	unsigned up_part, up_seen; // the split screen views upscaled in this frame, in the frame before
	nat_image *up_img[2]; // the passes' intermediate pictures (output size)
	UINT back_rtv[NAT12_FRAMES]; // render target view slots of the back buffers (HDR pass)
	// commands
	ID3D12CommandAllocator *alloc[NAT12_FRAMES];
	UINT64 alloc_value[NAT12_FRAMES];
	unsigned fidx;
	ID3D12GraphicsCommandList *list;
	unsigned list_gen;
	unsigned ring_epoch; // begin_list: the constant ring starts again
	unsigned presents; // nat_present's count (a buffer written in the last frames: nat12_buffer_version)
	int heaps_set;
	int cmds; // commands recorded since the list was reset
	// copy queue (texture uploads): batched, see nat_image_upload
	ID3D12CommandAllocator *calloc_;
	ID3D12GraphicsCommandList *clist;
	ID3D12Resource *up_buf[2];  // two persistently mapped upload buffers: the data of the copies not finished yet
	uint8_t *up_map[2];
	UINT64 up_off, up_fv[2]; // the next free byte of the current buffer; the copy fence value after which a buffer can be written again
	int up_cur;
	ID3D12CommandAllocator *ca_ring[8]; // one allocator per submission in flight
	UINT64 ca_val[8];
	unsigned ca_next;
	int ca_open, ca_cur;
	UINT64 up_wait, up_waited; // the last copy submission, and the one the main queue waits for already
	CRITICAL_SECTION ccs, lock;
	// descriptors
	dheap rtv, dsv, srv, smp;
	dheap gsrv, gsmp; // shader-visible
	UINT gsrv_seg_size, gsrv_off;
	UINT gsmp_next;
	dheap gsmp_h[NAT12_SMP_HEAPS]; // the shader-visible sampler heaps (2048 each, the most one may hold): gsmp is the one bound; when its tables are used up the next one is (nat12_sampler_full)
	UINT64 gsmp_used[NAT12_SMP_HEAPS]; // the last submission that can use each heap's tables
	unsigned gsmp_cur;
	volatile DWORD rt_tid; // the render thread (the one that presents): the command list is recorded and submitted there only
	volatile LONG kick_wanted; // another thread polled a query whose commands are not submitted yet: the render thread submits them at its next draw (nat12_kick_if_wanted)
	struct {
		UINT64 key[16];
		UINT idx;
	} stbl[128];
	UINT n_stbl;
	unsigned char stbl_slot[256]; // the tables by the hash of their key (index + 1; 0 empty)
	unsigned stbl_gen; // one more at each reset of the tables (natdraw12.c keeps the last table it got while this stays)
	// constants ring
	ID3D12Resource *ring;
	uint8_t *ring_map;
	D3D12_GPU_VIRTUAL_ADDRESS ring_va; // (read once: GetGPUVirtualAddress is a call into the runtime and the driver, and nat12_upload_alloc runs for every draw)
	UINT64 ring_size, ring_seg, ring_off;
	// scene
	nat_image *scene, *depth, *resolved;
	ID3D12Resource *null_dummy;
	UINT null_srv;
	// deferred releases
	garbage_t *gc;
	size_t gc_n, gc_cap;
	chunk_t *cur_chunk;
	chunk_t *cur_vchunk; // the same in video memory: the static vertex / index buffers (buffer_to_vram)
	volatile LONG64 vram_bytes; // QA: static buffer bytes in video memory, buffers there, buffers left in upload heaps (video memory full)
	volatile LONG vram_buffers, vram_refused;
	int gpu_upload; // the device has GPU upload heaps (D3D12_FEATURE_D3D12_OPTIONS16)
	unsigned gpu_upload_use; // what goes into them (QA, MW2COOP_GPUUPLOAD): 1 the constants ring, 2 the skinned vertex rings, 4 the other dynamic buffers
	// occlusion queries
	ID3D12QueryHeap *qheap;
	ID3D12Resource *qread;
	uint8_t *qread_map;
	UINT qnext;
	struct nat_query **qended;
	unsigned qended_n, qended_cap;
	struct nat_query *qopen[128]; // occlusion queries begun in this list and not ended yet (a flush in between ends them in it: see submit)
	unsigned qopen_n;
};

ID3D12Device *nat12_device(nat_device *d) { return d->dev; }
ID3D12GraphicsCommandList *nat12_list(nat_device *d) { nq_drain(); return d->list; } // (the caller uses the list directly: the submit thread's queue is replayed first)
ID3D12GraphicsCommandList *nat12_list_q(nat_device *d) { return d->list; } // (for natdraw12, whose calls go through the NQ_ macros: no drain)
unsigned nat12_list_generation(const nat_device *d) { return d->list_gen; }
unsigned long long nat12_pending_value(const nat_device *d) { return d->pending; }
unsigned long long nat12_completed_value(nat_device *d) { return ID3D12Fence_GetCompletedValue(d->fence); }
unsigned nat12_scene_samples(const nat_device *d) { return d->samples; }

static void wait_value(nat_device *d, UINT64 v)
{
	if (ID3D12Fence_GetCompletedValue(d->fence) >= v)
		return;
	ID3D12Fence_SetEventOnCompletion(d->fence, v, d->fevent);
	WaitForSingleObject(d->fevent, INFINITE);
}

static void gc_add(nat_device *d, ID3D12Resource *r)
{
	if (!r)
		return;
	EnterCriticalSection(&d->lock);
	if (d->gc_n == d->gc_cap) {
		d->gc_cap = d->gc_cap ? d->gc_cap * 2 : 256;
		d->gc = realloc(d->gc, d->gc_cap * sizeof(*d->gc));
	}
	d->gc[d->gc_n].res = r;
	d->gc[d->gc_n].value = d->pending;
	d->gc_n++;
	LeaveCriticalSection(&d->lock);
}
static void gc_collect(nat_device *d, int all)
{
	const UINT64 done = ID3D12Fence_GetCompletedValue(d->fence);
	EnterCriticalSection(&d->lock);
	size_t k = 0;
	for (size_t i = 0; i < d->gc_n; i++) {
		if (all || d->gc[i].value <= done)
			ID3D12Resource_Release(d->gc[i].res);
		else
			d->gc[k++] = d->gc[i];
	}
	d->gc_n = k;
	LeaveCriticalSection(&d->lock);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ command list and rings
static void begin_list(nat_device *d)
{
	ID3D12CommandAllocator_Reset(d->alloc[d->fidx]);
	ID3D12GraphicsCommandList_Reset(d->list, d->alloc[d->fidx], NULL);
	d->list_gen++;
	d->ring_epoch++;
	d->cmds = 0;
	d->heaps_set = 0;
	d->ring_off = 0;
	d->ring_seg = (UINT64)d->fidx * (d->ring_size / NAT12_FRAMES);
	d->gsrv_off = 0;
	nq_resume(); // (the submit thread: the reset list is recorded through the queue again)
}

void nat12_invalidate_state(nat_device *d)
{
	d->heaps_set = 0;
	d->list_gen++;
}

void nat12_set_heaps(nat_device *d)
{
	if (d->heaps_set)
		return;
	ID3D12DescriptorHeap *h[2] = {d->gsrv.heap, d->gsmp.heap};
	NQ_SetDescriptorHeaps(d->list, 2, h);
	d->heaps_set = 1;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ GPU timing (QA)
// MW2COOP_GPUTIME=1: a timestamp is written on the GPU every time the render target changes (nat12_gpu_mark, from set_targets and the stretch), the list's timestamps are resolved when it
// is submitted, and a few frames later (the fence) the time between two marks is added to the key of the first ("1920x1080 s2": the target's size and samples). Every 600 lists the biggest
// keys are logged: milliseconds per list. It shows where the GPU time of a frame goes (docs/native-dx-plan.md).
static ID3D12Resource *make_buffer(nat_device *d, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state);
#define TS_MAX 512
#define TS_SLOTS 8
static struct {
	int state; // 0 not asked yet, 1 on, -1 off
	ID3D12QueryHeap *heap;
	ID3D12Resource *rb[TS_SLOTS];
	UINT64 freq;
	unsigned n;
	char key[TS_MAX][28];
	struct {
		unsigned n;
		UINT64 fence;
		int used;
		char key[TS_MAX][28];
	} slot[TS_SLOTS];
	unsigned next;
	struct {
		char key[28];
		double ms;
		unsigned count;
	} agg[64];
	unsigned nagg, lists;
	double wait_ms; // the CPU time spent waiting for the GPU in submit(wait_idle) (a flush in the middle of a frame)
	unsigned waits;
	double present_call_ms, submit_ms, frame_ms;
	LARGE_INTEGER last_present;
	double present_ms, alloc_ms; // the CPU time in the swap chain's frame latency wait and in the wait for the frame that used this allocator
} TS;

static int ts_active(nat_device *d)
{
	if (TS.state)
		return TS.state > 0;
	TS.state = -1;
	if (!getenv("MW2COOP_GPUTIME"))
		return 0;
	D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, TS_MAX, 0};
	if (FAILED(ID3D12Device_CreateQueryHeap(d->dev, &qd, &IID_ID3D12QueryHeap, (void **)&TS.heap)))
		return 0;
	for (int i = 0; i < TS_SLOTS; i++) {
		TS.rb[i] = make_buffer(d, TS_MAX * 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
		if (!TS.rb[i])
			return 0;
	}
	ID3D12CommandQueue_GetTimestampFrequency(d->queue, &TS.freq);
	TS.state = 1;
	log_printf("native12: GPU timing on (MW2COOP_GPUTIME): the time between render target changes, logged every 600 lists");
	return 1;
}

int nat12_gpu_active(nat_device *d) { return ts_active(d); }

void nat12_gpu_mark(nat_device *d, const char *key)
{
	if (!ts_active(d) || TS.n >= TS_MAX - 1)
		return;
	NQ_EndQuery(d->list, TS.heap, D3D12_QUERY_TYPE_TIMESTAMP, TS.n);
	snprintf(TS.key[TS.n], sizeof(TS.key[0]), "%s", key);
	TS.n++;
}

static void ts_collect(nat_device *d)
{
	if (TS.state <= 0)
		return;
	const UINT64 done = ID3D12Fence_GetCompletedValue(d->fence);
	for (int i = 0; i < TS_SLOTS; i++) {
		if (!TS.slot[i].used || TS.slot[i].fence > done)
			continue;
		D3D12_RANGE rr = {0, TS.slot[i].n * 8};
		UINT64 *t = NULL;
		if (SUCCEEDED(ID3D12Resource_Map(TS.rb[i], 0, &rr, (void **)&t)) && t) {
			for (unsigned k = 0; k + 1 < TS.slot[i].n; k++) {
				const double ms = (double)(t[k + 1] - t[k]) * 1000.0 / (double)TS.freq;
				unsigned a = 0;
				while (a < TS.nagg && strcmp(TS.agg[a].key, TS.slot[i].key[k]))
					a++;
				if (a == TS.nagg && a < 64) {
					snprintf(TS.agg[a].key, sizeof(TS.agg[a].key), "%s", TS.slot[i].key[k]);
					TS.nagg++;
				}
				if (a < 64) {
					TS.agg[a].ms += ms;
					TS.agg[a].count++;
				}
			}
			D3D12_RANGE none = {0, 0};
			ID3D12Resource_Unmap(TS.rb[i], 0, &none);
		}
		TS.slot[i].used = 0;
		if (++TS.lists % 600 == 0) {
			double total = 0;
			for (unsigned a = 0; a < TS.nagg; a++)
				total += TS.agg[a].ms;
			log_printf("native12: GPU time per list over 600 lists: %.2f ms in all; flushes that waited for the GPU: %.2f per list, %.2f ms of waiting per list; present wait %.2f ms, allocator wait %.2f ms; Present call %.2f ms, submit call %.2f ms, time between presents %.2f ms per list", total / 600.0, TS.waits / 600.0, TS.wait_ms / 600.0, TS.present_ms / 600.0, TS.alloc_ms / 600.0, TS.present_call_ms / 600.0, TS.submit_ms / 600.0, TS.frame_ms / 600.0);
			TS.present_ms = TS.alloc_ms = TS.present_call_ms = TS.submit_ms = TS.frame_ms = 0;
			TS.waits = 0;
			TS.wait_ms = 0;
			for (int r = 0; r < 16; r++) { // (the 16 longest segments: the upscaler's steps among the world's)
				int best = -1;
				for (unsigned a = 0; a < TS.nagg; a++)
					if (TS.agg[a].ms > 0 && (best < 0 || TS.agg[a].ms > TS.agg[best].ms))
						best = (int)a;
				if (best < 0)
					break;
				log_printf("native12:   %-26s %6.2f ms per list, %u segments per list", TS.agg[best].key, TS.agg[best].ms / 600.0, TS.agg[best].count / 600);
				TS.agg[best].ms = 0;
			}
			memset(TS.agg, 0, sizeof(TS.agg));
			TS.nagg = 0;
		}
	}
}

// at the end of a list: the last mark, the resolve of the list's timestamps into a readback slot
static void ts_submit(nat_device *d)
{
	ts_collect(d);
	if (TS.state <= 0 || !TS.n)
		return;
	nat12_gpu_mark(d, "end");
	const int s = (int)(TS.next++ % TS_SLOTS);
	if (TS.slot[s].used) { // the slot is still waiting for its results: this list is not measured
		TS.n = 0;
		return;
	}
	ID3D12GraphicsCommandList_ResolveQueryData(d->list, TS.heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, TS.n, TS.rb[s], 0);
	TS.slot[s].n = TS.n;
	TS.slot[s].fence = d->pending;
	memcpy(TS.slot[s].key, TS.key, sizeof(TS.key[0]) * TS.n);
	TS.slot[s].used = 1;
	TS.n = 0;
}

static struct { // QA (MW2COOP_FRAMETIME=1): what the render thread did instead of waiting for the GPU in the middle of a frame, logged every 10 s from the present
	unsigned kicks, heap_switches, heap_flushes;
	volatile LONG offthread_polls;
	long long cpu[3]; // the upscaler's CPU time (nat12_qa_cpu_add), QueryPerformanceCounter ticks
	unsigned presents;
} QAC;
static int qa_cpu = -1;
unsigned nat12_ring_epoch(nat_device *d) { return d->ring_epoch; }
int nat12_qa_cpu_on(void)
{
	if (qa_cpu < 0)
		qa_cpu = getenv("MW2COOP_FRAMETIME") != NULL;
	return qa_cpu;
}
void nat12_qa_cpu_add(int part, long long ticks)
{
	if (part >= 0 && part < 3)
		QAC.cpu[part] += ticks;
}

static void upload_gpu_wait(nat_device *d);
static void submit(nat_device *d, int wait_idle)
{
	nq_drain(); // (the submit thread replays what is queued: from here the list is used directly)
	// An occlusion query begun in this list and not ended yet (a flush in the middle of a frame: the frame's constants or image tables ran out) is ended here, in the same list:
	// Direct3D 12 wants a query's begin and end in one command list, and the end that came later in the next list made the list invalid and the device was removed with
	// DXGI_ERROR_INVALID_CALL (QA 2026-12-01, Favela in the split screen, which since that day's build fix has one present per engine frame: twice the frame's allocations
	// between two presents, so flushes in the middle of a frame came more often). Its count then has the samples drawn before the flush; its own end call is skipped later.
	for (unsigned i = 0; i < d->qopen_n; i++) {
		struct nat_query *q = d->qopen[i];
		extern void nat12_query_force_end(nat_device *, struct nat_query *);
		nat12_query_force_end(d, q);
	}
	if (d->qopen_n) {
		static int told;
		if (told++ < 3 && nat_log_hook)
			nat_log_hook("native12: a command list was submitted with %u occlusion queries open (a flush in the middle of a frame): they are ended in it", d->qopen_n);
	}
	d->qopen_n = 0;
	// the occlusion queries ended in this list: their results go to the readback buffer
	for (unsigned i = 0; i < d->qended_n; i++) {
		struct nat_query *q = d->qended[i];
		extern void nat12_query_resolve(nat_device *, struct nat_query *);
		nat12_query_resolve(d, q);
	}
	d->qended_n = 0;
	ts_submit(d);
	const HRESULT closed = ID3D12GraphicsCommandList_Close(d->list);
	if (FAILED(closed)) { // (an invalid call recorded in it: executing it removes the device with DXGI_ERROR_INVALID_CALL)
		static int told;
		if (told++ < 5 && nat_log_hook)
			nat_log_hook("native12: the command list could not be closed: hr %08lx (an invalid call was recorded in it)", (unsigned long)closed);
	}
	upload_gpu_wait(d); // the textures this list draws with: their copies are submitted, and the queue waits for them on the GPU
	ID3D12CommandList *l[1] = {(ID3D12CommandList *)d->list};
	ID3D12CommandQueue_ExecuteCommandLists(d->queue, 1, l);
	ID3D12CommandQueue_Signal(d->queue, d->fence, d->pending);
	d->alloc_value[d->fidx] = d->pending;
	d->pending++;
	if (wait_idle) {
		LARGE_INTEGER w0, w1, wf;
		if (TS.state > 0)
			QueryPerformanceCounter(&w0);
		wait_value(d, d->pending - 1);
		if (TS.state > 0) {
			QueryPerformanceCounter(&w1);
			QueryPerformanceFrequency(&wf);
			TS.wait_ms += (double)(w1.QuadPart - w0.QuadPart) * 1000.0 / (double)wf.QuadPart;
			TS.waits++;
		}
	}
}

void nat12_note_commands(nat_device *d) { d->cmds = 1; }

// The commands recorded so far go to the GPU without waiting for it, and the recording goes on in the same list, reset with the same allocator (what that holds stays until the frame's
// allocator is reset after a present); the constants ring and the image tables go on from where they are (the GPU still reads the parts before). Only on the render thread.
void nat12_kick(nat_device *d)
{
	if (!d->cmds)
		return;
	submit(d, 0);
	ID3D12GraphicsCommandList_Reset(d->list, d->alloc[d->fidx], NULL);
	d->list_gen++;
	d->cmds = 0;
	d->heaps_set = 0;
	nq_resume();
	QAC.kicks++;
}

// at the start of a draw: the commands another thread is waiting for are submitted (not while an occlusion query is open: its count would be cut, see submit)
void nat12_kick_if_wanted(nat_device *d)
{
	if (d->kick_wanted && !d->qopen_n) {
		d->kick_wanted = 0;
		nat12_kick(d);
	}
}

void nat12_flush(nat_device *d)
{
	static int count_flushes = -1; // (QA, MW2COOP_FRAMETIME=1: read once)
	if (count_flushes < 0)
		count_flushes = getenv("MW2COOP_FRAMETIME") != NULL;
	if (count_flushes) { // flushes in the middle of a frame wait for the GPU: how many, and from where (rvas of the callers in this DLL, every 10 s when there were any)
		static unsigned n, by_n[6];
		static uintptr_t by[6];
		static ULONGLONG t0;
		const uintptr_t ra = (uintptr_t)__builtin_return_address(0);
		HMODULE me = NULL;
		GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)ra, &me);
		const uintptr_t rva = ra - (uintptr_t)me;
		n++;
		for (int i = 0; i < 6; i++)
			if (by[i] == rva || !by[i]) {
				by[i] = rva;
				by_n[i]++;
				break;
			}
		const ULONGLONG now = GetTickCount64();
		if (!t0)
			t0 = now;
		if (now - t0 >= 10000 && nat_log_hook) {
			nat_log_hook("native12: %u flushes in the middle of frames in %.0f s (callers: %llx x%u, %llx x%u, %llx x%u, %llx x%u)", n, (double)(now - t0) / 1000.0, (unsigned long long)by[0], by_n[0],
						 (unsigned long long)by[1], by_n[1], (unsigned long long)by[2], by_n[2], (unsigned long long)by[3], by_n[3]);
			n = 0;
			t0 = now;
			memset(by, 0, sizeof(by));
			memset(by_n, 0, sizeof(by_n));
		}
	}
	submit(d, 1);
	gc_collect(d, 0);
	begin_list(d);
}

void *nat12_upload_alloc(nat_device *d, unsigned size, D3D12_GPU_VIRTUAL_ADDRESS *gpu)
{
	const UINT64 seg = d->ring_size / NAT12_FRAMES;
	const UINT64 need = ((UINT64)size + 255) & ~255ull;
	if (d->ring_off + need > seg)
		return NULL;
	void *p = d->ring_map + d->ring_seg + d->ring_off;
	*gpu = d->ring_va + d->ring_seg + d->ring_off;
	d->ring_off += need;
	return p;
}

int nat12_srv_alloc(nat_device *d, unsigned count, D3D12_CPU_DESCRIPTOR_HANDLE *cpu, D3D12_GPU_DESCRIPTOR_HANDLE *gpu)
{
	if (d->gsrv_off + count > d->gsrv_seg_size)
		return 0;
	const UINT idx = d->fidx * d->gsrv_seg_size + d->gsrv_off;
	cpu->ptr = d->gsrv.base.ptr + (SIZE_T)idx * d->gsrv.inc;
	gpu->ptr = d->gsrv.gbase.ptr + (UINT64)idx * d->gsrv.inc;
	d->gsrv_off += count;
	return 1;
}

int nat12_sampler_create(nat_device *d, const D3D12_SAMPLER_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE *cpu)
{
	EnterCriticalSection(&d->lock);
	const UINT i = dheap_alloc(&d->smp);
	LeaveCriticalSection(&d->lock);
	if (!i)
		return 0;
	*cpu = dheap_cpu(&d->smp, i);
	ID3D12Device_CreateSampler(d->dev, desc, *cpu);
	return 1;
}

// a table of 16 sampler descriptors in the shader-visible heap, made once for each distinct set of 16 (the heap holds 2048 descriptors)
void nat12_sampler_reset(nat_device *d)
{
	d->n_stbl = 0;
	d->gsmp_next = 0;
	memset(d->stbl_slot, 0, sizeof(d->stbl_slot));
	d->stbl_gen++;
}
unsigned nat12_sampler_generation(const nat_device *d) { return d->stbl_gen; }
static unsigned stbl_hash(const UINT64 *k)
{
	UINT64 h = 1469598103934665603ull;
	for (int i = 0; i < 16; i++)
		h = (h ^ k[i] ^ k[i] >> 29) * 1099511628211ull;
	return (unsigned)(h ^ h >> 32) & 255u;
}

// The current heap's tables are used up (128 sets of 16 samplers: a busy level makes new sets every few frames). The next heap is bound and the commands go on in the same list: the
// draw that asked binds everything again (list_gen). Before, the commands were finished and waited for (nat12_flush + reset, about 55 times a second on Favela, QA 2026-12-01). The
// next heap was used frames ago and is normally free; only when its tables may still be in the commands not submitted yet (all four used up within one list) is the list finished.
void nat12_sampler_full(nat_device *d)
{
	d->gsmp_used[d->gsmp_cur] = d->pending;
	const unsigned next = (d->gsmp_cur + 1) % NAT12_SMP_HEAPS;
	if (d->gsmp_used[next] >= d->pending) {
		QAC.heap_flushes++;
		nat12_flush(d);
		nat12_sampler_reset(d);
		return;
	}
	wait_value(d, d->gsmp_used[next]); // (submitted at least one present ago)
	d->gsmp_cur = next;
	d->gsmp = d->gsmp_h[next];
	nat12_sampler_reset(d);
	d->heaps_set = 0; // (nat12_set_heaps binds the new heap)
	d->list_gen++;
	QAC.heap_switches++;
}

int nat12_sampler_table(nat_device *d, const D3D12_CPU_DESCRIPTOR_HANDLE cpu[16], D3D12_GPU_DESCRIPTOR_HANDLE *gpu)
{
	UINT64 key[16];
	for (int i = 0; i < 16; i++)
		key[i] = cpu[i].ptr;
	unsigned s = stbl_hash(key);
	for (; d->stbl_slot[s]; s = (s + 1) & 255u) {
		const UINT t = d->stbl_slot[s] - 1u;
		if (!memcmp(d->stbl[t].key, key, sizeof(key))) {
			gpu->ptr = d->gsmp.gbase.ptr + (UINT64)d->stbl[t].idx * d->gsmp.inc;
			return 1;
		}
	}
	if (d->n_stbl >= sizeof(d->stbl) / sizeof(d->stbl[0]) || d->gsmp_next + 16 > d->gsmp.cap)
		return 0;
	d->stbl_slot[s] = (unsigned char)(d->n_stbl + 1); // (128 tables in 256 slots: an empty one is always found)
	D3D12_CPU_DESCRIPTOR_HANDLE dst = {d->gsmp.base.ptr + (SIZE_T)d->gsmp_next * d->gsmp.inc};
	for (int i = 0; i < 16; i++) {
		D3D12_CPU_DESCRIPTOR_HANDLE one = {dst.ptr + (SIZE_T)i * d->gsmp.inc};
		ID3D12Device_CopyDescriptorsSimple(d->dev, 1, one, cpu[i], D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
	}
	memcpy(d->stbl[d->n_stbl].key, key, sizeof(key));
	d->stbl[d->n_stbl].idx = d->gsmp_next;
	gpu->ptr = d->gsmp.gbase.ptr + (UINT64)d->gsmp_next * d->gsmp.inc;
	d->n_stbl++;
	d->gsmp_next += 16;
	return 1;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ resources
static ID3D12Resource *make_buffer(nat_device *d, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state)
{
	D3D12_HEAP_PROPERTIES hp = {heap, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
	D3D12_RESOURCE_DESC rd = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, size ? size : 256, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
	ID3D12Resource *r = NULL;
	if (FAILED(ID3D12Device_CreateCommittedResource(d->dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, state, NULL, &IID_ID3D12Resource, (void **)&r)))
		return NULL;
	return r;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ images
typedef struct {
	DXGI_FORMAT dxgi, srv, srgb;
	int expand;
	int block;
	int bpp;
	int depth;
} fmt_t;

static int fmt_info(unsigned f, fmt_t *o)
{
	memset(o, 0, sizeof(*o));
	switch (f) {
	case 21: o->dxgi = DXGI_FORMAT_B8G8R8A8_TYPELESS; o->srv = DXGI_FORMAT_B8G8R8A8_UNORM; o->srgb = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; o->bpp = 4; return 1;
	case 22: o->dxgi = DXGI_FORMAT_B8G8R8X8_TYPELESS; o->srv = DXGI_FORMAT_B8G8R8X8_UNORM; o->srgb = DXGI_FORMAT_B8G8R8X8_UNORM_SRGB; o->bpp = 4; return 1;
	case 0x31545844: o->dxgi = DXGI_FORMAT_BC1_TYPELESS; o->srv = DXGI_FORMAT_BC1_UNORM; o->srgb = DXGI_FORMAT_BC1_UNORM_SRGB; o->block = 8; return 1;
	case 0x33545844: o->dxgi = DXGI_FORMAT_BC2_TYPELESS; o->srv = DXGI_FORMAT_BC2_UNORM; o->srgb = DXGI_FORMAT_BC2_UNORM_SRGB; o->block = 16; return 1;
	case 0x35545844: o->dxgi = DXGI_FORMAT_BC3_TYPELESS; o->srv = DXGI_FORMAT_BC3_UNORM; o->srgb = DXGI_FORMAT_BC3_UNORM_SRGB; o->block = 16; return 1;
	case 28: o->dxgi = o->srv = DXGI_FORMAT_A8_UNORM; o->bpp = 1; return 1;
	case 50: o->dxgi = DXGI_FORMAT_B8G8R8A8_TYPELESS; o->srv = DXGI_FORMAT_B8G8R8A8_UNORM; o->expand = 1; o->bpp = 1; return 1;
	case 51: o->dxgi = DXGI_FORMAT_B8G8R8A8_TYPELESS; o->srv = DXGI_FORMAT_B8G8R8A8_UNORM; o->expand = 2; o->bpp = 2; return 1;
	case 113: o->dxgi = o->srv = DXGI_FORMAT_R16G16B16A16_FLOAT; o->bpp = 8; return 1;
	case 116: o->dxgi = o->srv = DXGI_FORMAT_R32G32B32A32_FLOAT; o->bpp = 16; return 1;
	case 111: o->dxgi = o->srv = DXGI_FORMAT_R16_FLOAT; o->bpp = 2; return 1;
	case 112: o->dxgi = o->srv = DXGI_FORMAT_R16G16_FLOAT; o->bpp = 4; return 1;
	case 114: o->dxgi = o->srv = DXGI_FORMAT_R32_FLOAT; o->bpp = 4; return 1;
	case 115: o->dxgi = o->srv = DXGI_FORMAT_R32G32_FLOAT; o->bpp = 8; return 1;
	case 34: o->dxgi = o->srv = DXGI_FORMAT_R16G16_UNORM; o->bpp = 4; return 1;
	case 36: o->dxgi = o->srv = DXGI_FORMAT_R16G16B16A16_UNORM; o->bpp = 8; return 1;
	case 31: o->dxgi = o->srv = DXGI_FORMAT_R10G10B10A2_UNORM; o->bpp = 4; return 1;
	case 0x5a544e49: case 75: case 77: o->dxgi = DXGI_FORMAT_R24G8_TYPELESS; o->srv = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; o->bpp = 4; o->depth = 1; return 1;
	case 80: case 70: o->dxgi = DXGI_FORMAT_R16_TYPELESS; o->srv = DXGI_FORMAT_R16_UNORM; o->bpp = 2; o->depth = 1; return 1;
	case 0x4c4c554e: o->dxgi = DXGI_FORMAT_B8G8R8A8_TYPELESS; o->srv = DXGI_FORMAT_B8G8R8A8_UNORM; o->bpp = 4; return 1;
	}
	return 0;
}

// An image starts with a Direct3D 9 style vtable (Release +0x10, AddRef +0x8) for the engine's unload code that releases the stored pointer itself.
static void *image_vt[4];
static long image_nop(void *self)
{
	(void)self;
	return 0;
}
static long image_release(void *self);
static long image_addref(void *self);

struct nat_image {
	void **vt;
	int refs;
	nat_device *dev;
	nat_image_desc desc;
	fmt_t f;
	ID3D12Resource *res;
	UINT srv, srv_srgb, rtv, rtv_srgb, dsv; // descriptor indices + 1 (0 = none)
	D3D12_RESOURCE_STATES state;
	int tracked; // a render target or depth image: its state is transitioned explicitly
	unsigned levels, samples;
	DXGI_FORMAT dsv_fmt;
};

static void image_views(nat_device *d, nat_image *im)
{
	const nat_image_desc *desc = &im->desc;
	const int rt = (desc->flags & NAT_RENDER_TARGET) != 0, ds = (desc->flags & NAT_DEPTH) != 0 && desc->kind == NAT_IMAGE_2D;
	if (im->samples > 1 && ds) { // the multisampled scene depth: a Texture2DMS view (the SSAO pass reads sample 0)
		D3D12_SHADER_RESOURCE_VIEW_DESC sd = {0};
		sd.Format = im->f.srv;
		sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
		EnterCriticalSection(&d->lock);
		im->srv = dheap_alloc(&d->srv);
		LeaveCriticalSection(&d->lock);
		if (im->srv)
			ID3D12Device_CreateShaderResourceView(d->dev, im->res, &sd, dheap_cpu(&d->srv, im->srv));
	} else if (im->samples == 1) {
		D3D12_SHADER_RESOURCE_VIEW_DESC sd = {0};
		sd.Format = im->f.srv;
		sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		if (desc->kind == NAT_IMAGE_CUBE) {
			sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
			sd.TextureCube.MipLevels = im->levels;
		} else if (desc->kind == NAT_IMAGE_VOLUME) {
			sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
			sd.Texture3D.MipLevels = im->levels;
		} else {
			sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			sd.Texture2D.MipLevels = im->levels;
		}
		EnterCriticalSection(&d->lock);
		im->srv = dheap_alloc(&d->srv);
		if (im->f.srgb)
			im->srv_srgb = dheap_alloc(&d->srv);
		LeaveCriticalSection(&d->lock);
		if (im->srv)
			ID3D12Device_CreateShaderResourceView(d->dev, im->res, &sd, dheap_cpu(&d->srv, im->srv));
		if (im->srv_srgb) {
			sd.Format = im->f.srgb;
			ID3D12Device_CreateShaderResourceView(d->dev, im->res, &sd, dheap_cpu(&d->srv, im->srv_srgb));
		}
	}
	if (rt) {
		D3D12_RENDER_TARGET_VIEW_DESC rd = {0};
		rd.Format = im->f.srv;
		rd.ViewDimension = im->samples > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
		EnterCriticalSection(&d->lock);
		im->rtv = dheap_alloc(&d->rtv);
		if (im->f.srgb)
			im->rtv_srgb = dheap_alloc(&d->rtv);
		LeaveCriticalSection(&d->lock);
		if (im->rtv)
			ID3D12Device_CreateRenderTargetView(d->dev, im->res, &rd, dheap_cpu(&d->rtv, im->rtv));
		if (im->rtv_srgb) {
			rd.Format = im->f.srgb;
			ID3D12Device_CreateRenderTargetView(d->dev, im->res, &rd, dheap_cpu(&d->rtv, im->rtv_srgb));
		}
	}
	if (ds) {
		D3D12_DEPTH_STENCIL_VIEW_DESC dd = {0};
		dd.Format = im->dsv_fmt;
		dd.ViewDimension = im->samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
		EnterCriticalSection(&d->lock);
		im->dsv = dheap_alloc(&d->dsv);
		LeaveCriticalSection(&d->lock);
		if (im->dsv)
			ID3D12Device_CreateDepthStencilView(d->dev, im->res, &dd, dheap_cpu(&d->dsv, im->dsv));
	}
}

static unsigned mips_of(unsigned w, unsigned h, unsigned d)
{
	unsigned n = 1;
	while (w > 1 || h > 1 || d > 1) {
		w = w > 1 ? w >> 1 : 1;
		h = h > 1 ? h >> 1 : 1;
		d = d > 1 ? d >> 1 : 1;
		n++;
	}
	return n;
}

nat_image *nat_image_create(nat_device *d, const nat_image_desc *desc)
{
	fmt_t f;
	if (!fmt_info(desc->d3d9_format, &f))
		return NULL;
	nat_image *im = calloc(1, sizeof(*im));
	if (!image_vt[0]) {
		image_vt[0] = image_vt[3] = (void *)image_nop;
		image_vt[1] = (void *)image_addref;
		image_vt[2] = (void *)image_release;
	}
	im->vt = image_vt;
	im->refs = 1;
	im->dev = d;
	im->desc = *desc;
	im->f = f;
	const int rt = (desc->flags & NAT_RENDER_TARGET) != 0, ds = (desc->flags & NAT_DEPTH) != 0 && desc->kind == NAT_IMAGE_2D;
	im->levels = desc->levels ? desc->levels : mips_of(desc->w, desc->h, desc->kind == NAT_IMAGE_VOLUME ? desc->d : 1);
	im->samples = rt || ds ? (unsigned)(desc->msaa > 1 ? desc->msaa : 1) : 1;
	im->tracked = rt || ds;
	im->dsv_fmt = f.dxgi == DXGI_FORMAT_R16_TYPELESS ? DXGI_FORMAT_D16_UNORM : DXGI_FORMAT_D24_UNORM_S8_UINT;
	D3D12_HEAP_PROPERTIES hp = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
	D3D12_RESOURCE_DESC rd = {0};
	rd.Dimension = desc->kind == NAT_IMAGE_VOLUME ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	rd.Width = desc->w;
	rd.Height = desc->kind == NAT_IMAGE_CUBE ? desc->w : desc->h;
	rd.DepthOrArraySize = (UINT16)(desc->kind == NAT_IMAGE_CUBE ? 6 : desc->kind == NAT_IMAGE_VOLUME ? (desc->d ? desc->d : 1) : 1);
	rd.MipLevels = (UINT16)im->levels;
	rd.Format = f.dxgi;
	rd.SampleDesc.Count = im->samples;
	rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	if (rt)
		rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	if (ds)
		rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
	im->state = D3D12_RESOURCE_STATE_COMMON;
	if (FAILED(ID3D12Device_CreateCommittedResource(d->dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, NULL, &IID_ID3D12Resource, (void **)&im->res))) {
		free(im);
		return NULL;
	}
	image_views(d, im);
	return im;
}

void nat_image_addref(nat_image *i)
{
	if (i)
		i->refs++;
}

void nat_image_destroy(nat_image *i)
{
	if (!i)
		return;
	if (--i->refs > 0)
		return;
	nat_device *d = i->dev;
	EnterCriticalSection(&d->lock);
	dheap_free(&d->srv, i->srv);
	dheap_free(&d->srv, i->srv_srgb);
	dheap_free(&d->rtv, i->rtv);
	dheap_free(&d->rtv, i->rtv_srgb);
	dheap_free(&d->dsv, i->dsv);
	LeaveCriticalSection(&d->lock);
	gc_add(d, i->res);
	free(i);
}
static long image_release(void *self)
{
	nat_image_destroy((nat_image *)self);
	return 0;
}
static long image_addref(void *self)
{
	nat_image_addref((nat_image *)self);
	return 0;
}

// -- uploads: a copy queue. The data of a level goes into a persistently mapped upload buffer (no buffer made and no GPU wait per level: 20000 levels in a level load took 18 s that way),
// the copies are recorded on one copy list and submitted when the buffer is full or when the main queue is about to execute (upload_gpu_wait, which makes the main queue wait for them on the GPU).
#define UP_ARENA (32u << 20)
static ID3D12Resource *make_buffer(nat_device *d, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state);
static int copy_queue_init(nat_device *d)
{
	D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_COPY, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
	if (FAILED(ID3D12Device_CreateCommandQueue(d->dev, &qd, &IID_ID3D12CommandQueue, (void **)&d->cqueue)))
		return 0;
	for (int i = 0; i < 8; i++)
		if (FAILED(ID3D12Device_CreateCommandAllocator(d->dev, D3D12_COMMAND_LIST_TYPE_COPY, &IID_ID3D12CommandAllocator, (void **)&d->ca_ring[i])))
			return 0;
	d->calloc_ = d->ca_ring[0];
	if (FAILED(ID3D12Device_CreateCommandList(d->dev, 0, D3D12_COMMAND_LIST_TYPE_COPY, d->calloc_, NULL, &IID_ID3D12GraphicsCommandList, (void **)&d->clist)))
		return 0;
	ID3D12GraphicsCommandList_Close(d->clist);
	if (FAILED(ID3D12Device_CreateFence(d->dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&d->cfence)))
		return 0;
	d->cevent = CreateEventA(NULL, FALSE, FALSE, NULL);
	for (int i = 0; i < 2; i++) { // (a failure leaves the buffers NULL: uploads then go the slow synchronous way)
		d->up_buf[i] = make_buffer(d, UP_ARENA, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
		if (d->up_buf[i]) {
			D3D12_RANGE none = {0, 0};
			ID3D12Resource_Map(d->up_buf[i], 0, &none, (void **)&d->up_map[i]);
		}
	}
	return d->cevent != NULL;
}

static int nat_image_upload_impl(nat_image *i, unsigned face, unsigned level, const void *data, unsigned row_pitch, unsigned slice_pitch);
int nat_image_upload(nat_image *i, unsigned face, unsigned level, const void *data, unsigned row_pitch, unsigned slice_pitch)
{
	return nat_image_upload_impl(i, face, level, data, row_pitch, slice_pitch);
}

int nat_image_upload_box(nat_image *i, const void *data, unsigned row_pitch, unsigned slice_pitch, unsigned x0, unsigned y0, unsigned z0, unsigned x1, unsigned y1, unsigned z1)
{
	(void)x0, (void)y0, (void)z0, (void)x1, (void)y1, (void)z1; // (the whole level: the copy runs on the GPU's copy queue and does not hold the frame up)
	return nat_image_upload_impl(i, 0, 0, data, row_pitch, slice_pitch);
}

static void cpu_wait_copy(nat_device *d, UINT64 v)
{
	if (ID3D12Fence_GetCompletedValue(d->cfence) < v) {
		ID3D12Fence_SetEventOnCompletion(d->cfence, v, d->cevent);
		WaitForSingleObject(d->cevent, INFINITE);
	}
}

// submits the copies recorded so far (ccs held)
static void upload_submit(nat_device *d)
{
	if (!d->ca_open)
		return;
	ID3D12GraphicsCommandList_Close(d->clist);
	// Copies made while the game runs (the model lighting volume, the film planes, the console) go over an image the frames already submitted may
	// still sample: the copy queue waits on the GPU for the last submitted frame first (audit 2026-11-18, DX F5). The direct queue waits for the
	// copies in turn (upload_gpu_wait), on later values, so nothing waits in a circle; the CPU never waits here.
	const UINT64 submitted = d->pending > 1 ? d->pending - 1 : 0;
	if (submitted)
		ID3D12CommandQueue_Wait(d->cqueue, d->fence, submitted);
	ID3D12CommandList *l[1] = {(ID3D12CommandList *)d->clist};
	ID3D12CommandQueue_ExecuteCommandLists(d->cqueue, 1, l);
	const UINT64 v = ++d->cvalue;
	ID3D12CommandQueue_Signal(d->cqueue, d->cfence, v);
	d->ca_val[d->ca_cur] = v;
	d->up_fv[d->up_cur] = v;
	d->up_wait = v;
	d->ca_open = 0;
}

static void upload_gpu_wait(nat_device *d)
{
	EnterCriticalSection(&d->ccs);
	upload_submit(d);
	if (d->up_wait > d->up_waited) {
		ID3D12CommandQueue_Wait(d->queue, d->cfence, d->up_wait);
		d->up_waited = d->up_wait;
	}
	LeaveCriticalSection(&d->ccs);
}

// (ccs held) need bytes in the current upload buffer and an open copy list: the offset to write at (the caller adds need to up_off)
static UINT64 upload_reserve(nat_device *d, UINT64 need)
{
	if (d->up_off + need > UP_ARENA) { // this buffer is full: submit what is recorded and go on in the other one (when its copies are done)
		upload_submit(d);
		d->up_cur ^= 1;
		d->up_off = 0;
		cpu_wait_copy(d, d->up_fv[d->up_cur]);
	}
	if (!d->ca_open) { // a command allocator whose copies are done
		const unsigned idx = d->ca_next++ & 7;
		cpu_wait_copy(d, d->ca_val[idx]);
		ID3D12CommandAllocator_Reset(d->ca_ring[idx]);
		ID3D12GraphicsCommandList_Reset(d->clist, d->ca_ring[idx], NULL);
		d->ca_cur = idx;
		d->ca_open = 1;
	}
	return d->up_off;
}

static int nat_image_upload_sync(nat_image *i, unsigned face, unsigned level, const void *data, unsigned row_pitch, unsigned slice_pitch);
static int nat_image_upload_impl(nat_image *i, unsigned face, unsigned level, const void *data, unsigned row_pitch, unsigned slice_pitch)
{
	if (!i || level >= i->levels || (i->desc.kind == NAT_IMAGE_CUBE && face > 5))
		return 0;
	nat_device *d = i->dev;
	if (!d->up_map[0] || !d->up_map[1])
		return nat_image_upload_sync(i, face, level, data, row_pitch, slice_pitch);
	const unsigned w = i->desc.w >> level ? i->desc.w >> level : 1, h = i->desc.h >> level ? i->desc.h >> level : 1;
	const unsigned dl = i->desc.kind == NAT_IMAGE_VOLUME ? (i->desc.d >> level ? i->desc.d >> level : 1) : 1;
	const UINT sub = (UINT)(i->desc.kind == NAT_IMAGE_CUBE ? level + face * i->levels : level);
	D3D12_RESOURCE_DESC rd = ID3D12Resource_GetDesc(i->res);
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
	UINT rows = 0;
	UINT64 rowsize = 0, total = 0;
	ID3D12Device_GetCopyableFootprints(d->dev, &rd, sub, 1, 0, &fp, &rows, &rowsize, &total);
	const UINT64 need = (total + 511) & ~(UINT64)511;
	if (need > UP_ARENA)
		return nat_image_upload_sync(i, face, level, data, row_pitch, slice_pitch); // (a level bigger than a buffer)
	uint32_t *tmp = NULL;
	if (i->f.expand) {
		tmp = malloc((size_t)w * h * dl * 4);
		const uint8_t *src = data;
		const unsigned unit = i->f.expand == 1 ? 1 : 2;
		for (unsigned z = 0; z < dl; z++)
			for (unsigned y = 0; y < h; y++)
				for (unsigned x = 0; x < w; x++) {
					const uint8_t *s = src + (size_t)z * slice_pitch + (size_t)y * row_pitch + (size_t)x * unit;
					const uint32_t lum = s[0], a = unit == 1 ? 255 : s[1];
					tmp[((size_t)z * h + y) * w + x] = a << 24 | lum << 16 | lum << 8 | lum;
				}
		data = tmp;
		row_pitch = w * 4;
		slice_pitch = w * h * 4;
	}
	EnterCriticalSection(&d->ccs);
	const UINT64 off = upload_reserve(d, need);
	ID3D12Device_GetCopyableFootprints(d->dev, &rd, sub, 1, off, &fp, &rows, &rowsize, &total);
	uint8_t *map = d->up_map[d->up_cur] + off;
	const uint8_t *src = data;
	for (unsigned z = 0; z < fp.Footprint.Depth; z++)
		for (unsigned r = 0; r < rows; r++)
			memcpy(map + (size_t)z * fp.Footprint.RowPitch * rows + (size_t)r * fp.Footprint.RowPitch, src + (size_t)z * slice_pitch + (size_t)r * row_pitch, (size_t)rowsize);
	D3D12_TEXTURE_COPY_LOCATION dst = {0}, sl = {0};
	dst.pResource = i->res;
	dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	dst.SubresourceIndex = sub;
	sl.pResource = d->up_buf[d->up_cur];
	sl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	sl.PlacedFootprint = fp;
	ID3D12GraphicsCommandList_CopyTextureRegion(d->clist, &dst, 0, 0, 0, &sl, NULL);
	d->up_off = off + need;
	LeaveCriticalSection(&d->ccs);
	free(tmp);
	return 1;
}

static int nat_image_upload_sync(nat_image *i, unsigned face, unsigned level, const void *data, unsigned row_pitch, unsigned slice_pitch)
{
	if (!i || level >= i->levels || (i->desc.kind == NAT_IMAGE_CUBE && face > 5))
		return 0;
	nat_device *d = i->dev;
	const unsigned w = i->desc.w >> level ? i->desc.w >> level : 1, h = i->desc.h >> level ? i->desc.h >> level : 1;
	const unsigned dl = i->desc.kind == NAT_IMAGE_VOLUME ? (i->desc.d >> level ? i->desc.d >> level : 1) : 1;
	const UINT sub = (UINT)(i->desc.kind == NAT_IMAGE_CUBE ? level + face * i->levels : level);
	uint32_t *tmp = NULL;
	if (i->f.expand) {
		tmp = malloc((size_t)w * h * dl * 4);
		const uint8_t *src = data;
		const unsigned unit = i->f.expand == 1 ? 1 : 2;
		for (unsigned z = 0; z < dl; z++)
			for (unsigned y = 0; y < h; y++)
				for (unsigned x = 0; x < w; x++) {
					const uint8_t *s = src + (size_t)z * slice_pitch + (size_t)y * row_pitch + (size_t)x * unit;
					const uint32_t lum = s[0], a = unit == 1 ? 255 : s[1];
					tmp[((size_t)z * h + y) * w + x] = a << 24 | lum << 16 | lum << 8 | lum;
				}
		data = tmp;
		row_pitch = w * 4;
		slice_pitch = w * h * 4;
	}
	D3D12_RESOURCE_DESC rd = {0};
	rd = ID3D12Resource_GetDesc(i->res);
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
	UINT rows = 0;
	UINT64 rowsize = 0, total = 0;
	ID3D12Device_GetCopyableFootprints(d->dev, &rd, sub, 1, 0, &fp, &rows, &rowsize, &total);
	ID3D12Resource *up = make_buffer(d, total, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
	if (!up) {
		free(tmp);
		return 0;
	}
	uint8_t *map = NULL;
	D3D12_RANGE none = {0, 0};
	ID3D12Resource_Map(up, 0, &none, (void **)&map);
	const uint8_t *src = data;
	for (unsigned z = 0; z < fp.Footprint.Depth; z++)
		for (unsigned r = 0; r < rows; r++)
			memcpy(map + (size_t)z * fp.Footprint.RowPitch * rows + (size_t)r * fp.Footprint.RowPitch, src + (size_t)z * slice_pitch + (size_t)r * row_pitch, (size_t)rowsize);
	ID3D12Resource_Unmap(up, 0, NULL);
	EnterCriticalSection(&d->ccs);
	upload_submit(d);
	cpu_wait_copy(d, d->cvalue); // (the batched copies, then this one alone)
	ID3D12CommandAllocator_Reset(d->calloc_);
	ID3D12GraphicsCommandList_Reset(d->clist, d->calloc_, NULL);
	D3D12_TEXTURE_COPY_LOCATION dst = {0}, sl = {0};
	dst.pResource = i->res;
	dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	dst.SubresourceIndex = sub;
	sl.pResource = up;
	sl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	sl.PlacedFootprint = fp;
	ID3D12GraphicsCommandList_CopyTextureRegion(d->clist, &dst, 0, 0, 0, &sl, NULL);
	ID3D12GraphicsCommandList_Close(d->clist);
	if (d->pending > 1) // (as upload_submit: not over an image the submitted frames may still sample)
		ID3D12CommandQueue_Wait(d->cqueue, d->fence, d->pending - 1);
	ID3D12CommandList *l[1] = {(ID3D12CommandList *)d->clist};
	ID3D12CommandQueue_ExecuteCommandLists(d->cqueue, 1, l);
	const UINT64 v = ++d->cvalue;
	ID3D12CommandQueue_Signal(d->cqueue, d->cfence, v);
	if (ID3D12Fence_GetCompletedValue(d->cfence) < v) {
		ID3D12Fence_SetEventOnCompletion(d->cfence, v, d->cevent);
		WaitForSingleObject(d->cevent, INFINITE);
	}
	LeaveCriticalSection(&d->ccs);
	ID3D12Resource_Release(up);
	free(tmp);
	return 1;
}

int nat_image_is_depth(const nat_image *i) { return i && (i->desc.flags & NAT_DEPTH) != 0; }
void *nat_image_srv(nat_image *i, int srgb) { (void)i; (void)srgb; return NULL; }
void *nat_image_rtv(nat_image *i, int srgb) { (void)i; (void)srgb; return NULL; }
void *nat_image_dsv(nat_image *i) { (void)i; return NULL; }
void *nat_image_resource(nat_image *i) { return i->res; }
void nat_image_size(const nat_image *i, unsigned *w, unsigned *h, unsigned *samples)
{
	*w = i->desc.w;
	*h = i->desc.h;
	*samples = i->samples;
}
unsigned nat_image_dxgi_format(const nat_image *i) { return (unsigned)i->f.dxgi; }
unsigned nat_image_levels(const nat_image *i) { return i->levels; }

D3D12_CPU_DESCRIPTOR_HANDLE nat12_image_srv(nat_image *i, int srgb)
{
	return dheap_cpu(&i->dev->srv, srgb && i->srv_srgb ? i->srv_srgb : i->srv);
}
D3D12_CPU_DESCRIPTOR_HANDLE nat12_image_rtv(nat_image *i, int srgb) { return dheap_cpu(&i->dev->rtv, srgb && i->rtv_srgb ? i->rtv_srgb : i->rtv); }
D3D12_CPU_DESCRIPTOR_HANDLE nat12_image_dsv(nat_image *i) { return dheap_cpu(&i->dev->dsv, i->dsv); }
int nat12_image_has_rtv(const nat_image *i) { return i && i->rtv != 0; }
int nat12_image_has_dsv(const nat_image *i) { return i && i->dsv != 0; }
int nat12_image_has_srv(const nat_image *i) { return i && i->srv != 0; }
DXGI_FORMAT nat12_image_rtv_format(const nat_image *i, int srgb) { return srgb && i->rtv_srgb ? i->f.srgb : i->f.srv; }
DXGI_FORMAT nat12_image_dsv_format(const nat_image *i) { return i->dsv_fmt; }
DXGI_FORMAT nat12_image_resource_format(const nat_image *i) { return i->f.dxgi; }
ID3D12Resource *nat12_image_res(nat_image *i) { return i->res; }
int nat12_image_kind(const nat_image *i) { return i->desc.kind; }

void nat12_image_transition(nat_device *d, nat_image *i, D3D12_RESOURCE_STATES state)
{
	if (!i || !i->tracked || i->state == state)
		return;
	D3D12_RESOURCE_BARRIER b = {0};
	b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	b.Transition.pResource = i->res;
	b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	b.Transition.StateBefore = i->state;
	b.Transition.StateAfter = state;
	NQ_ResourceBarrier(d->list, 1, &b);
	d->cmds = 1;
	i->state = state;
}

D3D12_CPU_DESCRIPTOR_HANDLE nat12_null_srv(nat_device *d) { return dheap_cpu(&d->srv, d->null_srv); }

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the scene targets
nat_image *nat12_scene_image(nat_device *d) { return d->scene; }
nat_image *nat12_scene_depth_image(nat_device *d) { return d->depth; }
nat_image *nat12_scene_resolved_image(nat_device *d) { return d->resolved; }
void *nat_scene_resource(nat_device *d) { return d->scene ? d->scene->res : NULL; }
unsigned nat_scene_samples(const nat_device *d) { return d->samples; }
void *nat_scene_rtv(nat_device *d) { (void)d; return NULL; }
void *nat_scene_rtv_srgb(nat_device *d) { (void)d; return NULL; }
void *nat_scene_dsv(nat_device *d) { (void)d; return NULL; }
void *nat_scene_srv(nat_device *d) { (void)d; return NULL; }

static void release_scene(nat_device *d)
{
	nat_image_destroy(d->scene);
	nat_image_destroy(d->depth);
	nat_image_destroy(d->resolved);
	d->scene = d->depth = d->resolved = NULL;
	nat_image_destroy(d->up_img[0]);
	nat_image_destroy(d->up_img[1]);
	d->up_img[0] = d->up_img[1] = NULL;
	d->up_done = 0;
	d->up_global = 0;
	for (UINT i = 0; i < NAT12_FRAMES; i++)
		REL(d->back[i]);
}

static int build_scene(nat_device *d, char *err, size_t err_size)
{
	d->nback = NAT12_FRAMES;
	for (UINT i = 0; i < NAT12_FRAMES; i++) {
		HRESULT hr = IDXGISwapChain3_GetBuffer(d->swap, i, &IID_ID3D12Resource, (void **)&d->back[i]);
		if (FAILED(hr)) {
			set_err(err, err_size, "swap chain buffer: %lx", (unsigned long)hr);
			return 0;
		}
	}
	nat_image_desc sd = {NAT_IMAGE_2D, d->p.width, d->p.height, 1, 1, 21, NAT_RENDER_TARGET, (int)d->samples};
	d->scene = nat_image_create(d, &sd);
	nat_image_desc dd = {NAT_IMAGE_2D, d->p.width, d->p.height, 1, 1, 75, NAT_DEPTH, (int)d->samples};
	d->depth = nat_image_create(d, &dd);
	if (d->samples > 1) {
		nat_image_desc rr = {NAT_IMAGE_2D, d->p.width, d->p.height, 1, 1, 21, NAT_RENDER_TARGET, 0};
		d->resolved = nat_image_create(d, &rr);
	}
	if (!d->scene || !d->depth || (d->samples > 1 && !d->resolved)) {
		set_err(err, err_size, "scene targets %lu", 0);
		return 0;
	}
	return 1;
}

static unsigned pick_samples(nat_device *d, int wanted)
{
	for (unsigned s = wanted >= 8 ? 8 : wanted >= 4 ? 4 : wanted >= 2 ? 2 : 1; s > 1; s >>= 1) {
		D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q = {DXGI_FORMAT_B8G8R8A8_UNORM, s, D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0};
		if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q))) && q.NumQualityLevels > 0)
			return s;
	}
	return 1;
}

static void fill_caps(nat_device *d)
{
	nat_caps *c = &d->caps;
	memset(c, 0, sizeof(*c));
	c->dynamic_textures = 1;
	c->aniso_min_mag = 1;
	c->max_aniso = 16;
	c->max_texture = 16384;
	c->max_units = 16;
	c->clip_planes = 6;
	c->slope_scale_bias = 1;
	c->mip_cube = 1;
	c->hw_shadow_depth = 1;
	c->msaa_max = (int)pick_samples(d, 8);
	c->desktop_w = (unsigned)GetSystemMetrics(SM_CXSCREEN);
	c->desktop_h = (unsigned)GetSystemMetrics(SM_CYSCREEN);
	IDXGIAdapter1 *ad = NULL;
	const LUID luid = ID3D12Device_GetAdapterLuid(d->dev); // the adapter the device was made on (a laptop's driver may give another one than the first of the list)
	if (FAILED(IDXGIFactory4_EnumAdapterByLuid(d->factory, luid, &IID_IDXGIAdapter1, (void **)&ad)))
		ad = NULL;
	if (ad || (SUCCEEDED(IDXGIFactory4_EnumAdapters1(d->factory, 0, &ad)) && ad)) {
		DXGI_ADAPTER_DESC1 desc;
		if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &desc))) {
			WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, c->adapter, sizeof(c->adapter), NULL, NULL);
			c->vram_mb = (unsigned)(desc.DedicatedVideoMemory >> 20);
			c->vendor = desc.VendorId;
			c->device_id = desc.DeviceId;
		}
		IDXGIOutput *out = NULL;
		if (SUCCEEDED(IDXGIAdapter1_EnumOutputs(ad, 0, &out)) && out) {
			DXGI_OUTPUT_DESC od;
			if (SUCCEEDED(IDXGIOutput_GetDesc(out, &od))) {
				c->desktop_w = (unsigned)(od.DesktopCoordinates.right - od.DesktopCoordinates.left);
				c->desktop_h = (unsigned)(od.DesktopCoordinates.bottom - od.DesktopCoordinates.top);
			}
			IDXGIOutput_Release(out);
		}
		IDXGIAdapter1_Release(ad);
	}
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the device
static void hdr_setup(nat_device *d);

static int create_swap(nat_device *d, char *err, size_t err_size)
{
	DXGI_SWAP_CHAIN_DESC1 sc = {0};
	sc.Width = BW(d);
	sc.Height = BH(d);
	sc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sc.SampleDesc.Count = 1;
	sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sc.BufferCount = NAT12_FRAMES;
	sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	d->tearing = ns_tearing_supported((IUnknown *)d->factory);
	sc.Flags = ns_swap_flags(d->tearing);
	IDXGISwapChain1 *s1 = NULL;
	HRESULT hr = IDXGIFactory4_CreateSwapChainForHwnd(d->factory, (IUnknown *)d->queue, d->hwnd, &sc, NULL, NULL, &s1);
	if (FAILED(hr)) {
		set_err(err, err_size, "CreateSwapChainForHwnd: %lx", (unsigned long)hr);
		return 0;
	}
	hr = IDXGISwapChain1_QueryInterface(s1, &IID_IDXGISwapChain3, (void **)&d->swap);
	IDXGISwapChain1_Release(s1);
	if (FAILED(hr)) {
		set_err(err, err_size, "IDXGISwapChain3: %lx", (unsigned long)hr);
		return 0;
	}
	d->waitable = ns_waitable((IUnknown *)d->swap, d->p.low_latency ? 1 : 2);
	IDXGIFactory4_MakeWindowAssociation(d->factory, d->hwnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
	d->up_on = d->p.out_width != 0 && (d->p.out_width != d->p.width || d->p.out_height != d->p.height || d->p.up_same);
	if (d->p.hdr)
		hdr_setup(d);
	return 1;
}

// A removed device (a GPU fault or hang, TDR): the reason is logged once; with MW2COOP_DRED=1 (set before the device is made: Direct3D 12's Device Removed Extended Data, part of
// the runtime, no SDK layers needed) also the command lists the GPU had not finished, their last operations (D3D12_AUTO_BREADCRUMB_OP numbers: 3 draw, 4 indexed draw, 6 dispatch,
// 8 copy region, 9 copy resource, 11 resolve, 12 clear, 15 barrier) and the page fault's address with the resources near it (QA 2026-12-01: the device was lost on Favela in the
// split screen with FSR 3, and nothing said why).
static int dred_on;
static void dred_enable(void)
{
	if (!getenv("MW2COOP_DRED"))
		return;
	ID3D12DeviceRemovedExtendedDataSettings *s = NULL;
	if (SUCCEEDED(D3D12GetDebugInterface(&IID_ID3D12DeviceRemovedExtendedDataSettings, (void **)&s)) && s) {
		ID3D12DeviceRemovedExtendedDataSettings_SetAutoBreadcrumbsEnablement(s, D3D12_DRED_ENABLEMENT_FORCED_ON);
		ID3D12DeviceRemovedExtendedDataSettings_SetPageFaultEnablement(s, D3D12_DRED_ENABLEMENT_FORCED_ON);
		ID3D12DeviceRemovedExtendedDataSettings_Release(s);
		dred_on = 1;
	}
	if (nat_log_hook)
		nat_log_hook("native12: DRED (breadcrumbs, page faults) %s", dred_on ? "on" : "could not be switched on");
}
void nat12_report_removed(nat_device *d, const char *where)
{
	static volatile LONG told;
	if (!d || !d->dev || InterlockedExchange(&told, 1))
		return;
	const HRESULT why = ID3D12Device_GetDeviceRemovedReason(d->dev);
	if (nat_log_hook)
		nat_log_hook("native12: the Direct3D 12 device was removed (seen at %s): reason %08lx%s", where, (unsigned long)why, dred_on ? "" : " (MW2COOP_DRED=1 logs where the GPU was)");
	if (!dred_on || !nat_log_hook)
		return;
	ID3D12DeviceRemovedExtendedData *x = NULL;
	if (FAILED(ID3D12Device_QueryInterface(d->dev, &IID_ID3D12DeviceRemovedExtendedData, (void **)&x)) || !x)
		return;
	D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT bo;
	memset(&bo, 0, sizeof(bo));
	if (SUCCEEDED(ID3D12DeviceRemovedExtendedData_GetAutoBreadcrumbsOutput(x, &bo))) {
		int lists = 0;
		for (const D3D12_AUTO_BREADCRUMB_NODE *n = bo.pHeadAutoBreadcrumbNode; n && lists < 6; n = n->pNext) {
			const UINT done = n->pLastBreadcrumbValue ? *n->pLastBreadcrumbValue : 0;
			if (done >= n->BreadcrumbCount)
				continue; // (finished)
			lists++;
			char ops[400] = "";
			size_t o = 0;
			const UINT from = done > 12 ? done - 12 : 0, to = done + 6 < n->BreadcrumbCount ? done + 6 : n->BreadcrumbCount;
			for (UINT i = from; i < to && o + 16 < sizeof(ops); i++)
				o += (size_t)snprintf(ops + o, sizeof(ops) - o, i == done ? " [%d]" : " %d", (int)n->pCommandHistory[i]);
			nat_log_hook("native12: DRED: command list %ls: %u of %u operations done; around the last done one:%s", n->pCommandListDebugNameW ? n->pCommandListDebugNameW : L"(no name)", done,
						 n->BreadcrumbCount, ops);
		}
		if (!lists)
			nat_log_hook("native12: DRED: every command list was finished (a hang outside them, or a page fault)");
	}
	D3D12_DRED_PAGE_FAULT_OUTPUT po;
	memset(&po, 0, sizeof(po));
	if (SUCCEEDED(ID3D12DeviceRemovedExtendedData_GetPageFaultAllocationOutput(x, &po)) && po.PageFaultVA) {
		nat_log_hook("native12: DRED: page fault at GPU address %llx", (unsigned long long)po.PageFaultVA);
		int k = 0;
		for (const D3D12_DRED_ALLOCATION_NODE *a = po.pHeadExistingAllocationNode; a && k < 8; a = a->pNext, k++)
			nat_log_hook("native12: DRED:   existing allocation near it: %ls (type %d)", a->ObjectNameW ? a->ObjectNameW : L"(no name)", (int)a->AllocationType);
		k = 0;
		for (const D3D12_DRED_ALLOCATION_NODE *a = po.pHeadRecentFreedAllocationNode; a && k < 8; a = a->pNext, k++)
			nat_log_hook("native12: DRED:   recently freed allocation near it: %ls (type %d)", a->ObjectNameW ? a->ObjectNameW : L"(no name)", (int)a->AllocationType);
	}
	ID3D12DeviceRemovedExtendedData_Release(x);
}


int nat_no_device;

int nat_create(const nat_params *p, nat_device **out, char *err, size_t err_size)
{
	*out = NULL;
	nat_device *d = calloc(1, sizeof(*d));
	d->p = *p;
	d->hwnd = (HWND)p->hwnd;
	InitializeCriticalSection(&d->ccs);
	InitializeCriticalSection(&d->lock);
	if (!d->p.width || !d->p.height) {
		set_err(err, err_size, "empty size %lu", 0);
		free(d);
		return 0;
	}
	nat_no_device = 1; // (until the device is there)
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory4, (void **)&d->factory))) {
		set_err(err, err_size, "DXGI factory %lu", 0);
		free(d);
		return 0;
	}
	dred_enable();
	HRESULT hr = D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&d->dev);
	if (FAILED(hr)) {
		set_err(err, err_size, "D3D12CreateDevice: %lx", (unsigned long)hr);
		nat_destroy(d);
		return 0;
	}
	nat_no_device = 0;
	if (getenv("MW2COOP_QA_NODRVCACHE")) { // QA: a player's first run, whose driver has none of the mod's shaders compiled yet: this process does not use the driver's or Direct3D's
		// shader caches (Windows developer mode only; nothing is deleted, other programs keep theirs)
		ID3D12Device9 *d9 = NULL;
		HRESULT ch = E_NOINTERFACE;
		if (SUCCEEDED(ID3D12Device_QueryInterface(d->dev, &IID_ID3D12Device9, (void **)&d9))) {
			ch = ID3D12Device9_ShaderCacheControl(d9, D3D12_SHADER_CACHE_KIND_FLAG_IMPLICIT_D3D_CACHE_FOR_DRIVER | D3D12_SHADER_CACHE_KIND_FLAG_IMPLICIT_DRIVER_MANAGED,
							     D3D12_SHADER_CACHE_CONTROL_FLAG_DISABLE);
			ID3D12Device9_Release(d9);
		}
		if (nat_log_hook)
			nat_log_hook("native12: QA: the driver's shader caches are off for this run: 0x%lx (0 = done)", (unsigned long)ch);
	}
	D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
	if (FAILED(ID3D12Device_CreateCommandQueue(d->dev, &qd, &IID_ID3D12CommandQueue, (void **)&d->queue)) || FAILED(ID3D12Device_CreateFence(d->dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&d->fence))) {
		set_err(err, err_size, "queue / fence %lu", 0);
		nat_destroy(d);
		return 0;
	}
	d->fevent = CreateEventA(NULL, FALSE, FALSE, NULL);
	d->pending = 1;
	{ // GPU upload heaps (video memory the CPU writes through the PCIe BAR: Resizable BAR on, a recent runtime and driver)
		D3D12_FEATURE_DATA_D3D12_OPTIONS16 o16;
		memset(&o16, 0, sizeof(o16));
		d->gpu_upload = SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_D3D12_OPTIONS16, &o16, sizeof(o16))) && o16.GPUUploadHeapSupported;
		// The data the CPU writes for each frame (the draws' constants, the skinned vertices, the other dynamic vertices and indices) goes there when the device has them, else
		// to upload heaps, which are system memory the GPU reads over the PCIe bus. Trainer's heavy split screen scene, RTX 3060 Laptop, static buffers already in video memory:
		// 65 fps with all in upload heaps, GPU busy 92% of the frame; 71-72 fps with the skinned or the other dynamic buffers in video memory (the processor is then the
		// limit), GPU busy 30% with all three (2026-12-04). QA MW2COOP_GPUUPLOAD=<mask>: 1 the constants, 2 the skinned vertex rings, 4 the other dynamic buffers (0: none).
		const char *e = getenv("MW2COOP_GPUUPLOAD");
		d->gpu_upload_use = d->gpu_upload ? (e ? (unsigned)atoi(e) : 7u) : 0;
		if (nat_log_hook)
			nat_log_hook("native12: GPU upload heaps (CPU-written data in video memory, Resizable BAR): %s; used for: %u (1 the constants, 2 the skinned vertices, 4 the other dynamic buffers)",
				     d->gpu_upload ? "supported" : "not supported", d->gpu_upload_use);
	}
	for (int i = 0; i < NAT12_FRAMES; i++)
		if (FAILED(ID3D12Device_CreateCommandAllocator(d->dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&d->alloc[i]))) {
			set_err(err, err_size, "command allocator %lu", 0);
			nat_destroy(d);
			return 0;
		}
	if (FAILED(ID3D12Device_CreateCommandList(d->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, d->alloc[0], NULL, &IID_ID3D12GraphicsCommandList, (void **)&d->list))) {
		set_err(err, err_size, "command list %lu", 0);
		nat_destroy(d);
		return 0;
	}
	ID3D12GraphicsCommandList_Close(d->list); // (begin_list resets it with the frame's allocator)
	d->list_gen = 1;
	if (!copy_queue_init(d) || !dheap_init(d->dev, &d->rtv, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1024, 0) || !dheap_init(d->dev, &d->dsv, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 256, 0) ||
		!dheap_init(d->dev, &d->srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 65536, 0) || !dheap_init(d->dev, &d->smp, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2048, 0) ||
		!dheap_init(d->dev, &d->gsrv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1000000 / NAT12_FRAMES * NAT12_FRAMES, 1) || !dheap_init(d->dev, &d->gsmp_h[0], D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2048, 1) ||
		!dheap_init(d->dev, &d->gsmp_h[1], D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2048, 1) || !dheap_init(d->dev, &d->gsmp_h[2], D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2048, 1) ||
		!dheap_init(d->dev, &d->gsmp_h[3], D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 2048, 1)) {
		set_err(err, err_size, "descriptor heaps %lu", 0);
		nat_destroy(d);
		return 0;
	}
	d->gsrv_seg_size = d->gsrv.cap / NAT12_FRAMES;
	d->gsmp = d->gsmp_h[0];
	// the constants ring: 96 MB in three frame segments
	d->ring_size = 96ull << 20;
	d->ring = (d->gpu_upload_use & 1) ? make_buffer(d, d->ring_size, (D3D12_HEAP_TYPE)5 /* D3D12_HEAP_TYPE_GPU_UPLOAD */, D3D12_RESOURCE_STATE_COMMON) : NULL;
	if (!d->ring)
		d->ring = make_buffer(d, d->ring_size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
	if (!d->ring) {
		set_err(err, err_size, "constants ring %lu", 0);
		nat_destroy(d);
		return 0;
	}
	{
		D3D12_RANGE none = {0, 0};
		ID3D12Resource_Map(d->ring, 0, &none, (void **)&d->ring_map);
		d->ring_va = ID3D12Resource_GetGPUVirtualAddress(d->ring);
	}
	// occlusion queries: a heap of 4096 and a readback buffer
	{
		D3D12_QUERY_HEAP_DESC qh = {D3D12_QUERY_HEAP_TYPE_OCCLUSION, 4096, 0};
		ID3D12Device_CreateQueryHeap(d->dev, &qh, &IID_ID3D12QueryHeap, (void **)&d->qheap);
		d->qread = make_buffer(d, 4096 * 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
		if (d->qread) {
			D3D12_RANGE all = {0, 4096 * 8};
			ID3D12Resource_Map(d->qread, 0, &all, (void **)&d->qread_map);
		}
	}
	// a null shader resource view for the slots no image is bound to
	d->null_srv = dheap_alloc(&d->srv);
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC sd = {0};
		sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		sd.Texture2D.MipLevels = 1;
		ID3D12Device_CreateShaderResourceView(d->dev, NULL, &sd, dheap_cpu(&d->srv, d->null_srv));
	}
	d->samples = pick_samples(d, p->msaa);
	if (!create_swap(d, err, err_size) || !build_scene(d, err, err_size)) {
		nat_destroy(d);
		return 0;
	}
	fill_caps(d);
	{ // the submit thread wants a processor of its own: six logical processors or more for the process (as the mod's spinning waits)
		DWORD_PTR proc = 0, sys = 0;
		int cpus = 0;
		if (GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys))
			for (; proc; proc &= proc - 1)
				cpus++;
		if (p->submit_thread && cpus >= 6 && nq_start(d->list)) {
			if (nat_log_hook)
				nat_log_hook("native12: the command list's calls are replayed on a thread of their own ([display] dx12thread=1, %d logical processors)", cpus);
		} else if (p->submit_thread && nat_log_hook)
			nat_log_hook("native12: no submit thread (%d logical processors for the game, it wants 6 or more)", cpus);
	}
	begin_list(d);
	if (nat_log_hook)
		nat_log_hook("native: Direct3D 12 device (%u samples, %u back buffers)", d->samples, (unsigned)NAT12_FRAMES);
	if (d->p.fullscreen) {
		DXGI_MODE_DESC m = {0};
		m.Width = BW(d);
		m.Height = BH(d);
		m.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		m.RefreshRate.Numerator = d->p.refresh;
		m.RefreshRate.Denominator = d->p.refresh ? 1 : 0;
		IDXGISwapChain3_ResizeTarget(d->swap, &m);
		if (SUCCEEDED(IDXGISwapChain3_SetFullscreenState(d->swap, TRUE, NULL)))
			d->fullscreen_set = 1;
	}
	*out = d;
	return 1;
}

void nat_destroy(nat_device *d)
{
	if (!d)
		return;
	nq_stop(); // (replays what is left and ends the submit thread)
	if (d->swap && d->fullscreen_set)
		IDXGISwapChain3_SetFullscreenState(d->swap, FALSE, NULL);
	if (d->queue && d->list && d->fence) {
		ID3D12GraphicsCommandList_Close(d->list);
		ID3D12CommandQueue_Signal(d->queue, d->fence, d->pending);
		wait_value(d, d->pending);
	}
	release_scene(d);
	gc_collect(d, 1);
	REL(d->swap);
	if (d->waitable)
		CloseHandle(d->waitable);
	REL(d->factory);
	REL(d->list);
	for (int i = 0; i < NAT12_FRAMES; i++)
		REL(d->alloc[i]);
	REL(d->clist);
	for (int i = 0; i < 2; i++)
		REL(d->up_buf[i]);
	for (int i = 1; i < 8; i++)
		REL(d->ca_ring[i]);
	REL(d->calloc_);
	REL(d->queue);
	REL(d->cqueue);
	REL(d->fence);
	REL(d->cfence);
	REL(d->ring);
	REL(d->qheap);
	REL(d->qread);
	REL(d->dev);
	free(d);
}

const nat_caps *nat_get_caps(const nat_device *d) { return &d->caps; }
const char *nat_backend_name(void) { return "Direct3D 12"; }

int nat_reset(nat_device *d, const nat_params *p, char *err, size_t err_size)
{
	nat12_flush(d);
	release_scene(d);
	gc_collect(d, 1);
	d->p = *p;
	d->samples = pick_samples(d, p->msaa);
	if (d->fullscreen_set && !p->fullscreen) {
		IDXGISwapChain3_SetFullscreenState(d->swap, FALSE, NULL);
		d->fullscreen_set = 0;
	}
	DXGI_MODE_DESC m = {0};
	m.Width = BW(d);
	m.Height = BH(d);
	m.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	IDXGISwapChain3_ResizeTarget(d->swap, &m);
	if (p->fullscreen && !d->fullscreen_set && SUCCEEDED(IDXGISwapChain3_SetFullscreenState(d->swap, TRUE, NULL)))
		d->fullscreen_set = 1;
	HRESULT hr = IDXGISwapChain3_ResizeBuffers(d->swap, NAT12_FRAMES, BW(d), BH(d), d->hdr_on ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_UNKNOWN, ns_swap_flags(d->tearing));
	if (FAILED(hr)) {
		set_err(err, err_size, "ResizeBuffers: %lx", (unsigned long)hr);
		return 0;
	}
	return build_scene(d, err, err_size);
}

void nat_get_size(const nat_device *d, unsigned *w, unsigned *h)
{
	*w = d->p.width;
	*h = d->p.height;
}
void *nat_d3d_device(nat_device *d) { return d->dev; }
void *nat_d3d_context(nat_device *d) { nq_drain(); return d->list; } // (used directly: the queue is replayed first)

void nat_scene_resolve(nat_device *d)
{
	if (d->samples <= 1 || !d->resolved)
		return;
	nat12_image_transition(d, d->scene, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
	nat12_image_transition(d, d->resolved, D3D12_RESOURCE_STATE_RESOLVE_DEST);
	NQ_ResolveSubresource(d->list, d->resolved->res, 0, d->scene->res, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
	nat12_image_transition(d, d->resolved, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

static void barrier_res(nat_device *d, ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
	D3D12_RESOURCE_BARRIER rb = {0};
	rb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	rb.Transition.pResource = r;
	rb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	rb.Transition.StateBefore = a;
	rb.Transition.StateAfter = b;
	NQ_ResourceBarrier(d->list, 1, &rb);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ HDR
// When the monitor the window is on has HDR on in Windows (or MW2COOP_HDRFORCE is set: a test on an SDR monitor), the swap chain becomes scRGB (R16G16B16A16_FLOAT, linear, 1.0 = 80 nits) and the
// present is a pass that converts the scene into it: linearised (gamma 2.2), scaled to the paper white, the brightest highlights stretched towards the peak.
static void hdr_setup(nat_device *d)
{
	int on = getenv("MW2COOP_HDRFORCE") != NULL;
	IDXGIOutput *out = NULL;
	if (!on && SUCCEEDED(IDXGISwapChain3_GetContainingOutput(d->swap, &out)) && out) {
		IDXGIOutput6 *o6 = NULL;
		DXGI_OUTPUT_DESC1 od;
		if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)out, &IID_IDXGIOutput6, (void **)&o6)) && o6) {
			if (SUCCEEDED(IDXGIOutput6_GetDesc1(o6, &od)))
				on = od.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
			IDXGIOutput6_Release(o6);
		}
	}
	if (out)
		IDXGIOutput_Release(out);
	if (!on)
		return;
	UINT support = 0;
	// (the support is asked for the swap chain's current format: the buffers become half float first, and go back when scRGB is not available)
	const HRESULT hr = IDXGISwapChain3_ResizeBuffers(d->swap, NAT12_FRAMES, BW(d), BH(d), DXGI_FORMAT_R16G16B16A16_FLOAT, ns_swap_flags(d->tearing));
	const HRESULT hc = SUCCEEDED(hr) ? IDXGISwapChain3_CheckColorSpaceSupport(d->swap, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, &support) : hr;
	if (SUCCEEDED(hc) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) && SUCCEEDED(IDXGISwapChain3_SetColorSpace1(d->swap, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)))
		d->hdr_on = 1;
	else if (SUCCEEDED(hr))
		IDXGISwapChain3_ResizeBuffers(d->swap, NAT12_FRAMES, BW(d), BH(d), DXGI_FORMAT_B8G8R8A8_UNORM, ns_swap_flags(d->tearing));
}

int nat_hdr_active(const nat_device *d) { return d->hdr_on; }

static const char COPY_PS[] = "Texture2D t : register(t0); float4 main(float4 p : SV_Position) : SV_Target { return t.Load(int3(p.xy, 0)); }";
static const char HDR_VS[] = "void main(uint id : SV_VertexID, out float4 p : SV_Position) { float2 uv = float2((id << 1) & 2, id & 2); p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }";
static const char HDR_PS[] =
	"Texture2D t : register(t0);\n"
	"cbuffer C : register(b0) { float4 k; };\n" // x = paper white / 80, y = peak / paper white
	"float4 main(float4 p : SV_Position) : SV_Target {\n"
	"  float3 c = saturate(t.Load(int3(p.xy, 0)).rgb);\n"
	"  float3 lin = pow(c, 2.2);\n"
	"  float m = max(lin.r, max(lin.g, lin.b));\n"
	"  float e = 1.0 + (k.y - 1.0) * pow(smoothstep(0.55, 1.0, m), 2.0);\n"
	"  return float4(lin * e * k.x, 1.0);\n"
	"}\n";
// RCAS (robust contrast adaptive sharpening) on DLSS's output, which has no sharpening of its own: a port of RCAS from AMD's FidelityFX FSR 1 header (ffx_fsr1.h, MIT license,
// Copyright (C) Advanced Micro Devices, Inc.; the full notice is in src/fsr3.c, whose compute version for the Direct3D 9 on 12 path this is the pixel shader twin of: exact divisions kept
// finite, no noise detection). k0.x: the sharpness constant (natfsr3_dlss_sharpness), k0.yz: 1 / the size; k1: the view's rectangle (first and last pixel): the taps stay in it,
// so a split screen view's edge does not take a row of the other view or of the black margin (review 2026-12-01). The texture is read with the point sampler s0 at texel centres.
static const char RCAS_PS[] =
	"Texture2D tx : register(t0);\n"
	"SamplerState sm : register(s0);\n"
	"cbuffer K : register(b0) { float4 k0; float4 k1; };\n"
	"float3 Ld(float2 ip, float2 o) { return tx.SampleLevel(sm, (clamp(ip + o, k1.xy, k1.zw) + 0.5) * k0.yz, 0).rgb; }\n"
	"float4 main(float4 sv : SV_Position) : SV_Target\n"
	"{\n"
	"  float2 ip = floor(sv.xy);\n"
	"  float3 b = Ld(ip, float2(0.0, -1.0));\n"
	"  float3 d = Ld(ip, float2(-1.0, 0.0));\n"
	"  float3 e = Ld(ip, float2(0.0, 0.0));\n"
	"  float3 f = Ld(ip, float2(1.0, 0.0));\n"
	"  float3 h = Ld(ip, float2(0.0, 1.0));\n"
	"  float bL = b.b * 0.5 + (b.r * 0.5 + b.g);\n"
	"  float dL = d.b * 0.5 + (d.r * 0.5 + d.g);\n"
	"  float eL = e.b * 0.5 + (e.r * 0.5 + e.g);\n"
	"  float fL = f.b * 0.5 + (f.r * 0.5 + f.g);\n"
	"  float hL = h.b * 0.5 + (h.r * 0.5 + h.g);\n"
	"  float3 mn4 = min(min(min(b, d), f), h);\n"
	"  float3 mx4 = max(max(max(b, d), f), h);\n"
	"  float lowerLimiter = saturate(eL / max(min(min(min(bL, dL), fL), hL), 1e-6));\n"
	"  float3 hitMin = mn4 * (1.0 / max(4.0 * mx4, 1e-6)) * lowerLimiter;\n"
	"  float3 hitMax = (1.0 - mx4) * (1.0 / min(4.0 * mn4 - 4.0, -1e-6));\n"
	"  float3 lobeV = max(-hitMin, hitMax);\n"
	"  float lobe = max(-(0.25 - (1.0 / 16.0)), min(max(lobeV.x, max(lobeV.y, lobeV.z)), 0.0)) * k0.x;\n"
	"  float rcpL = 1.0 / (4.0 * lobe + 1.0);\n"
	"  float3 pix = (lobe * b + lobe * d + lobe * h + lobe * f + e) * rcpL;\n"
	"  return float4(pix, 1.0);\n"
	"}\n";
// the frame when FSR 3 / DLSS did not upscale it (their DLLs are missing, a pass failed): the picture stretched to the output size (bilinear, the linear sampler s1), so it is not black.
// k.xy: 1 / the output size.
static const char STRETCH_PS[] =
	"Texture2D t : register(t0);\n"
	"SamplerState lin : register(s1);\n"
	"cbuffer C : register(b0) { float4 k; };\n"
	"float4 main(float4 sv : SV_Position) : SV_Target { return float4(t.SampleLevel(lin, sv.xy * k.xy, 0).rgb, 1.0); }\n";

// a pipeline state per pass shader and target format (the root signature is one: 16 constants and a texture)
static ID3D12PipelineState *pass_pso(nat_device *d, int kind, DXGI_FORMAT fmt)
{
	for (int i = 0; i < d->npso; i++)
		if (d->pso[i].kind == kind && d->pso[i].fmt == fmt)
			return d->pso[i].pso;
	if (d->npso >= 8 || d->hdr_failed)
		return NULL;
	char err[160];
	if (!d->hdr_rs) {
		D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
		D3D12_ROOT_PARAMETER rp[2] = {0};
		rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		rp[0].Constants.Num32BitValues = 16;
		rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		rp[1].DescriptorTable.NumDescriptorRanges = 1;
		rp[1].DescriptorTable.pDescriptorRanges = &range;
		rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		D3D12_STATIC_SAMPLER_DESC ss[2] = {{0}}; // (RCAS reads its texture with a point sampler at s0, the stretch with a linear one at s1)
		ss[0].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
		ss[0].AddressU = ss[0].AddressV = ss[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
		ss[0].ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
		ss[0].MaxLOD = D3D12_FLOAT32_MAX;
		ss[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
		ss[1] = ss[0];
		ss[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
		ss[1].ShaderRegister = 1;
		D3D12_ROOT_SIGNATURE_DESC rd = {2, rp, 2, ss, D3D12_ROOT_SIGNATURE_FLAG_NONE};
		ID3DBlob *blob = NULL, *errs = NULL;
		if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errs)) ||
			FAILED(ID3D12Device_CreateRootSignature(d->dev, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&d->hdr_rs))) {
			d->hdr_failed = 1;
			return NULL;
		}
		ID3D10Blob_Release(blob);
	}
	if (!d->pass_vs)
		d->pass_vs = nat_shader_from_hlsl(d, HDR_VS, 1, err, sizeof(err));
	if (!d->pass_ps[kind])
		d->pass_ps[kind] = nat_shader_from_hlsl(d, kind == 0 ? STRETCH_PS : kind == 1 ? RCAS_PS : kind == 2 ? HDR_PS : COPY_PS, 0, err, sizeof(err));
	if (!d->pass_vs || !d->pass_ps[kind]) {
		d->hdr_failed = 1;
		return NULL;
	}
	size_t vsz, psz;
	void *vb = nat12_shader_blob(d->pass_vs, &vsz), *pb = nat12_shader_blob(d->pass_ps[kind], &psz);
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {0};
	pd.pRootSignature = d->hdr_rs;
	pd.VS.pShaderBytecode = vb;
	pd.VS.BytecodeLength = vsz;
	pd.PS.pShaderBytecode = pb;
	pd.PS.BytecodeLength = psz;
	pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	pd.RasterizerState.DepthClipEnable = TRUE;
	pd.BlendState.RenderTarget[0].RenderTargetWriteMask = 15;
	pd.SampleMask = 0xffffffffu;
	pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pd.NumRenderTargets = 1;
	pd.RTVFormats[0] = fmt;
	pd.SampleDesc.Count = 1;
	ID3D12PipelineState *pso = NULL;
	if (FAILED(ID3D12Device_CreateGraphicsPipelineState(d->dev, &pd, &IID_ID3D12PipelineState, (void **)&pso)))
		return NULL;
	d->pso[d->npso].kind = kind;
	d->pso[d->npso].fmt = fmt;
	d->pso[d->npso].pso = pso;
	d->npso++;
	return pso;
}

static void barrier_res(nat_device *d, ID3D12Resource *r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b);

// one full-screen pass of kind 0 (the stretch when FSR 3 / DLSS did not run), 1 (RCAS on DLSS's output), 2 (HDR) or 3 (a copy): the picture `src` is the shader's texture, k (nk float4) its constants, the target a render target image or (dst == NULL) the back buffer;
// `sc` (or NULL: all of it) is the part of the target it writes (one view of the split screen)
static int pass12(nat_device *d, int kind, nat_image *src, const float *k, unsigned nk, nat_image *dst, ID3D12Resource *back, UINT bi, DXGI_FORMAT fmt, unsigned w, unsigned h, const D3D12_RECT *sc_part)
{
	ID3D12PipelineState *pso = pass_pso(d, kind, fmt);
	if (!pso) {
		static int told;
		if (!told++ && nat_log_hook)
			nat_log_hook("native12: the final pass %d could not make its pipeline (format %d)", kind, (int)fmt);
		return 0;
	}
	D3D12_CPU_DESCRIPTOR_HANDLE cpu;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu;
	if (!nat12_srv_alloc(d, 1, &cpu, &gpu))
		return 0;
	D3D12_CPU_DESCRIPTOR_HANDLE rtv;
	if (dst) {
		nat12_image_transition(d, dst, D3D12_RESOURCE_STATE_RENDER_TARGET);
		rtv = nat12_image_rtv(dst, 0);
	} else {
		if (!d->back_rtv[bi]) {
			d->back_rtv[bi] = dheap_alloc(&d->rtv);
			if (!d->back_rtv[bi])
				return 0;
		}
		rtv = dheap_cpu(&d->rtv, d->back_rtv[bi]);
		ID3D12Device_CreateRenderTargetView(d->dev, back, NULL, rtv);
	}
	nat12_image_transition(d, src, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	ID3D12Device_CopyDescriptorsSimple(d->dev, 1, cpu, nat12_image_srv(src, 0), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	nat12_set_heaps(d);
	ID3D12GraphicsCommandList *l = d->list;
	float con[16] = {0};
	memcpy(con, k, nk * 16);
	ID3D12GraphicsCommandList_SetGraphicsRootSignature(l, d->hdr_rs);
	ID3D12GraphicsCommandList_SetPipelineState(l, pso);
	ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(l, 0, 16, con, 0);
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, 1, gpu);
	D3D12_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
	D3D12_RECT sc = {0, 0, (LONG)w, (LONG)h};
	if (sc_part)
		sc = *sc_part;
	ID3D12GraphicsCommandList_RSSetViewports(l, 1, &vp);
	ID3D12GraphicsCommandList_RSSetScissorRects(l, 1, &sc);
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D12GraphicsCommandList_OMSetRenderTargets(l, 1, &rtv, FALSE, NULL);
	ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
	d->list_gen++; // (the draw layer caches the root signature and tables it bound: a pass in the middle of a frame must make it bind them again)
	return 1;
}

// the upscale of one view: the scene (resolved when multisampled) -> FSR 3 or DLSS (natfsr3.c, with the game's depth and the view's camera, its own context and history) -> its
// rectangle of up_img[1] (output size), the picture the 2D passes draw into. Each view is upscaled when its own 2D list starts (the split screen: player 1's view before player 2's
// world is drawn; until 2026-12-01 the whole picture was upscaled once, at player 1's 2D, with player 2's half of the frame before). DLSS has no sharpening of its own: its output goes
// to up_img[0] and RCAS sharpens the view's rectangle into up_img[1] with [display] fsr3_sharpness, as src/fsr3.c does (0 = no RCAS). When neither ran (their DLLs are missing, a pass
// failed) the view is stretched (bilinear) into its rectangle of up_img[1], so the frame is not black. (Until 2026-11-18 that fallback was FSR 1, EASU + RCAS, which was removed.)
// 0 when nothing could be done.
static int up_stage(nat_device *d, int view, const long rect_in[4])
{
	nq_drain(); // (the upscalers record into the list directly)
	if (!d->up_on)
		return 0;
	nat_image *src = d->scene;
	if (d->samples > 1) {
		if (!d->resolved)
			return 0;
		nat_scene_resolve(d);
		src = d->resolved;
	}
	const unsigned iw = d->p.width, ih = d->p.height, ow = BW(d), oh = BH(d);
	long rect[4] = {0, 0, (long)iw, (long)ih};
	if (rect_in) { // (cut to the picture: a view one row past it was taken as the whole picture and its upscale wrote over the other view's, review 2026-12-01)
		const long c[4] = {rect_in[0] < 0 ? 0 : rect_in[0], rect_in[1] < 0 ? 0 : rect_in[1], rect_in[2] > (long)iw ? (long)iw : rect_in[2], rect_in[3] > (long)ih ? (long)ih : rect_in[3]};
		if (c[2] > c[0] && c[3] > c[1])
			memcpy(rect, c, sizeof(rect));
	}
	const long orect[4] = {(long)((double)rect[0] * ow / iw + 0.5), (long)((double)rect[1] * oh / ih + 0.5), (long)((double)rect[2] * ow / iw + 0.5), (long)((double)rect[3] * oh / ih + 0.5)};
	const D3D12_RECT part = {orect[0], orect[1], orect[2], orect[3]};
	const int whole = rect[0] == 0 && rect[1] == 0 && rect[2] == (long)iw && rect[3] == (long)ih;
	if (rect_in && !whole && view >= 0 && view < 2) { // (a split screen view: its rectangle for a frame in which its 2D list does not start, see final_passes)
		memcpy(d->up_rect[view], rect, sizeof(rect));
		d->up_part |= 1u << view;
	}
	for (int i = 0; i < 2; i++)
		if (!d->up_img[i]) {
			nat_image_desc ud = {NAT_IMAGE_2D, ow, oh, 1, 1, 21, NAT_RENDER_TARGET, 0};
			d->up_img[i] = nat_image_create(d, &ud);
			if (!d->up_img[i])
				return 0;
		}
	if (!whole && !d->up_done) { // the split screen: what the views do not cover (the console's staggered boxes, [native] viewlayout=1) is black, as in the scene
		static const float black[4] = {0, 0, 0, 1};
		nat12_image_transition(d, d->up_img[1], D3D12_RESOURCE_STATE_RENDER_TARGET);
		ID3D12GraphicsCommandList_ClearRenderTargetView(d->list, nat12_image_rtv(d->up_img[1], 0), black, 0, NULL);
	}
	const DXGI_FORMAT ifmt = DXGI_FORMAT_B8G8R8A8_UNORM;
	// A frame of the split screen in which no view's 2D list started (a blink between two split frames; the split's own end has view 0's 2D on the whole picture): stretched, so
	// that view 0's upscaler is not made again for the whole picture and then once more for its half (two waits for the GPU; QA 2026-12-01, Favela's console boxes: three times in
	// a minute)
	const int blink = !rect_in && d->up_seen;
	if (natfsr3_wanted() && !blink) {
		const float sharp = natfsr3_is_dlss() ? natfsr3_dlss_sharpness() : 0.0f;
		if (sharp > 0.0f) {
			static int noclamp = -1; // QA (MW2COOP_RCAS_NOCLAMP=1): the taps may leave the view, as until 2026-12-02 (an A/B of the seam in one build)
			if (noclamp < 0)
				noclamp = getenv("MW2COOP_RCAS_NOCLAMP") != NULL;
			const float k0[8] = {sharp, 1.0f / (float)ow, 1.0f / (float)oh, 0.0f, noclamp ? 0.0f : (float)orect[0], noclamp ? 0.0f : (float)orect[1],
								 (float)((noclamp ? (long)ow : orect[2]) - 1), (float)((noclamp ? (long)oh : orect[3]) - 1)};
			if (natfsr3_upscale(d, view, rect, orect, src, d->depth, d->up_img[0]) && (nat12_gpu_mark(d, "up: RCAS"), 1) &&
			    pass12(d, 1, d->up_img[0], k0, 2, d->up_img[1], NULL, 0, ifmt, ow, oh, &part)) {
				nat12_gpu_mark(d, "2D (after the upscale)");
				d->up_done |= 1u << view;
				return 1;
			}
		} else if (natfsr3_upscale(d, view, rect, orect, src, d->depth, d->up_img[1])) {
			nat12_gpu_mark(d, "2D (after the upscale)");
			d->up_done |= 1u << view;
			return 1;
		}
	}
	static int told;
	if (!blink && !told++ && nat_log_hook)
		nat_log_hook("native12: FSR 3 / DLSS did not upscale the view (see the natfsr3 / dlss lines): the %ux%u picture is stretched to %ux%u (bilinear) instead", d->p.width, d->p.height, ow, oh);
	const float k[4] = {1.0f / (float)ow, 1.0f / (float)oh, 0.0f, 0.0f};
	if (!pass12(d, 0, src, k, 1, d->up_img[1], NULL, 0, ifmt, ow, oh, &part))
		return 0;
	d->up_done |= 1u << view;
	return 1;
}

// natboot's hook around the scene's late 3D effects (rva 0x63680): after = 0 before them, 1 after (FSR 3's reactive mask, natfsr3_fx); 1 when done
int nat_fx_mark(nat_device *d, int view, const long rect[4], int after)
{
	if (!d->up_on || !natfsr3_wanted() || natfsr3_is_dlss())
		return 0;
	nat_image *src = d->scene;
	if (d->samples > 1) {
		if (!d->resolved)
			return 0;
		nat_scene_resolve(d);
		src = d->resolved;
	}
	if (!src)
		return 0;
	if (!nat12_qa_cpu_on())
		return natfsr3_fx(d, view, rect, src, after);
	LARGE_INTEGER a, b;
	QueryPerformanceCounter(&a);
	const int r = natfsr3_fx(d, view, rect, src, after);
	QueryPerformanceCounter(&b);
	nat12_qa_cpu_add(1, b.QuadPart - a.QuadPart);
	return r;
}

nat_image *nat_upscale_now(nat_device *d, int view, const long rect[4])
{
	if (view < 0) { // the frame's global 2D list (natframe2.c ngfr_453c0: the menus, the loading screens): the picture the views' 2D lists drew into, or when none started (the
			 // menus) the whole picture upscaled now, as final_passes would have done after it (until 2026-12-02 the menus were drawn at the render size and upscaled with it)
		if (d->up_done)
			return d->up_img[1];
		if (!up_stage(d, 0, NULL))
			return NULL;
		d->up_global = 1;
		return d->up_img[1];
	}
	if (view > 1)
		view = 0;
	if (d->up_done & (1u << view))
		return d->up_img[1];
	LARGE_INTEGER a, b;
	if (nat12_qa_cpu_on())
		QueryPerformanceCounter(&a);
	const int ok = up_stage(d, view, rect);
	if (nat12_qa_cpu_on()) {
		QueryPerformanceCounter(&b);
		nat12_qa_cpu_add(0, b.QuadPart - a.QuadPart);
	}
	return ok ? d->up_img[1] : NULL;
}

// the upscaled picture (with its 2D) and / or the HDR conversion into the back buffer; 0 when it cannot (the caller copies as usual)
static int final_passes(nat_device *d, ID3D12Resource *back, UINT bi)
{
	nat_image *src = d->scene;
	const unsigned ow = BW(d), oh = BH(d);
	const DXGI_FORMAT bfmt = d->hdr_on ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM;
	if (!d->up_on) { // (no upscaling on this device: the world's texture LOD bias of an earlier upscaled device does not stay, audit 2026-11-18, U1)
		extern float nd_lod_bias;
		nd_lod_bias = 0.0f;
	}
	if (d->up_on) {
		const unsigned done_before = d->up_global ? 0 : d->up_done; // (the menus' whole picture is not a view's: no view is upscaled again over their 2D)
		if (!d->up_done && !up_stage(d, 0, NULL)) // (a frame whose 2D list never started: the whole picture as view 0)
			return 0;
		// The split screen: a view upscaled in the frame before whose 2D list did not start in this one (player 1's frame without its 2D) is upscaled from its last rectangle
		// now; the other view's clear had left it black (review 2026-12-01)
		if (done_before)
			for (int v = 0; v < 2; v++)
				if ((d->up_seen & (1u << v)) && !(d->up_done & (1u << v)))
					up_stage(d, v, d->up_rect[v]);
		d->up_seen = d->up_part;
		d->up_part = 0;
		src = d->up_img[1];
	} else if (d->samples > 1) {
		if (!d->resolved)
			return 0;
		nat_scene_resolve(d);
		src = d->resolved;
	}
	barrier_res(d, back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
	nat12_gpu_mark(d, "final pass to the back buffer");
	int ok;
	if (d->hdr_on) {
		const float white = (float)(d->p.hdr_white > 0 ? d->p.hdr_white : 200), peak = (float)(d->p.hdr_peak > 0 ? d->p.hdr_peak : 600);
		const float k[4] = {white / 80.0f, peak > white ? peak / white : 1.0f, 0, 0};
		ok = pass12(d, 2, src, k, 1, NULL, back, bi, bfmt, ow, oh, NULL);
	} else {
		const float none[4] = {0, 0, 0, 0};
		ok = pass12(d, 3, src, none, 1, NULL, back, bi, bfmt, ow, oh, NULL);
	}
	barrier_res(d, back, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
	return ok;
}

static void qa_hitch_present(nat_device *d); // (QA, MW2COOP_HITCHLOG: below, by the shaders)
void (*nat_lost_hook)(long reason, const char *where);
int (*nat_qa_lose_hook)(void);

long nat_removed_reason(nat_device *d)
{
	const HRESULT why = d && d->dev ? ID3D12Device_GetDeviceRemovedReason(d->dev) : S_OK;
	return FAILED(why) ? (long)why : 0;
}

int nat_present(nat_device *d)
{
	nq_drain(); // (the final passes and the present use the list directly)
	if (nat_qa_lose_hook && nat_qa_lose_hook()) { // QA: a real removal, of this process's device only
		ID3D12Device5 *d5 = NULL;
		if (SUCCEEDED(ID3D12Device_QueryInterface(d->dev, &IID_ID3D12Device5, (void **)&d5))) {
			ID3D12Device5_RemoveDevice(d5);
			ID3D12Device5_Release(d5);
		}
	}
	d->presents++;
	d->rt_tid = GetCurrentThreadId();
	nc_frame_tick(); // (natcache.h: a level's load that waits for the shaders, then for the pipelines queued here)
	// (natdraw12.c) the frame left out draws whose pipeline states worker threads were making: they are made now, and this frame is finished as any other but not shown (the
	// picture before it stays on the screen), so that a picture with a draw missing never reaches the screen
	const int hold = nd_pipelines_hold();
	qa_hitch_present(d);
	{ // QA (MW2COOP_FRAMETIME=1): every 10 s, what was done instead of waiting for the GPU in the middle of frames (the waits themselves: nat12_flush's log)
		static int on = -1;
		static ULONGLONG t0;
		if (on < 0)
			on = getenv("MW2COOP_FRAMETIME") != NULL;
		const ULONGLONG now = on ? GetTickCount64() : 0;
		if (on && !t0)
			t0 = now;
		QAC.presents++;
		if (on && now - t0 >= 10000 && nat_log_hook) {
			nat_log_hook("native12: in %.0f s: %u submissions without a wait (polls from another thread: %ld), %u sampler heap switches, %u sampler heap flushes; static buffers put in "
				     "video memory since the start: %ld (%lld MB), left in system memory: %ld", (double)(now - t0) / 1000.0, QAC.kicks, (long)QAC.offthread_polls, QAC.heap_switches, QAC.heap_flushes,
				     (long)d->vram_buffers, (long long)(d->vram_bytes >> 20), (long)d->vram_refused);
			if (nq_running()) {
				unsigned long long recs, drains;
				double drain_ms;
				nq_stats(&recs, &drains, &drain_ms);
				nat_log_hook("native12: submit thread: %llu calls replayed (%.0f a frame), %llu waits for the replay (%.1f a frame), %.3f ms of waiting a frame", recs,
					     QAC.presents ? (double)recs / QAC.presents : 0.0, drains, QAC.presents ? (double)drains / QAC.presents : 0.0, QAC.presents ? drain_ms / QAC.presents : 0.0);
			}
			if (d->up_on && QAC.presents) {
				LARGE_INTEGER f;
				QueryPerformanceFrequency(&f);
				const double k = 1000.0 / (double)f.QuadPart / (double)QAC.presents;
				nat_log_hook("native12: the upscaler's CPU time per frame: upscale %.3f ms, reactive mask %.3f ms, the draws' jitter and constants %.3f ms (%u frames)", (double)QAC.cpu[0] * k,
							 (double)QAC.cpu[1] * k, (double)QAC.cpu[2] * k, QAC.presents);
			}
			memset(QAC.cpu, 0, sizeof(QAC.cpu));
			QAC.presents = 0;
			QAC.kicks = QAC.heap_switches = QAC.heap_flushes = 0;
			InterlockedExchange(&QAC.offthread_polls, 0);
			t0 = now;
		}
	}
	const UINT bi = IDXGISwapChain3_GetCurrentBackBufferIndex(d->swap);
	ID3D12Resource *back = d->back[bi];
	if (d->up_on && d->up_done && getenv("MW2COOP_DUMPBACK")) { // QA: MW2COOP_DUMPBACK=<n>[,<n>..]: the upscaled picture of those presents, with its 2D, as mw2coop/native11/back-<n>.bmp
		static unsigned n_present;
		if (ns_dump_wanted(++n_present) && d->up_img[1]) {
			void *data = NULL;
			unsigned pitch = 0, rows = 0;
			if (nat_image_download(d->up_img[1], 0, &data, &pitch, &rows)) {
				char dpath[64];
				snprintf(dpath, sizeof(dpath), "mw2coop/native11/back-%u.bmp", n_present);
				FILE *f = fopen(dpath, "wb");
				if (f) {
					const unsigned w = BW(d), h = BH(d);
					uint8_t hdr[54] = {'B', 'M'};
					const uint32_t size = 54 + w * h * 4, off = 54, dib = 40, planes_bpp = 1 | 32u << 16;
					memcpy(hdr + 2, &size, 4);
					memcpy(hdr + 10, &off, 4);
					memcpy(hdr + 14, &dib, 4);
					memcpy(hdr + 18, &w, 4);
					const int32_t nh = -(int32_t)h;
					memcpy(hdr + 22, &nh, 4);
					memcpy(hdr + 26, &planes_bpp, 4);
					fwrite(hdr, 1, 54, f);
					for (unsigned y = 0; y < h && y < rows; y++)
						fwrite((uint8_t *)data + (size_t)y * pitch, 4, w, f);
					fclose(f);
				}
				free(data);
			}
		}
	}
	if ((d->hdr_on || d->up_on) && final_passes(d, back, bi)) {
		// (the scene went through the final passes)
	} else if (BW(d) != d->p.width || BH(d) != d->p.height) {
		// (upscaling failed: there is nothing to copy 1:1)
	} else if (d->samples > 1) {
		nat12_image_transition(d, d->scene, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
		barrier_res(d, back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RESOLVE_DEST);
		ID3D12GraphicsCommandList_ResolveSubresource(d->list, back, 0, d->scene->res, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
		barrier_res(d, back, D3D12_RESOURCE_STATE_RESOLVE_DEST, D3D12_RESOURCE_STATE_PRESENT);
	} else {
		nat12_image_transition(d, d->scene, D3D12_RESOURCE_STATE_COPY_SOURCE);
		barrier_res(d, back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
		ID3D12GraphicsCommandList_CopyResource(d->list, back, d->scene->res);
		barrier_res(d, back, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
	}
	LARGE_INTEGER ts0, ts1, ts2, tsf;
	QueryPerformanceCounter(&ts0);
	submit(d, 0);
	QueryPerformanceCounter(&ts1);
	d->up_done = 0;
	d->up_global = 0;
	if (natfsr3_wanted())
		natfsr3_frame_end();
	if (!hold)
		fpslog_tick(1); // (QA: MW2COOP_FPSLOG)
	HRESULT hr = hold ? S_OK : IDXGISwapChain3_Present(d->swap, d->p.vsync ? 1 : 0, ns_present_flags(d->tearing, d->p.vsync, d->fullscreen_set));
	if (FAILED(hr)) {
		static int told;
		const long why = nat_removed_reason(d);
		if (told++ < 5 && nat_log_hook)
			nat_log_hook("native12: the present failed: %08lx, the device's removal reason %08lx", (unsigned long)hr, (unsigned long)why);
		if (why) {
			nat12_report_removed(d, "the present");
			if (nat_lost_hook)
				nat_lost_hook(why, "the present");
		}
	}
	QueryPerformanceCounter(&ts2);
	if (TS.state > 0) {
		QueryPerformanceFrequency(&tsf);
		TS.submit_ms += (double)(ts1.QuadPart - ts0.QuadPart) * 1000.0 / (double)tsf.QuadPart;
		TS.present_call_ms += (double)(ts2.QuadPart - ts1.QuadPart) * 1000.0 / (double)tsf.QuadPart;
		if (TS.last_present.QuadPart)
			TS.frame_ms += (double)(ts2.QuadPart - TS.last_present.QuadPart) * 1000.0 / (double)tsf.QuadPart;
		TS.last_present = ts2;
	}
	LARGE_INTEGER tq0, tq1, tq2, tqf;
	QueryPerformanceCounter(&tq0);
	if (d->waitable && !hold) // the next frame starts when the swap chain can take it (lower input latency; a frame not shown gave it nothing)
		WaitForSingleObjectEx(d->waitable, 100, TRUE);
	QueryPerformanceCounter(&tq1);
	d->fidx = (d->fidx + 1) % NAT12_FRAMES;
	wait_value(d, d->alloc_value[d->fidx]);
	QueryPerformanceCounter(&tq2);
	if (TS.state > 0) {
		QueryPerformanceFrequency(&tqf);
		TS.present_ms += (double)(tq1.QuadPart - tq0.QuadPart) * 1000.0 / (double)tqf.QuadPart;
		TS.alloc_ms += (double)(tq2.QuadPart - tq1.QuadPart) * 1000.0 / (double)tqf.QuadPart;
	}
	gc_collect(d, 0);
	begin_list(d);
	if (hr == DXGI_STATUS_OCCLUDED)
		return 1;
	if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
		nat12_report_removed(d, "the present");
		return -1;
	}
	return FAILED(hr) ? -1 : 0;
}

int nat_set_gamma(nat_device *d, const uint16_t ramp[3][256])
{
	(void)d;
	(void)ramp; // the flip model swap chain has no gamma control
	return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ queries
struct nat_query {
	void **vt;
	nat_device *dev;
	int occlusion;
	int open, forced; // begun in the current list and not ended; ended by a flush (submit) before its own end call
	UINT slot; // occlusion: the index in the query heap (+ 1)
	UINT64 value; // the fence value that proves the commands up to its end are done (0 = never ended)
};

static void *query_vt[16];
static long query_nop(void *self)
{
	(void)self;
	return 0;
}
static long query_release(void *self)
{
	nat_query_destroy((nat_query *)self);
	return 0;
}
void nat_query_begin(nat_query *q);
static long query_issue(void *self, unsigned flags)
{
	nat_query *q = (nat_query *)self;
	if (flags & 2) {
		if (q->occlusion)
			nat_query_begin(q);
	} else {
		nat_query_end(q);
	}
	return 0;
}
static long query_getdata(void *self, void *data, unsigned size, unsigned flags)
{
	(void)flags;
	nat_query *q = (nat_query *)self;
	unsigned v = 0;
	const int r = nat_query_get(q, &v);
	if (r == 1)
		return 1;
	if (r < 0)
		return (long)0x88760868;
	if (data && size >= 4)
		*(unsigned *)data = v;
	return 0;
}

nat_query *nat_query_create(nat_device *d, int occlusion)
{
	nat_query *q = calloc(1, sizeof(*q));
	if (!query_vt[0]) {
		for (int i = 0; i < 16; i++)
			query_vt[i] = (void *)query_nop;
		query_vt[2] = (void *)query_release;
		query_vt[6] = (void *)query_issue;
		query_vt[7] = (void *)query_getdata;
	}
	q->vt = query_vt;
	q->dev = d;
	q->occlusion = occlusion;
	if (occlusion) {
		EnterCriticalSection(&d->lock);
		q->slot = d->qnext < 4096 ? ++d->qnext : 0;
		LeaveCriticalSection(&d->lock);
	}
	return q;
}

void nat_query_destroy(nat_query *q)
{
	if (!q)
		return;
	nat_device *d = q->dev;
	if (q->open) { // its begin is in the current list: the end goes there too (a begin without an end makes the list invalid, review 2026-12-01)
		NQ_EndQuery(d->list, d->qheap, D3D12_QUERY_TYPE_OCCLUSION, q->slot - 1);
		for (unsigned i = 0; i < d->qopen_n; i++)
			if (d->qopen[i] == q) {
				d->qopen[i] = d->qopen[--d->qopen_n];
				break;
			}
	}
	for (unsigned i = 0; i < d->qended_n; i++) // (ended in the current list: submit resolved it after it was freed)
		if (d->qended[i] == q)
			d->qended[i--] = d->qended[--d->qended_n];
	free(q);
}

void nat_query_begin(nat_query *q)
{
	nat_device *d = q->dev;
	if (q->occlusion && q->slot) {
		NQ_BeginQuery(d->list, d->qheap, D3D12_QUERY_TYPE_OCCLUSION, q->slot - 1);
		q->forced = 0;
		if (!q->open && d->qopen_n < sizeof(d->qopen) / sizeof(d->qopen[0])) {
			q->open = 1;
			d->qopen[d->qopen_n++] = q;
		}
	}
}

void nat_query_end(nat_query *q)
{
	nat_device *d = q->dev;
	if (q->occlusion && q->slot && q->forced) { // ended and resolved by a flush already (submit): its value is that list's
		q->forced = 0;
		return;
	}
	if (q->occlusion && q->slot) {
		if (q->open) {
			q->open = 0;
			for (unsigned i = 0; i < d->qopen_n; i++)
				if (d->qopen[i] == q) {
					d->qopen[i] = d->qopen[--d->qopen_n];
					break;
				}
		}
		NQ_EndQuery(d->list, d->qheap, D3D12_QUERY_TYPE_OCCLUSION, q->slot - 1);
		if (d->qended_n == d->qended_cap) {
			d->qended_cap = d->qended_cap ? d->qended_cap * 2 : 64;
			d->qended = realloc(d->qended, d->qended_cap * sizeof(*d->qended));
		}
		d->qended[d->qended_n++] = q;
	}
	// an event: everything before it is done when the submission of the list the commands are in is; with nothing recorded since the last submission that is the last one
	q->value = (d->cmds || q->occlusion) ? d->pending : d->pending - 1;
	// An event the game ends in the middle of a frame (0x5b7f0, the end of a scene: the main thread waits for it before it fills that scene's frame data again, 0x2f800) sends the
	// commands so far to the GPU at once, so the GPU starts on them before the main thread asks (as a Direct3D 9 driver has them running by then). QA 2026-12-01, Favela's split
	// screen without an upscaler, twice each: 82 / 83 fps without, 104 / 104 with; the main thread's polls of commands not submitted yet went from ~320 a second to 0. One view:
	// 200 / 200 without, 213 / 225 with.
	// MW2COOP_NOEVENTKICK=1: off (QA).
	static int event_kick = -1;
	if (event_kick < 0)
		event_kick = getenv("MW2COOP_NOEVENTKICK") == NULL;
	if (event_kick && !q->occlusion && d->cmds && !d->qopen_n && d->rt_tid == GetCurrentThreadId())
		nat12_kick(d);
}

// a query still open when its list is submitted: ended in that list, resolved with its other ended queries, its value that list's
void nat12_query_force_end(nat_device *d, nat_query *q)
{
	NQ_EndQuery(d->list, d->qheap, D3D12_QUERY_TYPE_OCCLUSION, q->slot - 1);
	q->open = 0;
	q->forced = 1;
	q->value = d->pending;
	if (d->qended_n == d->qended_cap) {
		d->qended_cap = d->qended_cap ? d->qended_cap * 2 : 64;
		d->qended = realloc(d->qended, d->qended_cap * sizeof(*d->qended));
	}
	d->qended[d->qended_n++] = q;
}

void nat12_query_resolve(nat_device *d, nat_query *q)
{
	if (q->occlusion && q->slot)
		ID3D12GraphicsCommandList_ResolveQueryData(d->list, d->qheap, D3D12_QUERY_TYPE_OCCLUSION, q->slot - 1, 1, d->qread, (UINT64)(q->slot - 1) * 8);
}

int nat_query_get(nat_query *q, unsigned *value)
{
	nat_device *d = q->dev;
	if (!q->value) {
		if (value)
			*value = 0;
		return 0;
	}
	if (q->value >= d->pending) { // the query belongs to commands not submitted yet: nothing would ever finish it
		if (d->rt_tid && GetCurrentThreadId() != d->rt_tid) {
			// Another thread: the game's main thread waits for the event of the frame data it is about to fill again (0x2f800 in its wait loop 0x301e0) while the render thread
			// records. The command list is the render thread's: nothing here touches it (nat12_flush from this thread raced with the recording: QA 2026-12-01, about 65 a second on
			// Favela). The render thread submits the commands at its next draw; until then the query is pending, as Direct3D 9's GetData answers.
			d->kick_wanted = 1;
			InterlockedIncrement(&QAC.offthread_polls);
			return 1;
		}
		if (d->cmds)
			nat12_flush(d);
	}
	if (ID3D12Fence_GetCompletedValue(d->fence) < q->value)
		return 1;
	if (value) {
		unsigned v = 1;
		if (q->occlusion && q->slot && d->qread_map) {
			const UINT64 s = *(const UINT64 *)(d->qread_map + (size_t)(q->slot - 1) * 8);
			v = s > 0xffffffffu ? 0xffffffffu : (unsigned)s;
		}
		*value = v;
	}
	return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ buffers
typedef struct {
	ID3D12Resource *res;
	uint8_t *map;
	UINT64 value; // the last submission that read this version
	UINT64 off;   // the offset in res (a piece of a chunk), 0 for an own resource
	chunk_t *chunk;
	D3D12_GPU_VIRTUAL_ADDRESS va; // res's GPU address + off (read once: nat12_buffer_address runs for every stream of every draw)
} bver_t;

#define CHUNK_SIZE (32ull << 20)

// a piece of the current chunk: an upload chunk (mapped), or with vram a video memory chunk (not mapped: written by the copy queue, buffer_to_vram)
static int sub_alloc_in(nat_device *d, UINT64 size, bver_t *v, int vram)
{
	size = (size + 255) & ~255ull;
	if (size > CHUNK_SIZE / 4)
		return 0;
	EnterCriticalSection(&d->lock);
	chunk_t **cur = vram ? &d->cur_vchunk : &d->cur_chunk;
	chunk_t *c = *cur;
	if (!c || c->used + size > c->size) {
		if (c)
			c->full = 1;
		chunk_t *n = calloc(1, sizeof(*n));
		n->size = CHUNK_SIZE;
		// (a video memory buffer stays in COMMON: the copy queue's copy promotes it to COPY_DEST and the draws to the vertex / index buffer states, and a buffer
		// decays to COMMON again at the end of each ExecuteCommandLists, so no barrier is needed on either queue)
		n->res = make_buffer(d, CHUNK_SIZE, vram ? D3D12_HEAP_TYPE_DEFAULT : D3D12_HEAP_TYPE_UPLOAD, vram ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_GENERIC_READ);
		if (!n->res) {
			free(n);
			if (c && c->live == 0) {
				gc_add(d, c->res);
				free(c);
			}
			*cur = NULL;
			LeaveCriticalSection(&d->lock);
			return 0;
		}
		if (!vram) {
			D3D12_RANGE none = {0, 0};
			ID3D12Resource_Map(n->res, 0, &none, (void **)&n->map);
		}
		n->va = ID3D12Resource_GetGPUVirtualAddress(n->res);
		if (c && c->live == 0) {
			gc_add(d, c->res);
			free(c);
		}
		*cur = c = n;
	}
	v->res = c->res;
	v->map = c->map ? c->map + c->used : NULL;
	v->off = c->used;
	v->va = c->va + c->used;
	v->chunk = c;
	c->used += size;
	c->live++;
	LeaveCriticalSection(&d->lock);
	return 1;
}
static int sub_alloc(nat_device *d, UINT64 size, bver_t *v) { return sub_alloc_in(d, size, v, 0); }

static void version_free(nat_device *d, bver_t *v)
{
	if (!v->res)
		return;
	if (!v->chunk) {
		gc_add(d, v->res);
		return;
	}
	EnterCriticalSection(&d->lock);
	chunk_t *c = v->chunk;
	c->live--;
	if (c->live == 0 && c->full) {
		gc_add(d, c->res);
		free(c);
	}
	LeaveCriticalSection(&d->lock);
}

struct nat_buffer {
	void **vt;
	nat_device *dev;
	bver_t ver[8];
	int nver, cur;
	int dynamic;
	int is_index;
	unsigned size;
	uint8_t *cpu;
	uint8_t *stage;
	unsigned synced;
	const volatile int *used;
	int direct; // a staged ring written straight into its current upload version (no stage copy)
	unsigned written_at; // the device's present count at its last lock or map
	unsigned kind; // 2 a skinned vertex ring, 4 another dynamic buffer: the bit of gpu_upload_use that puts its versions into a GPU upload heap
};

static long buffer_nop(void *self)
{
	(void)self;
	return 0;
}
static long buffer_addref(void *self)
{
	(void)self;
	return 1;
}
static long buffer_release(void *self);
static long buffer_lock(void *self, unsigned off, unsigned size, void **out, unsigned flags);
static long buffer_unlock(void *self);
static void *buffer_vt[32];
static void buffer_vt_init(void)
{
	if (buffer_vt[0])
		return;
	for (int i = 0; i < 32; i++)
		buffer_vt[i] = (void *)buffer_nop;
	buffer_vt[1] = (void *)buffer_addref;
	buffer_vt[2] = (void *)buffer_release;
	buffer_vt[11] = (void *)buffer_lock;
	buffer_vt[12] = (void *)buffer_unlock;
}

void (*nat_log_hook)(const char *fmt, ...);

static int add_version(nat_buffer *b, int piece)
{
	if (b->nver >= 8)
		return -1;
	bver_t *v = &b->ver[b->nver];
	memset(v, 0, sizeof(*v));
	if (piece && sub_alloc(b->dev, b->size, v))
		return b->nver++;
	// (video memory the CPU writes through the BAR; not the skinned vertices while FSR 3 / DLSS runs: their motion vector pass reads three vertices of every skinned draw
	// back on the CPU (natdraw12.c mv_record), and a read through the BAR crosses the bus: the split screen with FSR 3 ran 52 fps that way against 67 from system memory)
	if (!piece && (b->dev->gpu_upload_use & b->kind) && !(b->kind == 2 && b->dev->up_on))
		v->res = make_buffer(b->dev, b->size, (D3D12_HEAP_TYPE)5 /* D3D12_HEAP_TYPE_GPU_UPLOAD */, D3D12_RESOURCE_STATE_COMMON);
	if (!v->res)
		v->res = make_buffer(b->dev, b->size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
	if (!v->res)
		return -1;
	D3D12_RANGE none = {0, 0};
	ID3D12Resource_Map(v->res, 0, &none, (void **)&v->map);
	v->va = ID3D12Resource_GetGPUVirtualAddress(v->res);
	return b->nver++;
}

// A static buffer's data (the level's and the models' vertices and indices, written once by the asset loader) goes to video memory, through the upload buffers and the copy
// queue the images use: the direct queue waits for those copies on the GPU before its next list (upload_gpu_wait). Until 2026-12-04 it stayed in an upload heap, which is
// system memory, and the GPU read the geometry over the PCIe bus at every draw: Trainer's heavy split screen scene took 23 ms of GPU time a frame on Direct3D 12 (42 fps)
// against 73 fps on Direct3D 11, whose static buffers are in video memory (MW2COOP_GPUTIME, RTX 3060 Laptop). 0: not done (no video memory left, no copy queue, the QA
// switch MW2COOP_STATIC_UPLOAD=1): the caller keeps the upload heap way.
static int buffer_to_vram(nat_buffer *b, const uint8_t *data)
{
	static int off = -1;
	if (off < 0)
		off = getenv("MW2COOP_STATIC_UPLOAD") != NULL;
	nat_device *d = b->dev;
	if (off || !data || !b->size || b->nver >= 8 || !d->up_map[0] || !d->up_map[1] || !d->clist)
		return 0;
	bver_t *v = &b->ver[b->nver];
	memset(v, 0, sizeof(*v));
	if (!sub_alloc_in(d, b->size, v, 1)) {
		if (b->size <= CHUNK_SIZE / 4 || !(v->res = make_buffer(d, b->size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON))) {
			memset(v, 0, sizeof(*v));
			if (InterlockedIncrement(&d->vram_refused) <= 3 && nat_log_hook)
				nat_log_hook("native12: a static buffer of %u bytes stays in system memory (no video memory for it)", b->size);
			return 0;
		}
		v->va = ID3D12Resource_GetGPUVirtualAddress(v->res);
	}
	EnterCriticalSection(&d->ccs);
	for (UINT64 done = 0; done < b->size;) {
		UINT64 piece = b->size - done;
		if (piece > UP_ARENA / 2)
			piece = UP_ARENA / 2;
		const UINT64 need = (piece + 511) & ~(UINT64)511, at = upload_reserve(d, need);
		memcpy(d->up_map[d->up_cur] + at, data + done, (size_t)piece);
		ID3D12GraphicsCommandList_CopyBufferRegion(d->clist, v->res, v->off + done, d->up_buf[d->up_cur], at, piece);
		d->up_off = at + need;
		done += piece;
	}
	LeaveCriticalSection(&d->ccs);
	InterlockedAdd64(&d->vram_bytes, b->size);
	if (InterlockedIncrement(&d->vram_buffers) == 1 && nat_log_hook)
		nat_log_hook("native12: static vertex and index buffers go to video memory through the copy queue (QA: MW2COOP_STATIC_UPLOAD=1 keeps them in system memory)");
	b->cur = b->nver++;
	return 1;
}

void nat_perf_take(char *out, unsigned out_size) // (Direct3D 11's counters only)
{
	if (out_size)
		out[0] = 0;
}

volatile long nat12_version_waits; // QA: DISCARDs that found all versions of a buffer in flight (each one drained the GPU)

// a fresh memory for a DISCARD: a version the GPU is done with, or a new one
static uint8_t *next_version(nat_buffer *b)
{
	nat_device *d = b->dev;
	const UINT64 done = ID3D12Fence_GetCompletedValue(d->fence);
	for (int k = 1; k <= b->nver; k++) {
		const int i = (b->cur + k) % b->nver;
		if (b->ver[i].value <= done) {
			b->cur = i;
			return b->ver[i].map;
		}
	}
	const int i = add_version(b, 0);
	if (i >= 0) {
		b->cur = i;
		return b->ver[i].map;
	}
	// all eight versions are in flight: finish the frame's commands (nat12_flush waits for the GPU to go idle) and reuse the oldest. Counted for the log: each one
	// stalls the frame (nat12_version_waits)
	nat12_flush(d);
	b->cur = (b->cur + 1) % b->nver;
	nat12_version_waits++;
	return b->ver[b->cur].map;
}

static nat_buffer *buffer_create_kind(nat_device *d, unsigned size, int is_index, int dynamic, const void *initial, unsigned kind)
{
	nat_buffer *b = calloc(1, sizeof(*b));
	buffer_vt_init();
	b->vt = buffer_vt;
	b->dev = d;
	b->dynamic = dynamic;
	b->kind = kind;
	b->is_index = is_index;
	b->size = size;
	if (!dynamic && initial && buffer_to_vram(b, initial)) // (the particles' fixed buffers, natres2.c)
		return b;
	if (add_version(b, !dynamic) < 0) {
		free(b);
		return NULL;
	}
	if (initial)
		memcpy(b->ver[0].map, initial, size);
	return b;
}
nat_buffer *nat_buffer_create(nat_device *d, unsigned size, int is_index, int dynamic, const void *initial) { return buffer_create_kind(d, size, is_index, dynamic, initial, dynamic ? 4 : 0); }

void nat_buffer_destroy(nat_buffer *b)
{
	if (!b)
		return;
	for (int i = 0; i < b->nver; i++)
		version_free(b->dev, &b->ver[i]);
	free(b->cpu);
	free(b->stage);
	free(b);
}

nat_buffer *nat_buffer_create_static(nat_device *d, unsigned size, int is_index, void **block)
{
	nat_buffer *b = calloc(1, sizeof(*b));
	buffer_vt_init();
	b->vt = buffer_vt;
	b->dev = d;
	b->is_index = is_index;
	b->size = size;
	b->cpu = calloc(1, size ? size : 1);
	if (!b->cpu) {
		free(b);
		return NULL;
	}
	*block = b->cpu;
	return b;
}

nat_buffer *nat_buffer_create_staged(nat_device *d, unsigned size, const volatile int *used)
{
	nat_buffer *b = buffer_create_kind(d, size, 0, 1, NULL, 2); // (own upload resources, rotated by Lock: the ring is big and rewritten every frame)
	if (!b)
		return NULL;
	b->dynamic = 0;
	// The game's worker threads skin straight into the upload version (write-combined memory the GPU reads, as Direct3D 9's driver memory was): its skinning code
	// took about four times as long writing into the cached stage (see nat11.c), and the copy to the version is gone. QA: MW2COOP_STAGE_CACHED=1 the old way.
	static int old = -1;
	if (old < 0)
		old = getenv("MW2COOP_STAGE_CACHED") != NULL;
	b->direct = !old;
	b->stage = calloc(1, size);
	if (!b->stage) {
		nat_buffer_destroy(b);
		return NULL;
	}
	b->used = used;
	return b;
}

int nat_buffer_is_staged(const nat_buffer *b) { return b && b->stage != NULL; }

void nat_buffer_sync(nat_buffer *b)
{
	if (!b || !b->stage || !b->used)
		return;
	int u = *b->used;
	if (u < 0)
		return;
	if ((unsigned)u > b->size)
		u = (int)b->size;
	if ((unsigned)u <= b->synced || b->direct)
		return;
	memcpy(b->ver[b->cur].map + b->synced, b->stage + b->synced, (size_t)u - b->synced);
	b->synced = (unsigned)u;
}

void *nat_buffer_map(nat_buffer *b, int mode)
{
	if (b)
		b->written_at = b->dev->presents;
	if (!b->dynamic || b->nver < 1)
		return NULL;
	if (mode == NAT_MAP_DISCARD)
		return next_version(b);
	return b->ver[b->cur].map;
}
void nat_buffer_unmap(nat_buffer *b) { (void)b; }
void *nat_buffer_resource(nat_buffer *b) { return b->ver[b->cur].res; }

D3D12_GPU_VIRTUAL_ADDRESS nat12_buffer_address(nat_buffer *b)
{
	if (!b || b->nver < 1)
		return 0;
	return b->ver[b->cur].va;
}
unsigned nat12_buffer_size(const nat_buffer *b) { return b ? b->size : 0; }
ID3D12Resource *nat12_buffer_version(nat_buffer *b, UINT64 *offset, int *dynamic, const uint8_t **cpu)
{
	if (!b || b->nver < 1)
		return NULL;
	*offset = b->ver[b->cur].off;
	*dynamic = b->dynamic || b->stage || b->dev->presents - b->written_at <= 2;
	*cpu = b->stage && !b->direct ? b->stage : b->ver[b->cur].map;
	return b->ver[b->cur].res;
}
void nat12_buffer_used(nat_device *d, nat_buffer *b)
{
	if (b && b->nver > 0)
		b->ver[b->cur].value = d->pending;
}

static long buffer_release(void *self)
{
	nat_buffer_destroy((nat_buffer *)self);
	return 0;
}

static long buffer_lock(void *self, unsigned off, unsigned size, void **out, unsigned flags)
{
	nat_buffer *b = (nat_buffer *)self;
	(void)size;
	(void)flags;
	if (off > b->size)
		return -1;
	b->written_at = b->dev->presents;
	if (b->stage) { // a staged ring: a new frame (Lock with DISCARD) is a fresh version and the whole stage is free again
		next_version(b);
		b->synced = 0;
		*out = (b->direct ? b->ver[b->cur].map : b->stage) + off;
		return 0;
	}
	if (b->dynamic) {
		uint8_t *p = (flags & 0x1000) ? b->ver[b->cur].map : next_version(b); // D3DLOCK_NOOVERWRITE = 0x1000
		if (!p)
			return -1;
		*out = p + off;
		return 0;
	}
	if (!b->cpu)
		b->cpu = calloc(1, b->size ? b->size : 1);
	if (!b->cpu)
		return -1;
	*out = b->cpu + off;
	return 0;
}

static long buffer_unlock(void *self)
{
	nat_buffer *b = (nat_buffer *)self;
	if (b->dynamic || b->stage || !b->cpu)
		return 0;
	if (buffer_to_vram(b, b->cpu)) {
		// (in video memory)
	} else if (add_version(b, 1) >= 0) {
		b->cur = b->nver - 1;
		memcpy(b->ver[b->cur].map, b->cpu, b->size);
	}
	free(b->cpu);
	b->cpu = NULL;
	return 0;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ shaders
struct nat_shader {
	IUnknown *blob;
	int is_vs;
	unsigned nconst;
	uint64_t id; // unique for the run (nat12_new_id): the pipeline cache's key, never an address a later shader can have
	uint64_t cache_key; // the disk cache's key of its HLSL (natcache.h nc_key): the same in every run, for the pipeline recipes
};

static volatile LONG64 next_object_id;
uint64_t nat12_new_id(void) { return (uint64_t)InterlockedIncrement64(&next_object_id); }
uint64_t nat12_shader_id(const nat_shader *s) { return s ? s->id : 0; }
uint64_t nat12_shader_cache_key(const nat_shader *s) { return s ? s->cache_key : 0; }
unsigned nat12_cache_key_seen(uint64_t key) { return nc_seen_has(key); }
unsigned nat12_cache_gen(int next) { return next ? (unsigned)InterlockedIncrement(&nc_seen_gen) : (unsigned)nc_seen_gen; }
unsigned nat12_hold_limit_ms(void) { return nc_hold_limit(); }
void *nat12_cache_blob(uint64_t key, size_t *size) { return nc_load_key(key, size); }
// any object (a pipeline state) released once the GPU is past what is recorded now: the garbage list releases through IUnknown's Release, the
// third slot of every COM object's table
void nat12_release_later(nat_device *d, void *object) { gc_add(d, (ID3D12Resource *)object); }

static struct {
	volatile LONG64 ticks[4]; // [3]: the present's wait for the pipelines worker threads made (n: how many), its frame not shown
	volatile LONG n[4];
	LONGLONG last; // the last present's QueryPerformanceCounter
	int ms;	       // MW2COOP_HITCHLOG (-1: not read yet, 0: off)
	unsigned logged;
} QAH = {{0}, {0}, 0, -1, 0};
void nat12_qa_hitch_wait(unsigned count, long long ticks)
{
	if (!nat12_qa_hitch_on())
		return;
	InterlockedAdd64(&QAH.ticks[3], ticks);
	InterlockedAdd(&QAH.n[3], (LONG)count);
}
int nat12_qa_hitch_on(void)
{
	if (QAH.ms < 0) {
		const char *v = getenv("MW2COOP_HITCHLOG");
		QAH.ms = v ? (atoi(v) > 0 ? atoi(v) : 25) : 0;
	}
	return QAH.ms;
}
void nat12_qa_hitch_add(int kind, long long ticks)
{
	if (kind < 0 || kind > 2 || !nat12_qa_hitch_on())
		return;
	InterlockedAdd64(&QAH.ticks[kind], ticks);
	InterlockedIncrement(&QAH.n[kind]);
}
// at each present: a frame longer than MW2COOP_HITCHLOG ms is logged with what it made that was new (up to 3000 lines: the loading screen alone, at 30 frames a second, used up 300 before a level began)
static void qa_hitch_present(nat_device *d)
{
	if (!nat12_qa_hitch_on())
		return;
	LARGE_INTEGER now, f;
	QueryPerformanceCounter(&now);
	QueryPerformanceFrequency(&f);
	const double ms = QAH.last ? (double)(now.QuadPart - QAH.last) * 1000.0 / (double)f.QuadPart : 0.0;
	QAH.last = now.QuadPart;
	double t[4];
	LONG n[4];
	for (int k = 0; k < 4; k++) {
		t[k] = (double)InterlockedExchange64(&QAH.ticks[k], 0) * 1000.0 / (double)f.QuadPart;
		n[k] = InterlockedExchange(&QAH.n[k], 0);
	}
	if (ms >= (double)QAH.ms && QAH.logged < 3000 && nat_log_hook) {
		QAH.logged++;
		nat_log_hook("native12: hitch %.1f ms at present %u: %ld new pipeline states (%.1f ms), %ld shaders from the disk cache (%.1f ms), %ld compiled (%.1f ms); %ld pipeline states "
			     "made by the workers (%.1f ms of waiting)", ms, d->presents, (long)n[0], t[0], (long)n[1], t[1], (long)n[2], t[2], (long)n[3], t[3]);
	}
}

static _Thread_local int qa_compiled_last; // (QA, MW2COOP_HITCHLOG: the last nat_shader_from_hlsl of this thread compiled, nothing in the disk cache)

nat_shader *nat_shader_from_hlsl(nat_device *d, const char *hlsl, int is_vs, char *err, size_t err_size)
{
	(void)d;
	LARGE_INTEGER qa_t0;
	if (nat12_qa_hitch_on())
		QueryPerformanceCounter(&qa_t0);
	int qa_compiled = 0;
	qa_compiled_last = 0;
	if (!load_compiler()) {
		set_err(err, err_size, "d3dcompiler_47.dll %lu", 0);
		return NULL;
	}
	IUnknown *code = NULL, *msgs = NULL;
	HRESULT hr = E_FAIL;
	{ // compiled before (an earlier run): the code comes from the disk cache
		size_t csize = 0;
		void *cdata = nc_load(hlsl, is_vs, &csize);
		if (cdata) {
			static HRESULT(WINAPI * p_blob)(SIZE_T, IUnknown **);
			if (!p_blob && h_compiler)
				p_blob = (void *)GetProcAddress(h_compiler, "D3DCreateBlob");
			if (p_blob && SUCCEEDED(p_blob(csize, &code)) && code) {
				memcpy(blob_ptr(code), cdata, csize);
				hr = S_OK;
			}
			free(cdata);
		}
	}
	if (!code) {
		qa_compiled = 1;
		hr = p_compile(hlsl, strlen(hlsl), "nat", NULL, NULL, "main", is_vs ? "vs_5_0" : "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | (1 << 14), 0, &code, &msgs);
		if (SUCCEEDED(hr) && code)
			nc_store(hlsl, is_vs, blob_ptr(code), blob_size(code));
	}
	if (nat12_qa_hitch_on()) {
		LARGE_INTEGER qa_t1;
		QueryPerformanceCounter(&qa_t1);
		nat12_qa_hitch_add(qa_compiled ? 2 : 1, qa_t1.QuadPart - qa_t0.QuadPart);
		qa_compiled_last = qa_compiled;
	}
	if (FAILED(hr) || !code) {
		if (err && err_size)
			snprintf(err, err_size, "compile: %lx %s", (unsigned long)hr, msgs ? (const char *)blob_ptr(msgs) : "");
		if (msgs)
			IUnknown_Release(msgs);
		return NULL;
	}
	if (msgs)
		IUnknown_Release(msgs);
	nat_shader *s = calloc(1, sizeof(*s));
	s->is_vs = is_vs;
	s->blob = code;
	s->id = nat12_new_id();
	s->cache_key = nc_key(hlsl, is_vs);
	nc_seen_add(s->cache_key);
	return s;
}

// (the worker threads of natcache.h) one variant of a shader, compiled into the disk cache when it is not there yet
static void warm_variant(const uint32_t *code, size_t dwords, int flags, const sm3_int_input *ints, int nints)
{
	char *hlsl = NULL, why[160] = "";
	int is_vs = 0;
	if (!sm3_translate_vs(code, dwords, flags, ints, nints, &hlsl, &is_vs, why, sizeof(why)))
		return;
	nc_seen_add(nc_key(hlsl, is_vs));
	if (nc_exists(hlsl, is_vs)) {
		// (in the cache already)
	} else if (load_compiler()) {
		IUnknown *blob = NULL, *msgs = NULL;
		if (SUCCEEDED(p_compile(hlsl, strlen(hlsl), "nat", NULL, NULL, "main", is_vs ? "vs_5_0" : "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | (1 << 14), 0, &blob, &msgs)) && blob) {
			nc_store(hlsl, is_vs, blob_ptr(blob), blob_size(blob));
		}
		if (blob)
			IUnknown_Release(blob);
		if (msgs)
			IUnknown_Release(msgs);
	}
	free(hlsl);
}

// the shader's warm-up variants (the common one, one per set of integer inputs or shadow sampler mask), or the one variant of the job
static void warm_one(const nc_job *j) { nc_warm_job(j, SM3_ALPHA_TEST | SM3_D3D12, warm_variant); }

void nat_shader_prewarm(const uint32_t *code, size_t dwords)
{
	nc_after_warm = nd_pipelines_prewarm; // (natdraw12.c: before a level's first picture, after the shaders)
	nc_pipes_start = nd_pipelines_prewarm_queue; // (the same while the level's load waits: natcache.h nc_frame_tick)
	nc_pipes_left = nd_pipelines_warm_left;
	nc_enqueue(code, dwords, warm_one);
}

void nat_shader_note_ints(const void *ints, int n, unsigned sig)
{
	if (nc_note_ints((const sm3_int_input *)ints, n, sig) && nat12_qa_hitch_on() && nat_log_hook)
		nat_log_hook("native12: warm-up: a new set of integer vertex inputs (%d of them): the vertex shaders queued from now on are compiled for it too", n);
}

void nat_shader_note_mask(unsigned mask)
{
	if (nc_note_mask(mask) && nat_log_hook)
		nat_log_hook("native12: warm-up: shadow maps in the samplers 0x%x: the pixel shaders queued from now on are compiled for them too", mask & 0xffffu);
}

// The variant from the disk cache only (the moving objects' velocity variants, natdraw12.c): when it is not compiled yet it is queued for the warm-up's workers, at the front, and NULL
// comes back with *pending set (try again later, with *pending still set: it is not queued twice); without workers (MW2COOP_NOPREWARM) it is compiled here as before
nat_shader *nat_shader_from_sm3_ready(nat_device *d, const uint32_t *code, size_t dwords, int alpha_test, const void *int_inputs, int nint_inputs, int *pending, char *err, size_t err_size)
{
	const int queued = *pending;
	*pending = 0;
	const int flags = (alpha_test & 1 ? SM3_ALPHA_TEST : 0) | (alpha_test & 0xffff00) | (alpha_test & 0x1000000 ? SM3_VELOCITY : 0) | (alpha_test & 0x2000000 ? SM3_VELOCITY_PREVPOS : 0) | SM3_D3D12;
	char *hlsl = NULL, why[160] = "";
	int is_vs = 0;
	if (!sm3_translate_vs(code, dwords, flags, (const sm3_int_input *)int_inputs, nint_inputs, &hlsl, &is_vs, why, sizeof(why))) {
		if (err && err_size)
			snprintf(err, err_size, "translate: %s", why);
		return NULL;
	}
	const unsigned nconst = (unsigned)sm3_last_const_count();
	if (!nc_exists(hlsl, is_vs)) {
		free(hlsl);
		if (queued || nc_enqueue_variant(code, dwords, flags, (const sm3_int_input *)int_inputs, nint_inputs, warm_one)) {
			*pending = 1;
			return NULL;
		}
		return nat_shader_from_sm3(d, code, dwords, alpha_test, int_inputs, nint_inputs, err, err_size); // (no workers: MW2COOP_NOPREWARM)
	}
	nat_shader *s = nat_shader_from_hlsl(d, hlsl, is_vs, err, err_size); // (from the disk cache; compiled here only when the file went away)
	free(hlsl);
	if (s)
		s->nconst = nconst;
	return s;
}

long long nat_shader_wait_queued(void)
{
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	nc_wait_variants(2000); // (a worker is free within one compile: natcache.h; what is not made by then is compiled in the frame that needs it, natdraw12.c variant())
	QueryPerformanceCounter(&t1);
	return t1.QuadPart - t0.QuadPart;
}

nat_shader *nat_shader_from_sm3(nat_device *d, const uint32_t *code, size_t dwords, int alpha_test, const void *int_inputs, int nint_inputs, char *err, size_t err_size)
{
	char *hlsl = NULL, why[160] = "";
	int is_vs = 0;
	// (alpha_test: bit 0 = the alpha test, bits 8..23 = SM3_SHADOW_MASK; the pixel shaders' constant buffers move to b3.. for the root signature)
	// (bit 24: SM3_VELOCITY, the moving objects' motion vectors: natdraw12.c nd_object_motion)
	if (!sm3_translate_vs(code, dwords, (alpha_test & 1 ? SM3_ALPHA_TEST : 0) | (alpha_test & 0xffff00) | (alpha_test & 0x1000000 ? SM3_VELOCITY : 0) | (alpha_test & 0x2000000 ? SM3_VELOCITY_PREVPOS : 0) | SM3_D3D12,
			       (const sm3_int_input *)int_inputs, nint_inputs, &hlsl, &is_vs, why, sizeof(why))) {
		if (err && err_size)
			snprintf(err, err_size, "translate: %s", why);
		return NULL;
	}
	const unsigned nconst = (unsigned)sm3_last_const_count();
	nat_shader *s = nat_shader_from_hlsl(d, hlsl, is_vs, err, err_size);
	free(hlsl);
	if (s)
		s->nconst = nconst;
	if (s && qa_compiled_last && nat12_qa_hitch_on()) { // QA: a shader compiled where it is drawn: which variant, and whether the warm-up's common variant of it was ready
		static LONG told;
		if (InterlockedIncrement(&told) <= 400 && nat_log_hook) {
			char *common = NULL;
			int cvs = 0, ready = -1;
			const int is_common = (alpha_test & ~1) == 0 && nint_inputs == 0; // (it was just stored: the cache says nothing about the warm-up then)
			if (!is_common && sm3_translate_vs(code, dwords, SM3_ALPHA_TEST | SM3_D3D12, NULL, 0, &common, &cvs, why, sizeof(why))) {
				ready = nc_exists(common, cvs);
				free(common);
			}
			nat_log_hook("native12: compiled at its draw: %s, flags 0x%x (shadow mask 0x%x%s%s), %d integer inputs; %s", is_vs ? "VS" : "PS", (unsigned)alpha_test,
				     (unsigned)(alpha_test >> 8) & 0xffffu, alpha_test & 0x1000000 ? ", velocity" : "", alpha_test & 0x2000000 ? ", previous positions" : "", nint_inputs,
				     is_common ? "the common variant: the warm-up had not reached it" : ready < 0 ? "the common variant does not translate"
				     : ready ? "another variant (the common one was in the cache)" : "another variant (the common one was not in the cache yet)");
		}
	}
	return s;
}

void nat_shader_destroy(nat_shader *s)
{
	if (!s)
		return;
	if (s->blob)
		IUnknown_Release(s->blob);
	free(s);
}
void *nat_shader_object(nat_shader *s) { (void)s; return NULL; }
void *nat_shader_blob(nat_shader *s, size_t *size)
{
	if (size)
		*size = blob_size(s->blob);
	return blob_ptr(s->blob);
}
void *nat12_shader_blob(nat_shader *s, size_t *size) { return nat_shader_blob(s, size); }
int nat_shader_is_vs(const nat_shader *s) { return s->is_vs; }
unsigned nat12_shader_nconst(const nat_shader *s) { return s->nconst ? s->nconst : 256; }

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ outputs, modes, screenshots
int nat_list_modes(int output, nat_mode *out, int max)
{
	IDXGIFactory *fac = NULL;
	IDXGIAdapter *ad = NULL;
	IDXGIOutput *o = NULL;
	int n = 0;
	if (FAILED(CreateDXGIFactory(&IID_IDXGIFactory, (void **)&fac)) || FAILED(IDXGIFactory_EnumAdapters(fac, 0, &ad)) || FAILED(IDXGIAdapter_EnumOutputs(ad, (UINT)output, &o)))
		goto done;
	{
		UINT count = 0;
		IDXGIOutput_GetDisplayModeList(o, DXGI_FORMAT_B8G8R8A8_UNORM, 0, &count, NULL);
		DXGI_MODE_DESC *m = calloc(count ? count : 1, sizeof(*m));
		if (m && SUCCEEDED(IDXGIOutput_GetDisplayModeList(o, DXGI_FORMAT_B8G8R8A8_UNORM, 0, &count, m))) {
			for (UINT i = 0; i < count && n < max; i++) {
				out[n].w = m[i].Width;
				out[n].h = m[i].Height;
				out[n].hz = m[i].RefreshRate.Denominator ? (m[i].RefreshRate.Numerator + m[i].RefreshRate.Denominator / 2) / m[i].RefreshRate.Denominator : 0;
				n++;
			}
		}
		free(m);
	}
done:
	if (o)
		IDXGIOutput_Release(o);
	if (ad)
		IDXGIAdapter_Release(ad);
	if (fac)
		IDXGIFactory_Release(fac);
	return n;
}

void *nat_output_monitor(int output)
{
	IDXGIFactory *fac = NULL;
	IDXGIAdapter *ad = NULL;
	IDXGIOutput *o = NULL;
	void *mon = NULL;
	if (SUCCEEDED(CreateDXGIFactory(&IID_IDXGIFactory, (void **)&fac)) && SUCCEEDED(IDXGIFactory_EnumAdapters(fac, 0, &ad)) && SUCCEEDED(IDXGIAdapter_EnumOutputs(ad, (UINT)output, &o))) {
		DXGI_OUTPUT_DESC od;
		if (SUCCEEDED(IDXGIOutput_GetDesc(o, &od)))
			mon = od.Monitor;
	}
	if (o)
		IDXGIOutput_Release(o);
	if (ad)
		IDXGIAdapter_Release(ad);
	if (fac)
		IDXGIFactory_Release(fac);
	return mon;
}

int nat_output_count(void)
{
	IDXGIFactory *fac = NULL;
	IDXGIAdapter *ad = NULL;
	int n = 0;
	if (SUCCEEDED(CreateDXGIFactory(&IID_IDXGIFactory, (void **)&fac)) && SUCCEEDED(IDXGIFactory_EnumAdapters(fac, 0, &ad))) {
		IDXGIOutput *o = NULL;
		while (SUCCEEDED(IDXGIAdapter_EnumOutputs(ad, (UINT)n, &o))) {
			IDXGIOutput_Release(o);
			n++;
		}
	}
	if (ad)
		IDXGIAdapter_Release(ad);
	if (fac)
		IDXGIFactory_Release(fac);
	return n;
}

unsigned nat_image_d3d9_format(const nat_image *i) { return i->desc.d3d9_format; }

int nat_image_download(nat_image *im, unsigned level, void **out, unsigned *pitch, unsigned *rows)
{
	nat_device *d = im ? im->dev : NULL;
	if (!d || !im->res || level >= im->levels)
		return 0;
	nat12_image_transition(d, im, D3D12_RESOURCE_STATE_COPY_SOURCE);
	D3D12_RESOURCE_DESC rd = ID3D12Resource_GetDesc(im->res);
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
	UINT nrows;
	UINT64 rowsize, total;
	ID3D12Device_GetCopyableFootprints(d->dev, &rd, level, 1, 0, &fp, &nrows, &rowsize, &total);
	ID3D12Resource *rb = make_buffer(d, total, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
	if (!rb)
		return 0;
	D3D12_TEXTURE_COPY_LOCATION dst = {0}, sl = {0};
	dst.pResource = rb;
	dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	dst.PlacedFootprint = fp;
	sl.pResource = im->res;
	sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	sl.SubresourceIndex = level;
	NQ_CopyTextureRegion(d->list, &dst, 0, 0, 0, &sl, NULL);
	nat12_flush(d);
	int ok = 0;
	uint8_t *map = NULL;
	D3D12_RANGE all = {0, (SIZE_T)total};
	if (SUCCEEDED(ID3D12Resource_Map(rb, 0, &all, (void **)&map))) {
		uint8_t *buf = malloc((size_t)fp.Footprint.RowPitch * nrows);
		if (buf) {
			memcpy(buf, map, (size_t)fp.Footprint.RowPitch * nrows);
			*out = buf;
			*pitch = fp.Footprint.RowPitch;
			*rows = nrows;
			ok = 1;
		}
		D3D12_RANGE none = {0, 0};
		ID3D12Resource_Unmap(rb, 0, &none);
	}
	ID3D12Resource_Release(rb);
	return ok;
}

// A texture read back off the render thread (the main thread builds the logo and the pad pictures from the game's textures at the main menu):
// nat_image_download records into the render thread's command list and flushes it, which that thread may be recording into at the same moment
// (audit 2026-11-18, DX F3). This one has an allocator, a list and a fence of its own on the same queue; an image whose state is tracked (a render
// target) is put back in the state it had. A plain texture needs no barrier: a copy promotes it and it decays back.
static SRWLOCK side_lock = SRWLOCK_INIT;
static ID3D12CommandAllocator *side_alloc;
static ID3D12GraphicsCommandList *side_list;
static ID3D12Fence *side_fence;
static HANDLE side_event;
static UINT64 side_value;

int nat12_image_download_side(nat_image *im, unsigned level, void **out, unsigned *pitch, unsigned *rows)
{
	nat_device *d = im ? im->dev : NULL;
	if (!d || !im->res || level >= im->levels)
		return 0;
	AcquireSRWLockExclusive(&side_lock);
	int ok = 0;
	if (!side_alloc) {
		if (FAILED(ID3D12Device_CreateCommandAllocator(d->dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&side_alloc)))
			side_alloc = NULL;
		else if (FAILED(ID3D12Device_CreateCommandList(d->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, side_alloc, NULL, &IID_ID3D12GraphicsCommandList, (void **)&side_list)) ||
			 FAILED(ID3D12Device_CreateFence(d->dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&side_fence)) ||
			 !(side_event = CreateEventA(NULL, FALSE, FALSE, NULL))) {
			if (side_list)
				ID3D12GraphicsCommandList_Release(side_list);
			if (side_fence)
				ID3D12Fence_Release(side_fence);
			ID3D12CommandAllocator_Release(side_alloc);
			side_alloc = NULL, side_list = NULL, side_fence = NULL;
		} else
			ID3D12GraphicsCommandList_Close(side_list);
	}
	if (!side_alloc) {
		ReleaseSRWLockExclusive(&side_lock);
		return 0;
	}
	D3D12_RESOURCE_DESC rd = ID3D12Resource_GetDesc(im->res);
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
	UINT nrows;
	UINT64 rowsize, total;
	ID3D12Device_GetCopyableFootprints(d->dev, &rd, level, 1, 0, &fp, &nrows, &rowsize, &total);
	ID3D12Resource *rb = make_buffer(d, total, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
	if (rb && SUCCEEDED(ID3D12CommandAllocator_Reset(side_alloc)) && SUCCEEDED(ID3D12GraphicsCommandList_Reset(side_list, side_alloc, NULL))) {
		const D3D12_RESOURCE_STATES was = im->state;
		D3D12_RESOURCE_BARRIER b = {0};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = im->res;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		const int turn = im->tracked && was != D3D12_RESOURCE_STATE_COPY_SOURCE;
		if (turn) {
			b.Transition.StateBefore = was;
			b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
			ID3D12GraphicsCommandList_ResourceBarrier(side_list, 1, &b);
		}
		D3D12_TEXTURE_COPY_LOCATION dst = {0}, sl = {0};
		dst.pResource = rb;
		dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		dst.PlacedFootprint = fp;
		sl.pResource = im->res;
		sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		sl.SubresourceIndex = level;
		ID3D12GraphicsCommandList_CopyTextureRegion(side_list, &dst, 0, 0, 0, &sl, NULL);
		if (turn) {
			b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
			b.Transition.StateAfter = was;
			ID3D12GraphicsCommandList_ResourceBarrier(side_list, 1, &b);
		}
		if (SUCCEEDED(ID3D12GraphicsCommandList_Close(side_list))) {
			upload_gpu_wait(d); // (the image's own upload, if it is still on the copy queue)
			ID3D12CommandList *l[1] = {(ID3D12CommandList *)side_list};
			ID3D12CommandQueue_ExecuteCommandLists(d->queue, 1, l);
			ID3D12CommandQueue_Signal(d->queue, side_fence, ++side_value);
			if (ID3D12Fence_GetCompletedValue(side_fence) < side_value) {
				ID3D12Fence_SetEventOnCompletion(side_fence, side_value, side_event);
				WaitForSingleObject(side_event, 5000);
			}
			uint8_t *map = NULL;
			D3D12_RANGE all = {0, (SIZE_T)total};
			if (ID3D12Fence_GetCompletedValue(side_fence) >= side_value && SUCCEEDED(ID3D12Resource_Map(rb, 0, &all, (void **)&map))) {
				uint8_t *buf = malloc((size_t)fp.Footprint.RowPitch * nrows);
				if (buf) {
					memcpy(buf, map, (size_t)fp.Footprint.RowPitch * nrows);
					*out = buf;
					*pitch = fp.Footprint.RowPitch;
					*rows = nrows;
					ok = 1;
				}
				D3D12_RANGE none = {0, 0};
				ID3D12Resource_Unmap(rb, 0, &none);
			}
		}
	}
	if (rb && ok)
		ID3D12Resource_Release(rb);
	else if (rb)
		gc_add(d, rb); // (not known to be finished: released once the main fence is past it)
	ReleaseSRWLockExclusive(&side_lock);
	return ok;
}

int nat_read_pixel(nat_device *d, nat_image *im, unsigned x, unsigned y, uint32_t *out)
{
	nat_image *src = im ? im : d->scene;
	if (!im && d->samples > 1 && d->resolved) {
		nat_scene_resolve(d);
		src = d->resolved;
	}
	if (x >= src->desc.w || y >= src->desc.h)
		return 0;
	nat12_image_transition(d, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
	D3D12_RESOURCE_DESC rd = ID3D12Resource_GetDesc(src->res);
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
	UINT rows;
	UINT64 rowsize, total;
	ID3D12Device_GetCopyableFootprints(d->dev, &rd, 0, 1, 0, &fp, &rows, &rowsize, &total);
	ID3D12Resource *rb = make_buffer(d, total, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
	if (!rb)
		return 0;
	D3D12_TEXTURE_COPY_LOCATION dst = {0}, sl = {0};
	dst.pResource = rb;
	dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	dst.PlacedFootprint = fp;
	sl.pResource = src->res;
	sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	NQ_CopyTextureRegion(d->list, &dst, 0, 0, 0, &sl, NULL);
	nat12_flush(d);
	int ok = 0;
	uint8_t *map = NULL;
	D3D12_RANGE all = {0, (SIZE_T)total};
	if (SUCCEEDED(ID3D12Resource_Map(rb, 0, &all, (void **)&map))) {
		*out = ((uint32_t *)(map + (size_t)y * fp.Footprint.RowPitch))[x];
		D3D12_RANGE none = {0, 0};
		ID3D12Resource_Unmap(rb, 0, &none);
		ok = 1;
	}
	ID3D12Resource_Release(rb);
	return ok;
}

int nat_sample_scene(nat_device *d, unsigned cols, unsigned rows, uint32_t *out)
{
	const unsigned w = d->p.width, h = d->p.height;
	for (unsigned r = 0; r < rows; r++)
		for (unsigned c = 0; c < cols; c++)
			if (!nat_read_pixel(d, NULL, (c * 2 + 1) * w / (cols * 2), (r * 2 + 1) * h / (rows * 2), &out[r * cols + c]))
				return 0;
	return 1;
}

nat_image *nat_frame_picture(nat_device *d) { return d->up_on && d->up_done && d->up_img[1] ? d->up_img[1] : NULL; }

int nat_save_scene_bmp(nat_device *d, const char *path)
{
	// (an upscaled frame: its output-size picture with the 2D, what the present shows; the scene has neither the HUD nor, since 2026-12-02, the menus)
	const int up = d->up_on && d->up_done && d->up_img[1];
	const unsigned w = up ? BW(d) : d->p.width, h = up ? BH(d) : d->p.height;
	nat_image *src = up ? d->up_img[1] : d->scene;
	if (!up && d->samples > 1 && d->resolved) {
		nat_scene_resolve(d);
		src = d->resolved;
	}
	nat12_image_transition(d, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
	D3D12_RESOURCE_DESC rd = ID3D12Resource_GetDesc(src->res);
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
	UINT rows;
	UINT64 rowsize, total;
	ID3D12Device_GetCopyableFootprints(d->dev, &rd, 0, 1, 0, &fp, &rows, &rowsize, &total);
	ID3D12Resource *rb = make_buffer(d, total, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
	if (!rb)
		return 0;
	D3D12_TEXTURE_COPY_LOCATION dst = {0}, sl = {0};
	dst.pResource = rb;
	dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	dst.PlacedFootprint = fp;
	sl.pResource = src->res;
	sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	sl.SubresourceIndex = 0;
	NQ_CopyTextureRegion(d->list, &dst, 0, 0, 0, &sl, NULL);
	nat12_flush(d);
	int ok = 0;
	uint8_t *map = NULL;
	D3D12_RANGE all = {0, (SIZE_T)total};
	if (SUCCEEDED(ID3D12Resource_Map(rb, 0, &all, (void **)&map))) {
		FILE *f = fopen(path, "wb");
		if (f) {
			uint8_t hdr[54] = {'B', 'M'};
			const uint32_t size = 54 + w * h * 4, off = 54, dib = 40, planes_bpp = 1 | 32u << 16;
			memcpy(hdr + 2, &size, 4);
			memcpy(hdr + 10, &off, 4);
			memcpy(hdr + 14, &dib, 4);
			memcpy(hdr + 18, &w, 4);
			const int32_t nh = -(int32_t)h;
			memcpy(hdr + 22, &nh, 4);
			memcpy(hdr + 26, &planes_bpp, 4);
			fwrite(hdr, 1, 54, f);
			for (unsigned y = 0; y < h; y++)
				fwrite(map + (size_t)y * fp.Footprint.RowPitch, 4, w, f);
			fclose(f);
			ok = 1;
		}
		D3D12_RANGE none = {0, 0};
		ID3D12Resource_Unmap(rb, 0, &none);
	}
	ID3D12Resource_Release(rb);
	return ok;
}
#endif
