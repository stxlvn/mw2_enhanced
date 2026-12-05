// The Direct3D 12 renderer's submit thread (see nat12q.h): a single-producer single-consumer ring of the command list's calls. The render thread (the producer)
// writes a record per call (an op, its size, the arguments by value: arrays and structures are copied, objects are pointers that the device keeps alive until the
// GPU is done with them, which is after the replay: their release is tied to a fence value that is only signalled by a submit, and a submit drains the queue first).
// The submit thread (the consumer) replays the records into the real list in order. When the ring is empty it spins a little and then sleeps on an event that the
// producer sets only while it sleeps.
#define COBJMACROS
#include <windows.h>
#include <d3d12.h>
#include <stdint.h>
#include <string.h>

#include "nat12q.h"

volatile int nq_rec_on;
ID3D12GraphicsCommandList *nq_list;

enum {
	OP_WRAP = 1,
	OP_ROOTSIG,
	OP_PSO,
	OP_CBV,
	OP_SRV,
	OP_TABLE,
	OP_HEAPS,
	OP_TOPO,
	OP_VB,
	OP_IB,
	OP_IB_NULL,
	OP_VP,
	OP_SC,
	OP_RT,
	OP_STENCIL,
	OP_CLEAR_RT,
	OP_CLEAR_DS,
	OP_DRAW,
	OP_DRAWI,
	OP_BARRIER,
	OP_RESOLVE,
	OP_COPYTEX,
	OP_COPYBUF,
	OP_QBEGIN,
	OP_QEND,
};

typedef struct {
	uint32_t op, size; // size: the whole record, a multiple of 8
} hdr_t;

#define RING_SIZE (4u << 20) // (a power of two)
#define REC_MAX 4096u

static uint8_t *ring;
static struct {
	volatile uint64_t pos;
	char pad[56];
} prod, cons; // prod.pos: bytes published by the render thread; cons.pos: bytes replayed (each on its own cache line)
static volatile LONG sleeping; // the consumer waits on `wake`
static HANDLE wake, thread;
static volatile int quit, running, direct;
static uint64_t wpos; // the producer's write position (published into prod.pos by publish, every 32 records and before any wait)
static unsigned long long n_records, n_drains;
static LONGLONG drain_ticks;

int nq_running(void) { return running; }

void nq_stats(unsigned long long *records, unsigned long long *drains, double *drain_ms)
{
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	*records = n_records, *drains = n_drains, *drain_ms = (double)drain_ticks * 1000.0 / (double)f.QuadPart;
	n_records = n_drains = 0, drain_ticks = 0;
}

#define CBAR() __asm__ __volatile__("" ::: "memory") // (orders the compiler only: x86 keeps stores after stores and loads after loads)
static unsigned unpublished; // records written since the last publish
// The records written so far become visible to the submit thread, which is woken if it sleeps (one SetEvent a sleep: the one who clears the flag sets the event).
static void publish(void)
{
	CBAR();
	prod.pos = wpos;
	unpublished = 0;
	MemoryBarrier(); // (the store above before the read below: else a sleeper that looked just before it would not be woken)
	if (sleeping && InterlockedExchange(&sleeping, 0))
		SetEvent(wake);
}

