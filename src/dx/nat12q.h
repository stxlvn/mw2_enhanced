#pragma once
// The Direct3D 12 renderer's submit thread ([display] dx12thread): the render thread records its command list calls into a queue, and a thread of the mod's own
// replays them into the real list, so the driver's work for the calls (most of the render thread's own time after the translation) runs beside the game's render
// thread instead of in it. Only the main command list's calls are queued (a call on another list, the copy queue's for one, goes straight to Direct3D 12).
// Order: a call that uses the list directly (submit, present, the upscalers, anything that takes the list from nat12_list) first waits until the queue is replayed
// (nq_drain) and the queue then stays direct until nq_resume, which only the places that use the macros below call (natdraw12's entry, after a list's reset).
#include <d3d12.h>
#include <stdint.h>

extern volatile int nq_rec_on;		     // recording now (the thread runs and the queue is not direct)
extern ID3D12GraphicsCommandList *nq_list; // the list the queue replays into
#define NQ_REC(l) (nq_rec_on && (ID3D12GraphicsCommandList *)(l) == nq_list)

int nq_start(ID3D12GraphicsCommandList *list); // 1 when the thread runs (the device's list; again after a device reset)
void nq_stop(void);			       // replays what is left and ends the thread
void nq_drain(void);			       // waits until every queued call is replayed; direct until nq_resume
void nq_resume(void);			       // records again (only where the list is used through the NQ_ macros)
int nq_running(void);
void nq_stats(unsigned long long *records, unsigned long long *drains, double *drain_ms);

void nq_SetGraphicsRootSignature(ID3D12RootSignature *rs);
void nq_SetPipelineState(ID3D12PipelineState *p);
void nq_SetGraphicsRootConstantBufferView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS va);
void nq_SetGraphicsRootShaderResourceView(UINT i, D3D12_GPU_VIRTUAL_ADDRESS va);
void nq_SetGraphicsRootDescriptorTable(UINT i, D3D12_GPU_DESCRIPTOR_HANDLE h);
void nq_SetDescriptorHeaps(UINT n, ID3D12DescriptorHeap *const *h);
void nq_IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY t);
void nq_IASetVertexBuffers(UINT start, UINT n, const D3D12_VERTEX_BUFFER_VIEW *v);
void nq_IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW *v);
void nq_RSSetViewports(UINT n, const D3D12_VIEWPORT *v);
void nq_RSSetScissorRects(UINT n, const D3D12_RECT *r);
void nq_OMSetRenderTargets(UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE *rtv, BOOL single, const D3D12_CPU_DESCRIPTOR_HANDLE *dsv);
void nq_OMSetStencilRef(UINT ref);
void nq_ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE rtv, const FLOAT rgba[4], UINT n, const D3D12_RECT *r);
void nq_ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE dsv, D3D12_CLEAR_FLAGS f, FLOAT depth, UINT8 stencil, UINT n, const D3D12_RECT *r);
void nq_DrawInstanced(UINT a, UINT b, UINT c, UINT e);
void nq_DrawIndexedInstanced(UINT a, UINT b, UINT c, INT base, UINT e);
void nq_ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER *b);
void nq_ResolveSubresource(ID3D12Resource *dst, UINT ds, ID3D12Resource *src, UINT ss, DXGI_FORMAT f);
void nq_CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION *dst, UINT x, UINT y, UINT z, const D3D12_TEXTURE_COPY_LOCATION *src, const D3D12_BOX *box);
void nq_CopyBufferRegion(ID3D12Resource *dst, UINT64 doff, ID3D12Resource *src, UINT64 soff, UINT64 n);
void nq_BeginQuery(ID3D12QueryHeap *h, D3D12_QUERY_TYPE t, UINT i);
void nq_EndQuery(ID3D12QueryHeap *h, D3D12_QUERY_TYPE t, UINT i);

// The calls as the code writes them: queued when recording on that list, else straight to Direct3D 12.
#define NQ_(l, name, ...)                                                    \
	do {                                                                 \
		if (NQ_REC(l))                                               \
			nq_##name(__VA_ARGS__);                              \
		else                                                         \
			ID3D12GraphicsCommandList_##name((l), __VA_ARGS__); \
	} while (0)
#define NQ_SetGraphicsRootSignature(l, ...) NQ_(l, SetGraphicsRootSignature, __VA_ARGS__)
#define NQ_SetPipelineState(l, ...) NQ_(l, SetPipelineState, __VA_ARGS__)
#define NQ_SetGraphicsRootConstantBufferView(l, ...) NQ_(l, SetGraphicsRootConstantBufferView, __VA_ARGS__)
#define NQ_SetGraphicsRootShaderResourceView(l, ...) NQ_(l, SetGraphicsRootShaderResourceView, __VA_ARGS__)
#define NQ_SetGraphicsRootDescriptorTable(l, ...) NQ_(l, SetGraphicsRootDescriptorTable, __VA_ARGS__)
#define NQ_SetDescriptorHeaps(l, ...) NQ_(l, SetDescriptorHeaps, __VA_ARGS__)
#define NQ_IASetPrimitiveTopology(l, ...) NQ_(l, IASetPrimitiveTopology, __VA_ARGS__)
#define NQ_IASetVertexBuffers(l, ...) NQ_(l, IASetVertexBuffers, __VA_ARGS__)
#define NQ_IASetIndexBuffer(l, ...) NQ_(l, IASetIndexBuffer, __VA_ARGS__)
#define NQ_RSSetViewports(l, ...) NQ_(l, RSSetViewports, __VA_ARGS__)
#define NQ_RSSetScissorRects(l, ...) NQ_(l, RSSetScissorRects, __VA_ARGS__)
#define NQ_OMSetRenderTargets(l, ...) NQ_(l, OMSetRenderTargets, __VA_ARGS__)
#define NQ_OMSetStencilRef(l, ...) NQ_(l, OMSetStencilRef, __VA_ARGS__)
#define NQ_ClearRenderTargetView(l, ...) NQ_(l, ClearRenderTargetView, __VA_ARGS__)
#define NQ_ClearDepthStencilView(l, ...) NQ_(l, ClearDepthStencilView, __VA_ARGS__)
#define NQ_DrawInstanced(l, ...) NQ_(l, DrawInstanced, __VA_ARGS__)
#define NQ_DrawIndexedInstanced(l, ...) NQ_(l, DrawIndexedInstanced, __VA_ARGS__)
#define NQ_ResourceBarrier(l, ...) NQ_(l, ResourceBarrier, __VA_ARGS__)
#define NQ_ResolveSubresource(l, ...) NQ_(l, ResolveSubresource, __VA_ARGS__)
#define NQ_CopyTextureRegion(l, ...) NQ_(l, CopyTextureRegion, __VA_ARGS__)
#define NQ_CopyBufferRegion(l, ...) NQ_(l, CopyBufferRegion, __VA_ARGS__)
#define NQ_BeginQuery(l, ...) NQ_(l, BeginQuery, __VA_ARGS__)
#define NQ_EndQuery(l, ...) NQ_(l, EndQuery, __VA_ARGS__)
