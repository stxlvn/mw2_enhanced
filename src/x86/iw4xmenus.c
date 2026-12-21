// The iw4x-sp client frees the menus it read from .menu files itself (2026-12-21: the Briefing mod's client and its ui/pc_options_video.menu): when the UI shuts down
// (UI_Shutdown, at every level start: the client's call at 0x4f4c4f) and when the cgame does (CG_Shutdown, at a level's end: its call at 0x447905), it frees each item's
// expressions and handlers (the client's ui.cpp, menu_free_memory). The mod's copies of items share those with the items they were copied from: the options pages'
// Enhanced button is a copy of Controls, whose `visible when(1)` was freed twice, a heap corruption (0xc0000374) when the first level started, on both PCs of a network
// pair. So before either runs, the menus the mod changed get their own item lists back (menus.c, ui_menus_give_back): the client frees what it made, once, and the mod
// puts its items in again when the menus are back. 32 bits, the iw4x-sp client only (Steam's game never frees a menu: they live in the zones).
#include <windows.h>
#include <stdint.h>

#include "hook.h"
#include "iw4xmenus.h"
#include "log.h"
#include "menus_ui.h"

#define UI_SHUTDOWN_VA 0x4f4c30u // int UI_Shutdown(void) of the client's 1.0.159 image (no arguments)
#define CG_SHUTDOWN_VA 0x4478f0u // void CG_Shutdown(void) (no arguments: it reads none from the stack)
static const uint8_t ui_head[7] = {0x83, 0x3d, 0xbc, 0x78, 0x89, 0x00, 0x00}; // cmp dword [0x8978bc], 0
static const uint8_t cg_head[5] = {0x55, 0x56, 0x57, 0x33, 0xed};             // push ebp; push esi; push edi; xor ebp, ebp

static int (*ui_original)(void);
static int ui_hook(void)
{
	ui_menus_give_back("the UI shuts down");
	return ui_original();
}

static void (*cg_original)(void);
static void cg_hook(void)
{
	ui_menus_give_back("the cgame shuts down");
	ui_menus_note();
	cg_original();
	ui_menus_drop_emptied("the cgame shut down");
}

void iw4xmenus_install(void)
{
	const int ui = hook_function((uint8_t *)(uintptr_t)UI_SHUTDOWN_VA, ui_head, sizeof(ui_head), (void *)ui_hook, (void **)&ui_original);
	const int cg = hook_function((uint8_t *)(uintptr_t)CG_SHUTDOWN_VA, cg_head, sizeof(cg_head), (void *)cg_hook, (void **)&cg_original);
	if (ui && cg)
		log_printf("iw4xmenus: the changed menus get their own items back before the client frees its .menu files' menus (UI_Shutdown, CG_Shutdown hooked)");
	else
		log_printf("iw4xmenus: UI_Shutdown %s, CG_Shutdown %s: a mod's .menu file that the mod changes can be freed with the mod's items in it",
			   ui ? "hooked" : "not as expected", cg ? "hooked" : "not as expected");
}
