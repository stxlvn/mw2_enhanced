#pragma once
// Bink movies on a screen that is not the movie's shape (src/native.c bink_fit_movie_viewport on the Direct3D 9 device): the movie's quad covers the whole viewport, so the viewport is made the
// movie's shape, centred (black bars). The draw is a movie's when its pass bound textures of the movie's size (the luma plane) and of half that size (the chroma planes).
#include <stdio.h>
#include <stdlib.h>

#include "natdraw11.h"
#include "state11.h"

// native.c: the size of the movie being played (0 when none)
extern int native_nat_film_size(unsigned *w, unsigned *h);

// the viewport (x, y, w, h) of a draw made smaller to the movie's shape; 1 when it changed
static int nf_fit(float vp[4], unsigned mw, unsigned mh)
{
	const double ma = (double)mw / (double)mh, va = (double)vp[2] / (double)vp[3];
	if (va > ma + 0.0001) {
		const float w = (float)((double)vp[3] * ma + 0.5);
		if (w <= 0 || w > vp[2])
			return 0;
		vp[0] += (vp[2] - w) / 2;
		vp[2] = w;
		return 1;
	}
	if (va + 0.0001 < ma) {
		const float h = (float)((double)vp[2] / ma + 0.5);
		if (h <= 0 || h > vp[3])
			return 0;
		vp[1] += (vp[3] - h) / 2;
		vp[3] = h;
		return 1;
	}
	return 0;
}

// The draw's viewport fitted to the movie being played when the draw is the movie's (fit: x, y, w, h); 1 when it was. Only the samplers the draw's own pass bound count (ng_state.tex_bound):
// the slots keep the images earlier passes left in them, and the text drawn over a film still had the film's planes in its unused slots. It was narrowed with the film's shape while the
// film was not (a player at 21:9 on Direct3D 11 / 12, 2026-12-05). Not a movie a level plays on things in the world, drawn with the depth test on (Just Like Old Times' control room
// TVs, see native.c bink_is_movie_quad). QA: MW2COOP_QA_FILMLOG=1 logs the first draws of each film with what was seen.
static int nf_film_fit(const ng_state *g, nat_image *(*image)(void *), unsigned prim_count, const float vp[4], float fit[4])
{
	unsigned mw, mh;
	if (!native_nat_film_size(&mw, &mh) || !mw || !mh)
		return 0;
	static unsigned qa_film_w, qa_film_h;
	static int qa = -1, qa_n;
	if (qa < 0)
		qa = getenv("MW2COOP_QA_FILMLOG") != NULL;
	int depth_on = 0;
	if (g->words_valid) {
		state11_t fs;
		state11_decode(g->word0, g->word1, &fs);
		depth_on = fs.z_enable != 0;
	}
	int luma = 0, chroma = 0, left = 0;
	char seen[160];
	int n = 0;
	seen[0] = 0;
	for (int i = 0; i < 16; i++) {
		nat_image *im = g->tex[i] ? image(g->tex[i]) : NULL;
		if (!im)
			continue;
		unsigned w, h, s;
		nat_image_size(im, &w, &h, &s);
		const int l = w == mw && h == mh, c = w == mw / 2 && h == mh / 2;
		const int bound = (g->tex_bound >> i) & 1;
		if (bound) {
			luma |= l;
			chroma |= c;
		} else
			left |= l || c;
		if (qa > 0 && n < (int)sizeof(seen) - 24)
			n += snprintf(seen + n, sizeof(seen) - (size_t)n, " %d%s:%ux%u", i, bound ? "" : "(left)", w, h);
	}
	fit[0] = vp[0], fit[1] = vp[1], fit[2] = vp[2], fit[3] = vp[3];
	const int r = !depth_on && luma && chroma && nf_fit(fit, mw, mh);
	if (qa > 0) {
		if (qa_film_w != mw || qa_film_h != mh)
			qa_film_w = mw, qa_film_h = mh, qa_n = 0;
		if ((luma || chroma || left) && qa_n < 24 && nat_log_hook) {
			qa_n++;
			nat_log_hook("natfilm: movie %ux%u draw prims %u depth %d viewport %.0f %.0f %.0f %.0f bound %04x ->%s fitted %d (%.0f %.0f %.0f %.0f); slots%s", mw, mh, prim_count, depth_on, vp[0], vp[1],
				     vp[2], vp[3], g->tex_bound, luma && chroma ? " the movie" : left && !(luma && chroma) ? " a draw after it" : "", r, fit[0], fit[1], fit[2], fit[3], seen);
		}
	}
	return r;
}
