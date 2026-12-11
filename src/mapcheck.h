#pragma once
// Are the two PCs' files of this mission the same? (mapcheck.c; told to the players by netwatch.c when the games go apart)
void mapcheck_clipmap(const char *name, const void *clipmap);		   // localize.c: the game looked up a map's collision (asset type 14, "maps/<map>.d3dbsp")
void mapcheck_zone_script(const char *name, const char *text, int len);	   // scripts.c: the text of a script of the game's, before the mod's patches
int mapcheck_packet(char *out, int size);				   // netwatch.c: "mw2coop_nw map ..." of the map loaded here; 0: none is known
void mapcheck_on_packet(const char *args);				   // netwatch.c: the partner's
int mapcheck_differs(void);						   // 1: the two PCs' files of the map loaded here differ; 0: they are the same; -1: not known
