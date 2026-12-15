#pragma once
// The character looks add-on (src/looks.c): other levels' models in the running level. Nothing without mw2coop\looks\catalog.txt.
void looks_early(void);                  // DllMain, after settings_load: the add-on's list; a larger zone memory and asset table (64-bit)
void looks_install(void);                // with the other hooks: the source zones' registration filter
void looks_level_begin(void);            // before a level's own zones (zones.c)
void looks_level_zones(const char *map); // after them: the catalog's own zones built once, the chosen ones loaded, waited for
int looks_active(void);                  // the add-on is there and works in this game
int looks_room_held(void);               // the fitting room is open and the level held (native.c: the level's own black screen is not drawn over it)
void looks_after_continue(void);          // saves.c: a session continued from a checkpoint is loaded: the players wear the kept choice
int looks_mode(void);                    // the lobby's Change of looks row (access.c): 0 off, 1 once a session, 2 before each mission (the host's pick)
void looks_mode_set(int mode);           // (kept in mw2coop\looks\cache\mode.txt for the next games)
