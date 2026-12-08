// The mod's own options page in the game's menu: Settings > Enhanced (owner, 2026-11-11: "enhance game settings page, add more parameters"). Until now the mod's settings lived in
// settings.ini only; the ones a player changes most often get rows on a page of the game's own look, made from its Look page (pc_options_look) the way the gamepad pages are
// (padopts.c): its slider and its yes / no rows, and a choice row taken from the advanced video page, bound to dvars, so the game draws and changes them like its own options
// (mouse, keyboard or pad).
//
// Three kinds of rows:
//   - a dvar of the game itself (com_maxfps): the row only shows it;
//   - a game dvar with a slider (cg_fov): the slider edits it directly, and the game saves it in players\config.cfg;
//   - a dvar that mirrors settings.ini: read from the file when the page is made, written back when the player changes it. Some take effect at once (the upscaler's sharpening,
//     the HUD text sizes: settings.c has setters for them); the rest are read while the graphics device is created, so a change of one of them opens a pop-up that offers
//     to restart the game (owner, 2026-11-11: no "(restart)" in the rows' names, a pop-up instead).
// The upscalers are one row with a choice (owner: "make switchable, Upscaler FSR1 FSR3 DLSS"): Off, FSR 3, DLSS; it writes the two keys fsr3 / dlss. FSR 1 (its key was
// "upscale") was removed on 2026-11-18 (owner: "remove FSR1 altogether"): a file that still switches it on shows Off. 64-bit build only: the 32-bit builds have no upscaler, so no row.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "enhopts.h"
#include "addr.h"
#include "game.h"
#include "log.h"
#include "menus_ui.h"
#include "settings.h"
#include "console.h"
#include "native.h"
#include "hook.h"
#include "update.h"

#ifdef _WIN64
#define REF_DVAR_REGISTER_BOOL 0x26c930  // dvar_t *(const char *name, bool value, unsigned flags, const char *description)
#define REF_DVAR_REGISTER_FLOAT 0x26cb90 // dvar_t *(const char *name, float value, float min, float max, unsigned flags, const char *description)
// multiDef_s (the data of a choice row, item type 12): const char *dvarList[32]; const char *dvarStr[32]; float dvarValue[32]; int count; int strDef;
#define MULTI_VALUE 0x200
#define MULTI_COUNT 0x280
#define MULTI_SIZE 0x288
#else
#define REF_DVAR_REGISTER_BOOL 0x866b0
#define REF_DVAR_REGISTER_FLOAT 0x9f700
#define MULTI_VALUE 0x100
#define MULTI_COUNT 0x180
#define MULTI_SIZE 0x188
#endif
#define RVA_DVAR_REGISTER_BOOL XR(REF_DVAR_REGISTER_BOOL)
#define RVA_DVAR_REGISTER_FLOAT XR(REF_DVAR_REGISTER_FLOAT)
#define UPSCALERS 3 // Off, FSR 3, DLSS (the row is in the 64-bit build only)
#ifdef _WIN64
#define ITEM_FONT 0xd0 // int fontEnum, then textAlignMode (int), textalignx and textaligny (float), as in menus.c
#else
#define ITEM_FONT 0xc4
#endif
#define ITEM_TEXT_ALIGN (ITEM_FONT + 4)
#define ITEM_TEXT_ALIGN_X (ITEM_FONT + 8)
#define ALIGN_MIDDLE_LEFT 4
#define ROW_H 20.0f	// the rows of the page are this far apart, as on the game's pages (until 2026-12-02 the distance shrank so that all rows fit: 11 units at 28 lines)
#define PAGE_H 345.0f // the height of the window that shows the rows above Back; the page scrolls when its rows, group names and gaps are taller (see scroll_apply)
#define GROUP_GAP 6.0f // extra space before a group's name
#define SLIDER_BAR_W 96.0f // the drawn bar of the game's slider is about this wide (units; its rectangle is wider, 344 here), measured on 1920 x 1080
#define DVAR_ARCHIVE 1
#define ITEM_TYPE_SLIDER 10
#define ITEM_TYPE_YESNO 11
#define ITEM_TYPE_MULTI 12
#define ITEM_STYLE (ITEM_DYNAMIC_FLAGS - 0x18)      // windowDef_t: style, border, ownerDraw, ownerDrawFlags, borderSize, staticFlags (ints), then dynamicFlags
#define WINDOW_STYLE_FILLED 1
#define ITEM_RECT_CLIENT_ALIGN_H (ITEM_RECT_CLIENT_Y + 0x0c) // (rectClient's own alignment bytes: the UI's layout pass reads both sets, as in menus.c)
#define ITEM_RECT_CLIENT_ALIGN_V (ITEM_RECT_CLIENT_Y + 0x0d)

enum { K_SLIDER, K_YESNO, K_UPSCALER, K_DIRECTX, K_UPQUALITY }; // K_UPSCALER, K_DIRECTX and K_UPQUALITY: choice rows
enum { LIVE_NONE, LIVE_SHARP, LIVE_HUDTEXT, LIVE_NAMETAG, LIVE_FALL, LIVE_CINEMA, LIVE_SSAO, LIVE_INTRO }; // LIVE_INTRO: the row mirrors the game's dvar intro (follow_intro)
// What a row applies to; the page lists the rows by these groups (in this order), each under its name, not by how a change takes effect.
enum { GROUP_PICTURE, GROUP_WINDOW, GROUP_UPSCALING, GROUP_HUD, GROUP_CONTROLS, GROUP_COOP, GROUP_MOD, GROUPS };
static const char *const group_names[GROUPS] = {"@MW2COOP_ENH_G_PICTURE", "@MW2COOP_ENH_G_WINDOW", "@MW2COOP_ENH_G_UPSCALING", "@MW2COOP_ENH_G_HUD", "@MW2COOP_ENH_G_CONTROLS", "@MW2COOP_ENH_G_COOP", "@MW2COOP_ENH_G_MOD"};
enum { OPT_FOV, OPT_MAXFPS }; // positions in opts[] (the order in the page is the group's, then this one); the others are found by their dvar (opt_index)

typedef struct {
	const char *dvar;	   // the dvar the row is bound to
	const char *label;	   // the row's text (a REFERENCE in mw2coop.str)
	int kind;
	float lo, hi, def;
	const char *section, *key; // settings.ini: where the value is kept; NULL: the game's config keeps the dvar (K_UPSCALER: two keys, see upscaler_write)
	int own;		   // 1: registered here; 0: the game's own dvar
	int live;		   // what a change does at once
	int restart;		   // it takes effect when the game starts next: a change opens the pop-up
	const char *description;
	int group;		   // GROUP_*: what the row applies to
} opt_t;

