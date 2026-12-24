// The native Direct3D 11 device layer (see nat11.h). No Direct3D 9 header, no Direct3D 9 object. Windows only (64 and 32 bit).
#include "nat11.h"

#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include "natswap.h"
#include <dxgi1_6.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sm3.h"
#include "natcache.h"
#include "../fpslog.h"

#ifndef D3DCOMPILE_ENABLE_STRICTNESS
#define D3DCOMPILE_ENABLE_STRICTNESS (1 << 11)
#endif

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the device
struct nat_device {
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	IDXGIFactory *factory;
	IDXGISwapChain *swap;
	HWND hwnd;
	nat_params p;
	nat_caps caps;
	unsigned samples;
	ID3D11Texture2D *scene, *resolved, *depth;
	ID3D11RenderTargetView *scene_rtv, *scene_rtv_srgb;
	ID3D11ShaderResourceView *scene_srv;
	ID3D11DepthStencilView *depth_dsv;
	ID3D11ShaderResourceView *depth_srv; // the scene depth as a texture (SSAO); NULL when the device could not make it
	ID3D11Texture2D *backbuffer;
	int fullscreen_set;
	int tearing; // the swap chain allows tearing
	HANDLE waitable; // the frame latency waitable object
	// HDR: the swap chain is scRGB (R16G16B16A16_FLOAT, linear, 1.0 = 80 nits) and the present is a pass that converts the scene into it
	int hdr_on;
	ID3D11RenderTargetView *back_rtv;
	nat_shader *hdr_vs, *hdr_ps;
	ID3D11SamplerState *hdr_smp;
	ID3D11Buffer *hdr_cb;
	ID3D11RasterizerState *hdr_rs;
	ID3D11DepthStencilState *hdr_ds;
	ID3D11BlendState *hdr_bs;
};

static HMODULE h_compiler;
static HRESULT(WINAPI *p_compile)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, ID3DBlob **, ID3DBlob **);

static void set_err(char *err, size_t n, const char *fmt, unsigned long a)
{
	if (err && n)
		snprintf(err, n, fmt, a);
}

static void release_targets(nat_device *d)
{
#define REL(x) \
	do { \
		if (x) { \
			IUnknown_Release((IUnknown *)(x)); \
			(x) = NULL; \
		} \
	} while (0)
	REL(d->scene_rtv);
	REL(d->scene_rtv_srgb);
	REL(d->scene_srv);
	REL(d->depth_dsv);
	REL(d->depth_srv);
	REL(d->scene);
	REL(d->resolved);
	REL(d->depth);
	REL(d->backbuffer);
	REL(d->back_rtv);
}

static nat_shader *shader_from_hlsl(nat_device *d, const char *hlsl, int is_vs, char *err, size_t err_size);

// HDR: when the monitor the window is on has HDR on in Windows (or MW2COOP_HDRFORCE is set: a test on an SDR monitor), the swap chain becomes scRGB
static void hdr_setup(nat_device *d)
{
	int on = getenv("MW2COOP_HDRFORCE") != NULL;
	IDXGIOutput *out = NULL;
	if (!on && SUCCEEDED(IDXGISwapChain_GetContainingOutput(d->swap, &out)) && out) {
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
	IDXGISwapChain3 *s3 = NULL;
	UINT support = 0;
	if (FAILED(IUnknown_QueryInterface((IUnknown *)d->swap, &IID_IDXGISwapChain3, (void **)&s3)) || !s3)
		return;
	// (the support is asked for the swap chain's current format: the buffers become half float first, and go back when scRGB is not available)
	const HRESULT hr = IDXGISwapChain_ResizeBuffers(d->swap, 0, d->p.width, d->p.height, DXGI_FORMAT_R16G16B16A16_FLOAT, ns_swap_flags(d->tearing));
	const HRESULT hc = SUCCEEDED(hr) ? IDXGISwapChain3_CheckColorSpaceSupport(s3, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, &support) : hr;
	if (SUCCEEDED(hc) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) && SUCCEEDED(IDXGISwapChain3_SetColorSpace1(s3, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)))
		d->hdr_on = 1;
	else if (SUCCEEDED(hr))
		IDXGISwapChain_ResizeBuffers(d->swap, 0, d->p.width, d->p.height, DXGI_FORMAT_B8G8R8A8_UNORM, ns_swap_flags(d->tearing));
	if (nat_log_hook)
		nat_log_hook("native11: HDR: ResizeBuffers %lx, colour space support %lx / %x -> %s", (unsigned long)hr, (unsigned long)hc, support, d->hdr_on ? "scRGB on" : "off");
	IDXGISwapChain3_Release(s3);
}

int nat_hdr_active(const nat_device *d) { return d->hdr_on; }

static const char HDR_VS[] = "void main(uint id : SV_VertexID, out float4 p : SV_Position) { float2 uv = float2((id << 1) & 2, id & 2); p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); }";
// the picture is display-referred gamma 2.2: linearised, scaled to the paper white (scRGB 1.0 = 80 nits) and its brightest highlights stretched towards the peak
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

volatile long nat12_version_waits; // (natboot.c logs it; only the Direct3D 12 back end counts)
extern volatile unsigned nat11_state_epoch; // natdraw11.c: moved on by everything that binds state of its own

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ the final pass (HDR)
static nat_shader *shader_from_hlsl(nat_device *d, const char *hlsl, int is_vs, char *err, size_t err_size);

