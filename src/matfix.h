#pragma once
// The 64-bit game's model surfaces whose texture coordinates lie off a texture that does not repeat: the Black Hawk's rotors first of all
// (src/matfix.c). Nothing in the 32-bit build.
void matfix_install(void);
