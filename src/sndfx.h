#pragma once
// The 64-bit game's lost reverb and equalizer, made again on its XAudio2 back end (src/sndfx.c). Nothing in the 32-bit build: Miles does them there.

// Hooks the game's empty reverb / equalizer calls and its voice creation; the effects come in with the next sound the game starts.
void sndfx_install(void);