// one full-screen pass: the shader's texture t0 is `srv`, its constants (up to four float4) are k, the target is `rtv` of w x h pixels
static int pass11(nat_device *d, nat_shader *ps, ID3D11ShaderResourceView *srv, const float *k, unsigned nk, ID3D11RenderTargetView *rtv, unsigned w, unsigned h)
{
	if (!d->hdr_vs) {
		char err[160];
		d->hdr_vs = shader_from_hlsl(d, HDR_VS, 1, err, sizeof(err));
		D3D11_BUFFER_DESC bd = {64, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
		ID3D11Device_CreateBuffer(d->dev, &bd, NULL, &d->hdr_cb);
		D3D11_RASTERIZER_DESC rd = {0};
		rd.FillMode = D3D11_FILL_SOLID;
		rd.CullMode = D3D11_CULL_NONE;
		ID3D11Device_CreateRasterizerState(d->dev, &rd, &d->hdr_rs);
		D3D11_DEPTH_STENCIL_DESC dd = {0};
		ID3D11Device_CreateDepthStencilState(d->dev, &dd, &d->hdr_ds);
		D3D11_BLEND_DESC bl = {0};
		bl.RenderTarget[0].RenderTargetWriteMask = 15;
		ID3D11Device_CreateBlendState(d->dev, &bl, &d->hdr_bs);
		D3D11_SAMPLER_DESC sd = {0};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		sd.MaxLOD = D3D11_FLOAT32_MAX;
		ID3D11Device_CreateSamplerState(d->dev, &sd, &d->hdr_smp);
	}
	if (!d->hdr_vs || !ps || !d->hdr_cb || !rtv || !srv)
		return 0;
	D3D11_MAPPED_SUBRESOURCE m;
	if (SUCCEEDED(ID3D11DeviceContext_Map(d->ctx, (ID3D11Resource *)d->hdr_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		memset(m.pData, 0, 64);
		memcpy(m.pData, k, nk * 16);
		ID3D11DeviceContext_Unmap(d->ctx, (ID3D11Resource *)d->hdr_cb, 0);
	}
	ID3D11DeviceContext *x = d->ctx;
	nat11_state_epoch++; // (the draws' record of what is bound is stale after this pass, natdraw11.c)
	ID3D11DeviceContext_OMSetRenderTargets(x, 1, &rtv, NULL);
	D3D11_VIEWPORT vp = {0, 0, (float)w, (float)h, 0, 1};
	ID3D11DeviceContext_RSSetViewports(x, 1, &vp);
	ID3D11DeviceContext_RSSetState(x, d->hdr_rs);
	ID3D11DeviceContext_OMSetBlendState(x, d->hdr_bs, NULL, 0xffffffffu);
	ID3D11DeviceContext_OMSetDepthStencilState(x, d->hdr_ds, 0);
	ID3D11DeviceContext_IASetInputLayout(x, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_VSSetShader(x, (ID3D11VertexShader *)nat_shader_object(d->hdr_vs), NULL, 0);
	ID3D11DeviceContext_PSSetShader(x, (ID3D11PixelShader *)nat_shader_object(ps), NULL, 0);
	ID3D11DeviceContext_PSSetConstantBuffers(x, 0, 1, &d->hdr_cb);
	ID3D11DeviceContext_PSSetShaderResources(x, 0, 1, &srv);
	ID3D11DeviceContext_PSSetSamplers(x, 0, 1, &d->hdr_smp);
	ID3D11DeviceContext_Draw(x, 3, 0);
	ID3D11ShaderResourceView *none = NULL;
	ID3D11DeviceContext_PSSetShaderResources(x, 0, 1, &none);
	ID3D11DeviceContext_OMSetRenderTargets(x, 0, NULL, NULL);
	return 1;
}

// No upscaler on Direct3D 11 (FSR 1, its only one, was removed on 2026-11-18; FSR 3 and DLSS need Direct3D 12): the picture is always the window's size.
nat_image *nat_upscale_now(nat_device *d, int view, const long rect[4])
{
	(void)d;
	(void)view;
	(void)rect;
	return NULL;
}
int nat_fx_mark(nat_device *d, int view, const long rect[4], int after)
{
	(void)d;
	(void)view;
	(void)rect;
	(void)after;
	return 0;
}

// the present of an HDR picture: scene -> HDR conversion -> the back buffer; 0 when it could not be done
static int final_passes(nat_device *d)
{
	char err[160];
	if (!d->back_rtv || !d->hdr_on)
		return 0;
	nat_scene_resolve(d);
	if (!d->hdr_ps)
		d->hdr_ps = shader_from_hlsl(d, HDR_PS, 0, err, sizeof(err));
	const float white = (float)(d->p.hdr_white > 0 ? d->p.hdr_white : 200), peak = (float)(d->p.hdr_peak > 0 ? d->p.hdr_peak : 600);
	const float k[4] = {white / 80.0f, peak > white ? peak / white : 1.0f, 0, 0};
	return pass11(d, d->hdr_ps, d->scene_srv, k, 1, d->back_rtv, d->p.width, d->p.height);
}

static int build_targets(nat_device *d, char *err, size_t err_size)
{
	HRESULT hr = IDXGISwapChain_GetBuffer(d->swap, 0, &IID_ID3D11Texture2D, (void **)&d->backbuffer);
	if (FAILED(hr)) {
		set_err(err, err_size, "swap chain buffer: %lx", (unsigned long)hr);
		return 0;
	}
	if (d->hdr_on)
		ID3D11Device_CreateRenderTargetView(d->dev, (ID3D11Resource *)d->backbuffer, NULL, &d->back_rtv);
	D3D11_TEXTURE2D_DESC td = {0};
	td.Width = d->p.width;
	td.Height = d->p.height;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
	td.SampleDesc.Count = d->samples;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET | (d->samples > 1 ? 0 : D3D11_BIND_SHADER_RESOURCE);
	hr = ID3D11Device_CreateTexture2D(d->dev, &td, NULL, &d->scene);
	if (FAILED(hr)) {
		set_err(err, err_size, "scene target: %lx", (unsigned long)hr);
		return 0;
	}
	D3D11_RENDER_TARGET_VIEW_DESC rd = {0};
	rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	rd.ViewDimension = d->samples > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
	ID3D11Device_CreateRenderTargetView(d->dev, (ID3D11Resource *)d->scene, &rd, &d->scene_rtv);
	rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	ID3D11Device_CreateRenderTargetView(d->dev, (ID3D11Resource *)d->scene, &rd, &d->scene_rtv_srgb);
	ID3D11Texture2D *srv_src = d->scene;
	if (d->samples > 1) {
		td.SampleDesc.Count = 1;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		hr = ID3D11Device_CreateTexture2D(d->dev, &td, NULL, &d->resolved);
		if (FAILED(hr)) {
			set_err(err, err_size, "resolve target: %lx", (unsigned long)hr);
			return 0;
		}
		srv_src = d->resolved;
	}
	D3D11_SHADER_RESOURCE_VIEW_DESC sd = {0};
	sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	sd.Texture2D.MipLevels = 1;
	ID3D11Device_CreateShaderResourceView(d->dev, (ID3D11Resource *)srv_src, &sd, &d->scene_srv);
	D3D11_TEXTURE2D_DESC dd = {0};
	dd.Width = d->p.width;
	dd.Height = d->p.height;
	dd.MipLevels = 1;
	dd.ArraySize = 1;
	dd.Format = DXGI_FORMAT_R24G8_TYPELESS; // (typeless: the depth is also read as a texture, by the SSAO pass)
	dd.SampleDesc.Count = d->samples;
	dd.Usage = D3D11_USAGE_DEFAULT;
	dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
	hr = ID3D11Device_CreateTexture2D(d->dev, &dd, NULL, &d->depth);
	if (FAILED(hr)) { // (a device that cannot read it: depth only, as before)
		dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
		hr = ID3D11Device_CreateTexture2D(d->dev, &dd, NULL, &d->depth);
	}
	if (FAILED(hr)) {
		set_err(err, err_size, "depth target: %lx", (unsigned long)hr);
		return 0;
	}
	D3D11_DEPTH_STENCIL_VIEW_DESC dv = {0};
	dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
	dv.ViewDimension = d->samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
	ID3D11Device_CreateDepthStencilView(d->dev, (ID3D11Resource *)d->depth, &dv, &d->depth_dsv);
	if (dd.BindFlags & D3D11_BIND_SHADER_RESOURCE) {
		D3D11_SHADER_RESOURCE_VIEW_DESC ds = {0};
		ds.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		ds.ViewDimension = d->samples > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
		ds.Texture2D.MipLevels = 1;
		ID3D11Device_CreateShaderResourceView(d->dev, (ID3D11Resource *)d->depth, &ds, &d->depth_srv);
	}
	return d->scene_rtv && d->scene_srv && d->depth_dsv;
}

static unsigned pick_samples(nat_device *d, int wanted)
{
	for (unsigned s = wanted >= 8 ? 8 : wanted >= 4 ? 4 : wanted >= 2 ? 2 : 1; s > 1; s >>= 1) {
		UINT q = 0;
		if (SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(d->dev, DXGI_FORMAT_B8G8R8A8_UNORM, s, &q)) && q > 0)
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
	c->max_texture = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
	c->max_units = 16;
	c->clip_planes = 6;
	c->slope_scale_bias = 1;
	c->mip_cube = 1;
	c->hw_shadow_depth = 1;
	c->msaa_max = (int)pick_samples(d, 8);
	c->desktop_w = (unsigned)GetSystemMetrics(SM_CXSCREEN);
	c->desktop_h = (unsigned)GetSystemMetrics(SM_CYSCREEN);
	IDXGIAdapter *ad = NULL;
	IDXGIDevice *xd = NULL; // the adapter the device was made on (a laptop's driver may give another one than the first of the list)
	if (SUCCEEDED(ID3D11Device_QueryInterface(d->dev, &IID_IDXGIDevice, (void **)&xd)) && xd) {
		if (FAILED(IDXGIDevice_GetAdapter(xd, &ad)))
			ad = NULL;
		IDXGIDevice_Release(xd);
	}
	if (ad || (SUCCEEDED(IDXGIFactory_EnumAdapters(d->factory, 0, &ad)) && ad)) {
		DXGI_ADAPTER_DESC desc;
		if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &desc))) {
			WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, c->adapter, sizeof(c->adapter), NULL, NULL);
			c->vram_mb = (unsigned)(desc.DedicatedVideoMemory >> 20);
			c->vendor = desc.VendorId;
			c->device_id = desc.DeviceId;
		}
		IDXGIOutput *out = NULL;
		if (SUCCEEDED(IDXGIAdapter_EnumOutputs(ad, 0, &out)) && out) {
			DXGI_OUTPUT_DESC od;
			if (SUCCEEDED(IDXGIOutput_GetDesc(out, &od))) {
				c->desktop_w = (unsigned)(od.DesktopCoordinates.right - od.DesktopCoordinates.left);
				c->desktop_h = (unsigned)(od.DesktopCoordinates.bottom - od.DesktopCoordinates.top);
			}
			IDXGIOutput_Release(out);
		}
		IDXGIAdapter_Release(ad);
	}
}

static int load_compiler(void)
{
	if (p_compile)
		return 1;
	h_compiler = LoadLibraryA("d3dcompiler_47.dll");
	if (h_compiler)
		p_compile = (void *)GetProcAddress(h_compiler, "D3DCompile");
	return p_compile != NULL;
}

