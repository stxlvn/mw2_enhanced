// A level's start waits for the renderer's shaders and pipelines (shadergate.c; the renderer's side: src/dx/natcache.h).
#pragma once
#include <windows.h>

typedef struct {
	volatile LONG serial; // one more for every level load that came to its end on this PC
	volatile LONG active; // 1 while a load waits
	long (*volatile left)(long *total);		       // the renderer's, set when its shader cache starts: what is still to make, and the most there was in this wait
	void (*volatile box)(int show, long left, long total); // the renderer's: the progress box over the game's window
} shader_gate_t;
extern shader_gate_t shader_gate;

void shadergate_install(void);
