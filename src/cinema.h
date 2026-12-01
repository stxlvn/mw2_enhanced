#pragma once
// Cinematic look ([display] cinematic=<0-100>): src/cinema.c. Direct3D 9: the game's film, nudged; the native DirectX 11 / 12 renderers: the mod's own grade pass.
void cinema_install(void);	 // the hook on the film constants (from the DLL's start, with the other code hooks)
int cinema_native_k(float k[12]); // the native grade's constants for the current setting; 0 when the look is off
void cinema_counts(long *calls, long *graded);