static const opt_t opts[] = {
    {"cg_fov", "@MW2COOP_ENH_FOV", K_SLIDER, 65, 120, 65, NULL, NULL, 0, LIVE_NONE, 0, "Enhanced: the game's field of view in degrees (the cg_fov dvar)", GROUP_PICTURE},
    {"com_maxfps", "@MW2COOP_ENH_MAXFPS", K_SLIDER, 0, 300, 0, NULL, NULL, 0, LIVE_NONE, 0, NULL, GROUP_PICTURE},
#ifdef _WIN64
    {"mw2coop_opt_ssao", "@MW2COOP_ENH_SSAO", K_SLIDER, 0, 100, 0, "display", "ssao", 1, LIVE_SSAO, 0, "Enhanced: screen-space ambient occlusion of the native DirectX 11 / 12 renderers: corners, the ground under objects and the feet get darker, 0 = off, 1-100 = how strong", GROUP_PICTURE},
    {"mw2coop_opt_softshadows", "@MW2COOP_ENH_SOFTSHADOWS", K_YESNO, 0, 1, 0, "display", "softshadows", 1, LIVE_NONE, 1, "Enhanced: soft shadow edges on the native DirectX 11 / 12 renderers (four shadow map comparisons instead of one) (next start)", GROUP_PICTURE},
    {"mw2coop_opt_shadowmap", "@MW2COOP_ENH_SHADOWMAP", K_SLIDER, 0, 2, 0, "display", "shadowmap", 1, LIVE_NONE, 1, "Enhanced: the sun's shadow map, 0 = the game's 1024, 1 = 2048, 2 = 4096 texels a side: sharper sun shadows over the same distance (next start)", GROUP_PICTURE},
#endif
    {"mw2coop_opt_cinema", "@MW2COOP_ENH_CINEMA", K_SLIDER, 0, 100, 0, "display", "cinematic", 1, LIVE_CINEMA, 0, "Enhanced: a cinematic colour grade of the world picture, 0 = off, 1-100 = how strong (DirectX 9: the game's own film, nudged; DirectX 11 / 12: the mod's own grade with a vignette)", GROUP_PICTURE},
#ifdef _WIN64
    {"mw2coop_opt_upscaler", "@MW2COOP_ENH_UPSCALER", K_UPSCALER, 0, UPSCALERS - 1, 0, "display", NULL, 1, LIVE_NONE, 1, "Enhanced: the upscaler, 0 off, 1 FSR 3, 2 DLSS (next start)", GROUP_UPSCALING},
    {"mw2coop_opt_upquality", "@MW2COOP_ENH_UPQUALITY", K_UPQUALITY, 0, 5, 0, "display", NULL, 1, LIVE_NONE, 1, "Enhanced: the size FSR 3 / DLSS render at: 0 = the game's own resolution, 1 = Native AA / DLAA, 2 = Quality (output / 1.5), 3 = Balanced (/ 1.7), 4 = Performance (/ 2), 5 = Ultra Performance (/ 3) (next start)", GROUP_UPSCALING},
    {"mw2coop_opt_sharp", "@MW2COOP_ENH_SHARP", K_SLIDER, 0, 100, 60, "display", "fsr3_sharpness", 1, LIVE_SHARP, 0, "Enhanced: sharpening of FSR 3 and DLSS, 0-100", GROUP_UPSCALING},
#endif
    {"mw2coop_opt_hudtext", "@MW2COOP_ENH_HUDTEXT", K_SLIDER, 20, 200, 50, "display", "hudtextscale", 1, LIVE_HUDTEXT, 0, "Enhanced: size of the objective labels, percent", GROUP_HUD},
    {"mw2coop_opt_nametag", "@MW2COOP_ENH_NAMETAG", K_SLIDER, 20, 200, 70, "display", "nametagscale", 1, LIVE_NAMETAG, 0, "Enhanced: size of the names over players, percent", GROUP_HUD},
    {"mw2coop_opt_subhud", "@MW2COOP_ENH_SUBHUD", K_YESNO, 0, 1, 1, "display", "hud_with_subtitles", 1, LIVE_NONE, 1, "Enhanced: the weapon, stance and action slot HUD stays while a subtitle shows (next start)", GROUP_HUD},
#ifdef _WIN64
    {"mw2coop_opt_rawmouse", "@MW2COOP_ENH_RAWMOUSE", K_YESNO, 0, 1, 1, "input", "rawmouse", 1, LIVE_NONE, 1, "Enhanced: raw mouse input for the view (next start)", GROUP_CONTROLS},
#endif
    {"mw2coop_opt_falldmg", "@MW2COOP_ENH_FALLDMG", K_YESNO, 0, 1, 0, "gameplay", "fall_damage", 1, LIVE_FALL, 0, "Enhanced: fall damage in a co-op session", GROUP_COOP},
    {"mw2coop_opt_boxview", "@MW2COOP_ENH_BOXVIEW", K_YESNO, 0, 1, 0, "native", "viewlayout", 1, LIVE_NONE, 0, "Enhanced: split screen views as the console draws them: two staggered boxes, top left and bottom right (from the next split screen start)", GROUP_COOP},
#ifdef _WIN64
    {"mw2coop_opt_directx", "@MW2COOP_ENH_DIRECTX", K_DIRECTX, 0, 3, 0, "display", NULL, 1, LIVE_NONE, 1, "Enhanced: DirectX version, 0 = 9 (the game's own), 1 = 9Ex ([display] d3d9ex), 2 = 11 and 3 = 12 (the mod's own Direct3D 11 / 12 renderers, experimental: [display] directx11 / directx12; MSAA, anisotropy, HDR, low frame delay and FSR 3 / DLSS need 11 or 12) (next start)", GROUP_WINDOW},
#endif
#ifdef _WIN64
    {"mw2coop_opt_msaa", "@MW2COOP_ENH_MSAA", K_SLIDER, 1, 8, 1, "display", "msaa", 1, LIVE_NONE, 1, "Enhanced: native DirectX 11 / 12 anti-aliasing samples: 1 = the game's own setting (settings.ini msaa=0), 2 / 4 / 8 = that many; not used while FSR 3 or DLSS is on (next start)", GROUP_WINDOW},
    {"mw2coop_opt_aniso", "@MW2COOP_ENH_ANISO", K_SLIDER, 0, 16, 0, "display", "aniso", 1, LIVE_NONE, 1, "Enhanced: native DirectX 11 / 12 anisotropic filtering, 0 = the game's own setting, 2-16 = that level (next start)", GROUP_WINDOW},
    {"mw2coop_opt_hdr", "@MW2COOP_ENH_HDR", K_YESNO, 0, 1, 0, "display", "hdr", 1, LIVE_NONE, 1, "Enhanced: HDR output (native DirectX 11 / 12, a monitor with HDR on in Windows) (next start)", GROUP_WINDOW},
    {"mw2coop_opt_lowlat", "@MW2COOP_ENH_LOWLAT", K_YESNO, 0, 1, 0, "display", "lowlatency", 1, LIVE_NONE, 1, "Enhanced: low frame delay (native DirectX 11 / 12): one frame waits in the queue instead of two, so the picture reaches the screen sooner (next start)", GROUP_WINDOW},
#endif
    {"mw2coop_opt_borderless", "@MW2COOP_ENH_BORDERLESS", K_YESNO, 0, 1, 1, "display", "borderless", 1, LIVE_NONE, 1, "Enhanced: full screen as a borderless window (next start)", GROUP_WINDOW},
    {"mw2coop_opt_darktitle", "@MW2COOP_ENH_DARKTITLE", K_YESNO, 0, 1, 1, "display", "darktitle", 1, LIVE_NONE, 1, "Enhanced: dark title bar (next start)", GROUP_WINDOW},
    // the game's intro at start, the other way round: Yes = the game's dvar intro is 0 (owner, 2026-12-08: "skip the intro automatically, on by default"; see intro_first_start)
    {"mw2coop_opt_skipintro", "@MW2COOP_ENH_SKIPINTRO", K_YESNO, 0, 1, 1, NULL, NULL, 1, LIVE_INTRO, 0, "Enhanced: skip the intro at start, the Infinity Ward logo and the legal screen (the game's dvar intro the other way round: 1 = intro 0)", GROUP_MOD},
    {"mw2coop_opt_update", "@MW2COOP_ENH_UPDATE", K_YESNO, 0, 1, 1, "update", "check", 1, LIVE_NONE, 0, "Enhanced: ask GitHub for a newer release of the mod at start and offer it at the main menu", GROUP_MOD},
};
#define OPTS ((int)(sizeof(opts) / sizeof(opts[0])))

static dvar_t *dvars[sizeof(opts) / sizeof(opts[0])];
static float last[sizeof(opts) / sizeof(opts[0])]; // the value written to settings.ini (or applied) last
static int registered;
static int restart_wanted; // a row that waits for the next start was changed since the page's pop-up was last shown
static float started[sizeof(opts) / sizeof(opts[0])]; // each row's value when the game started: what the running game uses
// Menu item pointers are used by dim_rows() and belong to the current UI zone.
static uint8_t *grey_items[OPTS][3];
static float grey_alpha[OPTS][3];
static int grey_saved[OPTS][3];

static float value_of(int o)
{
	dvar_t *d = dvars[o];
	if (!d)
		return opts[o].def;
	if (d->type == DVAR_TYPE_BOOL)
		return (float)d->current.enabled;
	if (d->type == DVAR_TYPE_INT)
		return (float)d->current.integer;
	return d->current.value;
}

// the upscaler in settings.ini: two switches (dlss wins over fsr3, as settings.c reads them). FSR 1's key (removed on 2026-11-18) is not read: a file with only that one on shows Off.
static int upscaler_read(const char *path)
{
	int v = 0;
	if (GetPrivateProfileIntA("display", "fsr3", 0, path))
		v = 1;
	if (GetPrivateProfileIntA("display", "dlss", 0, path))
		v = 2;
	return v;
}

static void upscaler_write(const char *path, int v)
{
	int ok = WritePrivateProfileStringA("display", "fsr3", v == 1 ? "1" : "0", path);
	ok &= WritePrivateProfileStringA("display", "dlss", v == 2 ? "1" : "0", path);
	if (ok)
		log_printf("enhopts: settings.ini [display] fsr3=%d dlss=%d (the upscaler: %s)", v == 1, v == 2, v == 1 ? "FSR 3" : v == 2 ? "DLSS" : "off");
	else
		log_printf("enhopts: settings.ini could not be written (the upscaler, error %lu)", GetLastError());
}

static int opt_index(const char *dvar)
{
	for (int o = 0; o < OPTS; o++)
		if (!strcmp(opts[o].dvar, dvar))
			return o;
	return -1;
}

