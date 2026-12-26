#pragma once
#include <stdint.h>

// <game dir>\mw2coop\settings.ini; call from DllMain, before the game starts.
void settings_load(void);
// The game's network port (default 28960).
uint16_t settings_port(void);
// settings.ini [network] steam_relay (default 0).
int settings_steam_relay(void);
int settings_steam_fallback(void);
// settings.ini [network] version_check (default 1): the host lets a PC join only when it runs the same mod (access.c, modver.c); 0 lets every version in.
int settings_version_check(void);
// settings.ini [network] smooth (default 1): on a bad link the partner's picture catches up smoothly (lockstep.c); 0: the game's own fast forward.
int settings_smooth(void);
// settings.ini [display] fonts (default 1): the Russian game gets the mod's fonts (fonts.c); 0 keeps the game's own.
int settings_fonts(void);
// settings.ini [display] fontmip (default 1): the mod's font atlas is filtered between its mip levels (trilinear), so small text is smooth; 0 keeps the game's plain bilinear.
int settings_fontmip(void);
// settings.ini [display] darktitle (default 1): the game window gets the dark title bar and square corners of Windows 10/11 (window.c); 0 leaves it as the game makes it.
int settings_darktitle(void);
// settings.ini [display] window_fit (default 1): a game window (windowed mode) that would not fit on the screen with its frame gets the largest of the
// game's resolutions that does (window.c, 64-bit); 0 leaves the size the game picks (r_mode, by default the screen's own).
int settings_window_fit(void);
// settings.ini [display] marker_distance (default 1): the partner's marker and the marker wheel's markers show the distance in metres over the icon
// (markers.c); 0: the icons alone, as the game draws them.
int settings_marker_distance(void);
// settings.ini [display] safearea_auto (default 1): on a screen wider than 16:9 the dvar safeArea_horizontal is lowered by 16:9 / the screen's ratio, so the menus keep the 16:9 margins (window.c); 0 leaves it as it is.
int settings_safearea(void);
// settings.ini [display] wide_aspect (default 1): on a screen wider than 16:9 the game counts with the screen's own ratio instead of 16:9, so in full screen the HUD, the menus and the texts are not stretched sideways (widescreen.c); 0: the game's choice.
int settings_wide_aspect(void);
// settings.ini [display] hwgamma (default 1): the game sets the display's hardware gamma ramp from r_gamma (default 0.8, a darker picture than the windowed and borderless modes, which have no ramp) in exclusive full screen; 0 sets r_ignorehwgamma so that full screen looks like them (guards.c).
int settings_hwgamma(void);
// settings.ini [native] unlinkguard (default 1): the iw4x-sp client only, see guards.c.
int settings_unlinkguard(void);
// settings.ini [native] hotguards (default 1): 0 leaves the game's per-entity weapon definition and entity table lookups unguarded (QA: tells their cost from the game's own).
int settings_hotguards(void);
// settings.ini [display] hudtextscale (default 50, percent, 20-200): the size of the objective pointer labels ("Follow", "Protect", the distance such as "2.0m") relative to the game's own (guards.c).
int settings_hudtextscale(void);
// settings.ini [display] hud_with_subtitles (default 1): the weapon and ammunition, the stance, the action slots and the "climb over" hint stay on the screen while a
// subtitle shows (menus.c hud_subs_f); 0: the game hides them for every subtitle, as its console versions do.
int settings_hud_with_subtitles(void);
void settings_set_hudtextscale(int percent);
// settings.ini [display] nametagscale (default 70, percent, 20-200): the same for the names over other players.
int settings_nametagscale(void);
void settings_set_nametagscale(int percent);
// The full path of settings.ini (after settings_load); the options page (enhopts.c) writes the player's choices there.
const char *settings_ini_path(void);
// The file the game keeps the player's own settings and keys in, next to the running exe: players\config.cfg, for the iw4x-sp client players\iw4x_sp_config.cfg (its
// own; a config.cfg there is the original game's). 0 when the path does not fit (then "").
int settings_game_config(char *path, int size);
// settings.ini [display] d3d9ex (default 0 until tested, then 1): the game's Direct3D 9 is the extended one (Direct3DCreate9Ex, src/d3dcap.c): a window that loses the focus (Alt+Tab) does not lose the device,
// so the render thread does not stop and a co-op partner is not left waiting. Not in the iw4x-sp profile (it has its own r_useD3D9Ex).
int settings_d3d9ex(void);
// settings.ini [display] directx11 (default 0, experimental): the game's own Direct3D 9 back end is replaced by the mod's native Direct3D 11 one (src/dx/natboot.c); no Direct3D 9 device
// exists then, so what needs one (the mod's console overlay, screenshots, FSR 3 / DLSS) is off. MW2COOP_NATIVE11=1 does the same for a test.
int settings_directx11(void);
// settings.ini [display] directx12 (default 0, experimental): the same with the mod's native Direct3D 12 renderer (src/dx/nat12.c; MW2COOP_NATIVE12=1 for a test)
int settings_directx12(void);
// [display] dx12thread (default 1): the native Direct3D 12 renderer replays its command list's calls on a thread of their own (src/dx/nat12q.c); QA: MW2COOP_DX12THREAD=0/1
int settings_dx12thread(void);
// settings.ini [display] lowlatency (default 0): the native renderers queue one frame for the display instead of two (lower input latency, a little less smooth when the GPU is the limit)
int settings_lowlatency(void);
// settings.ini [display] aniso (default 0 = the game's own setting): 2, 4, 8 or 16 forces anisotropic filtering on the textures the game filters with mipmaps (native DirectX 11 / 12)
int settings_aniso(void);
// settings.ini [display] atoc (default 1): the native renderers draw alpha tested things (foliage, fences) into a multisampled target with alpha to coverage; msaa (default 0 = the game's own
// anti-aliasing setting): 1 = off, 2 / 4 / 8 = that many samples on the native renderers (lowered to what the adapter supports)
int settings_atoc(void);
int settings_msaa(void);
// settings.ini [display] hdr (default 0), hdr_white (paper white in nits, default 200), hdr_peak (the highlights' peak in nits, default 600): the native renderers present to an HDR (scRGB) swap chain
// when Windows has HDR on for the monitor the window is on. Returns hdr; white / peak may be NULL.
int settings_hdr(int *white, int *peak);
// settings.ini [network] guard (default 1): packets no co-op session sends (joinParty, rcon, a co-op command from a stranger, a map name with a command separator) are dropped before the game sees them (netguard.c); 0: the game sees everything.
int settings_netguard(void);
// settings.ini [display] d3d9on12 (default 0, experimental): the game's Direct3D 9 runs on Windows' Direct3D 12 (d3d9.dll Direct3DCreate9On12), the way to DX12 and, through D3D11On12, DX11 (d3dcap.c).
int settings_d3d9on12(void);
// settings.ini [display] fsr3 (default 0, experimental): FSR 3 on the game's frame (fsr3.c; switches d3d9on12 on); fsr3_dir: the folder with AMD's amd_fidelityfx_loader_dx12.dll.
// 64-bit build only: always 0 in the 32-bit and iw4x builds (AMD's DLLs are 64-bit only).
int settings_fsr3(void);
const char *settings_fsr3_dir(void);
// settings.ini [display] dlss (default 0, experimental): NVIDIA's DLSS Super Resolution instead of FSR 3 on the same frame path (it also makes settings_fsr3() 1); dlss_dir: the folder with
// mw2coop_dlss.dll (src/dlss, the bridge to NVIDIA's SDK) and nvngx_dlss.dll. 64-bit build only.
int settings_dlss(void);
const char *settings_dlss_dir(void);
// dlss_preset (empty by default: NVIDIA's own choice, the transformer model K for the quality mode): the DLSS model, a letter J, K, L or M.
const char *settings_dlss_preset(void);
// a dlss_preset text (the setting, or QA's DLSS_PRESET) as NVIDIA's preset number for the bridge: J = 10 .. M = 13; empty = K; "auto" (or anything else) = 0, NVIDIA's own choice
unsigned settings_dlss_preset_number(const char *want);
// fsr3_sharpness (0-100, default 60): the sharpening FSR 3 applies to its output, and the mod's RCAS pass to DLSS's (0 = off).
int settings_fsr3_sharpness(void);
void settings_set_fsr3_sharpness(int percent);
int settings_cinematic(void);		 // [display] cinematic: the cinematic look, 0-100 (0 = off); src/cinema.c
void settings_set_cinematic(int percent); // the Enhanced page's live change
int settings_ssao(void);		    // [display] ssao: the native DirectX 11 / 12 renderers' SSAO, 0-100 (0 = off)
void settings_set_ssao(int percent);
int settings_ssao_debug(void); // QA: [display] ssao_debug (1 the occlusion term, 2 the depth, 3 red)
// fsr3_refine (default 1): how FSR 3 gets motion for what moves on its own (soldiers, the weapon): 0 = the camera's motion only, 1 = strict image-based correction (near, clearly
// matching blocks only), 2 = the classic correction (every block; guesses motion from the jitter's aliasing on distant fine detail).
int settings_fsr3_refine(void);
// fsr3_reactive (default 1): FSR 3 on the native DirectX 12 renderer gets a reactive mask for the game's late 3D effects (dust, smoke, sparks): less smearing behind them
int settings_fsr3_reactive(void);
// fsr3_lodbias (empty by default: AMD's log2(render / output) - 1): the texture LOD bias of the world pass with FSR 3; 1 and the value when set.
int settings_fsr3_lodbias(float *bias);
// settings.ini [display] upscale_width / upscale_height: the output size of FSR 3 and DLSS (the game renders at the size of its own video settings and is upscaled to this, upscale.c);
// the desktop's size when one of them is on and the keys are not set. ([display] upscale, FSR 1, was removed on 2026-11-18: an old upscale=1 is ignored.)
int settings_upscale_width(void);
int settings_upscale_height(void);
// settings.ini [display] upscale_quality: the size FSR 3 / DLSS render at, as their quality modes: 0 "game" (the default: the game's own resolution), 1 "native" (Native AA /
// DLAA: the output size, DirectX 12 only), 2 "quality" (output / 1.5), 3 "balanced" (/ 1.7), 4 "performance" (/ 2), 5 "ultra" (ultra performance, / 3); the ratio (0 for 0)
int settings_upscale_quality(void);
float settings_upscale_ratio(void);
const char *settings_upscale_quality_name(int q);
// settings.ini [display] d3d9on12_adapter (default -1: the adapter with the primary display attached): the graphics adapter index the Direct3D 12 device is made on.
int settings_d3d9on12_adapter(void);
// settings.ini [display] borderless (default 1): the game's exclusive full screen is made a window of the whole screen without a border (d3dcap.c).
int settings_borderless(void);
// settings.ini [native] keepads (default 1): the aim bit stays in the player's command while the Cliffhanger climb reads it (climbads.c).
int settings_keepads(void);
// settings.ini [gameplay] fall_damage (0 or 1, -1: the game's own), jump_height (1-1000, 0: the game's own), gravity (1-5000, 0: the game's own): set at start as the session dvars
// mw2coop_fall_damage, mw2coop_jump_height, mw2coop_gravity (maps\_mw2coop_options).
int settings_gameplay_fall_damage(void);
int settings_gameplay_jump_height(void);
int settings_gameplay_gravity(void);
// settings.ini [discord] client_id: the id of a Discord application (digits); empty (the default): no Discord presence (discord.c).
const char *settings_discord_id(void);
// The picture of the Discord card: the address of a file of the mod's repository (fixed, not a setting).
const char *settings_discord_image(void);
// mw2coop\player.ini [player] id: 32 lowercase hex digits, made up once (main thread only).
const char *settings_player_id(void);
// [player] name in player.ini: the co-op lobby's nickname (nick.c); "" when none is set
void settings_player_name(char *out, int size);
void settings_set_player_name(const char *name);
