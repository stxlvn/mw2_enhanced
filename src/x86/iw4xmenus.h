#pragma once
// The menus the mod changed get their own item lists back before the iw4x-sp client frees the menus it read from .menu files (iw4xmenus.c). 32 bits, the iw4x-sp client only.
void iw4xmenus_install(void);
