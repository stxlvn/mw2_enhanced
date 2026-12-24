#pragma once
#include <windows.h>

// Hang log (src/hang.c): when the game stops answering, what every thread is doing goes into mw2coop.log ([log] hanglog=0: off).
void hang_tick(void);		// crash.c's watchdog thread, twice a second, from before the game's window on
void hang_frame(void);		// the game's main loop came round (net.c: it asks its socket in every frame)
void hang_state(const char *map, int ui, int client, int server); // where the game is (the control thread's poll): kept for the record, which reads nothing of the game's