static void register_dvars(void)
{
	if (registered)
		return;
	if (!game_find_dvar("com_maxfps")) // the game's dvar table is not there yet
		return;
	// on a build whose addresses moved, a register function that was not found is a `ret` block handing back no dvar: the options stay at their defaults, as
	// padopts.c does (audit 2026-11-18, menus F6)
	if (!addr_resolved(REF_DVAR_REGISTER_BOOL) || !addr_resolved(REF_DVAR_REGISTER_FLOAT)) {
		registered = 1;
		log_printf("enhopts: the dvar register functions were not found in this build: the Enhanced options stay at their defaults");
		return;
	}
	uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
	dvar_t *(*reg_bool)(const char *, int, unsigned, const char *) = (void *)(base + RVA_DVAR_REGISTER_BOOL);
	dvar_t *(*reg_float)(const char *, float, float, float, unsigned, const char *) = (void *)(base + RVA_DVAR_REGISTER_FLOAT);
	// The field-of-view row is the game's cg_fov, and the game registers that with its cgame, when a level loads: in the main menu, where the page is reached, it
	// did not exist, so the page waited for it and was never made (no Enhanced button in Settings since 2026-11-25; owner, 2026-11-26). Registered here as the
	// game does it (rva 0xa7180: 65, 1..160, CHEAT | SAVED, its description), plus ARCHIVE so that the slider's angle is kept in players\config.cfg; the game's
	// own registration later finds it and keeps its value and flags. A value from config.cfg (an external string dvar until then) is taken over.
	dvar_t *fov = game_find_dvar("cg_fov");
	if (!fov || fov->type != DVAR_TYPE_FLOAT) {
		fov = reg_float("cg_fov", 65.0f, 1.0f, 160.0f, 0x44u | DVAR_ARCHIVE, "The field of view angle in degrees");
		log_printf("enhopts: cg_fov registered for the page (%s, %.0f degrees)", fov && fov->type == DVAR_TYPE_FLOAT ? "float" : "FAILED", fov && fov->type == DVAR_TYPE_FLOAT ? fov->current.value : 0.0f);
	}
	if (!fov || fov->type != DVAR_TYPE_FLOAT)
		return;
	registered = 1;
	const char *path = settings_ini_path();
	for (int o = 0; o < OPTS; o++) {
		const opt_t *t = &opts[o];
		if (!t->own) {
			// Engine-owned dvars are bound directly by the page; console.c prepares com_maxfps
			// flags before the page reads or changes it.
			dvars[o] = game_find_dvar(t->dvar);
			last[o] = value_of(o);
			continue;
		}
		float v = t->def;
		if (t->kind == K_UPSCALER)
			v = (float)upscaler_read(path);
		else if (t->kind == K_UPQUALITY)
			v = (float)settings_upscale_quality();
		else if (t->kind == K_DIRECTX)
			v = settings_directx12() ? 3.0f : settings_directx11() ? 2.0f : settings_d3d9ex() && !settings_d3d9on12() ? 1.0f : 0.0f; // (the Direct3D 9 on 12 layer, [display] d3d9on12, has no row: it shows as 9; FSR 3 and DLSS pick 12)
		else if (t->live == LIVE_INTRO) { // the game's own dvar decides (it is in players\config.cfg); follow_intro keeps the two together from here on
			dvar_t *in = game_find_dvar("intro");
			if (in && in->type == DVAR_TYPE_BOOL)
				v = in->current.enabled ? 0.0f : 1.0f;
		} else if (t->section) { // the file's value, else the default
			int iv = (int)GetPrivateProfileIntA(t->section, t->key, (int)t->def, path);
			if ((float)iv >= t->lo && (float)iv <= t->hi)
				v = (float)iv;
		}
		// a settings.ini value is saved there, not in the game's config too; the intro row's value is the game's dvar intro, which the game saves itself
		const unsigned flags = t->section || t->live == LIVE_INTRO ? 0 : DVAR_ARCHIVE;
		dvars[o] = t->kind == K_YESNO ? reg_bool(t->dvar, v != 0, flags, t->description) : reg_float(t->dvar, v, t->lo, t->hi, flags, t->description);
		last[o] = value_of(o);
		started[o] = last[o];
	}
	const int is = opt_index("mw2coop_opt_sharp");
	log_printf("enhopts: %d options registered (field of view %.0f, sharpening %.0f)", OPTS, value_of(OPT_FOV), is >= 0 ? value_of(is) : -1.0f);
}

// The Enhanced page binds its field-of-view slider to the game's cg_fov itself. cg_fovScale remains
// under the game's control (notably for split screen and scripted views); weaponfov.c reads the live
// cg_fov * cg_fovScale pair, so its weapon projection follows changes made by this slider too.

// FSR 3 and DLSS run on the Direct3D 12 layer (settings.c switches it on for them, fsr3.c does nothing without it). The two rows follow that: choosing FSR 3 or DLSS sets DirectX to 12,
// choosing DirectX 9 while one of them is on turns the upscaler off (the plain game needs no layer). The one that was changed last decides.
static void keep_upscaler_and_directx(int changed_upscaler, int changed_directx)
{
	const int iu = opt_index("mw2coop_opt_upscaler"), id = opt_index("mw2coop_opt_directx");
	if ((!changed_upscaler && !changed_directx) || iu < 0 || id < 0 || !dvars[iu] || !dvars[id])
		return;
	if (value_of(iu) < 0.5f || value_of(id) > 2.5f) // (Off needs nothing; 12 is what FSR 3 and DLSS need: with 9, 9Ex or 11 chosen the two rows disagree)
		return;
	if (changed_directx && !changed_upscaler) {
		game_cbuf_addtext("set mw2coop_opt_upscaler 0\n");
		log_printf("enhopts: DirectX 9 / 9Ex / 11 chosen while FSR 3 / DLSS is on: the upscaler is turned off (they need DirectX 12)");
	} else {
		game_cbuf_addtext("set mw2coop_opt_directx 3\n");
		log_printf("enhopts: FSR 3 / DLSS needs DirectX 12: the DirectX row is set to 12");
	}
}

// The intro row and the game's dvar intro, kept together both ways: the player switching the row sets intro (seta: the game writes it to players\config.cfg itself);
// intro changed anywhere else (the console, the config the game ran at start) moves the row. Until the game's dvar has the value the row asked for (the command waits in
// the command buffer for a frame), the dvar is not read back, or the row would jump back for that frame.
static void follow_intro(int o)
{
	static int wanted = -1; // the value of intro the row asked for, -1: none waiting
	static DWORD wanted_at;
	dvar_t *in = game_find_dvar("intro");
	if (!dvars[o] || !in || in->type != DVAR_TYPE_BOOL)
		return;
	const int skip = value_of(o) != 0.0f, intro_on = in->current.enabled != 0;
	if ((float)skip != last[o]) { // the player switched the row
		last[o] = (float)skip;
		wanted = !skip;
		wanted_at = GetTickCount();
		char cmd[32];
		snprintf(cmd, sizeof(cmd), "seta intro %d\n", wanted);
		game_cbuf_addtext(cmd);
		log_printf("enhopts: the intro row: %s (seta intro %d)", skip ? "skipped" : "played", wanted);
		return;
	}
	if (wanted >= 0) {
		if (intro_on == wanted || GetTickCount() - wanted_at > 3000)
			wanted = -1;
		return;
	}
	if (skip == intro_on) { // they disagree: intro was changed elsewhere
		dvars[o]->current.enabled = !intro_on;
		dvars[o]->modified = 1;
		last[o] = value_of(o);
		log_printf("enhopts: the intro row follows the game's dvar intro %d (%s)", intro_on, intro_on ? "played" : "skipped");
	}
}

