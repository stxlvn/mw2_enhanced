#pragma once
// The game under Wine or Steam's Proton (Linux, Steam Deck): src/wine.c

// Wine's version ("10.0"), NULL on Windows
const char *wine_version(void);
// "Wine 10.0 on Linux 6.11.0", or an empty text on Windows
void wine_describe(char *out, int size);
// the player's Linux home folder as Wine names it in Windows paths ("\home\name", no drive), and the name alone; empty on Windows
void wine_home(char *home, int home_size, char *name, int name_size);
