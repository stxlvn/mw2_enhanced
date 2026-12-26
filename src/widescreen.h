#pragma once
// The screen's true shape for the game on a screen wider than 16:9 (widescreen.c)

// The ratio the game should count with: `game` is the one it picked (4:3, 16:10 or 16:9: it knows no wider one), w x h the screen it is for. Only its 16:9 is changed, and only when the
// screen is wider; a 4:3 or 16:10 the player chose in the options stays. (src/dx/natstart.c, the DirectX 11 / 12 copy of the game's choice, uses it too)
static inline float widescreen_pick(float game, int w, int h)
{
	const float wide = 16.0f / 9.0f;
	if (w <= 0 || h <= 0 || game < wide - 0.01f || game > wide + 0.01f)
		return game;
	const float r = (float)w / (float)h;
	return r > wide + 0.02f && r < 12.0f ? r : game;
}

// d3dcap.c, at the game's first Direct3DCreate9 (main thread, the exe's code is unpacked and its window is not made yet)
void widescreen_install(void);
// The shape of the picture as the player sees it: the monitor's in full screen (borderless too: the picture fills the screen whatever its resolution), the window's in a window; 0 when it is
// not known. why: with the numbers it was made from, for the log.
float widescreen_ratio(int *w, int *h);
// how many of the 2D's units (480 to the screen's height) the screen is wide: 640 at 4:3, 853.3 at 16:9, 1146.7 at 21:9; 0 when it is not known
float widescreen_units(void);
// QA: MW2COOP_QA_DESKTOP=3440x1440: a windowed run counts as full screen on such a monitor (the test PCs have 16:9 ones); 1 when set
int widescreen_qa_desktop(int *w, int *h);
