#pragma once
// The game's own dead screen for a failed co-op mission (maps\_mw2coop::mission_failed calls MissionFailed()) on each PC's screen: src/deadquote.c.
void deadquote_install(void);	   // control_start: its console command (the main thread's share) and the hooks on the quote's text draw and the message windows
void deadquote_poll(void);	   // from the script channel's poll (control.c): the mark mw2coop_deadscreen, the held restart
void deadquote_draw(void);	   // native.c, after every cgame draw (main thread): the split screen's one quote, over the whole screen
int deadquote_hold_restart(void);  // control.c, the host's "restart" request (control thread): 1 when it is held until g_deathDelay has passed since the failure
