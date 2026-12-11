#pragma once
#include <stdint.h>
// Network co-op on a bad link (lockstep.c): this PC's usercmd as the game made it, before it is kept and sent (native.c make_cmd_hook, once per drawn frame).
void lockstep_cmd(uint8_t *cmd);
void lockstep_install(void); // the partner's smooth picture