// a changed row: its settings.ini key is written and what can follow at once is done; a row that waits for the next start asks for the pop-up
static void follow_changes(void)
{
	char text[32], cmd[64];
	const char *path = settings_ini_path();
	int changed_upscaler = 0, changed_directx = 0;
	for (int o = 0; o < OPTS; o++) {
		const opt_t *t = &opts[o];
		if (!dvars[o])
			continue;
		if (t->kind == K_SLIDER && dvars[o]->type == DVAR_TYPE_FLOAT && t->own) { // whole numbers for our own sliders; engine-owned dvars retain their own updates
			const float whole = (float)(int)(dvars[o]->current.value + 0.5f);
			if (whole != dvars[o]->current.value) {
				dvars[o]->current.value = whole;
				dvars[o]->modified = 1;
			}
		}
		if (!t->own) {
			if (o == OPT_MAXFPS) {
				dvar_t *current = game_find_dvar(t->dvar);
				if (current && current->type == DVAR_TYPE_INT) {
					dvars[o] = current;
					float v = value_of(o);
					if (v != last[o])
						last[o] = v;
				}
			}
			continue; // engine-owned rows are updated by the game; the Enhanced Max FPS page commits its value on close
		}
		if (t->live == LIVE_INTRO) {
			follow_intro(o);
			continue;
		}
		float v = value_of(o);
		if (t->kind != K_YESNO)
			v = (float)(int)(v + 0.5f); // whole numbers in the file
		if (v == last[o])
			continue;
		last[o] = v;
		changed_upscaler |= t->kind == K_UPSCALER;
		changed_directx |= t->kind == K_DIRECTX;
		if (t->kind == K_UPSCALER)
			upscaler_write(path, (int)v);
		else if (t->kind == K_UPQUALITY) {
			const char *name = settings_upscale_quality_name((int)v);
			log_printf("enhopts: settings.ini [display] upscale_quality=%s%s", name, WritePrivateProfileStringA("display", "upscale_quality", name, path) ? "" : ", NOT written");
		}
		else if (t->kind == K_DIRECTX) { // 9Ex is d3d9ex, 11 is directx11, 12 is directx12; the Direct3D 9 on 12 layer (d3d9on12) is switched off by a choice made here
			const int ok = WritePrivateProfileStringA("display", "d3d9ex", (int)v == 1 ? "1" : "0", path) & WritePrivateProfileStringA("display", "d3d9on12", "0", path) & WritePrivateProfileStringA("display", "directx11", (int)v == 2 ? "1" : "0", path) & WritePrivateProfileStringA("display", "directx12", (int)v == 3 ? "1" : "0", path);
			log_printf("enhopts: settings.ini [display] d3d9ex=%d directx11=%d directx12=%d (DirectX %s)%s", (int)v == 1, (int)v == 2, (int)v == 3, (int)v == 3 ? "12" : (int)v == 2 ? "11" : (int)v == 1 ? "9Ex" : "9", ok ? "" : ", NOT written");
		} else if (t->section) {
			snprintf(text, sizeof(text), "%d", !strcmp(t->key, "msaa") && (int)v == 1 ? 0 : (int)v); // (the MSAA row starts at 1x: the game's own setting, which the file keeps as 0)
			if (WritePrivateProfileStringA(t->section, t->key, text, path))
				log_printf("enhopts: settings.ini [%s] %s=%s", t->section, t->key, text);
			else
				log_printf("enhopts: settings.ini could not be written ([%s] %s=%s, error %lu)", t->section, t->key, text, GetLastError());
		}
		if (t->restart)
			restart_wanted = 1;
		switch (t->live) {
		case LIVE_SHARP:
			settings_set_fsr3_sharpness((int)v);
			break;
		case LIVE_SSAO:
			settings_set_ssao((int)v);
			break;
		case LIVE_CINEMA:
			settings_set_cinematic((int)v);
			break;
		case LIVE_HUDTEXT:
			settings_set_hudtextscale((int)v);
			break;
		case LIVE_NAMETAG:
			settings_set_nametagscale((int)v);
			break;
		case LIVE_FALL: // the session dvar the co-op scripts read (control.c sets it from settings.ini at the start)
			snprintf(cmd, sizeof(cmd), "set mw2coop_fall_damage %d\n", (int)v);
			game_cbuf_addtext(cmd);
			break;
		default:
			break;
		}
	}
	keep_upscaler_and_directx(changed_upscaler, changed_directx);
}

static uint8_t *item_by_text(uint8_t *menu, const char *text)
{
	int count = *(int *)(menu + MENU_ITEM_COUNT);
	uint8_t **items = *(uint8_t ***)(menu + MENU_ITEMS);
	for (int i = 0; i < count; i++) {
		const char *t = *(const char **)(items[i] + ITEM_TEXT);
		if (t && !strcmp(t, text))
			return items[i];
	}
	return NULL;
}

static uint8_t *item_by_type(uint8_t *menu, int type)
{
	int count = *(int *)(menu + MENU_ITEM_COUNT);
	uint8_t **items = *(uint8_t ***)(menu + MENU_ITEMS);
	for (int i = 0; i < count; i++)
		if (*(int *)(items[i] + ITEM_TYPE) == type)
			return items[i];
	return NULL;
}

// The stock advanced-video menu limits ui_r_aasamples to 4x. Its multiDef_s has 32 fixed slots,
// so append 8x and 16x to the existing list rather than replacing the game's menu or its handlers.
static void patch_advanced_video_aa(void)
{
	static void *warned_data;
	uint8_t *menu = ui_find_menu("pc_options_advanced_video");
	if (!menu)
		return;
	int count = *(int *)(menu + MENU_ITEM_COUNT);
	uint8_t **items = *(uint8_t ***)(menu + MENU_ITEMS);
	if (count <= 0 || count > 1024 || !items)
		return;
	for (int i = 0; i < count; i++) {
		uint8_t *item = items[i];
		const char *dvar = item ? *(const char **)(item + ITEM_DVAR) : NULL;
		if (!item || *(int *)(item + ITEM_TYPE) != ITEM_TYPE_MULTI || !dvar || strcmp(dvar, "ui_r_aasamples"))
			continue;
		uint8_t *multi = *(uint8_t **)(item + ITEM_TYPE_DATA);
		if (!multi)
			return;
		const char **names = (const char **)multi;
		float *values = (float *)(multi + MULTI_VALUE);
		int n = *(int *)(multi + MULTI_COUNT);
		if (n == 5 && names[0] && names[1] && names[2] && names[3] && names[4] &&
		    !strcmp(names[0], "@MENU_OFF") && !strcmp(names[1], "@MENU_2X") && !strcmp(names[2], "@MENU_4X") &&
		    !strcmp(names[3], "@MENU_8X") && !strcmp(names[4], "@MENU_16X") &&
		    values[0] == 1.0f && values[1] == 2.0f && values[2] == 4.0f && values[3] == 8.0f && values[4] == 16.0f) {
			return;
		}
		if (n != 3 || !names[0] || !names[1] || !names[2] ||
		    strcmp(names[0], "@MENU_OFF") || strcmp(names[1], "@MENU_2X") || strcmp(names[2], "@MENU_4X") ||
		    values[0] != 1.0f || values[1] != 2.0f || values[2] != 4.0f) {
			if (warned_data != multi) {
				log_printf("enhopts: ui_r_aasamples list has an unexpected layout; 8x / 16x were not added");
				warned_data = multi;
			}
			return;
		}
		names[3] = "@MENU_8X";
		names[4] = "@MENU_16X";
		values[3] = 8.0f;
		values[4] = 16.0f;
		*(int *)(multi + MULTI_COUNT) = 5;
		log_printf("enhopts: the original advanced-video menu now offers MSAA 8x and 16x");
		return;
	}
}

static void place(uint8_t *item, float y)
{
	*(float *)(item + ITEM_RECT_Y) = y;
	*(float *)(item + ITEM_RECT_CLIENT_Y) = y;
	memset(item + ITEM_TEXT_RECT, 0, 4 * sizeof(float)); // (the place of its text is kept from its first paint: worked out again where the item now is, as menus.c does)
}

// The upscaler's choice row: a copy of a choice row of the advanced video page (same place and size as the Look page's yes / no rows) with a list of its own
static uint8_t *choice_item(uint8_t *menu, const char *const *names, int n)
{
	uint8_t *video = ui_find_menu("pc_options_advanced_video");
	uint8_t *src = video ? item_by_type(video, ITEM_TYPE_MULTI) : NULL;
	if (!src || !*(void **)(src + ITEM_TYPE_DATA))
		return NULL;
	uint8_t *it = ui_clone_item(src, menu);
	uint8_t *multi = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, MULTI_SIZE);
	for (int i = 0; i < n; i++) {
		((const char **)multi)[i] = names[i];
		((float *)(multi + MULTI_VALUE))[i] = (float)i;
	}
	*(int *)(multi + MULTI_COUNT) = n;
	*(int *)(multi + MULTI_COUNT + 4) = 0; // strDef: the list holds numbers
	*(void **)(it + ITEM_TYPE_DATA) = multi;
	return it;
}

// A menu's event handler sets (onOpen, onCloseRequest, onClose, onESC; menus.c has the same two types): a count and a list of handlers, each one a menu script.
#ifdef _WIN64
typedef struct {
	void *data;
	char type;
	char pad[7];
} ev_handler_t;
typedef struct {
	int count;
	int pad;
	ev_handler_t **handlers;
} ev_set_t;
#else
typedef struct {
	void *data;
	char type;
	char pad[3];
} ev_handler_t;
typedef struct {
	int count;
	ev_handler_t **handlers;
} ev_set_t;
#endif

// Append a script to a menu event while preserving any handlers supplied by the game.
static void append_menu_event(uint8_t *menu, size_t event_offset, const char *script)
{
	const ev_set_t *old = *(ev_set_t **)(menu + event_offset);
	const int n = old && old->count > 0 && old->count < 64 ? old->count : 0;
	ev_set_t *set = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*set));
	ev_handler_t **list = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (n + 1) * sizeof(*list));
	if (!set || !list) {
		if (set) HeapFree(GetProcessHeap(), 0, set);
		if (list) HeapFree(GetProcessHeap(), 0, list);
		return;
	}
	for (int i = 0; i < n; i++)
		list[i] = old->handlers[i];
	ev_handler_t *h = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*h));
	if (!h) {
		HeapFree(GetProcessHeap(), 0, list);
		HeapFree(GetProcessHeap(), 0, set);
		return;
	}
	h->data = (void *)script;
	h->type = 0;
	list[n] = h;
	set->count = n + 1;
	set->handlers = list;
	*(ev_set_t **)(menu + event_offset) = set;
}

