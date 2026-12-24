#pragma once
// The game's own question before its window, "the configuration of your computer has changed: set optimal settings?" (startbox.c)

// d3dcap.c, at the game's first Direct3DCreate9: the exe's code is unpacked by then and the question has not been asked yet (main thread)
void startbox_install(void);
