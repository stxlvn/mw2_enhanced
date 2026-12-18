#pragma once
// The 64-bit game's music position across a saved game (src/sndpos.c). Nothing in the 32-bit build: Miles seeks its streams there.
void sndpos_install(void);
void sndpos_frame(void); // every sound frame (src/sndfx.c calls it from the game's SND_Update): the voices' played counts