// One more script at the end of a menu's onClose; what the menu ran there before stays.
static void append_on_close(uint8_t *menu, const char *script)
{
	append_menu_event(menu, MENU_ON_CLOSE, script);
}

// Run when the Enhanced page is opened; the close handler commits the final slider value.
static void append_on_open(uint8_t *menu, const char *script)
{
	append_menu_event(menu, MENU_ON_OPEN, script);
}

// ---- The page scrolls (owner, 2026-12-02: "make the page scrollable, we have too many options"). The rows keep the game's distance (ROW_H) and a window PAGE_H high shows
// part of them, with a scroll bar on the right. The mouse wheel and Page Up / Down move it (ui_key_hook, 64-bit: the 32-bit page has fewer rows, they fit); the arrow keys and
// the pad move the focus row by row as on any page, also to a row outside the window, and the window follows that row (with its group's name for a group's first row).
// A row outside the window is parked above the screen, where the mouse cannot reach it.
#define VIEW_TOP 28.0f	     // the window's top: the first group name's top on the page
#define PARKED_Y (-1000.0f)    // where a row outside the window waits
#define SCROLL_STEP (3 * ROW_H) // one notch of the wheel
#define BAR_DX 165.0f	     // the scroll bar's x from the sliders' x (right of the longest value, "Ultra performance" in Russian)
#define BAR_W 3.0f
#define SCROLL_MAX (3 * OPTS + GROUPS)
static struct {
	uint8_t *menu; // the page its items belong to (a level's zone makes the page again)
	int n;
	uint8_t *item[SCROLL_MAX];
	float y[SCROLL_MAX], top[SCROLL_MAX], reveal[SCROLL_MAX]; // on the page unscrolled: the item's y, its row's top, the top that must show when it has the focus
	float content, at, shown;				       // the rows' height from VIEW_TOP; how far the page is scrolled; what the items show now (-1: not placed yet)
	uint8_t *thumb;						       // the scroll bar's thumb (with its track only when the rows do not fit)
} S;

static void scroll_add(uint8_t *item, float y, float top, float reveal)
{
	if (S.n >= SCROLL_MAX)
		return;
	S.item[S.n] = item;
	S.y[S.n] = y;
	S.top[S.n] = top;
	S.reveal[S.n] = reveal;
	S.n++;
}

// the rows in the window at their place, the others parked; the thumb. Main thread (the menu tick, the menu's key handler).
static void scroll_apply(void)
{
	if (!S.menu || S.shown == S.at)
		return;
	for (int i = 0; i < S.n; i++) {
		const float t = S.top[i] - S.at;
		const int in = t >= VIEW_TOP - 0.5f && t + ROW_H <= VIEW_TOP + PAGE_H + 0.5f;
		place(S.item[i], in ? S.y[i] - S.at : PARKED_Y);
	}
	if (S.thumb && S.content > 0.0f) {
		const float h = PAGE_H * PAGE_H / S.content;
		place(S.thumb, VIEW_TOP + S.at * PAGE_H / S.content);
		*(float *)(S.thumb + ITEM_RECT + 12) = h; // (rect: x, y, w, h; rectClient the same)
		*(float *)(S.thumb + ITEM_RECT_CLIENT_Y + 8) = h;
	}
	S.shown = S.at;
}

static void scroll_to(float at)
{
	const float most = S.content > PAGE_H ? S.content - PAGE_H : 0.0f;
	S.at = at < 0.0f ? 0.0f : at > most ? most : at;
	scroll_apply();
}

// the page's row that has the focus is brought into the window (after a key moved the focus)
static void scroll_follow(void)
{
	for (int i = 0; i < S.n; i++)
		if (*(uint32_t *)(S.item[i] + ITEM_DYNAMIC_FLAGS) & WINDOW_HASFOCUS) {
			if (S.reveal[i] - S.at < VIEW_TOP - 0.5f)
				scroll_to(S.reveal[i] - VIEW_TOP);
			else if (S.top[i] + ROW_H - S.at > VIEW_TOP + PAGE_H + 0.5f)
				scroll_to(S.top[i] + ROW_H - VIEW_TOP - PAGE_H);
			return;
		}
}

#ifdef _WIN64
// The open menu's keys (UI_KeyEvent, rva 0x24c540: local client, key, down; the engine's key event calls it while a menu has the keys). The game gives the mouse wheel only to
// a list box that has the focus (Menu_HandleKey, 0x2578d0, keys 205 / 206), so the page takes the wheel here, and Page Down / Up (163 / 164); every other key goes on to the
// game, and the window then follows the focus.
#define REF_UI_KEY_EVENT 0x24c540
#define REF_MENU_GET_FOCUSED 0x257720 // menuDef_t *(UiContext *): the top open menu that is visible and has the focus
#define REF_UI_CONTEXT 0x1a3ab00
#define K_PGDN 163
#define K_PGUP 164
#define K_MWHEELDOWN 205
#define K_MWHEELUP 206
static const uint8_t ui_key_bytes[] = {0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x20};
static void (*ui_key_original)(int, int, int);
static int key_hooked; // (without the hook the menu tick brings the focused row into the window)
static void ui_key_hook(int lc, int key, int down)
{
	uint8_t *exe = (uint8_t *)GetModuleHandleA(NULL);
	uint8_t *focused = S.menu ? ((uint8_t * (*)(void *))(exe + XR(REF_MENU_GET_FOCUSED)))(exe + XR(REF_UI_CONTEXT)) : NULL;
	const int ours = focused && focused == S.menu;
	if (ours && S.content > PAGE_H && (key == K_MWHEELDOWN || key == K_MWHEELUP || key == K_PGDN || key == K_PGUP)) {
		if (down)
			scroll_to(S.at + (key == K_MWHEELDOWN ? SCROLL_STEP : key == K_MWHEELUP ? -SCROLL_STEP : key == K_PGDN ? PAGE_H - ROW_H : -(PAGE_H - ROW_H)));
		return;
	}
	ui_key_original(lc, key, down);
	if (ours && down)
		scroll_follow();
}
#endif

