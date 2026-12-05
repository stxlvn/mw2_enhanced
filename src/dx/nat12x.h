#pragma once
// Private interface between nat12.c (the Direct3D 12 device layer) and natdraw12.c (its flush half): descriptors, resource states, the command list and the upload rings. Direct3D 12 headers needed.
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include "nat11.h"

#define NAT12_FRAMES 3

// the device's command list of the frame being recorded (render thread only) and what a draw needs from the device
ID3D12Device *nat12_device(nat_device *d);
ID3D12GraphicsCommandList *nat12_list(nat_device *d); // waits for the submit thread's queue first (the caller uses the list directly)
ID3D12GraphicsCommandList *nat12_list_q(nat_device *d); // the same list without the wait: only for calls through the NQ_ macros (nat12q.h)
// bumps when the list was reset (a new frame or a flush): everything bound in a list must be bound again
unsigned nat12_list_generation(const nat_device *d);
// the fence value the next submission will signal (a resource used by commands recorded now is free when the fence has reached it)
unsigned long long nat12_pending_value(const nat_device *d);
unsigned long long nat12_completed_value(nat_device *d);
// submits what is recorded and waits until the GPU is done with it (readbacks, a full upload ring, a resize); the list is open again afterwards
void nat12_flush(nat_device *d);
uint64_t nat12_new_id(void);                              // a number never handed out before in this run
uint64_t nat12_shader_id(const nat_shader *s);            // the shader's number (0 for none)
void nat12_release_later(nat_device *d, void *object);    // a COM object released once the GPU is past the commands recorded now
// commands were recorded in the list (an event query issued before any is complete with the submissions already made)
void nat12_note_commands(nat_device *d);
int nat12_gpu_active(nat_device *d);
void nat12_gpu_mark(nat_device *d, const char *key); // QA (MW2COOP_GPUTIME=1): a GPU timestamp for the segment that starts here
// QA (MW2COOP_FRAMETIME=1): the render thread's CPU time in the upscaler's parts (0 the upscale, 1 the reactive mask, 2 the draws' jitter and constants), in
// QueryPerformanceCounter ticks; nat_present's 10 s line prints them per frame. nat12_qa_cpu_on: 1 while counted.
int nat12_qa_cpu_on(void);
// how many times the constant ring was started again (a flush that waited for the GPU, a new frame): constants uploaded in another epoch may have been written over
unsigned nat12_ring_epoch(nat_device *d);
void nat12_qa_cpu_add(int part, long long ticks);
// QA (MW2COOP_HITCHLOG=<ms>, 2026-12-02, owner: "the stutters come when the camera turns"): what a frame longer than <ms> made that was new to it. kind 0: a pipeline state
// (natdraw12.c), 1: a shader from the disk cache, 2: a shader compiled; ticks: QueryPerformanceCounter ticks it took. nat12_qa_hitch_on: 0 when the log is off.
int nat12_qa_hitch_on(void);
void nat12_qa_hitch_add(int kind, long long ticks);
// (natdraw12.c nd_pipelines_hold) the present waited `ticks` for `count` pipeline states the workers made, and its frame is not shown
void nat12_qa_hitch_wait(unsigned count, long long ticks);
// (natdraw12.c, called by nat_present) 1: the frame left out draws whose pipeline states worker threads were making; they are waited for, and the frame is not shown
int nd_pipelines_hold(void);
// (natdraw12.c, render thread) before a level's first picture: the pipeline states that earlier runs made of this run's shaders are made by the driver now
void nd_pipelines_prewarm(void);
void nd_pipelines_prewarm_queue(void); // the same without waiting for them (render thread, while a level's load waits: natcache.h)
long nd_pipelines_warm_left(void);     // those of them the workers have not made yet
// a shader's disk cache key (the same in every run), the generation this run last met a key in (0: never; nat12_cache_gen(0) the current one, (1) begins the next:
// after a level's pipelines have been made), and the compiled code of a key (malloc, or NULL)
uint64_t nat12_shader_cache_key(const nat_shader *s);
unsigned nat12_cache_key_seen(uint64_t key);
unsigned nat12_cache_gen(int next);
unsigned nat12_hold_limit_ms(void); // how long a level's first picture may wait (natcache.h nc_hold_limit: short in a network game)
void *nat12_cache_blob(uint64_t key, size_t *size);
// (natfsr3.c) frames not shown by nd_pipelines_hold: the upscaler's next frame of each view starts a new history (the frame not shown had draws left out)
extern unsigned natfsr3_frames_held;
// nat_shader_from_sm3 from the disk cache only: a variant not compiled yet is queued for the warm-up's workers and NULL comes back with *pending set (natdraw12.c's velocity variants:
// the moving object keeps the camera's vectors until it is ready, instead of a 25-60 ms compile in the frame); pass *pending back as it was, so that it is not queued twice
nat_shader *nat_shader_from_sm3_ready(nat_device *d, const uint32_t *code, size_t dwords, int alpha_test, const void *int_inputs, int nint_inputs, int *pending, char *err, size_t err_size);
// waits (10 s at most) until the warm-up's workers have compiled every variant queued by nat_shader_from_sm3_ready; the QueryPerformanceCounter ticks it waited
long long nat_shader_wait_queued(void);
// the frame's upload memory for constants and the like: 256-byte aligned, valid until the GPU is done with the frame; NULL when the frame's ring is full (nat12_flush and ask again)
void *nat12_upload_alloc(nat_device *d, unsigned size, D3D12_GPU_VIRTUAL_ADDRESS *gpu);
// shader-visible descriptor rings of the frame (count descriptors, contiguous): NULL when full. The heaps are set on the list by nat12_set_heaps.
int nat12_srv_alloc(nat_device *d, unsigned count, D3D12_CPU_DESCRIPTOR_HANDLE *cpu, D3D12_GPU_DESCRIPTOR_HANDLE *gpu);
void nat12_set_heaps(nat_device *d);
// something else (FidelityFX) recorded on the list and set its own heaps / root signatures: the draw layer must bind its own again
void nat12_invalidate_state(nat_device *d);
// FSR 3 (natfsr3.c): wanted by the settings; the upscale of a frame into `out_img` (1 = done); the end of the frame
int natfsr3_fx(nat_device *d, int view, const long rect[4], nat_image *img, int after);
void nat12_report_removed(nat_device *d, const char *where); // a removed device: its reason (and with MW2COOP_DRED=1 where the GPU was), logged once
int natfsr3_wanted(void);
int natfsr3_is_dlss(void);
// DLSS: the constant of the RCAS pass nat12.c runs on its output ([display] fsr3_sharpness, as src/fsr3.c maps it); 0 = no sharpening
float natfsr3_dlss_sharpness(void);
// one view (0 or 1: the split screen's players, each with its own history): rect / orect = its rectangle of the picture and of out_img (left, top, right, bottom)
int natfsr3_upscale(nat_device *d, int view, const long rect[4], const long orect[4], nat_image *color_img, nat_image *depth_img, nat_image *out_img);
void natfsr3_frame_end(void);

