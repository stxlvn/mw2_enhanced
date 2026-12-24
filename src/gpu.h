#pragma once
// The graphics card of a PC that has two (gpu.c): the main menu offers the faster one when the game runs on the other.

// d3dcap.c, dx/natbring.c: the game's device was made on this card
void gpu_card(unsigned vendor, unsigned device, const char *name);
// menus.c: the question in the main menu (main thread)
void gpu_tick(int main_menu);
void gpu_install(void); // the commands of its buttons