// The sharpening row (control, label, number) is drawn dimmed while the upscaler is Off: it only does something for FSR 3 and DLSS (Vlad, 2026-11-13)
// The same for the rows that only the native DirectX 11 / 12 renderers read (MSAA, anisotropy, HDR, low frame delay): dimmed while the DirectX version is 9 or 9Ex, where they do nothing.
// The page: the Look page's backgrounds, title and Back items, then the rows ROW_H units apart from y 28, in groups by what a row applies to (GROUP_*), each group under its
// name, in a window that scrolls (scroll_apply).
static void add_page(void)
{
	if (ui_find_menu("mw2coop_enhanced"))
		return;
	uint8_t *src = ui_find_menu("pc_options_look");
	if (!src)
		return;
	uint8_t *menu = ui_clone_menu(src, "mw2coop_enhanced");
	append_on_close(menu, "\"exec\" \"set mw2coop_enh_left 1\" ; "); // leaving the page (Back, Esc): tick_f asks the restart pop-up if a row that waits for the next start changed
	append_on_open(menu, "\"exec\" \"mw2coop_com_maxfps_ui_open\" ; ");
	append_on_open(menu, "\"exec\" \"mw2coop_enh_top\" ; "); // (the page opens at its top)
	append_on_close(menu, "\"exec\" \"mw2coop_com_maxfps_ui_close\" ; ");
	int count = *(int *)(menu + MENU_ITEM_COUNT);
	uint8_t **items = *(uint8_t ***)(menu + MENU_ITEMS);
	uint8_t *title = item_by_text(menu, "@MENU_LOOK"), *slider = item_by_type(menu, ITEM_TYPE_SLIDER), *yesno = item_by_type(menu, ITEM_TYPE_YESNO);
	uint8_t *slider_label = item_by_text(menu, "@MENU_MOUSE_SENSITIVITY"), *label = item_by_text(menu, "@MENU_INVERT_MOUSE");
	if (!title || !slider || !yesno || !slider_label || !label) {
		log_printf("enhopts: the Look page is not as expected, no Enhanced page");
		return;
	}
	memset(grey_items, 0, sizeof(grey_items));
	memset(grey_saved, 0, sizeof(grey_saved));
	int title_at = 0;
	while (items[title_at] != title)
		title_at++;
	uint8_t **list = HeapAlloc(GetProcessHeap(), 0, (count + 3 * OPTS + GROUPS + 4) * sizeof(*list)); // (+ the scroll bar's two items)
	int n = 0;
	for (int i = 0; i <= title_at; i++) // the backgrounds and the title
		list[n++] = items[i];
	*(const char **)(title + ITEM_TEXT) = "@MW2COOP_ENH_MENU";
	const float slider_dy = *(float *)(slider + ITEM_RECT_Y) - *(float *)(slider_label + ITEM_RECT_Y);
	void *click = ui_script_set(UI_S_CLICK);
	int used_slider = 0, used_yesno = 0, used_label = 0, rows = 0;
	memset(&S, 0, sizeof(S));
	S.shown = -1.0f;
	float y = VIEW_TOP; // the next row's top on the unscrolled page: the rows are ROW_H units apart, a group starts GROUP_GAP units lower than the end of the one above
	for (int g = 0; g < GROUPS; g++) {
		int first = 1;
		for (int o = 0; o < OPTS; o++) {
			const opt_t *t = &opts[o];
			if (t->group != g)
				continue;
			uint8_t *control, *text;
			if (t->kind == K_SLIDER) {
				control = used_slider ? ui_clone_item(slider, menu) : slider;
				text = used_slider ? ui_clone_item(slider_label, menu) : slider_label;
				used_slider = 1;
				float *field = HeapAlloc(GetProcessHeap(), 0, 0x20); // the slider's range: editFieldDef {minVal, maxVal, defVal, range, ...}
				memcpy(field, *(void **)(slider + ITEM_TYPE_DATA), 0x20);
				field[0] = t->lo, field[1] = t->hi, field[2] = t->def, field[3] = t->hi - t->lo;
				*(void **)(control + ITEM_TYPE_DATA) = field;
			} else {
				if (t->kind == K_UPSCALER || t->kind == K_DIRECTX || t->kind == K_UPQUALITY) {
					static const char *const upscaler_names[UPSCALERS] = {"@MW2COOP_ENH_OFF", "FSR 3", "DLSS"};
					static const char *const directx_names[4] = {"DirectX 9", "DirectX 9Ex", "DirectX 11", "DirectX 12"};
					static const char *const quality_names[6] = {"@MW2COOP_ENH_Q_GAME", "Native AA / DLAA", "@MW2COOP_ENH_Q_QUALITY", "@MW2COOP_ENH_Q_BALANCED",
													"@MW2COOP_ENH_Q_PERF", "@MW2COOP_ENH_Q_ULTRA"};
					control = t->kind == K_UPSCALER ? choice_item(menu, upscaler_names, UPSCALERS) : t->kind == K_UPQUALITY ? choice_item(menu, quality_names, 6) : choice_item(menu, directx_names, 4);
					if (!control) {
						log_printf("enhopts: no choice row to copy from the advanced video page: no %s row", t->kind == K_UPSCALER ? "Upscaler" : t->kind == K_UPQUALITY ? "Upscaling quality" : "DirectX");
						continue;
					}
				} else {
					control = used_yesno ? ui_clone_item(yesno, menu) : yesno;
					used_yesno = 1;
				}
				text = used_label ? ui_clone_item(label, menu) : label;
				used_label = 1;
				*(void **)(control + ITEM_ACTION) = click; // (the mouse pitch row also ran "uiScript update ui_mousePitch")
			}
			float reveal = -1.0f; // the top that must show when this row has the focus: its group's name for the group's first row
			if (first) { // the group's name, a text row in the highlight colour, before its first row
				first = 0;
				if (rows)
					y += GROUP_GAP;
				reveal = y;
				uint8_t *head = ui_clone_item(label, menu);
				*(const char **)(head + ITEM_TEXT) = group_names[g];
				float *color = (float *)(head + ITEM_DYNAMIC_FLAGS + 8); // windowDef_t: dynamicFlags, nextTime, foreColor[4]
				color[0] = 1.0f, color[1] = 0.82f, color[2] = 0.3f, color[3] = 1.0f;
				place(head, y);
				list[n++] = head;
				scroll_add(head, y, y, y);
				y += ROW_H;
			}
			if (reveal < 0.0f)
				reveal = y;
			place(control, t->kind == K_SLIDER ? y + slider_dy : y);
			place(text, y);
			scroll_add(control, t->kind == K_SLIDER ? y + slider_dy : y, y, reveal);
			scroll_add(text, y, y, reveal);
			*(const char **)(control + ITEM_DVAR) = t->dvar;
			*(const char **)(text + ITEM_TEXT) = t->label;
			list[n++] = control;
			list[n++] = text;
			grey_items[o][0] = control;
			grey_items[o][1] = text;
			if (t->kind == K_SLIDER) { // the slider's number, right of the bar: a text item without a text that shows the dvar's value (the game's sliders show none)
				uint8_t *tag = ui_clone_item(label, menu);
				*(const char **)(tag + ITEM_TEXT) = NULL;
				*(void **)(tag + ITEM_TEXT_EXP) = NULL;
				*(const char **)(tag + ITEM_DVAR) = t->dvar;
				const float *cr = (const float *)(control + ITEM_RECT);
				*(float *)(tag + ITEM_RECT) = cr[0] + SLIDER_BAR_W + 8.0f;
				*(float *)(tag + ITEM_RECT_CLIENT_Y - 4) = cr[0] + SLIDER_BAR_W + 8.0f;
				*(float *)(tag + ITEM_RECT + 8) = 40.0f;
				tag[ITEM_RECT_ALIGN_H] = control[ITEM_RECT_ALIGN_H]; // the same anchor as the bar, so the same x means the same place
				tag[ITEM_RECT_ALIGN_V] = control[ITEM_RECT_ALIGN_V];
				*(int *)(tag + ITEM_TEXT_ALIGN) = ALIGN_MIDDLE_LEFT;
				*(float *)(tag + ITEM_TEXT_ALIGN_X) = 0;
				place(tag, y);
				list[n++] = tag;
				grey_items[o][2] = tag;
				scroll_add(tag, y, y, reveal);
			}
			rows++;
			y += ROW_H;
		}
	}
	S.content = y - VIEW_TOP;
	if (S.content > PAGE_H + 0.5f) { // the scroll bar: a track the window's height and a thumb that shows which part of the page is in it (two filled text items)
		for (int k = 0; k < 2; k++) {
			uint8_t *b = ui_clone_item(label, menu);
			*(const char **)(b + ITEM_TEXT) = NULL;
			*(void **)(b + ITEM_TEXT_EXP) = NULL;
			*(const char **)(b + ITEM_DVAR) = NULL;
			*(int *)(b + ITEM_STYLE) = WINDOW_STYLE_FILLED;
			float *bc = (float *)(b + ITEM_BACK_COLOR);
			if (k) // the thumb: the group names' colour
				bc[0] = 1.0f, bc[1] = 0.82f, bc[2] = 0.3f, bc[3] = 0.85f;
			else
				bc[0] = bc[1] = bc[2] = 1.0f, bc[3] = 0.15f;
			float *r = (float *)(b + ITEM_RECT), *c = (float *)(b + ITEM_RECT_CLIENT_Y - 4);
			r[0] = c[0] = *(const float *)(slider + ITEM_RECT) + BAR_DX;
			r[2] = c[2] = BAR_W;
			r[3] = c[3] = PAGE_H;
			b[ITEM_RECT_ALIGN_H] = b[ITEM_RECT_CLIENT_ALIGN_H] = slider[ITEM_RECT_ALIGN_H]; // (the sliders' anchor: the same x means the same place)
			b[ITEM_RECT_ALIGN_V] = b[ITEM_RECT_CLIENT_ALIGN_V] = slider[ITEM_RECT_ALIGN_V];
			place(b, VIEW_TOP);
			list[n++] = b;
			if (k)
				S.thumb = b;
		}
	}
	S.menu = menu;
	scroll_apply();
	for (int i = title_at + 1; i < count; i++) { // the Back items stay
		const char *t = *(const char **)(items[i] + ITEM_TEXT);
		if (t && !strcmp(t, "@PLATFORM_BACK_CAPS"))
			list[n++] = items[i];
	}
	*(uint8_t ***)(menu + MENU_ITEMS) = list;
	*(int *)(menu + MENU_ITEM_COUNT) = n;
	if (ui_register_menu(menu))
		log_printf("enhopts: page mw2coop_enhanced added (%d items, %d rows; %.0f of %.0f units show at once%s)", n, rows, S.content < PAGE_H ? S.content : PAGE_H, S.content,
			   S.content > PAGE_H + 0.5f ? ": it scrolls" : "");
}

