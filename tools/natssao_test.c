// Backend neutral test of the ambient occlusion (src/dx/natssao.h, nd_ssao in natdraw11.c + nat11.c or natdraw12.c + nat12.c) on a real device: a room of flat grey surfaces is drawn with
// the depth the game's camera would give them, the pass goes over it, and the pixels are read back. Windows only.
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/dx/natdraw11.h"
#include "../src/dx/natssao.h"
#include "../src/dx/state11.h"

static int fails;
#define CHECK(c, ...) \
	do { \
		if (!(c)) { \
			fails++; \
			printf("FAIL line %d: ", __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
		} \
	} while (0)

enum { W = 960, H = 540, GREY = 160 };
// the camera: near plane 4 units, half the vertical field of view as a tangent, the world's part of the depth range (the weapon has the part below it), as in the game
#define NEARZ 4.0f
#define TANV 0.478f
#define MINZ 0.0156f

// vs_3_0: dcl_position v0, dcl_position o0, mov o0, v0; ps_3_0: mov oC0, c0
static const uint32_t VS3[] = {0xfffe0300, 0x0200001f, 0x80000000, 0x900f0000, 0x0200001f, 0x80000000, 0xe00f0000, 0x02000001, 0xe00f0000, 0x90e40000, 0x0000ffff};
static const uint32_t PS3[] = {0xffff0300, 0x02000001, 0x800f0800, 0xa0e40000, 0x0000ffff};

static nd_shader *id_shader(void *p) { return p; }
static nd_decl *id_decl(void *p) { return p; }
static nat_image *id_image(void *p) { return p; }
static const nd_ops OPS = {id_shader, id_decl, id_image, NULL};

#ifdef NAT_BACKEND_12
int nd_pipelines_hold(void);
#endif

static nat_device *dev;
static nd *d;
static ng_state g;
static nat_buffer *ib;
static uint32_t *before, *after; // the picture

// where a point of the view (x right, y up, z forward, in world units) lies on the screen, and its depth
static void project(const float v[3], float o[3])
{
	o[0] = v[0] / (v[2] * TANV * ((float)W / H));
	o[1] = v[1] / (v[2] * TANV);
	o[2] = MINZ + (1.0f - MINZ) * (1.0f - NEARZ / v[2]);
}

static void quad(const float v[4][3], int projected, float level)
{
	float p[4][3];
	for (int i = 0; i < 4; i++)
		if (projected)
			memcpy(p[i], v[i], sizeof(p[i]));
		else
			project(v[i], p[i]);
	nat_buffer *vb = nat_buffer_create(dev, sizeof(p), 0, 0, p);
	nd_set_stream(d, 0, vb, 0, 12);
	nd_set_indices(d, ib, 0);
	for (int i = 0; i < 4; i++)
		g.ps_c[0][i] = i < 3 ? level : 1.0f;
	g.ps_dirty[0] |= 1;
	int ok = nd_draw_indexed(d, &g, 0, 0, 2);
#ifdef NAT_BACKEND_12 // (a draw is left out while the workers make its pipeline: again after the wait the present would do)
	for (int i = 0; !ok && i < 3 && nd_pipelines_hold(); i++)
		ok = nd_draw_indexed(d, &g, 0, 0, 2);
#endif
	CHECK(ok, "a surface was not drawn: %s", nd_last_error(d));
	nd_set_stream(d, 0, NULL, 0, 12);
	nat_buffer_destroy(vb);
}

// a room: the back wall 300 units away, the floor 60 units below the camera, the sky above the wall; a post 150 units away, in front of the wall; the weapon at the lower right
static void room(void)
{
	const float black[4] = {0, 0, 0, 1};
	nd_set_targets(d, NULL, NULL);
	nd_set_viewport(d, 0, 0, W, H, 0, 1);
	nd_clear(d, 7, black, 1.0f, 0);
	const float grey = GREY / 255.0f, sky[4][3] = {{-1, 1, 1}, {1, 1, 1}, {-1, -1, 1}, {1, -1, 1}}, weapon[4][3] = {{0.6f, -0.4f, 0.01f}, {1, -0.4f, 0.01f}, {0.6f, -1, 0.005f}, {1, -1, 0.005f}};
	const float wall[4][3] = {{-400, 90, 300}, {400, 90, 300}, {-400, -60, 300}, {400, -60, 300}}, floor_[4][3] = {{-400, -60, 300}, {400, -60, 300}, {-160, -60, 100}, {160, -60, 100}};
	const float post[4][3] = {{-30, 60, 150}, {-20, 60, 150}, {-30, -60, 150}, {-20, -60, 150}};
	quad(sky, 1, grey);
	quad(wall, 0, grey);
	quad(floor_, 0, grey);
	quad(post, 0, grey);
	quad(weapon, 1, grey);
}

static void picture(uint32_t *out)
{
	nat_image_desc id = {NAT_IMAGE_2D, W, H, 1, 1, 21, NAT_RENDER_TARGET, 0};
	nat_image *copy = nat_image_create(dev, &id);
	void *px = NULL;
	unsigned pitch = 0, rows = 0;
	CHECK(copy && nd_stretch(d, NULL, NULL, copy, NULL, 0) && nat_image_download(copy, 0, &px, &pitch, &rows) && px, "the picture could not be read back: %s", nd_last_error(d));
	for (unsigned y = 0; px && y < H; y++)
		memcpy(out + y * W, (char *)px + y * pitch, W * 4);
	free(px);
	if (copy)
		nat_image_destroy(copy);
}

// what is left of the grey (1 = untouched) round the pixel where a point of the view is seen, or round a screen position; `spread` the difference of its brightest and darkest pixel
static float left_at(int x, int y, int n, int *spread)
{
	int lo = 255, hi = 0, sum = 0;
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			const int c = (int)(after[(y + j) * W + x + i] >> 8 & 255);
			sum += c, lo = c < lo ? c : lo, hi = c > hi ? c : hi;
		}
	if (spread)
		*spread = hi - lo;
	return (float)sum / (float)(n * n) / GREY;
}
static float left_of(float x, float y, float z, int *spread)
{
	const float v[3] = {x, y, z};
	float p[3];
	project(v, p);
	return left_at((int)((p[0] * 0.5f + 0.5f) * W) - 2, (int)((0.5f - p[1] * 0.5f) * H) - 2, 4, spread);
}