int nat_create(const nat_params *p, nat_device **out, char *err, size_t err_size)
{
	*out = NULL;
	nat_device *d = calloc(1, sizeof(*d));
	d->p = *p;
	d->hwnd = (HWND)p->hwnd;
	if (!d->p.width || !d->p.height) {
		set_err(err, err_size, "empty size %lu", 0);
		free(d);
		return 0;
	}
	const D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_0};
	HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, lv, 1, D3D11_SDK_VERSION, &d->dev, NULL, &d->ctx);
	if (FAILED(hr) && getenv("MW2COOP_NAT_WARP")) // tests on machines without a usable adapter
		hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, lv, 1, D3D11_SDK_VERSION, &d->dev, NULL, &d->ctx);
	nat_no_device = FAILED(hr);
	if (FAILED(hr)) {
		set_err(err, err_size, "D3D11CreateDevice: %lx", (unsigned long)hr);
		free(d);
		return 0;
	}
	// the game calls the device from its loader thread too (it asked for D3DCREATE_MULTITHREADED): the immediate context is serialised by the runtime
	ID3D10Multithread *mt = NULL;
	if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(d->ctx, &IID_ID3D10Multithread, (void **)&mt)) && mt) {
		ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
		ID3D10Multithread_Release(mt);
	}
	IDXGIDevice *dxdev = NULL;
	IDXGIAdapter *ad = NULL;
	if (FAILED(ID3D11Device_QueryInterface(d->dev, &IID_IDXGIDevice, (void **)&dxdev)) || FAILED(IDXGIDevice_GetAdapter(dxdev, &ad)) || FAILED(IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void **)&d->factory))) {
		set_err(err, err_size, "DXGI factory %lu", 0);
		if (ad)
			IDXGIAdapter_Release(ad);
		if (dxdev)
			IDXGIDevice_Release(dxdev);
		nat_destroy(d);
		return 0;
	}
	IDXGIAdapter_Release(ad);
	IDXGIDevice_Release(dxdev);
	d->samples = pick_samples(d, p->msaa);
	DXGI_SWAP_CHAIN_DESC sc = {0};
	sc.BufferDesc.Width = d->p.width;
	sc.BufferDesc.Height = d->p.height;
	sc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sc.SampleDesc.Count = 1;
	sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sc.BufferCount = 2;
	sc.OutputWindow = d->hwnd;
	sc.Windowed = TRUE;
	sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; // (flip model: variable refresh rate, tearing and the waitable object need it; the scene is a texture of its own, copied into the buffer)
	d->tearing = ns_tearing_supported((IUnknown *)d->factory);
	sc.Flags = ns_swap_flags(d->tearing);
	hr = IDXGIFactory_CreateSwapChain(d->factory, (IUnknown *)d->dev, &sc, &d->swap);
	if (FAILED(hr)) {
		set_err(err, err_size, "CreateSwapChain: %lx", (unsigned long)hr);
		nat_destroy(d);
		return 0;
	}
	d->waitable = ns_waitable((IUnknown *)d->swap, d->p.low_latency ? 1 : 2);
	IDXGIFactory_MakeWindowAssociation(d->factory, d->hwnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER); // the game handles Alt+Enter itself
	if (d->p.hdr)
		hdr_setup(d);
	if (!build_targets(d, err, err_size)) {
		nat_destroy(d);
		return 0;
	}
	fill_caps(d);
	if (d->p.fullscreen) {
		DXGI_MODE_DESC m = sc.BufferDesc;
		m.RefreshRate.Numerator = d->p.refresh;
		m.RefreshRate.Denominator = d->p.refresh ? 1 : 0;
		IDXGISwapChain_ResizeTarget(d->swap, &m);
		if (SUCCEEDED(IDXGISwapChain_SetFullscreenState(d->swap, TRUE, NULL)))
			d->fullscreen_set = 1;
	}
	*out = d;
	return 1;
}

void nat_destroy(nat_device *d)
{
	if (!d)
		return;
	if (d->swap && d->fullscreen_set)
		IDXGISwapChain_SetFullscreenState(d->swap, FALSE, NULL);
	if (d->ctx)
		ID3D11DeviceContext_ClearState(d->ctx);
	release_targets(d);
	REL(d->swap);
	if (d->waitable)
		CloseHandle(d->waitable);
	REL(d->factory);
	REL(d->ctx);
	REL(d->dev);
	free(d);
}

const char *nat_backend_name(void) { return "Direct3D 11"; }

const nat_caps *nat_get_caps(const nat_device *d)
{
	return &d->caps;
}

int nat_reset(nat_device *d, const nat_params *p, char *err, size_t err_size)
{
	ID3D11DeviceContext_ClearState(d->ctx);
	nat11_state_epoch++;
	release_targets(d);
	d->p = *p;
	d->samples = pick_samples(d, p->msaa);
	if (d->fullscreen_set && !p->fullscreen) {
		IDXGISwapChain_SetFullscreenState(d->swap, FALSE, NULL);
		d->fullscreen_set = 0;
	}
	DXGI_MODE_DESC m = {0};
	m.Width = d->p.width;
	m.Height = d->p.height;
	m.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	IDXGISwapChain_ResizeTarget(d->swap, &m);
	if (p->fullscreen && !d->fullscreen_set && SUCCEEDED(IDXGISwapChain_SetFullscreenState(d->swap, TRUE, NULL)))
		d->fullscreen_set = 1;
	HRESULT hr = IDXGISwapChain_ResizeBuffers(d->swap, 0, d->p.width, d->p.height, d->hdr_on ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_UNKNOWN, ns_swap_flags(d->tearing));
	if (FAILED(hr)) {
		set_err(err, err_size, "ResizeBuffers: %lx", (unsigned long)hr);
		return 0;
	}
	return build_targets(d, err, err_size);
}