// The pop-up a row that waits for the next start opens: the game's quit pop-up with a text of its own. Yes restarts the game (update_relaunch: a helper starts it again once
// it has quit; until 1.7.2 Yes only quit, and a tester took that for a restart that failed, 2026-12-06), No goes on playing.
static void add_popup(void)
{
	if (ui_find_menu("mw2coop_restart"))
		return;
	uint8_t *src = ui_find_menu("quit_popmenu");
	int yes = src ? ui_item_index(src, "yes") : -1;
	if (yes < 1 || ui_item_index(src, "no") < 0)
		return;
	uint8_t *menu = ui_clone_menu(src, "mw2coop_restart");
	uint8_t **items = *(uint8_t ***)(menu + MENU_ITEMS);
	int count = *(int *)(menu + MENU_ITEM_COUNT);
	for (int i = 0; i < count; i++) {
		const char *text = *(const char **)(items[i] + ITEM_TEXT);
		if (text && strcmp(text, "@MENU_NOTICE") == 0)
			*(const char **)(items[i] + ITEM_TEXT) = "@MW2COOP_ENH_RESTART_TITLE";
	}
	*(const char **)(items[yes - 1] + ITEM_TEXT) = "@MW2COOP_ENH_RESTART_TEXT"; // the question, just above Yes
	*(void **)(items[yes - 1] + ITEM_TEXT_EXP) = NULL;
	ui_popup_question_lines(menu, yes - 1, "MW2COOP_ENH_RESTART_TEXT", 3);
	*(void **)(items[yes] + ITEM_ACTION) = ui_script_set("\"play\" \"mouse_click\" ; \"close\" \"self\" ; \"exec\" \"mw2coop_enh_restart\" ; ");
	*(void **)(items[ui_item_index(src, "no")] + ITEM_ACTION) = ui_script_set(UI_S_CLICK_CLOSE);
	if (ui_register_menu(menu))
		log_printf("enhopts: restart pop-up added");
}

// The page's button in the options menu (main_options: Video, Audio, Controls, Voice, Chat, a line, Optimal settings): a copy of the Controls button right under the last page
// button above the line; the line and what is below it in that column move one row down.
static void patch_options_menu(uint8_t *menu, const char *menu_name)
{
	static int logged;
	if (!menu || ui_item_index(menu, "mw2coop_enhanced_btn") >= 0)
		return;
	int count = *(int *)(menu + MENU_ITEM_COUNT);
	uint8_t **items = *(uint8_t ***)(menu + MENU_ITEMS);
	uint8_t *controls = NULL;
	float line_y = -1;
	for (int i = 0; i < count; i++) {
		const char *t = *(const char **)(items[i] + ITEM_TEXT);
		const float *r = (const float *)(items[i] + ITEM_RECT);
		if (t && !strcmp(t, "@MENU_CONTROLS") && *(int *)(items[i] + ITEM_TYPE) == 1)
			controls = items[i];
		if (r[3] == 1.0f && r[1] > 0 && r[1] < 400.0f && line_y < 0) // the separator: a 1 unit high rule
			line_y = r[1];
	}
	if (!controls) {
		if (!logged++)
			log_printf("enhopts: no Controls button in %s, no Enhanced button", menu_name);
		return;
	}
	const float *cr = (const float *)(controls + ITEM_RECT);
	float y = line_y;
	if (y < 0) { // no line: under the lowest button of the column
		for (int i = 0; i < count; i++) {
			const float *r = (const float *)(items[i] + ITEM_RECT);
			if (*(int *)(items[i] + ITEM_TYPE) == 1 && r[0] == cr[0] && items[i][ITEM_RECT_ALIGN_V] == controls[ITEM_RECT_ALIGN_V] && r[1] + BUTTON_HEIGHT > y)
				y = r[1] + BUTTON_HEIGHT;
		}
	}
	uint8_t **list = HeapAlloc(GetProcessHeap(), 0, (count + 1) * sizeof(*list));
	for (int i = 0; i < count; i++) { // the line and the rows below it, top-aligned like the buttons: one row down (copies: the old items stay as the UI may still read them)
		uint8_t *it = items[i];
		const float *r = (const float *)(it + ITEM_RECT);
		// the column's own items (the buttons: the Controls button's x; the line: x 0, a 1 unit rule), not the page's rows on the right, which start at the same height
		const int in_column = r[0] == cr[0] || (r[3] == 1.0f && r[0] == 0.0f);
		if (in_column && line_y >= 0 && it[ITEM_RECT_ALIGN_V] == controls[ITEM_RECT_ALIGN_V] && r[1] >= line_y - 0.5f && r[1] < 400.0f && r[3] <= cr[3] + 0.5f) {
			uint8_t *moved = ui_clone_item(it, menu);
			place(moved, r[1] + BUTTON_HEIGHT);
			it = moved;
		}
		list[i] = it;
	}
	uint8_t *it = ui_clone_item(controls, menu);
	*(const char **)it = "mw2coop_enhanced_btn";
	*(const char **)(it + ITEM_TEXT) = "@MW2COOP_ENH_MENU";
	// a plain open: the page goes over the options page that is open (in a level that is the Video page alone: the pause menu's Settings has no menu under it), so Esc comes
	// back to it, as from the game's own sub pages; the other column buttons close their siblings, which would leave this page with nothing under it and Esc would end in the game
	*(void **)(it + ITEM_ACTION) = ui_script_set("\"play\" \"mouse_click\" ; \"open\" \"mw2coop_enhanced\" ; ");
	place(it, y);
	int after = -1; // the last page button above the line (Chat): the button follows it in the focus order
	float best = -1;
	for (int i = 0; i < count; i++) {
		const float *r = (const float *)(items[i] + ITEM_RECT);
		if (*(int *)(items[i] + ITEM_TYPE) == 1 && r[0] == cr[0] && items[i][ITEM_RECT_ALIGN_V] == controls[ITEM_RECT_ALIGN_V] && (line_y < 0 || r[1] < line_y - 0.5f) && r[1] > best) {
			best = r[1];
			after = i;
		}
	}
	if (after < 0)
		after = count - 1;
	memmove(&list[after + 2], &list[after + 1], (size_t)(count - after - 1) * sizeof(*list));
	list[after + 1] = it;
	*(uint8_t ***)(menu + MENU_ITEMS) = list; // the old items stay valid, so the UI may read the new array before the new count
	*(int *)(menu + MENU_ITEM_COUNT) = count + 1;
	log_printf("enhopts: Enhanced button added to %s at y %.0f", menu_name, y);
}

// The button goes into every instance of the game's options menus: the main menu's and a level's (the pause menu's Settings opens Video, which has its own copy of the left column).
static void patch_options(void)
{
	static const char *const names[] = {"main_options", "pc_options_video", "pc_options_audio", "pc_options_controls", "pc_options_voice", "pc_options_chat"};
	for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
		uint8_t *all[8];
		const int n = ui_menu_instances(names[k], all, 8);
		for (int i = 0; i < n; i++)
			patch_options_menu(all[i], names[k]);
	}
}

// dims a row that does nothing with the current choices (its alpha goes to 40 %); it works again the moment they change: the sharpening row needs FSR 3 or DLSS (not Off), the
// native renderers' rows need the DirectX version 11 or 12 (not 9 or 9Ex), and the MSAA row also needs the upscaler Off
static void dim_rows(void)
{
	const int iu = opt_index("mw2coop_opt_upscaler"), id = opt_index("mw2coop_opt_directx");
	for (int o = 0; o < OPTS; o++) {
		int dim = 0, known = 0;
		const char *d = opts[o].dvar;
		if (!strcmp(d, "mw2coop_opt_sharp") || !strcmp(d, "mw2coop_opt_upquality")) {
			known = iu >= 0 && dvars[iu];
			dim = known && value_of(iu) < 0.5f;
		} else if (!strcmp(d, "mw2coop_opt_msaa") || !strcmp(d, "mw2coop_opt_ssao") || !strcmp(d, "mw2coop_opt_softshadows") || !strcmp(d, "mw2coop_opt_aniso") || !strcmp(d, "mw2coop_opt_hdr") || !strcmp(d, "mw2coop_opt_lowlat")) {
			known = id >= 0 && dvars[id];
			dim = known && value_of(id) < 1.5f;
			// (owner, 2026-12-04: "make the MSAA slider grey too while the upscaler is on": FSR 3 and DLSS anti-alias the picture themselves, and the native
			// renderer draws without MSAA under them, natbring.c)
			if (!strcmp(d, "mw2coop_opt_msaa") && iu >= 0 && dvars[iu] && value_of(iu) >= 0.5f)
				known = 1, dim = 1;
		}
		if (!known)
			continue;
		for (int i = 0; i < 3; i++) {
			if (!grey_items[o][i])
				continue;
			float *color = (float *)(grey_items[o][i] + ITEM_DYNAMIC_FLAGS + 8); // windowDef_t: dynamicFlags, nextTime, foreColor[4]
			if (!grey_saved[o][i]) {
				grey_alpha[o][i] = color[3];
				grey_saved[o][i] = 1;
			}
			color[3] = dim ? grey_alpha[o][i] * 0.4f : grey_alpha[o][i];
		}
	}
}

