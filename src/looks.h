#pragma once
// The character looks add-on (src/looks.c): other levels' models in the running level. Nothing without mw2coop\looks\catalog.txt.
void looks_early(void);                  // DllMain, after settings_load: the add-on's list; a larger zone memory and asset table
void looks_install(void);                // with the other hooks: the source zones' registration filter
void looks_level_begin(void);            // before a level's own zones (zones.c)
void looks_level_zones(const char *map); // after them: the catalog's own zones built once, the chosen ones loaded, waited for
int looks_active(void);                  // the add-on is there and works in this game
int looks_room_held(void);               // the fitting room is open and the level held (native.c: the level's own black screen is not drawn over it)
void looks_after_continue(void);          // saves.c: a session continued from a checkpoint is loaded: the players wear the kept choice
int looks_mode(void);                    // the lobby's Change of looks row (access.c): 0 off, 1 once a session, 2 before each mission (the host's pick)
void looks_mode_set(int mode);           // (kept in mw2coop\looks\cache\mode.txt for the next games)

// The fitting room's menu of a player (src/looks_menu.c draws it): what the room shows him while it is open
#define LOOKS_MENU_ROWS 5
typedef struct {
	int rows;                         // 2 (head, body), 3 (and the first-person hands), and two more with the weapons
	int row, state;                   // the chosen row (of the rows shown); 1 choosing, 2 ready
	int partner;                      // the other player's state: 0 none, 1 choosing, 2 ready
	int kind[LOOKS_MENU_ROWS];        // what each row shown is: 0 head, 1 body, 2 hands, 3 primary weapon, 4 secondary
	int index[LOOKS_MENU_ROWS];       // each row's place in its list (0: the mission's own)
	int count[LOOKS_MENU_ROWS];       // each list's length
	int later[LOOKS_MENU_ROWS];       // 1: the row's hands are not built on this PC yet: worn from the next level load (looks.c: hands_later)
	char value[LOOKS_MENU_ROWS][200]; // each row's value (the game's code page)
} looks_menu_t;
int looks_menu_get(int seat, looks_menu_t *m); // seat 0 player 1, 1 player 2; 0 when his room is not open (main thread)
void looks_menu_draw(void);                    // native.c, after every cgame draw: the menu over this view (looks_menu.c)
void looks_menu_draw_view(int seat);           // native.c, the split screen: player 1's menu in his own frame, before player 2's begins