static void replay(const hdr_t *h)
{
	ID3D12GraphicsCommandList *l = nq_list;
	const uint8_t *p = (const uint8_t *)(h + 1);
#define ARG(type, off) (*(type const *)(p + (off)))
	switch (h->op) {
	case OP_ROOTSIG:
		ID3D12GraphicsCommandList_SetGraphicsRootSignature(l, ARG(ID3D12RootSignature *, 0));
		break;
	case OP_PSO:
		ID3D12GraphicsCommandList_SetPipelineState(l, ARG(ID3D12PipelineState *, 0));
		break;
	case OP_CBV:
		ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(l, ARG(UINT, 0), ARG(D3D12_GPU_VIRTUAL_ADDRESS, 8));
		break;
	case OP_SRV:
		ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(l, ARG(UINT, 0), ARG(D3D12_GPU_VIRTUAL_ADDRESS, 8));
		break;
	case OP_TABLE:
		ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(l, ARG(UINT, 0), ARG(D3D12_GPU_DESCRIPTOR_HANDLE, 8));
		break;
	case OP_HEAPS:
		ID3D12GraphicsCommandList_SetDescriptorHeaps(l, ARG(UINT, 0), (ID3D12DescriptorHeap *const *)(p + 8));
		break;
	case OP_TOPO:
		ID3D12GraphicsCommandList_IASetPrimitiveTopology(l, ARG(D3D12_PRIMITIVE_TOPOLOGY, 0));
		break;
	case OP_VB:
		ID3D12GraphicsCommandList_IASetVertexBuffers(l, ARG(UINT, 0), ARG(UINT, 4), (const D3D12_VERTEX_BUFFER_VIEW *)(p + 8));
		break;
	case OP_IB:
		ID3D12GraphicsCommandList_IASetIndexBuffer(l, (const D3D12_INDEX_BUFFER_VIEW *)p);
		break;
	case OP_IB_NULL:
		ID3D12GraphicsCommandList_IASetIndexBuffer(l, NULL);
		break;
	case OP_VP:
		ID3D12GraphicsCommandList_RSSetViewports(l, ARG(UINT, 0), (const D3D12_VIEWPORT *)(p + 8));
		break;
	case OP_SC:
		ID3D12GraphicsCommandList_RSSetScissorRects(l, ARG(UINT, 0), (const D3D12_RECT *)(p + 8));
		break;
	case OP_RT: { // n, single, has_dsv, dsv, rtv[n]
		const UINT n = ARG(UINT, 0);
		const int has_dsv = (int)ARG(UINT, 8);
		ID3D12GraphicsCommandList_OMSetRenderTargets(l, n, n ? (const D3D12_CPU_DESCRIPTOR_HANDLE *)(p + 24) : NULL, (BOOL)ARG(UINT, 4), has_dsv ? (const D3D12_CPU_DESCRIPTOR_HANDLE *)(p + 16) : NULL);
		break;
	}
	case OP_STENCIL:
		ID3D12GraphicsCommandList_OMSetStencilRef(l, ARG(UINT, 0));
		break;
	case OP_CLEAR_RT: { // rtv, rgba[4], n, rects
		const UINT n = ARG(UINT, 24);
		ID3D12GraphicsCommandList_ClearRenderTargetView(l, ARG(D3D12_CPU_DESCRIPTOR_HANDLE, 0), (const FLOAT *)(p + 8), n, n ? (const D3D12_RECT *)(p + 32) : NULL);
		break;
	}
	case OP_CLEAR_DS: { // dsv, flags, depth, stencil, n, rects
		const UINT n = ARG(UINT, 20);
		ID3D12GraphicsCommandList_ClearDepthStencilView(l, ARG(D3D12_CPU_DESCRIPTOR_HANDLE, 0), ARG(D3D12_CLEAR_FLAGS, 8), ARG(FLOAT, 12), (UINT8)ARG(UINT, 16), n, n ? (const D3D12_RECT *)(p + 24) : NULL);
		break;
	}
	case OP_DRAW:
		ID3D12GraphicsCommandList_DrawInstanced(l, ARG(UINT, 0), ARG(UINT, 4), ARG(UINT, 8), ARG(UINT, 12));
		break;
	case OP_DRAWI:
		ID3D12GraphicsCommandList_DrawIndexedInstanced(l, ARG(UINT, 0), ARG(UINT, 4), ARG(UINT, 8), ARG(INT, 12), ARG(UINT, 16));
		break;
	case OP_BARRIER:
		ID3D12GraphicsCommandList_ResourceBarrier(l, ARG(UINT, 0), (const D3D12_RESOURCE_BARRIER *)(p + 8));
		break;
	case OP_RESOLVE:
		ID3D12GraphicsCommandList_ResolveSubresource(l, ARG(ID3D12Resource *, 0), ARG(UINT, 16), ARG(ID3D12Resource *, 8), ARG(UINT, 20), ARG(DXGI_FORMAT, 24));
		break;
	case OP_COPYTEX: { // dst, src, x, y, z, has_box, box
		const D3D12_TEXTURE_COPY_LOCATION *dst = (const D3D12_TEXTURE_COPY_LOCATION *)p, *src = dst + 1;
		const uint8_t *q = (const uint8_t *)(src + 1);
		ID3D12GraphicsCommandList_CopyTextureRegion(l, dst, *(const UINT *)q, *(const UINT *)(q + 4), *(const UINT *)(q + 8), src, *(const UINT *)(q + 12) ? (const D3D12_BOX *)(q + 16) : NULL);
		break;
	}
	case OP_COPYBUF:
		ID3D12GraphicsCommandList_CopyBufferRegion(l, ARG(ID3D12Resource *, 0), ARG(UINT64, 8), ARG(ID3D12Resource *, 16), ARG(UINT64, 24), ARG(UINT64, 32));
		break;
	case OP_QBEGIN:
		ID3D12GraphicsCommandList_BeginQuery(l, ARG(ID3D12QueryHeap *, 0), ARG(D3D12_QUERY_TYPE, 8), ARG(UINT, 12));
		break;
	case OP_QEND:
		ID3D12GraphicsCommandList_EndQuery(l, ARG(ID3D12QueryHeap *, 0), ARG(D3D12_QUERY_TYPE, 8), ARG(UINT, 12));
		break;
	}
#undef ARG
}

