#pragma once

// QA frame meter (fpslog.c): MW2COOP_FPSLOG=<seconds per line>. fpslog_tick(0) at a scene's end (shot.c), fpslog_tick(1) at a present of the split screen or of
// a native renderer; nothing when the meter is off.
void fpslog_install(void);
void fpslog_tick(int present);
// shot.c: a scene's end and the code that ended it (the game ends two scenes a frame from two places: the frames are the ends from the first place seen)
void fpslog_scene_end(void *caller);