// images: the scene's own, CPU descriptors (copy them into the shader-visible ring), resource state tracking (only render targets and depth images are transitioned: other textures stay in COMMON
// and are promoted implicitly by the first read)
nat_image *nat12_scene_image(nat_device *d);
nat_image *nat12_scene_depth_image(nat_device *d);
nat_image *nat12_scene_resolved_image(nat_device *d); // single-sample copy of the scene for sampling (NULL when the scene is not multisampled: the scene itself)
D3D12_CPU_DESCRIPTOR_HANDLE nat12_image_srv(nat_image *i, int srgb);
D3D12_CPU_DESCRIPTOR_HANDLE nat12_image_rtv(nat_image *i, int srgb);
D3D12_CPU_DESCRIPTOR_HANDLE nat12_image_dsv(nat_image *i);
int nat12_image_has_rtv(const nat_image *i);
int nat12_image_has_dsv(const nat_image *i);
int nat12_image_has_srv(const nat_image *i);
DXGI_FORMAT nat12_image_rtv_format(const nat_image *i, int srgb);
DXGI_FORMAT nat12_image_dsv_format(const nat_image *i);
DXGI_FORMAT nat12_image_resource_format(const nat_image *i);
ID3D12Resource *nat12_image_res(nat_image *i);
int nat12_image_kind(const nat_image *i);
// moves the resource to `state` (a no-op for an image that is not tracked: plain textures)
void nat12_image_transition(nat_device *d, nat_image *i, D3D12_RESOURCE_STATES state);
D3D12_CPU_DESCRIPTOR_HANDLE nat12_null_srv(nat_device *d);

// buffers: the current GPU address of the version a draw reads (and the size left after `offset`)
D3D12_GPU_VIRTUAL_ADDRESS nat12_buffer_address(nat_buffer *b);
// the resource (an upload heap's, GENERIC_READ: a copy source) and the offset of the version of a buffer the draws now use, whether its contents change between frames
// (a dynamic buffer, a staged ring, or one written in the last two frames: the CPU-skinned models' cache), and where the CPU sees its contents; NULL when it has none
ID3D12Resource *nat12_buffer_version(nat_buffer *b, UINT64 *offset, int *dynamic, const uint8_t **cpu);
unsigned nat12_buffer_size(const nat_buffer *b);
void nat12_buffer_used(nat_device *d, nat_buffer *b); // the frame's commands read this buffer version
// shader blobs (DXBC) for the pipeline states
void *nat12_shader_blob(nat_shader *s, size_t *size);
unsigned nat12_shader_nconst(const nat_shader *s); // constant registers (float4) the shader reads: the size of the constant buffer it needs is 16 times this

// the CPU descriptor of a sampler made from a description (cached by the caller), and a shader-visible table of 16 of them
int nat12_sampler_create(nat_device *d, const D3D12_SAMPLER_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE *cpu);
// returns 0 when the table cache is full: the caller calls nat12_sampler_full (the next sampler heap, or the commands finished as a last resort) and starts again (its bindings are reset)
int nat12_sampler_table(nat_device *d, const D3D12_CPU_DESCRIPTOR_HANDLE cpu[16], D3D12_GPU_DESCRIPTOR_HANDLE *gpu);
unsigned nat12_sampler_generation(const nat_device *d); // changes when the sampler tables are made again (a heap switch): a table's GPU handle got before is not good after
void nat12_sampler_reset(nat_device *d);
void nat12_sampler_full(nat_device *d);
// the commands recorded so far to the GPU without waiting (the render thread only; the list's bindings are reset); nat12_kick_if_wanted: when another thread waits for them
void nat12_kick(nat_device *d);
void nat12_kick_if_wanted(nat_device *d);

// the scene's swap: the present of the frame (called by nat_present only), the render target's width and height
unsigned nat12_scene_samples(const nat_device *d);