static DWORD WINAPI consumer(LPVOID unused)
{
	(void)unused;
	uint64_t pos = cons.pos;
	for (;;) {
		uint64_t end = prod.pos;
		CBAR();
		if (pos == end) {
			if (quit)
				break;
			unsigned spin = 0;
			while ((end = prod.pos) == pos && !quit && ++spin < 4000)
				YieldProcessor();
			if (end == pos && !quit) {
				InterlockedExchange(&sleeping, 1); // (a full fence: the publisher that stores its position and then reads this sees it, or this sees the position)
				if (prod.pos == pos && !quit)
					WaitForSingleObject(wake, INFINITE);
				InterlockedExchange(&sleeping, 0);
			}
			continue;
		}
		while (pos != end) {
			const hdr_t *h = (const hdr_t *)(ring + (pos & (RING_SIZE - 1)));
			if (h->op != OP_WRAP)
				replay(h);
			pos += h->size;
			CBAR();
			cons.pos = pos; // (after the call: a drain that sees it empty knows every call is made)
		}
	}
	return 0;
}

int nq_start(ID3D12GraphicsCommandList *list)
{
	if (running)
		nq_stop();
	if (!ring)
		ring = VirtualAlloc(NULL, RING_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (!wake)
		wake = CreateEventA(NULL, FALSE, FALSE, NULL);
	if (!ring || !wake)
		return 0;
	nq_list = list;
	wpos = prod.pos = cons.pos = 0;
	quit = 0;
	direct = 1; // (recording starts at the first nq_resume: after the list's first reset)
	nq_rec_on = 0;
	thread = CreateThread(NULL, 0, consumer, NULL, 0, NULL);
	if (!thread)
		return 0;
	SetThreadPriority(thread, THREAD_PRIORITY_NORMAL);
	running = 1;
	return 1;
}

void nq_stop(void)
{
	if (!running)
		return;
	nq_rec_on = 0;
	publish();
	quit = 1;
	SetEvent(wake);
	WaitForSingleObject(thread, INFINITE);
	CloseHandle(thread);
	thread = NULL;
	running = 0;
	nq_list = NULL;
}

void nq_drain(void)
{
	if (!running)
		return;
	nq_rec_on = 0;
	direct = 1;
	if (cons.pos == wpos)
		return;
	LARGE_INTEGER t0, t1;
	QueryPerformanceCounter(&t0);
	publish();
	for (unsigned spin = 0; cons.pos != wpos; spin++) {
		if (spin < 2000)
			YieldProcessor();
		else
			SwitchToThread();
	}
	MemoryBarrier();
	QueryPerformanceCounter(&t1);
	drain_ticks += t1.QuadPart - t0.QuadPart;
	n_drains++;
}

void nq_resume(void)
{
	if (running && direct) {
		direct = 0;
		nq_rec_on = 1;
	}
}

// ---------------------------------------------------------------------------------------------------------------------------------------- recording (the render thread)
static uint64_t rec_next; // the absolute position after the record being written
static uint8_t *rec_begin(uint32_t op, uint32_t payload)
{
	const uint32_t size = (uint32_t)((sizeof(hdr_t) + payload + 7) & ~7u);
	uint64_t at = wpos & (RING_SIZE - 1), start = wpos;
	const int wrap = at + size > RING_SIZE; // (a record never wraps: the rest of the ring is skipped with a wrap record, at least 8 bytes since every size is a multiple of 8)
	const uint64_t need = wrap ? (RING_SIZE - at) + size : size;
	if (wpos + need - cons.pos > RING_SIZE)
		publish();
	for (unsigned spin = 0; wpos + need - cons.pos > RING_SIZE; spin++) { // full: wait for the replay
		if (spin < 2000)
			YieldProcessor();
		else
			SwitchToThread();
	}
	if (wrap) {
		hdr_t *w = (hdr_t *)(ring + at);
		w->op = OP_WRAP;
		w->size = (uint32_t)(RING_SIZE - at);
		start += w->size;
		at = 0;
	}
	hdr_t *h = (hdr_t *)(ring + at);
	h->op = op;
	h->size = size;
	rec_next = start + size;
	return (uint8_t *)(h + 1);
}

static void rec_end(void) // the record (and a wrap record before it) is written; it is published with the next 31 (publish)
{
	wpos = rec_next;
	n_records++;
	if (++unpublished >= 32)
		publish();
}

#define REC(op, bytes) uint8_t *p = rec_begin(op, bytes)
#define PUT(type, off, v) (*(type *)(p + (off)) = (v))

void nq_SetGraphicsRootSignature(ID3D12RootSignature *rs)
{
	REC(OP_ROOTSIG, 8);
	PUT(ID3D12RootSignature *, 0, rs);
	rec_end();
}
void nq_SetPipelineState(ID3D12PipelineState *pso)
{
	REC(OP_PSO, 8);
	PUT(ID3D12PipelineState *, 0, pso);
	rec_end();
}
void nq_SetGraphicsRootConstantBufferView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS va)
{
	REC(OP_CBV, 16);
	PUT(UINT, 0, i);
	PUT(D3D12_GPU_VIRTUAL_ADDRESS, 8, va);
	rec_end();
}
void nq_SetGraphicsRootShaderResourceView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS va)
{
	REC(OP_SRV, 16);
	PUT(UINT, 0, i);
	PUT(D3D12_GPU_VIRTUAL_ADDRESS, 8, va);
	rec_end();
}
void nq_SetGraphicsRootDescriptorTable(UINT i, D3D12_GPU_DESCRIPTOR_HANDLE hnd)
{
	REC(OP_TABLE, 16);
	PUT(UINT, 0, i);
	PUT(D3D12_GPU_DESCRIPTOR_HANDLE, 8, hnd);
	rec_end();
}
void nq_SetDescriptorHeaps(UINT n, ID3D12DescriptorHeap *const *heaps)
{
	REC(OP_HEAPS, 8 + n * 8);
	PUT(UINT, 0, n);
	memcpy(p + 8, heaps, n * sizeof(*heaps));
	rec_end();
}
void nq_IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY t)
{
	REC(OP_TOPO, 8);
	PUT(D3D12_PRIMITIVE_TOPOLOGY, 0, t);
	rec_end();
}
void nq_IASetVertexBuffers(UINT start, UINT n, const D3D12_VERTEX_BUFFER_VIEW *v)
{
	REC(OP_VB, 8 + n * (UINT)sizeof(*v));
	PUT(UINT, 0, start);
	PUT(UINT, 4, n);
	memcpy(p + 8, v, n * sizeof(*v));
	rec_end();
}
void nq_IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW *v)
{
	if (!v) {
		REC(OP_IB_NULL, 0);
		(void)p;
		rec_end();
		return;
	}
	REC(OP_IB, sizeof(*v));
	memcpy(p, v, sizeof(*v));
	rec_end();
}
void nq_RSSetViewports(UINT n, const D3D12_VIEWPORT *v)
{
	REC(OP_VP, 8 + n * (UINT)sizeof(*v));
	PUT(UINT, 0, n);
	memcpy(p + 8, v, n * sizeof(*v));
	rec_end();
}
void nq_RSSetScissorRects(UINT n, const D3D12_RECT *r)
{
	REC(OP_SC, 8 + n * (UINT)sizeof(*r));
	PUT(UINT, 0, n);
	memcpy(p + 8, r, n * sizeof(*r));
	rec_end();
}
void nq_OMSetRenderTargets(UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE *rtv, BOOL single, const D3D12_CPU_DESCRIPTOR_HANDLE *dsv)
{
	const UINT copies = (n && single) ? 1 : n; // (with single, one handle starts a range)
	REC(OP_RT, 24 + copies * 8);
	PUT(UINT, 0, n);
	PUT(UINT, 4, (UINT)single);
	PUT(UINT, 8, dsv ? 1u : 0u);
	if (dsv)
		PUT(D3D12_CPU_DESCRIPTOR_HANDLE, 16, *dsv);
	if (copies)
		memcpy(p + 24, rtv, copies * sizeof(*rtv));
	rec_end();
}
void nq_OMSetStencilRef(UINT ref)
{
	REC(OP_STENCIL, 8);
	PUT(UINT, 0, ref);
	rec_end();
}
void nq_ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE rtv, const FLOAT rgba[4], UINT n, const D3D12_RECT *r)
{
	REC(OP_CLEAR_RT, 32 + n * (UINT)sizeof(*r));
	PUT(D3D12_CPU_DESCRIPTOR_HANDLE, 0, rtv);
	memcpy(p + 8, rgba, 16);
	PUT(UINT, 24, n);
	if (n)
		memcpy(p + 32, r, n * sizeof(*r));
	rec_end();
}
void nq_ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE dsv, D3D12_CLEAR_FLAGS f, FLOAT depth, UINT8 stencil, UINT n, const D3D12_RECT *r)
{
	REC(OP_CLEAR_DS, 24 + n * (UINT)sizeof(*r));
	PUT(D3D12_CPU_DESCRIPTOR_HANDLE, 0, dsv);
	PUT(D3D12_CLEAR_FLAGS, 8, f);
	PUT(FLOAT, 12, depth);
	PUT(UINT, 16, (UINT)stencil);
	PUT(UINT, 20, n);
	if (n)
		memcpy(p + 24, r, n * sizeof(*r));
	rec_end();
}
void nq_DrawInstanced(UINT a, UINT b, UINT c, UINT e)
{
	REC(OP_DRAW, 16);
	PUT(UINT, 0, a);
	PUT(UINT, 4, b);
	PUT(UINT, 8, c);
	PUT(UINT, 12, e);
	rec_end();
}
void nq_DrawIndexedInstanced(UINT a, UINT b, UINT c, INT base, UINT e)
{
	REC(OP_DRAWI, 24);
	PUT(UINT, 0, a);
	PUT(UINT, 4, b);
	PUT(UINT, 8, c);
	PUT(INT, 12, base);
	PUT(UINT, 16, e);
	rec_end();
}
void nq_ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER *b)
{
	REC(OP_BARRIER, 8 + n * (UINT)sizeof(*b));
	PUT(UINT, 0, n);
	memcpy(p + 8, b, n * sizeof(*b));
	rec_end();
}
void nq_ResolveSubresource(ID3D12Resource *dst, UINT ds, ID3D12Resource *src, UINT ss, DXGI_FORMAT f)
{
	REC(OP_RESOLVE, 32);
	PUT(ID3D12Resource *, 0, dst);
	PUT(ID3D12Resource *, 8, src);
	PUT(UINT, 16, ds);
	PUT(UINT, 20, ss);
	PUT(DXGI_FORMAT, 24, f);
	rec_end();
}
void nq_CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION *dst, UINT x, UINT y, UINT z, const D3D12_TEXTURE_COPY_LOCATION *src, const D3D12_BOX *box)
{
	REC(OP_COPYTEX, 2 * (UINT)sizeof(*dst) + 16 + (UINT)sizeof(D3D12_BOX));
	memcpy(p, dst, sizeof(*dst));
	memcpy(p + sizeof(*dst), src, sizeof(*src));
	uint8_t *q = p + 2 * sizeof(*dst);
	*(UINT *)q = x, *(UINT *)(q + 4) = y, *(UINT *)(q + 8) = z, *(UINT *)(q + 12) = box ? 1u : 0u;
	if (box)
		memcpy(q + 16, box, sizeof(*box));
	rec_end();
}
void nq_CopyBufferRegion(ID3D12Resource *dst, UINT64 doff, ID3D12Resource *src, UINT64 soff, UINT64 n)
{
	REC(OP_COPYBUF, 40);
	PUT(ID3D12Resource *, 0, dst);
	PUT(UINT64, 8, doff);
	PUT(ID3D12Resource *, 16, src);
	PUT(UINT64, 24, soff);
	PUT(UINT64, 32, n);
	rec_end();
}
void nq_BeginQuery(ID3D12QueryHeap *h, D3D12_QUERY_TYPE t, UINT i)
{
	REC(OP_QBEGIN, 16);
	PUT(ID3D12QueryHeap *, 0, h);
	PUT(D3D12_QUERY_TYPE, 8, t);
	PUT(UINT, 12, i);
	rec_end();
}
void nq_EndQuery(ID3D12QueryHeap *h, D3D12_QUERY_TYPE t, UINT i)
{
	REC(OP_QEND, 16);
	PUT(ID3D12QueryHeap *, 0, h);
	PUT(D3D12_QUERY_TYPE, 8, t);
	PUT(UINT, 12, i);
	rec_end();
}