// a second scene without an end: a wall 70 units away and a floor 25 units below the camera. What must be left of the grey at a pixel is computed here in plain C: the same horizons, but
// along 64 directions in 300 steps, from the two planes themselves and not from the depth picture and its smaller levels
enum { NEAR_WALL = 70, NEAR_FLOOR = 25 };
static void near_corner(void)
{
	const float black[4] = {0, 0, 0, 1}, grey = GREY / 255.0f, wall[4][3] = {{-90, 60, NEAR_WALL}, {90, 60, NEAR_WALL}, {-90, -NEAR_FLOOR, NEAR_WALL}, {90, -NEAR_FLOOR, NEAR_WALL}},
				floor_[4][3] = {{-90, -NEAR_FLOOR, NEAR_WALL}, {90, -NEAR_FLOOR, NEAR_WALL}, {-60, -NEAR_FLOOR, 45}, {60, -NEAR_FLOOR, 45}};
	nd_set_targets(d, NULL, NULL);
	nd_set_viewport(d, 0, 0, W, H, 0, 1);
	nd_clear(d, 7, black, 1.0f, 0);
	quad(wall, 0, grey);
	quad(floor_, 0, grey);
}
static void near_point(double x, double y, double o[3]) // what a place on the screen shows
{
	const double nx = (x / W * 2 - 1) * TANV * W / H, ny = (1 - y / H * 2) * TANV, z = ny < -(double)NEAR_FLOOR / NEAR_WALL ? -NEAR_FLOOR / ny : NEAR_WALL;
	o[0] = nx * z, o[1] = ny * z, o[2] = z;
}
static double dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float near_expected(int x, int y, double radius)
{
	double p[3], v[3], sum = 0;
	near_point(x + 0.5, y + 0.5, p);
	const double n[3] = {0, p[2] < NEAR_WALL - 1e-6, p[2] < NEAR_WALL - 1e-6 ? 0 : -1}, len = sqrt(dot3(p, p)), ppu = 0.5 * H / (TANV * p[2]), rpx = fmin(radius * ppu, 0.3 * H), rr = rpx / ppu;
	for (int i = 0; i < 3; i++)
		v[i] = -p[i] / len;
	for (int s = 0; s < 64; s++) {
		const double phi = (s + 0.5) / 64 * 3.14159265358979, dir[3] = {cos(phi), sin(phi), 0};
		double od[3], ax[3], pn[3], h[2];
		for (int i = 0; i < 3; i++)
			od[i] = dir[i] - dot3(dir, v) * v[i];
		ax[0] = od[1] * v[2] - od[2] * v[1], ax[1] = od[2] * v[0] - od[0] * v[2], ax[2] = od[0] * v[1] - od[1] * v[0];
		const double al = sqrt(dot3(ax, ax));
		for (int i = 0; i < 3; i++)
			ax[i] /= al;
		for (int i = 0; i < 3; i++)
			pn[i] = n[i] - ax[i] * dot3(n, ax);
		const double pl = sqrt(dot3(pn, pn)), cn = fmin(1, fmax(0, dot3(pn, v) / pl)), a = (dot3(od, pn) < 0 ? -1 : 1) * acos(cn);
		for (int side = 0; side < 2; side++) {
			const double sg = side ? -1 : 1, low = cos(a + sg * 3.14159265358979 / 2);
			h[side] = low;
			for (int k = 1; k <= 300; k++) {
				const double qx = x + 0.5 + sg * dir[0] * rpx * k / 300, qy = y + 0.5 - sg * dir[1] * rpx * k / 300;
				double q[3];
				if (qx < 0 || qy < 0 || qx >= W || qy >= H)
					break;
				near_point(qx, qy, q);
				for (int i = 0; i < 3; i++)
					q[i] -= p[i];
				const double l = sqrt(dot3(q, q)), w = fmin(1, fmax(0, (rr - l) / (0.615 * rr)));
				h[side] = fmax(h[side], low + (dot3(q, v) / l - low) * w);
			}
		}
		const double a0 = -acos(h[1]), a1 = acos(h[0]);
		sum += pl * (2 * cn + 2 * (a0 + a1) * sin(a) - cos(2 * a0 - a) - cos(2 * a1 - a)) / 4;
	}
	const double vis = fmin(1, sum / 64), c = (GREY / 255.0) * (GREY / 255.0);
	return (float)fmax(vis, ((vis * (2.0404 * c - 0.3324) + (-4.7951 * c + 0.6417)) * vis + (2.7552 * c + 0.6903)) * vis);
}

