#pragma once
// The guard of the mod's own Direct3D 11 / 12 renderers (natguard.c, 64-bit build): a renderer that cannot start gives way to DirectX 9, a lost graphics card restarts the game.

// settings.c, at the game's start: the renderer the settings ask for (11, 12; 0 = the game's Direct3D 9); returns the one to use, and writes DirectX 9 into settings_ini when
// the last start with it failed.
int natguard_start(int api, const char *settings_ini);
// natbring.c: the renderer is about to make its device; removed answers why the device was removed (0 while it is fine)
void natguard_device_begin(int api, long (*removed)(void));
// natboot.c: a picture was shown
void natguard_frame(void);
// The renderer cannot start: the game is started again with DirectX 9 (does not return; it does only with the QA switch MW2COOP_QA_NATGUARD=0).
void natguard_start_failed(int api, const char *why);
// The device was lost: the game is started again (does not return; it does only with the QA switch MW2COOP_QA_NATGUARD=0).
void natguard_lost(int api, long reason, const char *where);
// crash.c: a crash; restarts the game if the graphics card's loss is behind it, else returns
void natguard_on_error(const char *what);
// natboot.c: the engine ends the game with an error; as above, and in the renderer's start the game is started again with DirectX 9
void natguard_engine_error(const char *text);
// main.c: the process ends
void natguard_exit(void);
// menus.c: the note in the main menu
void natguard_tick(int main_menu);
// QA: 1 when the device is to be "impossible to make" (MW2COOP_QA_NATFAIL=create); 1 at the present that loses the device (MW2COOP_QA_NATLOSE)
int natguard_qa_no_device(void);
int natguard_qa_lose(void);
