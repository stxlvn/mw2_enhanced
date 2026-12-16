#pragma once

// No Russian: the crew's mesh on the co-op body's skeleton, in memory (transplant.c).
void transplant_install(void);
// Control thread, every 250 ms: queues the main-thread work a level script asked for.
void transplant_poll(void);
// "mw2coop_rider" (the dvar of that name holding "<skeleton> <mesh>"): a copy of the skeleton
// model wearing the mesh model's surfaces (NULL for other names or when the models are not
// loaded); called from the DB_FindXAssetHeader hook with the original function.
void *transplant_clone(const char *name, void *(*find)(int, const char *));

// A level is loading (zones.c): the buffers of the models made two levels ago are freed.
void transplant_new_level(void);

// The looks add-on's fitting room (main thread): the target model wears the donor's surfaces (1 done, 0 a model not loaded, -1 failed); undo gives the
// target its own back (before the donor's zone is unloaded).
int transplant_wear(const char *target, const char *donor);
// A loaded model's bones and its first LOD's vertices and triangles; 0 when it is not loaded.
int transplant_measure(const char *name, int *bones, int *verts, int *tris);
void transplant_undo(const char *target);
// Whether a player's look copy (mw2coop_look_b0 ...) is made in this level (any thread).
int transplant_look_made(const char *name);
void transplant_look_sources(const char *kept); // saves.c map_cmd: the models a checkpoint's look copies copied ("set mw2coop_look_b0 \"<model>\"" lines), for its load
