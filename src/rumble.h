#pragma once

// Vibration for the split screen players' pads (rumble.c). Main thread.
void rumble_install(void);
// Each frame of a player with a pad: his motors from the rumbles playing on him or near him (player: the split screen's player 0 / 1, whose motors these are;
// ent: his entity, 0 or 1: the player himself in the split screen, and outside it this PC's own player, 1 on the client's PC of a network co-op game, where the
// scripts run too (lockstep) and play his rumbles on entity 1; pad: his XInput pad, on: his vibration option)
void rumble_frame(int player, int ent, int pad, int on);
// Motors off and every rumble forgotten (a session ends)
void rumble_reset(void);
// QA: log each rumble a script plays ([native] rumblelog=1)
void rumble_set_log(int on);
