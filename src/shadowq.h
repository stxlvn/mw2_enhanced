#pragma once
// Sun shadow detail ([display] shadowmap=0|1|2): src/shadowq.c.
void shadowq_early(void);	 // the size patches, from DllMain (before the renderer makes its shadow maps)
unsigned shadowq_sun_size(void); // the sun shadow map's size the running game uses: 1024 (the game's), 2048 or 4096