void nat_scene_resolve(nat_device *d)
{
	if (d->samples > 1)
		ID3D11DeviceContext_ResolveSubresource(d->ctx, (ID3D11Resource *)d->resolved, 0, (ID3D11Resource *)d->scene, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
}

// QA: MW2COOP_DUMPBACK=<n>: the back buffer (B8G8R8A8) of the n-th present is written to mw2coop\native11\back.bmp (what the final pass made)
static void dump_back(nat_device *d, unsigned n)
{
	D3D11_TEXTURE2D_DESC td;
	ID3D11Texture2D_GetDesc(d->backbuffer, &td);
	if (td.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
		return;
	td.Usage = D3D11_USAGE_STAGING;
	td.BindFlags = 0;
	td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	td.MiscFlags = 0;
	ID3D11Texture2D *st = NULL;
	if (FAILED(ID3D11Device_CreateTexture2D(d->dev, &td, NULL, &st)))
		return;
	ID3D11DeviceContext_CopyResource(d->ctx, (ID3D11Resource *)st, (ID3D11Resource *)d->backbuffer);
	D3D11_MAPPED_SUBRESOURCE m;
	if (SUCCEEDED(ID3D11DeviceContext_Map(d->ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
		char dpath[64];
		snprintf(dpath, sizeof(dpath), "mw2coop/native11/back-%u.bmp", n);
		FILE *f = fopen(dpath, "wb");
		if (f) {
			const unsigned w = td.Width, h = td.Height;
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
				fwrite((uint8_t *)m.pData + (size_t)y * m.RowPitch, 4, w, f);
			fclose(f);
		}
		ID3D11DeviceContext_Unmap(d->ctx, (ID3D11Resource *)st, 0);
	}
	ID3D11Texture2D_Release(st);
}

void (*nat_lost_hook)(long reason, const char *where);
int (*nat_qa_lose_hook)(void);
int nat_no_device;
static int qa_lost; // QA: Direct3D 11 has no call that removes a device, so its answers are made up from here on

long nat_removed_reason(nat_device *d)
{
	const HRESULT why = !d || !d->dev ? S_OK : qa_lost ? DXGI_ERROR_DEVICE_REMOVED : ID3D11Device_GetDeviceRemovedReason(d->dev);
	return FAILED(why) ? (long)why : 0;
}

int nat_present(nat_device *d)
{
	nc_frame_tick(); // (natcache.h: a level's load that waits for the shaders)
	if (nat_qa_lose_hook && nat_qa_lose_hook())
		qa_lost = 1;
	if (d->hdr_on && final_passes(d)) {
		static unsigned n_present;
		if (getenv("MW2COOP_DUMPBACK") && ns_dump_wanted(++n_present))
			dump_back(d, n_present);
	}
	else if (d->samples > 1)
		ID3D11DeviceContext_ResolveSubresource(d->ctx, (ID3D11Resource *)d->backbuffer, 0, (ID3D11Resource *)d->scene, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
	else
		ID3D11DeviceContext_CopyResource(d->ctx, (ID3D11Resource *)d->backbuffer, (ID3D11Resource *)d->scene);
	fpslog_tick(1); // (QA: MW2COOP_FPSLOG)
	HRESULT hr = qa_lost ? DXGI_ERROR_DEVICE_REMOVED : IDXGISwapChain_Present(d->swap, d->p.vsync ? 1 : 0, ns_present_flags(d->tearing, d->p.vsync, d->fullscreen_set));
	if (FAILED(hr)) {
		static int told;
		const long why = nat_removed_reason(d);
		if (told++ < 5 && nat_log_hook)
			nat_log_hook("native11: the present failed: %08lx, the device's removal reason %08lx", (unsigned long)hr, (unsigned long)why);
		if (why && nat_lost_hook)
			nat_lost_hook(why, "the present");
	}
	if (d->waitable) // the next frame starts when the swap chain can take it (at most the set number of frames are queued: lower input latency)
		WaitForSingleObjectEx(d->waitable, 100, TRUE);
	if (hr == DXGI_STATUS_OCCLUDED)
		return 1;
	if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
		return -1;
	return FAILED(hr) ? -1 : 0;
}

void nat_get_size(const nat_device *d, unsigned *w, unsigned *h)
{
	*w = d->p.width;
	*h = d->p.height;
}
void *nat_d3d_device(nat_device *d) { return d->dev; }
void *nat_d3d_context(nat_device *d) { return d->ctx; }
void *nat_scene_rtv(nat_device *d) { return d->scene_rtv; }
void *nat_scene_rtv_srgb(nat_device *d) { return d->scene_rtv_srgb; }
void *nat_scene_dsv(nat_device *d) { return d->depth_dsv; }
void *nat_scene_depth_srv(nat_device *d) { return d->depth_srv; }
void *nat_scene_srv(nat_device *d) { return d->scene_srv; }

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ images
typedef struct {
	DXGI_FORMAT dxgi, srv, srgb;
	int expand; // 1: L8, 2: A8L8, widened to 8888
	int block; // bytes per 4x4 block, 0 = not compressed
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
	case 0x5a544e49: case 75: case 77: o->dxgi = DXGI_FORMAT_R24G8_TYPELESS; o->srv = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; o->bpp = 4; o->depth = 1; return 1; // INTZ, D24S8, D24X8
	case 80: case 70: o->dxgi = DXGI_FORMAT_R16_TYPELESS; o->srv = DXGI_FORMAT_R16_UNORM; o->bpp = 2; o->depth = 1; return 1;
	case 0x4c4c554e: o->dxgi = DXGI_FORMAT_B8G8R8A8_TYPELESS; o->srv = DXGI_FORMAT_B8G8R8A8_UNORM; o->bpp = 4; return 1; // "NULL": the depth-only render target trick, a plain target here
	}
	return 0;
}

// An image starts with a Direct3D 9 style vtable (Release +0x10) for the engine's unload code that releases the stored pointer itself (the film planes, 0x9f10).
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
	int refs; // the Direct3D 9 surfaces of a texture (the render-target table's entries) hold references: the image is freed with the last release
	nat_device *dev;
	nat_image_desc desc;
	fmt_t f;
	ID3D11Resource *res;
	ID3D11ShaderResourceView *srv, *srv_srgb;
	ID3D11RenderTargetView *rtv, *rtv_srgb;
	ID3D11DepthStencilView *dsv;
	unsigned levels;
};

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
	const unsigned samples = rt || ds ? (unsigned)(desc->msaa > 1 ? desc->msaa : 1) : 1;
	HRESULT hr;
	if (desc->kind == NAT_IMAGE_VOLUME) {
		D3D11_TEXTURE3D_DESC vd = {0};
		vd.Width = desc->w;
		vd.Height = desc->h;
		vd.Depth = desc->d ? desc->d : 1;
		vd.MipLevels = im->levels;
		vd.Format = f.dxgi;
		vd.Usage = D3D11_USAGE_DEFAULT;
		vd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		hr = ID3D11Device_CreateTexture3D(d->dev, &vd, NULL, (ID3D11Texture3D **)&im->res);
	} else {
		D3D11_TEXTURE2D_DESC td = {0};
		td.Width = desc->w;
		td.Height = desc->h;
		td.MipLevels = im->levels;
		td.ArraySize = desc->kind == NAT_IMAGE_CUBE ? 6 : 1;
		td.Format = f.dxgi;
		td.SampleDesc.Count = samples;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = samples > 1 ? 0 : D3D11_BIND_SHADER_RESOURCE;
		if (desc->kind == NAT_IMAGE_CUBE)
			td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
		if (rt)
			td.BindFlags |= D3D11_BIND_RENDER_TARGET;
		if (ds)
			td.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
		hr = ID3D11Device_CreateTexture2D(d->dev, &td, NULL, (ID3D11Texture2D **)&im->res);
	}
	if (FAILED(hr)) {
		free(im);
		return NULL;
	}
	if (samples == 1) {
		D3D11_SHADER_RESOURCE_VIEW_DESC sd = {0};
		sd.Format = f.srv;
		if (desc->kind == NAT_IMAGE_CUBE) {
			sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
			sd.TextureCube.MipLevels = im->levels;
		} else if (desc->kind == NAT_IMAGE_VOLUME) {
			sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
			sd.Texture3D.MipLevels = im->levels;
		} else {
			sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			sd.Texture2D.MipLevels = im->levels;
		}
		ID3D11Device_CreateShaderResourceView(d->dev, im->res, &sd, &im->srv);
		if (f.srgb) {
			sd.Format = f.srgb;
			ID3D11Device_CreateShaderResourceView(d->dev, im->res, &sd, &im->srv_srgb);
		}
	}
	if (rt) {
		D3D11_RENDER_TARGET_VIEW_DESC rd = {0};
		rd.ViewDimension = samples > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
		rd.Format = f.srv;
		ID3D11Device_CreateRenderTargetView(d->dev, im->res, &rd, &im->rtv);
		if (f.srgb) {
			rd.Format = f.srgb;
			ID3D11Device_CreateRenderTargetView(d->dev, im->res, &rd, &im->rtv_srgb);
		}
	}
	if (ds) {
		D3D11_DEPTH_STENCIL_VIEW_DESC dd = {0};
		dd.ViewDimension = samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
		dd.Format = f.dxgi == DXGI_FORMAT_R16_TYPELESS ? DXGI_FORMAT_D16_UNORM : DXGI_FORMAT_D24_UNORM_S8_UINT;
		ID3D11Device_CreateDepthStencilView(d->dev, im->res, &dd, &im->dsv);
	}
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
	REL(i->srv);
	REL(i->srv_srgb);
	REL(i->rtv);
	REL(i->rtv_srgb);
	REL(i->dsv);
	REL(i->res);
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

static struct { LONG up_calls, sync_calls; LONG64 up_bytes, sync_bytes, up_qpc, sync_qpc, map_qpc; } PF;
static LONG64 pf_now(void)
{
	LARGE_INTEGER c;
	QueryPerformanceCounter(&c);
	return c.QuadPart;
}
void nat_perf_take(char *out, unsigned out_size)
{
	LARGE_INTEGER f;
	QueryPerformanceFrequency(&f);
	snprintf(out, out_size, "; uploads %ld (%.1f MB, %.1f ms), syncs %ld (%.1f MB, %.1f ms, of it the streaming copy %.1f ms)", (long)PF.up_calls, (double)PF.up_bytes / 1048576.0, (double)PF.up_qpc * 1000.0 / (double)f.QuadPart,
		 (long)PF.sync_calls, (double)PF.sync_bytes / 1048576.0, (double)PF.sync_qpc * 1000.0 / (double)f.QuadPart, (double)PF.map_qpc * 1000.0 / (double)f.QuadPart);
	memset(&PF, 0, sizeof(PF));
}

static int nat_image_upload_inner(nat_image *i, unsigned face, unsigned level, const void *data, unsigned row_pitch, unsigned slice_pitch);
int nat_image_upload(nat_image *i, unsigned face, unsigned level, const void *data, unsigned row_pitch, unsigned slice_pitch)
{
	const LONG64 t0 = pf_now();
	const int r = nat_image_upload_inner(i, face, level, data, row_pitch, slice_pitch);
	PF.up_calls++;
	if (i && level < i->levels) {
		const unsigned h = i->desc.h >> level ? i->desc.h >> level : 1, dl = i->desc.kind == NAT_IMAGE_VOLUME ? (i->desc.d >> level ? i->desc.d >> level : 1) : 1;
		PF.up_bytes += dl > 1 ? (LONG64)slice_pitch * dl : (LONG64)row_pitch * h;
	}
	PF.up_qpc += pf_now() - t0;
	return r;
}

int nat_image_upload_box(nat_image *i, const void *data, unsigned row_pitch, unsigned slice_pitch, unsigned x0, unsigned y0, unsigned z0, unsigned x1, unsigned y1, unsigned z1)
{
	if (!i || !i->levels || i->f.expand || i->desc.kind == NAT_IMAGE_CUBE)
		return nat_image_upload(i, 0, 0, data, row_pitch, slice_pitch);
	const unsigned w = i->desc.w, h = i->desc.h, dl = i->desc.kind == NAT_IMAGE_VOLUME ? (i->desc.d ? i->desc.d : 1) : 1;
	x1 = x1 > w ? w : x1, y1 = y1 > h ? h : y1, z1 = z1 > dl ? dl : z1;
	if (x0 >= x1 || y0 >= y1 || z0 >= z1)
		return 1;
	const LONG64 t0 = pf_now();
	D3D11_BOX box = {x0, y0, z0, x1, y1, z1};
	const uint8_t *src = (const uint8_t *)data + (size_t)z0 * slice_pitch + (size_t)y0 * row_pitch + (size_t)x0 * 4; // (4 bytes a texel: the box is for the plain 32-bit formats)
	ID3D11DeviceContext_UpdateSubresource(i->dev->ctx, i->res, 0, &box, src, row_pitch, slice_pitch);
	PF.up_calls++;
	PF.up_bytes += (LONG64)(x1 - x0) * 4 * (y1 - y0) * (z1 - z0);
	PF.up_qpc += pf_now() - t0;
	return 1;
}

static int nat_image_upload_inner(nat_image *i, unsigned face, unsigned level, const void *data, unsigned row_pitch, unsigned slice_pitch)
{
	if (!i || level >= i->levels || (i->desc.kind == NAT_IMAGE_CUBE && face > 5))
		return 0;
	const unsigned w = i->desc.w >> level ? i->desc.w >> level : 1, h = i->desc.h >> level ? i->desc.h >> level : 1;
	unsigned dl = i->desc.kind == NAT_IMAGE_VOLUME ? (i->desc.d >> level ? i->desc.d >> level : 1) : 1;
	const UINT sub = (UINT)(i->desc.kind == NAT_IMAGE_CUBE ? face * i->levels + level : level);
	ID3D11DeviceContext *ctx = i->dev->ctx;
	if (i->f.expand) {
		uint32_t *tmp = malloc((size_t)w * h * dl * 4);
		const uint8_t *src = data;
		const unsigned unit = i->f.expand == 1 ? 1 : 2;
		for (unsigned z = 0; z < dl; z++)
			for (unsigned y = 0; y < h; y++)
				for (unsigned x = 0; x < w; x++) {
					const uint8_t *s = src + (size_t)z * slice_pitch + (size_t)y * row_pitch + (size_t)x * unit;
					const uint32_t lum = s[0], a = unit == 1 ? 255 : s[1];
					tmp[((size_t)z * h + y) * w + x] = a << 24 | lum << 16 | lum << 8 | lum;
				}
		ID3D11DeviceContext_UpdateSubresource(ctx, i->res, sub, NULL, tmp, w * 4, w * h * 4);
		free(tmp);
		return 1;
	}
	ID3D11DeviceContext_UpdateSubresource(ctx, i->res, sub, NULL, data, row_pitch, slice_pitch);
	return 1;
}

int nat_image_download(nat_image *i, unsigned level, void **out, unsigned *pitch, unsigned *rows)
{
	if (!i || !i->res || level >= i->levels)
		return 0;
	D3D11_TEXTURE2D_DESC td;
	ID3D11Texture2D_GetDesc((ID3D11Texture2D *)i->res, &td);
	td.Width = td.Width >> level ? td.Width >> level : 1;
	td.Height = td.Height >> level ? td.Height >> level : 1;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Usage = D3D11_USAGE_STAGING;
	td.BindFlags = 0;
	td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	td.MiscFlags = 0;
	td.SampleDesc.Count = 1;
	ID3D11Texture2D *st = NULL;
	if (FAILED(ID3D11Device_CreateTexture2D(i->dev->dev, &td, NULL, &st)))
		return 0;
	ID3D11DeviceContext_CopySubresourceRegion(i->dev->ctx, (ID3D11Resource *)st, 0, 0, 0, 0, i->res, level, NULL);
	D3D11_MAPPED_SUBRESOURCE m;
	int ok = 0;
	if (SUCCEEDED(ID3D11DeviceContext_Map(i->dev->ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
		const unsigned r = ((td.Format >= 70 && td.Format <= 84) || (td.Format >= 94 && td.Format <= 99)) ? (td.Height + 3) / 4 : td.Height;
		uint8_t *buf = malloc((size_t)m.RowPitch * r);
		if (buf) {
			memcpy(buf, m.pData, (size_t)m.RowPitch * r);
			*out = buf;
			*pitch = m.RowPitch;
			*rows = r;
			ok = 1;
		}
		ID3D11DeviceContext_Unmap(i->dev->ctx, (ID3D11Resource *)st, 0);
	}
	ID3D11Texture2D_Release(st);
	return ok;
}

unsigned nat_image_d3d9_format(const nat_image *i) { return i->desc.d3d9_format; }
int nat_image_is_depth(const nat_image *i) { return i && (i->desc.flags & NAT_DEPTH) != 0; }
void *nat_image_srv(nat_image *i, int srgb) { return srgb && i->srv_srgb ? i->srv_srgb : i->srv; }
void *nat_image_rtv(nat_image *i, int srgb) { return srgb && i->rtv_srgb ? i->rtv_srgb : i->rtv; }
void *nat_image_dsv(nat_image *i) { return i->dsv; }
void *nat_image_resource(nat_image *i) { return i->res; }
void nat_image_size(const nat_image *i, unsigned *w, unsigned *h, unsigned *samples)
{
	*w = i->desc.w;
	*h = i->desc.h;
	*samples = i->desc.msaa > 1 ? (unsigned)i->desc.msaa : 1;
}
unsigned nat_image_dxgi_format(const nat_image *i) { return (unsigned)i->f.dxgi; }
void *nat_scene_resource(nat_device *d) { return d->scene; }
unsigned nat_scene_samples(const nat_device *d) { return d->samples; }
unsigned nat_image_levels(const nat_image *i) { return i->levels; }

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ buffers
// The first member is the vtable pointer of a Direct3D 9 vertex / index buffer: the engine's loader creates static buffers through 0x24d00 / 0x24df0 and then writes and releases them
// through the stored pointer with the Direct3D 9 calls (Lock +0x58, Unlock +0x60, Release +0x10); only those slots are real, the others do nothing.
struct nat_buffer {
	void **vt;
	nat_device *dev;
	ID3D11Buffer *buf;
	int dynamic;
	int is_index;
	unsigned size;
	uint8_t *cpu; // a static buffer being written (Lock .. Unlock): the block, uploaded and freed at Unlock
	uint8_t *stage;        // a staged buffer: the memory the engine writes through Lock for the whole frame (its worker threads fill it), copied to the GPU buffer by nat_buffer_sync
	unsigned synced;       // the bytes of the stage already copied
	int mapped;            // a dynamic buffer locked through the vtable (Map until Unlock)
	int discarded;         // a dynamic buffer that has had its first DISCARD (a no-overwrite map is only valid after one)
	const volatile int *used; // the engine's own count of the bytes it has reserved in the stage (the ring struct's first field)
	int stage_wc; // the stage is write-combined memory, copied out with streaming loads
	int stage_va; // the stage is from VirtualAlloc (freed with VirtualFree)
	uint8_t *bounce; // (a write-combined stage) the cached block the stage is copied into before UpdateSubresource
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
	buffer_vt[2] = (void *)buffer_release; // +0x10
	buffer_vt[11] = (void *)buffer_lock;   // +0x58
	buffer_vt[12] = (void *)buffer_unlock; // +0x60
}

nat_buffer *nat_buffer_create(nat_device *d, unsigned size, int is_index, int dynamic, const void *initial)
{
	D3D11_BUFFER_DESC bd = {0};
	bd.ByteWidth = size;
	bd.BindFlags = is_index ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER;
	if (dynamic) {
		bd.Usage = D3D11_USAGE_DYNAMIC;
		bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	} else {
		bd.Usage = D3D11_USAGE_DEFAULT;
	}
	D3D11_SUBRESOURCE_DATA sd = {initial, 0, 0};
	nat_buffer *b = calloc(1, sizeof(*b));
	buffer_vt_init();
	b->vt = buffer_vt;
	b->dev = d;
	b->dynamic = dynamic;
	b->is_index = is_index;
	b->size = size;
	if (FAILED(ID3D11Device_CreateBuffer(d->dev, &bd, initial ? &sd : NULL, &b->buf))) {
		free(b);
		return NULL;
	}
	return b;
}

void nat_buffer_destroy(nat_buffer *b)
{
	if (!b)
		return;
	REL(b->buf);
	free(b->cpu);
	if (b->stage_va)
		VirtualFree(b->stage, 0, MEM_RELEASE);
	else
		free(b->stage);
	_aligned_free(b->bounce);
	free(b);
}

// A copy out of write-combined memory: SSE4.1 streaming loads (MOVNTDQA) read it at full speed where plain loads are uncached reads (QA wcbench on the dev
// machine: 3.6 GB/s against memcpy's 0.23 GB/s). The source is aligned to 16 bytes first; the destination (a mapped dynamic buffer, write-combined too) takes
// plain stores (it is the cached bounce block UpdateSubresource reads right after). Without SSE4.1, memcpy.
#include <immintrin.h>
__attribute__((target("sse4.1"))) static void stream_copy_sse41(uint8_t *dst, const uint8_t *src, size_t n)
{
	while (n && ((uintptr_t)src & 15)) {
		*dst++ = *src++;
		n--;
	}
	{
		for (; n >= 64; n -= 64, src += 64, dst += 64) {
			const __m128i a = _mm_stream_load_si128((__m128i *)src), b2 = _mm_stream_load_si128((__m128i *)(src + 16)), c = _mm_stream_load_si128((__m128i *)(src + 32)),
				      e = _mm_stream_load_si128((__m128i *)(src + 48));
			_mm_storeu_si128((__m128i *)dst, a);
			_mm_storeu_si128((__m128i *)(dst + 16), b2);
			_mm_storeu_si128((__m128i *)(dst + 32), c);
			_mm_storeu_si128((__m128i *)(dst + 48), e);
		}
	}
	for (; n >= 16; n -= 16, src += 16, dst += 16)
		_mm_storeu_si128((__m128i *)dst, _mm_stream_load_si128((__m128i *)src));
	while (n--)
		*dst++ = *src++;
	_mm_sfence();
}
static int stream_copy_mode = -1; // 1: SSE4.1 (logged once)
static void stream_copy(uint8_t *dst, const uint8_t *src, size_t n)
{
	if (stream_copy_mode < 0) {
		__builtin_cpu_init();
		stream_copy_mode = __builtin_cpu_supports("sse4.1") ? 1 : 0;
		if (nat_log_hook)
			nat_log_hook("native11: the skinned-vertex rings are copied %s", stream_copy_mode ? "with SSE4.1 streaming loads" : "with memcpy (no SSE4.1)");
	}
	if (stream_copy_mode)
		stream_copy_sse41(dst, src, n);
	else
		memcpy(dst, src, n);
}

// A vertex buffer the engine locks for a whole frame and writes from several threads (the skinned-vertex rings): a GPU buffer plus a stage of the same size. Lock hands out the stage;
// `used` is the engine's byte counter for it; nat_buffer_sync copies what is reserved so far to the GPU buffer, and is called before a draw reads the buffer.
// The skinned-vertex rings (two of 4.5 MB): the game's worker threads skin the frame's models into the memory Lock gives them. On Direct3D 9 that is the driver's
// write-combined memory, and the game's skinning code is made for it: in ordinary cached memory the same surfaces took about four times as long (QA [native]
// skincount, airport: 84-93 us a surface against Direct3D 9's 20, 2.7 cores of the worker threads against 1.2; the native renderers ran ~165 fps where Direct3D 9
// ran ~295, and a weaker CPU makes it worse). The stage is write-combined memory now (skinning back at ~20 us a surface) and the GPU buffer is a dynamic one that
// nat_buffer_sync fills with streaming copies (SSE4.1 non-temporal loads read write-combined memory at full speed; a plain memcpy from it took more than half of the
// render thread). The streaming copy goes to a cached bounce block that UpdateSubresource then reads: a mapped dynamic buffer was uncached memory on the dev machine
// (~125 MB/s), while UpdateSubresource from cached memory ran ~8 GB/s.
// Why the game's skinning wants write-combined memory: it writes each 32-byte vertex as a non-temporal store of the first 16 bytes and plain stores of the rest into the
// same cache line; in cached memory the non-temporal store pushes the line out and the plain stores read it straight back. When the mod has made those stores plain
// (nat_skin_plain_hook, src/native.c: movntps -> movups at the 15 places), the stage is ordinary cached memory and UpdateSubresource reads it as it is: no streaming
// copy on the render thread (it was 0.31 ms of the 0.41 ms the ring cost a ~3.6 ms frame on the dev machine). Otherwise the write-combined stage above.
// QA: MW2COOP_STAGE_WC=1 the write-combined stage, MW2COOP_STAGE_CACHED=1 the old way (cached stage, the game's own stores: skinning ~4x slower).
static int stage_mode = -1; // 0 cached stage with the game's own stores (old), 1 write-combined stage + streaming copy, 2 cached stage with the stores made plain
nat_buffer *nat_buffer_create_staged(nat_device *d, unsigned size, const volatile int *used)
{
	if (stage_mode < 0) {
		if (getenv("MW2COOP_STAGE_CACHED"))
			stage_mode = 0;
		else if (getenv("MW2COOP_STAGE_WC") || !nat_skin_plain_hook || !nat_skin_plain_hook())
			stage_mode = 1;
		else
			stage_mode = 2;
		if (nat_log_hook)
			nat_log_hook("native11: the skinned-vertex rings are %s", stage_mode == 2 ? "cached memory (the game's skinning stores made plain), sent with UpdateSubresource"
										  : stage_mode == 1 ? "write-combined memory, copied out with streaming loads"
										  : "cached memory with the game's own non-temporal stores (MW2COOP_STAGE_CACHED: the old, slow way)");
	}
	nat_buffer *b = nat_buffer_create(d, size, 0, 0, NULL);
	if (!b)
		return NULL;
	b->dynamic = 0; // (the ring is driven by Lock and nat_buffer_sync, not as a dynamic buffer)
	if (stage_mode == 0) {
		b->stage = calloc(1, size);
	} else {
		b->stage = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, stage_mode == 1 ? PAGE_READWRITE | PAGE_WRITECOMBINE : PAGE_READWRITE);
		b->stage_va = b->stage != NULL;
		b->stage_wc = stage_mode == 1 && b->stage;
		if (b->stage_wc && !(b->bounce = _aligned_malloc(size, 64))) {
			VirtualFree(b->stage, 0, MEM_RELEASE);
			b->stage = calloc(1, size);
			b->stage_va = b->stage_wc = 0;
		}
	}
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
	if ((unsigned)u <= b->synced)
		return;
	const LONG64 t0 = pf_now();
	if (b->stage_wc) { // write-combined stage -> (streaming loads) the cached bounce block -> UpdateSubresource
		stream_copy(b->bounce + b->synced, b->stage + b->synced, (size_t)u - b->synced);
		PF.map_qpc += pf_now() - t0;
		D3D11_BOX box = {b->synced, 0, 0, (UINT)u, 1, 1};
		ID3D11DeviceContext_UpdateSubresource(b->dev->ctx, (ID3D11Resource *)b->buf, 0, &box, b->bounce + b->synced, 0, 0);
	} else {
		D3D11_BOX box = {b->synced, 0, 0, (UINT)u, 1, 1};
		ID3D11DeviceContext_UpdateSubresource(b->dev->ctx, (ID3D11Resource *)b->buf, 0, &box, b->stage + b->synced, 0, 0);
	}
	PF.sync_calls++;
	PF.sync_bytes += (LONG64)u - b->synced;
	PF.sync_qpc += pf_now() - t0;
	b->synced = (unsigned)u;
}

// A static buffer the engine writes after creating it (0x24d00 / 0x24df0): no Direct3D 11 buffer exists until Unlock, which makes it from the written block. Returns the block to write.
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

static long buffer_release(void *self)
{
	nat_buffer_destroy((nat_buffer *)self);
	return 0;
}

void (*nat_log_hook)(const char *fmt, ...); // diagnostics (set by natboot.c)
nat_image *nat_frame_picture(nat_device *d) { (void)d; return NULL; } // (no upscaler on Direct3D 11: the scene is the picture)
int (*nat_skin_plain_hook)(void);           // (set by natboot.c)
static long buffer_lock(void *self, unsigned off, unsigned size, void **out, unsigned flags)
{
	nat_buffer *b = (nat_buffer *)self;
	{
		static int n_logged;
		if (nat_log_hook && n_logged < 24 && (b->dynamic || b->stage)) {
			n_logged++;
			nat_log_hook("native11: Lock buffer %p size %u dynamic %d staged %d, off %u size %u flags %x", (void *)b, b->size, b->dynamic, b->stage != NULL, off, size, flags);
		}
	}
	(void)size;
	(void)flags;
	if (b->stage) { // a new frame (Lock with DISCARD): the whole stage is free again
		if (off > b->size)
			return -1;
		b->synced = 0;
		*out = b->stage + off;
		return 0;
	}
	if (b->dynamic) { // a dynamic buffer locked by the engine's front end (the frame's vertex buffer): Map until the engine's Unlock; D3DLOCK_NOOVERWRITE = 0x1000
		D3D11_MAPPED_SUBRESOURCE m;
		if (off > b->size || b->mapped)
			return -1;
		const int no_overwrite = (flags & 0x1000) && b->discarded;
		if (FAILED(ID3D11DeviceContext_Map(b->dev->ctx, (ID3D11Resource *)b->buf, 0, no_overwrite ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m)))
			return -1;
		b->mapped = 1;
		b->discarded = 1;
		*out = (uint8_t *)m.pData + off;
		return 0;
	}
	if (off > b->size)
		return -1;
	if (!b->cpu) // a second Lock of a made buffer: a fresh block (the first contents are not read back)
		b->cpu = calloc(1, b->size ? b->size : 1);
	if (!b->cpu)
		return -1;
	*out = b->cpu + off;
	return 0;
}

static long buffer_unlock(void *self)
{
	nat_buffer *b = (nat_buffer *)self;
	{
		static int n_logged;
		if (nat_log_hook && n_logged < 12 && (b->dynamic || b->stage)) {
			n_logged++;
			nat_log_hook("native11: Unlock buffer %p (mapped %d)", (void *)b, b->mapped);
		}
	}
	if (b->dynamic) {
		if (b->mapped) {
			ID3D11DeviceContext_Unmap(b->dev->ctx, (ID3D11Resource *)b->buf, 0);
			b->mapped = 0;
		}
		return 0;
	}
	if (!b->cpu)
		return 0;
	D3D11_BUFFER_DESC bd = {0};
	bd.ByteWidth = b->size;
	bd.BindFlags = b->is_index ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER;
	bd.Usage = D3D11_USAGE_DEFAULT;
	D3D11_SUBRESOURCE_DATA sd = {b->cpu, 0, 0};
	ID3D11Buffer *nb = NULL;
	if (SUCCEEDED(ID3D11Device_CreateBuffer(b->dev->dev, &bd, &sd, &nb))) {
		REL(b->buf);
		b->buf = nb;
	}
	free(b->cpu);
	b->cpu = NULL;
	return 0;
}

void *nat_buffer_map(nat_buffer *b, int mode)
{
	D3D11_MAPPED_SUBRESOURCE m;
	if (!b->dynamic || FAILED(ID3D11DeviceContext_Map(b->dev->ctx, (ID3D11Resource *)b->buf, 0, (mode == NAT_MAP_NOOVERWRITE && b->discarded) ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m)))
		return NULL;
	b->discarded = 1;
	return m.pData;
}

void nat_buffer_unmap(nat_buffer *b)
{
	ID3D11DeviceContext_Unmap(b->dev->ctx, (ID3D11Resource *)b->buf, 0);
}

void *nat_buffer_resource(nat_buffer *b) { return b->buf; }

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ shaders
struct nat_shader {
	void *obj;
	ID3DBlob *blob;
	int is_vs;
};

static nat_shader *shader_from_hlsl(nat_device *d, const char *hlsl, int is_vs, char *err, size_t err_size)
{
	if (!load_compiler()) {
		set_err(err, err_size, "d3dcompiler_47.dll %lu", 0);
		return NULL;
	}
	ID3DBlob *code = NULL, *msgs = NULL;
	HRESULT hr = E_FAIL;
	LARGE_INTEGER t0, t1, t2, tf;
	QueryPerformanceCounter(&t0);
	int from_cache = 0;
	{ // compiled before (an earlier run): the code comes from the disk cache
		size_t csize = 0;
		void *cdata = nc_load(hlsl, is_vs, &csize);
		if (cdata) {
			static HRESULT(WINAPI * p_blob)(SIZE_T, ID3DBlob **);
			if (!p_blob && h_compiler)
				p_blob = (void *)GetProcAddress(h_compiler, "D3DCreateBlob");
			if (p_blob && SUCCEEDED(p_blob(csize, &code)) && code) {
				memcpy(ID3D10Blob_GetBufferPointer(code), cdata, csize);
				hr = S_OK;
				from_cache = 1;
			}
			free(cdata);
		}
	}
	if (!code) {
		hr = p_compile(hlsl, strlen(hlsl), "nat", NULL, NULL, "main", is_vs ? "vs_5_0" : "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | (1 << 14), 0, &code, &msgs);
		if (SUCCEEDED(hr) && code)
			nc_store(hlsl, is_vs, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code));
	}
	if (FAILED(hr) || !code) {
		if (err && err_size)
			snprintf(err, err_size, "compile: %lx %s", (unsigned long)hr, msgs ? (const char *)ID3D10Blob_GetBufferPointer(msgs) : "");
		if (msgs)
			ID3D10Blob_Release(msgs);
		return NULL;
	}
	if (msgs) // (a compile with warnings hands them back too: released on success as well, audit 2026-11-18, DX F9)
		ID3D10Blob_Release(msgs);
	QueryPerformanceCounter(&t1);
	nat_shader *s = calloc(1, sizeof(*s));
	s->is_vs = is_vs;
	s->blob = code;
	hr = is_vs ? ID3D11Device_CreateVertexShader(d->dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, (ID3D11VertexShader **)&s->obj)
			   : ID3D11Device_CreatePixelShader(d->dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, (ID3D11PixelShader **)&s->obj);
	if (FAILED(hr)) {
		set_err(err, err_size, "create shader: %lx", (unsigned long)hr);
		ID3D10Blob_Release(code);
		free(s);
		return NULL;
	}
	if (nat_log_hook && getenv("MW2COOP_FRAMETIME")) { // QA: where the time of a new shader goes (the compiler, or the driver in CreateVertexShader / CreatePixelShader)
		QueryPerformanceCounter(&t2);
		QueryPerformanceFrequency(&tf);
		nat_log_hook("shader: %s %s: compile %.1f ms, create %.1f ms", is_vs ? "vs" : "ps", from_cache ? "cached" : "compiled", (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)tf.QuadPart, (double)(t2.QuadPart - t1.QuadPart) * 1000.0 / (double)tf.QuadPart);
	}
	return s;
}

nat_shader *nat_shader_from_hlsl(nat_device *d, const char *hlsl, int is_vs, char *err, size_t err_size)
{
	return shader_from_hlsl(d, hlsl, is_vs, err, err_size);
}

nat_shader *nat_shader_from_sm3(nat_device *d, const uint32_t *code, size_t dwords, int alpha_test, const void *int_inputs, int nint_inputs, char *err, size_t err_size)
{
	char *hlsl = NULL, why[160] = "";
	int is_vs = 0;
	// (alpha_test: bit 0 = the alpha test, bits 8..23 = SM3_SHADOW_MASK)
	if (!sm3_translate_vs(code, dwords, (alpha_test & 1 ? SM3_ALPHA_TEST : 0) | (alpha_test & 0xffff00), (const sm3_int_input *)int_inputs, nint_inputs, &hlsl, &is_vs, why, sizeof(why))) {
		if (err && err_size)
			snprintf(err, err_size, "translate: %s", why);
		return NULL;
	}
	nat_shader *s = shader_from_hlsl(d, hlsl, is_vs, err, err_size);
	free(hlsl);
	return s;
}

// (the worker threads of natcache.h) one variant of a shader, compiled into the disk cache when it is not there yet
static void warm_variant(const uint32_t *code, size_t dwords, int flags, const sm3_int_input *ints, int nints)
{
	char *hlsl = NULL, why[160] = "";
	int is_vs = 0;
	if (!sm3_translate_vs(code, dwords, flags, ints, nints, &hlsl, &is_vs, why, sizeof(why)))
		return;
	if (nc_exists(hlsl, is_vs)) {
		// (in the cache already)
	} else if (load_compiler()) {
		ID3DBlob *blob = NULL, *msgs = NULL;
		if (SUCCEEDED(p_compile(hlsl, strlen(hlsl), "nat", NULL, NULL, "main", is_vs ? "vs_5_0" : "ps_5_0", D3DCOMPILE_ENABLE_STRICTNESS | (1 << 14), 0, &blob, &msgs)) && blob) {
			nc_store(hlsl, is_vs, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob));
		}
		if (blob)
			ID3D10Blob_Release(blob);
		if (msgs)
			ID3D10Blob_Release(msgs);
	}
	free(hlsl);
}

// the shader's warm-up variants (the common one, one per set of integer inputs or shadow sampler mask)
static void warm_one(const nc_job *j) { nc_warm_job(j, SM3_ALPHA_TEST, warm_variant); }

void nat_shader_prewarm(const uint32_t *code, size_t dwords) { nc_enqueue(code, dwords, warm_one); }
void nat_shader_note_ints(const void *ints, int n, unsigned sig) { nc_note_ints((const sm3_int_input *)ints, n, sig); }
void nat_shader_note_mask(unsigned mask)
{
	if (nc_note_mask(mask) && nat_log_hook)
		nat_log_hook("native11: warm-up: shadow maps in the samplers 0x%x: the pixel shaders queued from now on are compiled for them too", mask & 0xffffu);
}

void nat_shader_destroy(nat_shader *s)
{
	if (!s)
		return;
	REL(s->obj);
	if (s->blob)
		ID3D10Blob_Release(s->blob);
	free(s);
}

void *nat_shader_object(nat_shader *s) { return s->obj; }
void *nat_shader_blob(nat_shader *s, size_t *size)
{
	if (size)
		*size = ID3D10Blob_GetBufferSize(s->blob);
	return ID3D10Blob_GetBufferPointer(s->blob);
}
int nat_shader_is_vs(const nat_shader *s) { return s->is_vs; }

#else
int nat_create(const nat_params *p, nat_device **out, char *err, size_t err_size)
{
	(void)p;
	(void)err;
	(void)err_size;
	*out = NULL;
	return 0;
}
#endif

// ------------------------------------------------------------------------------------------------------------------------------------------------------------------ queries and gamma
#ifdef _WIN32
struct nat_query {
	void **vt; // a Direct3D 9 query vtable first (see query_vt)
	nat_device *dev;
	ID3D11Query *q;
	int occlusion;
};

// A nat_query starts with the vtable pointer of a Direct3D 9 query, because the engine's loops that were not rewritten call GetData (+0x38) and Issue (+0x30) on the stored pointer.
void nat_query_destroy(nat_query *q);
void nat_query_end(nat_query *q);
int nat_query_get(nat_query *q, unsigned *value);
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
static long query_issue(void *self, unsigned flags)
{
	nat_query *q = (nat_query *)self;
	if (flags & 2) { // D3DISSUE_BEGIN (occlusion queries only)
		if (q->occlusion)
			ID3D11DeviceContext_Begin(q->dev->ctx, (ID3D11Asynchronous *)q->q);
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
		return 1; // S_FALSE: not ready yet
	if (r < 0)
		return (long)0x88760868; // D3DERR_DEVICELOST
	if (data && size >= 4)
		*(unsigned *)data = v;
	return 0;
}
static void query_vt_init(void)
{
	if (query_vt[0])
		return;
	for (int i = 0; i < 16; i++)
		query_vt[i] = (void *)query_nop;
	query_vt[1] = (void *)query_nop;
	query_vt[2] = (void *)query_release; // +0x10
	query_vt[6] = (void *)query_issue;   // +0x30
	query_vt[7] = (void *)query_getdata; // +0x38
}

nat_query *nat_query_create(nat_device *d, int occlusion)
{
	D3D11_QUERY_DESC qd = {occlusion ? D3D11_QUERY_OCCLUSION : D3D11_QUERY_EVENT, 0};
	nat_query *q = calloc(1, sizeof(*q));
	query_vt_init();
	q->vt = query_vt;
	q->dev = d;
	q->occlusion = occlusion;
	if (FAILED(ID3D11Device_CreateQuery(d->dev, &qd, &q->q))) {
		free(q);
		return NULL;
	}
	return q;
}

void nat_query_destroy(nat_query *q)
{
	if (!q)
		return;
	REL(q->q);
	free(q);
}

void nat_query_end(nat_query *q)
{
	ID3D11DeviceContext_End(q->dev->ctx, (ID3D11Asynchronous *)q->q);
}

int nat_query_get(nat_query *q, unsigned *value)
{
	UINT64 v64 = 0;
	BOOL b = FALSE;
	HRESULT hr = q->occlusion ? ID3D11DeviceContext_GetData(q->dev->ctx, (ID3D11Asynchronous *)q->q, &v64, sizeof(v64), 0) : ID3D11DeviceContext_GetData(q->dev->ctx, (ID3D11Asynchronous *)q->q, &b, sizeof(b), 0);
	if (hr == S_OK) {
		if (value)
			*value = q->occlusion ? (unsigned)(v64 > 0xffffffffu ? 0xffffffffu : v64) : (b ? 1u : 0u);
		return 0;
	}
	if (hr == S_FALSE)
		return 1;
	return -1;
}

int nat_set_gamma(nat_device *d, const uint16_t ramp[3][256])
{
	if (!d->fullscreen_set)
		return 0;
	IDXGIOutput *out = NULL;
	if (FAILED(IDXGISwapChain_GetContainingOutput(d->swap, &out)) || !out)
		return 0;
	DXGI_GAMMA_CONTROL gc;
	memset(&gc, 0, sizeof(gc));
	gc.Scale.Red = gc.Scale.Green = gc.Scale.Blue = 1.0f;
	for (int i = 0; i < 1025; i++) {
		const int j = i * 255 / 1024;
		gc.GammaCurve[i].Red = ramp[0][j] / 65535.0f;
		gc.GammaCurve[i].Green = ramp[1][j] / 65535.0f;
		gc.GammaCurve[i].Blue = ramp[2][j] / 65535.0f;
	}
	const HRESULT hr = IDXGIOutput_SetGammaControl(out, &gc);
	IDXGIOutput_Release(out);
	return SUCCEEDED(hr);
}
#endif

#ifdef _WIN32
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
#endif

#ifdef _WIN32
int nat_read_pixel(nat_device *d, nat_image *im, unsigned x, unsigned y, uint32_t *out)
{
	ID3D11Resource *src = im ? im->res : (ID3D11Resource *)d->scene;
	const unsigned w = im ? im->desc.w : d->p.width, h = im ? im->desc.h : d->p.height;
	if (x >= w || y >= h)
		return 0;
	D3D11_TEXTURE2D_DESC td = {0};
	td.Width = w;
	td.Height = h;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_STAGING;
	td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Texture2D *st = NULL;
	if (FAILED(ID3D11Device_CreateTexture2D(d->dev, &td, NULL, &st)))
		return 0;
	ID3D11Texture2D *tmp = NULL;
	if (!im && d->samples > 1) {
		D3D11_TEXTURE2D_DESC rd = td;
		rd.Usage = D3D11_USAGE_DEFAULT;
		rd.CPUAccessFlags = 0;
		rd.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
		if (SUCCEEDED(ID3D11Device_CreateTexture2D(d->dev, &rd, NULL, &tmp))) {
			ID3D11DeviceContext_ResolveSubresource(d->ctx, (ID3D11Resource *)tmp, 0, src, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
			src = (ID3D11Resource *)tmp;
		}
	}
	ID3D11DeviceContext_CopyResource(d->ctx, (ID3D11Resource *)st, src);
	D3D11_MAPPED_SUBRESOURCE m;
	int ok = 0;
	if (SUCCEEDED(ID3D11DeviceContext_Map(d->ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
		*out = ((uint32_t *)((uint8_t *)m.pData + (size_t)y * m.RowPitch))[x];
		ID3D11DeviceContext_Unmap(d->ctx, (ID3D11Resource *)st, 0);
		ok = 1;
	}
	if (tmp)
		ID3D11Texture2D_Release(tmp);
	ID3D11Texture2D_Release(st);
	return ok;
}

int nat_sample_scene(nat_device *d, unsigned cols, unsigned rows, uint32_t *out)
{
	const unsigned w = d->p.width, h = d->p.height;
	D3D11_TEXTURE2D_DESC td = {0};
	td.Width = w;
	td.Height = h;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_STAGING;
	td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Texture2D *st = NULL;
	if (FAILED(ID3D11Device_CreateTexture2D(d->dev, &td, NULL, &st)))
		return 0;
	ID3D11Resource *src = (ID3D11Resource *)d->scene;
	ID3D11Texture2D *tmp = NULL;
	if (d->samples > 1) {
		D3D11_TEXTURE2D_DESC rd = td;
		rd.Usage = D3D11_USAGE_DEFAULT;
		rd.CPUAccessFlags = 0;
		rd.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
		if (SUCCEEDED(ID3D11Device_CreateTexture2D(d->dev, &rd, NULL, &tmp))) {
			ID3D11DeviceContext_ResolveSubresource(d->ctx, (ID3D11Resource *)tmp, 0, src, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
			src = (ID3D11Resource *)tmp;
		}
	}
	ID3D11DeviceContext_CopyResource(d->ctx, (ID3D11Resource *)st, src);
	D3D11_MAPPED_SUBRESOURCE m;
	int ok = 0;
	if (SUCCEEDED(ID3D11DeviceContext_Map(d->ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
		for (unsigned r = 0; r < rows; r++)
			for (unsigned c = 0; c < cols; c++)
				out[r * cols + c] = ((uint32_t *)((uint8_t *)m.pData + (size_t)((r * 2 + 1) * h / (rows * 2)) * m.RowPitch))[(c * 2 + 1) * w / (cols * 2)];
		ID3D11DeviceContext_Unmap(d->ctx, (ID3D11Resource *)st, 0);
		ok = 1;
	}
	if (tmp)
		ID3D11Texture2D_Release(tmp);
	ID3D11Texture2D_Release(st);
	return ok;
}

int nat_save_scene_bmp(nat_device *d, const char *path)
{
	D3D11_TEXTURE2D_DESC td = {0};
	td.Width = d->p.width;
	td.Height = d->p.height;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_STAGING;
	td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Texture2D *st = NULL;
	if (FAILED(ID3D11Device_CreateTexture2D(d->dev, &td, NULL, &st)))
		return 0;
	ID3D11Texture2D *src = d->scene;
	ID3D11Texture2D *tmp = NULL;
	if (d->samples > 1) {
		D3D11_TEXTURE2D_DESC rd = td;
		rd.Usage = D3D11_USAGE_DEFAULT;
		rd.CPUAccessFlags = 0;
		rd.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
		if (SUCCEEDED(ID3D11Device_CreateTexture2D(d->dev, &rd, NULL, &tmp))) {
			ID3D11DeviceContext_ResolveSubresource(d->ctx, (ID3D11Resource *)tmp, 0, (ID3D11Resource *)d->scene, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
			src = tmp;
		}
	}
	ID3D11DeviceContext_CopyResource(d->ctx, (ID3D11Resource *)st, (ID3D11Resource *)src);
	D3D11_MAPPED_SUBRESOURCE m;
	int ok = 0;
	if (SUCCEEDED(ID3D11DeviceContext_Map(d->ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
		FILE *f = fopen(path, "wb");
		if (f) {
			const unsigned w = d->p.width, h = d->p.height;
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
				fwrite((uint8_t *)m.pData + (size_t)y * m.RowPitch, 4, w, f);
			fclose(f);
			ok = 1;
		}
		ID3D11DeviceContext_Unmap(d->ctx, (ID3D11Resource *)st, 0);
	}
	if (tmp)
		ID3D11Texture2D_Release(tmp);
	ID3D11Texture2D_Release(st);
	return ok;
}
#endif
