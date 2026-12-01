// Sun shadow detail ([display] shadowmap=0|1|2: the sun's shadow map 1024 (the game's), 2048 or 4096 texels a side; Enhanced > Picture; from the next start).
//
// The game makes the sun's shadow map once, when the renderer starts, and every frame's sun shadow set-up takes the same size again (static reading of the 64-bit exe,
// 2026-12-01):
//   rva 0x396e8  mov edx, 0x400   the shadow maps' creation: the creator (rva 0x39310: size, partitions, render target entry) makes the sun's map 1024 x 2048 (two
//                                 partitions: the near and the far part of the view) into render target entry 10; next to it (rva 0x3970d, mov edx, 0x200) the spot
//                                 lights' map, 512 x 2048 (four partitions), entry 11
//   rva 0x5198   mov r13d, 0x400  the frame's sun shadow set-up: the size it lays the partitions out with (the view's +0x1388 / +0x138c / +0x1390: size, target entry,
//                                 partitions), the texel snap (0x1441136fc) and the shader's texel sizes (0.25 / size, 0.5 / size ... at 0x1440d29e0..0x1440d29ec);
//                                 its low-quality branch (0x144113700 set) uses the spot map instead (mov r13d, 0x200 at 0x53e8), which this leaves alone
// The world area a partition covers is sm_sunSampleSizeNear (0.25 by default) times a constant, not times the size: a bigger map gives sharper sun shadows over the same
// distance.
// The sun in the spot lights' map: when no spot light needs that map (rva 0x1d140) or the sun hardly reaches the view (the scene's test loop, rva 0x656e) the game sets the
// flag 0x144113700 and the next set-up draws the sun's shadow into the spot map instead (512 a side, four partitions: the low branch above). One flag for every view: in the
// split screen the two players' frames took each other's decision (QA, [native] sundiag: the branch changed between the players' frames). At 1024 that mix-up hardly shows,
// because both maps are 2048 texels high and the shader's partition step (0.5 / 2048) is the same for both; with a bigger sun map the steps differ and the wrong branch's
// shadow showed as dark rectangles with straight edges on the floor and the walls (the museum, player 2's half, DX9 and DX12 alike; QA 2026-12-01). So with a bigger map
// the flag is never set (both writes of 1 write 0): the sun always uses its own map, and the spot lights keep the whole spot map. Both sizes are patched together from DllMain (before the renderer makes the map; the address table is not resolved yet, so the places are the build's own,
// checked byte for byte, as native_light_cache_early does). The native DirectX 11 / 12 renderers make the map themselves (src/dx/natbring.c shadow_map), with
// shadowq_sun_size(). 32-bit builds: not done yet (the game's own 1024).
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "log.h"
#include "settings.h"
#include "shadowq.h"

static unsigned sun_size = 0x400; // the size the running game uses (the patched one, or the game's own)

// [display] softshadows=1 (the native DirectX 11 / 12 renderers): the translated shaders compare with a shadow map four times, 0.75 texel apart (src/dx/sm3.c sh_soft), for
// smoother shadow edges. Read here, at DllMain, before any shader is translated (next start).
extern int sm3_soft_shadows;
static void soft_switch(const char *path)
{
	sm3_soft_shadows = GetPrivateProfileIntA("display", "softshadows", 0, path) != 0;
	if (sm3_soft_shadows)
		log_printf("shadowq: soft shadows on the native renderers ([display] softshadows=1)");
}

unsigned shadowq_sun_size(void)
{
	return sun_size;
}

#ifdef _WIN64
static int patch_u32(uint8_t *at, uint32_t v)
{
	DWORD old;
	if (!VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old))
		return 0;
	memcpy(at, &v, 4);
	VirtualProtect(at, 4, old, &old);
	FlushInstructionCache(GetCurrentProcess(), at, 4);
	return 1;
}

static int readable(const uint8_t *p, size_t n)
{
	MEMORY_BASIC_INFORMATION mbi;
	return VirtualQuery(p, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
	       p + n <= (const uint8_t *)mbi.BaseAddress + mbi.RegionSize;
}

void shadowq_early(void)
{
	char path[MAX_PATH];
	lstrcpynA(path, settings_ini_path(), sizeof(path));
	soft_switch(path);
	const int level = (int)GetPrivateProfileIntA("display", "shadowmap", 0, path);
	if (level <= 0)
		return;
	const uint32_t size = level >= 2 ? 0x1000 : 0x800;
	uint8_t *img = (uint8_t *)GetModuleHandleW(NULL);
	uint8_t *create = img + 0x396e8, *frame = img + 0x5198; // raw-ok: DllMain, before the address table; the bytes are checked
	static const uint8_t want_create[5] = {0xba, 0x00, 0x04, 0x00, 0x00}, want_frame[6] = {0x41, 0xbd, 0x00, 0x04, 0x00, 0x00};
	if (!readable(create, 5) || !readable(frame, 6) || memcmp(create, want_create, 5) || memcmp(frame, want_frame, 6)) {
		log_printf("shadowq: the sun shadow map's size is not at a known place in this build: the game's 1024");
		return;
	}
	// the "sun in the spot map" flag's two writes of 1: mov dword [rip+rel], 1 (c7 05 rel32 01 00 00 00) at rva 0x656e and 0x1d140, both to 0x144113700
	uint8_t *flag_a = img + 0x656e, *flag_b = img + 0x1d140; // raw-ok: DllMain, checked byte for byte
	static const uint8_t want_a[10] = {0xc7, 0x05, 0x88, 0xd1, 0x10, 0x04, 0x01, 0x00, 0x00, 0x00}, want_b[10] = {0xc7, 0x05, 0xb6, 0x65, 0x0f, 0x04, 0x01, 0x00, 0x00, 0x00};
	if (!readable(flag_a, 10) || !readable(flag_b, 10) || memcmp(flag_a, want_a, 10) || memcmp(flag_b, want_b, 10)) {
		log_printf("shadowq: the sun-in-the-spot-map flag is not at a known place in this build: the game's 1024");
		return;
	}
	if (!patch_u32(create + 1, size) || !patch_u32(frame + 2, size) || !patch_u32(flag_a + 6, 0) || !patch_u32(flag_b + 6, 0)) {
		log_printf("shadowq: the code could not be written: the game's 1024");
		return;
	}
	sun_size = size;
	log_printf("shadowq: the sun's shadow map is %ux%u ([display] shadowmap=%d; the game's 1024x2048), and the sun always uses it (never the spot lights' map)", size, size * 2, level);
}
#else
void shadowq_early(void)
{
	char path[MAX_PATH];
	lstrcpynA(path, settings_ini_path(), sizeof(path));
	soft_switch(path);
	if (GetPrivateProfileIntA("display", "shadowmap", 0, path) > 0)
		log_printf("shadowq: [display] shadowmap is for the 64-bit build only so far: the game's 1024");
}
#endif