// What follows the player's changes, in the menus and in a level alike: settings.ini keys, live effects and the pop-up after the page was left. The Enhanced Max FPS slider commits its final dvar value through the page onClose event.
static void follow_all(void)
{
	static volatile LONG busy;
	if (InterlockedExchange(&busy, 1))
		return;
	add_page(); // a level's zone starts the UI's list of menus anew: the page, the pop-up and the buttons are made again for it
	add_popup();
	patch_options();
	follow_changes();
	dim_rows();
#ifdef _WIN64
	if (!key_hooked)
#endif
		scroll_follow();
	scroll_apply();
	// the page was left (its onClose set mw2coop_enh_left): a row that waits for the next start now differs from what the running game uses -> the pop-up
	char left[8];
	if (game_dvar_raw("mw2coop_enh_left", left, sizeof(left)) && left[0] == '1') {
		game_cbuf_addtext("set mw2coop_enh_left 0\n");
		int differs = 0;
		for (int o = 0; o < OPTS; o++)
			differs |= opts[o].restart && dvars[o] && value_of(o) != started[o];
		if (restart_wanted && differs && ui_find_menu("mw2coop_restart")) {
			game_cbuf_addtext("openmenu mw2coop_restart\n");
			log_printf("enhopts: the page was left after a change that takes effect at the next start: the restart pop-up is opened");
		}
		restart_wanted = 0;
	}
	InterlockedExchange(&busy, 0);
}

// (the control thread, every 250 ms, also in a level where the menu tick does not run) The menu work (the page, the pop-up, the rows: the game's
// menu list, which a level load rebuilds on the main thread) is asked of the main thread as a command. It was done on this thread and could race
// the game's own changes of that list (audit 2026-11-18, menus F2). The field-of-view slider edits cg_fov directly; no polling override is needed.
void enhopts_level_tick(void)
{
	if (!registered)
		return;
	game_cbuf_addtext("mw2coop_enh_tick\n");
}

static void enh_tick_f(void)
{
	const long long t0 = native_perf_cmd_begin();
	if (registered)
		follow_all();
	native_perf_cmd_end("mw2coop_enh_tick", t0);
}

// the restart pop-up's Yes
static void enh_restart_f(void)
{
	update_relaunch("enhopts");
}

// the page's onOpen: it opens at its top
static void enh_top_f(void)
{
	scroll_to(0.0f);
}

static cmd_function_t commands[] = {
	{NULL, "mw2coop_enh_tick", NULL, NULL, enh_tick_f CMD_NODE_FLAG},
	{NULL, "mw2coop_enh_top", NULL, NULL, enh_top_f CMD_NODE_FLAG},
	{NULL, "mw2coop_enh_restart", NULL, NULL, enh_restart_f CMD_NODE_FLAG},
};

void enhopts_install(void)
{
	for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++)
		game_add_command(&commands[i]);
#ifdef _WIN64
	uint8_t *exe = (uint8_t *)GetModuleHandleA(NULL);
	if (!addr_resolved(REF_UI_KEY_EVENT) || !addr_resolved(REF_MENU_GET_FOCUSED) || !addr_resolved(REF_UI_CONTEXT) ||
	    memcmp(exe + XR(REF_UI_KEY_EVENT), ui_key_bytes, sizeof(ui_key_bytes)) ||
	    !hook_function(exe + XR(REF_UI_KEY_EVENT), ui_key_bytes, sizeof(ui_key_bytes), (void *)ui_key_hook, (void **)&ui_key_original))
		log_printf("enhopts: the menu key handler is not as expected: the Enhanced page follows the arrow keys a moment later, and not the wheel");
	else
		key_hooked = 1;
#endif
}

int enhopts_sharpness(void)
{
	const int is = opt_index("mw2coop_opt_sharp");
	return registered && is >= 0 && dvars[is] ? (int)(value_of(is) + 0.5f) : -1;
}

void enhopts_tick(int ui_state)
{
	(void)ui_state; // com_maxfps intent is committed by the Enhanced page's onClose event.
	patch_advanced_video_aa();
	register_dvars();
	if (!registered)
		return;
	follow_all();
}

// The intro at start (owner, 2026-12-08: "add an automatic skip of the intro to the mod's settings, on by default: at the very first start set seta intro "0" in
// config.cfg; if the player then turns it back, the mod no longer interferes"). The game's dvar intro ("Intro movie should play", on, ARCHIVE: registered at rva
// 0x1fc7b0) makes Com_Init (rva 0x1fd458) play "autocinematic IW_logo" and then the legal screen. Com_Init runs "exec default.cfg" and then players\config.cfg before that
// check (rva 0x1fcec8), so a line seta intro "0" in the config, written here at process attach (before the game starts), is enough. Once: settings.ini [startup]
// intro_done=1 records it; from then on the Enhanced page's row (follow_intro) and the console decide, and the mod leaves the dvar alone. [startup] skip_intro=0: never.
static int is_intro_line(const char *s, size_t n)
{
	while (n && (*s == ' ' || *s == '\t'))
		s++, n--;
	const size_t k = n >= 5 && !_strnicmp(s, "seta ", 5) ? 5 : n >= 4 && !_strnicmp(s, "set ", 4) ? 4 : 0;
	if (!k)
		return 0;
	s += k, n -= k;
	while (n && (*s == ' ' || *s == '\t'))
		s++, n--;
	return n > 5 && !_strnicmp(s, "intro", 5) && (s[5] == ' ' || s[5] == '\t');
}

void enhopts_intro_first_start(void)
{
	const char *ini = settings_ini_path();
	if (!ini || !ini[0] || GetPrivateProfileIntA("startup", "intro_done", 0, ini))
		return;
	if (!GetPrivateProfileIntA("startup", "skip_intro", 1, ini)) {
		log_printf("enhopts: the intro: settings.ini [startup] skip_intro=0, the game's config is left as it is");
		return;
	}
	char path[MAX_PATH], tmp[MAX_PATH + 16];
	DWORD n = GetModuleFileNameA(NULL, path, sizeof(path));
	char *slash = n && n < sizeof(path) ? strrchr(path, '\\') : NULL;
	if (!slash || (size_t)(slash + 1 - path) + sizeof("players\\config.cfg") > sizeof(path))
		return;
	strcpy(slash + 1, "players");
	CreateDirectoryA(path, NULL); // (a game that was never started has no players folder yet: the game runs default.cfg, then this one line)
	strcat(path, "\\config.cfg");
	char *old = NULL;
	size_t len = 0;
	FILE *f = fopen(path, "rb");
	const int had_file = f != NULL;
	if (f) {
		if (!fseek(f, 0, SEEK_END)) {
			const long size = ftell(f);
			if (size > 0 && size < 4 * 1024 * 1024 && !fseek(f, 0, SEEK_SET) && (old = malloc((size_t)size + 1)) != NULL) {
				len = fread(old, 1, (size_t)size, f);
				old[len] = 0;
			}
		}
		fclose(f);
	}
	const char *eol = old && strstr(old, "\r\n") ? "\r\n" : "\n";
	static const char line[] = "seta intro \"0\"";
	char was[64] = "";
	snprintf(tmp, sizeof(tmp), "%s.mw2coop-new", path);
	FILE *out = fopen(tmp, "wb");
	int ok = out != NULL, found = 0;
	for (size_t i = 0; ok && i < len;) { // every line as it is, but a "seta intro" line becomes seta intro "0"
		size_t e = i;
		while (e < len && old[e] != '\n')
			e++;
		size_t body = e;
		if (body > i && old[body - 1] == '\r')
			body--;
		if (is_intro_line(old + i, body - i)) {
			if (!found)
				snprintf(was, sizeof(was), "%.*s", (int)(body - i), old + i);
			found = 1;
			ok &= fputs(line, out) >= 0 && fwrite(old + body, 1, e - body, out) == e - body;
		} else
			ok &= fwrite(old + i, 1, body - i, out) == body - i && fwrite(old + body, 1, e - body, out) == e - body;
		if (e < len)
			ok &= fputc('\n', out) != EOF;
		i = e + 1;
	}
	if (ok && !found) { // no line: one at the end
		if (len && old[len - 1] != '\n')
			ok &= fputs(eol, out) >= 0;
		ok &= fputs(line, out) >= 0 && fputs(eol, out) >= 0;
	}
	if (out)
		ok &= fclose(out) == 0;
	free(old);
	if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		log_printf("enhopts: the intro: players\\config.cfg could not be written (error %lu); the intro plays, the next start tries again", GetLastError());
		DeleteFileA(tmp);
		return;
	}
	const int marked = WritePrivateProfileStringA("startup", "intro_done", "1", ini) != 0;
	log_printf("enhopts: the intro is skipped from this start on: players\\config.cfg has seta intro \"0\" (%s%s); settings.ini [startup] intro_done=1%s",
		   found ? "was: " : had_file ? "no line before" : "a new file", found ? was : "", marked ? "" : " NOT written");
}