static void run(int msaa)
{
	char err[512] = "";
	nat_params p = {.hwnd = CreateWindowA("natssaotest", "natssao test", WS_OVERLAPPEDWINDOW, 50, 50, 300, 300, NULL, NULL, GetModuleHandleA(NULL), NULL), .width = W, .height = H, .msaa = msaa};
	if (!nat_create(&p, &dev, err, sizeof(err))) {
		fails++;
		printf("FAIL create: %s\n", err);
		return;
	}
	const int samples = (int)nat_scene_samples(dev);
	d = nd_create(dev, &OPS);
	nd_shader *vs = nd_shader_create(d, VS3, sizeof(VS3) / 4), *ps = nd_shader_create(d, PS3, sizeof(PS3) / 4);
	const nd_elem el = {0, 0, 2, 0, 0};
	nd_decl *decl = nd_decl_create(&el, 1);
	static const uint16_t idx[6] = {0, 1, 2, 2, 1, 3};
	ib = nat_buffer_create(dev, sizeof(idx), 1, 0, idx);
	ng_init(&g);
	g.vs = vs, g.ps = ps, g.decl = decl, g.words_valid = 1;
	g.word0 = 1u << 27 | 1u << 28 | 1u << 14 | 1u << 11; // write all channels, no culling, alpha test off, blending off
	g.word1 = 1u;                                        // depth write on, the test always passes
	const nd_rect all = {0, 0, W, H}, half = {W / 2, 0, W, H};
	float k[8] = {1.0f, 40.0f, NEARZ, TANV, MINZ, 1.0f, 1500.0f, 3500.0f};
	int spread, spread2;

	room();
	picture(before);
	CHECK((before[(H / 2) * W + W / 2] & 0xffffff) == GREY * 0x010101u, "the room before the pass: %08x", before[(H / 2) * W + W / 2]);
	CHECK(nd_ssao(d, &all, k), "the pass was not drawn: %s", nd_last_error(d));
	picture(after);
	const float wall = left_of(120, 40, 300, &spread), fl = left_of(110, -60, 200, &spread2), corner = left_of(60, -59, 300, NULL), wall10 = left_of(60, -50, 300, NULL), wall25 = left_of(60, -35, 300, NULL),
				floor10 = left_of(60, -60, 290, NULL), beside = left_of(-34, 0, 300, NULL), sky = left_at(W / 2, 8, 4, NULL), weapon = left_at(W * 9 / 10, H * 9 / 10, 4, NULL), foot = left_of(-15, -60, 152, NULL);
	printf("samples %d: wall %.3f (spread %d), floor %.3f (%d), corner %.3f, wall 10 / 25 units up %.3f / %.3f, floor 10 units out %.3f, behind the post %.3f, foot of the post %.3f\n", samples, wall, spread, fl, spread2, corner,
		   wall10, wall25, floor10, beside, foot);
	CHECK(wall > 0.97f && fl > 0.97f, "an open surface must stay as it is");
	CHECK(spread <= 3 && spread2 <= 5, "the pattern of the search is left in an open surface");
	CHECK(corner > 0.3f && corner < 0.85f, "the corner of the wall and the floor must be dark");
	CHECK(corner < wall10 && wall10 < 0.98f && wall25 > 0.98f && floor10 > corner && floor10 < 0.97f, "the darkness must fade away from the corner");
	CHECK(beside > 0.95f, "a post 150 units in front of the wall must not darken it");
	CHECK(foot < fl, "the ground at the foot of the post must be darker than the open floor");
	CHECK(sky == 1.0f && weapon == 1.0f, "the sky (%.3f) and the weapon (%.3f) must stay as they are", sky, weapon);

	room();
	k[0] = 0.5f;
	CHECK(nd_ssao(d, &half, k), "half the picture was not drawn: %s", nd_last_error(d));
	picture(after);
	int touched = 0;
	for (int y = 0; y < H; y++)
		touched += memcmp(before + y * W, after + y * W, W / 2 * 4) != 0;
	CHECK(!touched, "the other half of the split screen must stay as it is: %d rows changed", touched);
	const float c2 = left_of(60, -59, 300, NULL);
	CHECK(c2 > corner + 0.05f && c2 < 0.95f, "half the strength (%.3f) must be lighter than the full one (%.3f)", c2, corner);

	near_corner();
	k[0] = 1.0f;
	CHECK(nd_ssao(d, &all, k), "the near corner was not drawn: %s", nd_last_error(d));
	picture(after);
	float worst = 0, least = 1;
	const int edge = (int)((0.5 + 0.5 * NEAR_FLOOR / (NEAR_WALL * TANV)) * H); // (the row where the wall ends)
	for (int off = -120; off <= 60; off += 10) {
		const int y = edge + off;
		const float got = left_at(W / 2 + 30, y, 4, NULL), want = near_expected(W / 2 + 32, y + 2, 40);
		if (off != 0 && fabsf(got - want) > worst)
			worst = fabsf(got - want);
		if (want < least)
			least = want;
		CHECK(off == 0 || fabsf(got - want) < 0.045f, "%d rows %s the near corner: %.3f of the grey is left, %.3f expected", abs(off), off < 0 ? "above" : "below", got, want);
	}
	printf("samples %d: near corner (row %d): at most %.3f from the expected values, of which the darkest is %.3f\n", samples, edge, worst, least);

	nat_buffer_destroy(ib);
	nd_shader_destroy(vs);
	nd_shader_destroy(ps);
	nd_decl_destroy(decl);
	nd_destroy(d);
	nat_destroy(dev);
	dev = NULL;
	DestroyWindow(p.hwnd);
}

int main(void)
{
	WNDCLASSA wc = {0};
	wc.lpfnWndProc = DefWindowProcA;
	wc.hInstance = GetModuleHandleA(NULL);
	wc.lpszClassName = "natssaotest";
	RegisterClassA(&wc);
	before = calloc(W * H, 4);
	after = calloc(W * H, 4);
	// the levels of the depth image lie apart from each other and inside it
	for (int h = 32; h < 2200; h += 7) {
		int a[4], b[4];
		for (int l = 1; l < SSAO_LEVELS; l++) {
			ssao_level_rect(h * 16 / 9, h, l - 1, a);
			ssao_level_rect(h * 16 / 9, h, l, b);
			CHECK((l == 1 ? b[0] >= a[2] : b[1] >= a[3]) && b[2] <= SSAO_DEPTH_W(h * 16 / 9) && b[3] <= SSAO_DEPTH_H(h), "level %d of a picture %d high", l, h);
		}
	}
	run(0);
	run(4);
	printf(fails ? "%d checks FAILED\n" : "all checks passed\n", fails);
	return fails ? 1 : 0;
}
