#pragma once
// MW2COOP_NATIVE11=1: the native renderer in place of the game's Direct3D 9 back end (see natboot.c).
void natboot_install(void);
void *natboot_trap_device(void);
// 1 when the native renderer is on (MW2COOP_NATIVE11): the mod's own users of the game's Direct3D 9 textures and device (fonts atlas, screenshots, ...) must stay off then
#ifdef _WIN64
int natboot_active(void);
// QA / the console command !shot: the next presented frame goes to <game>\mw2coop\shots\<name>.bmp (name already cleaned)
void natboot_shot(const char *name);
// FSR 3 / DLSS with a crisp HUD (native Direct3D 12): begin upscales the view's 3D picture (view 0, or 1 for the split screen's second player; rect = its rectangle in the game's
// pixels) and points the 2D draws at the output-size image (1 when it did), end puts the targets back. View -1 (rect NULL): the frame's global 2D list (the menus, natframe2.c)
int natboot_hud_begin(int view, const long rect[4]);
void natboot_hud_end(void);
// the cinematic look (src/cinema.c) over rect (left, top, right, bottom in the game's screen pixels) of the picture the 2D draws into; 1 when drawn
int natboot_grade(const long rect[4], const float k[12]);
// SSAO over rect of the scene (k: strength, radius, near plane, tan(vfov / 2), the world depth range, fade start and end); 1 when drawn
int natboot_ssao(const long rect[4], const float k[8]);
// textures of the active native renderer for the mod's own code (src/modtex.c)
void *natboot_tex_create(unsigned w, unsigned h, unsigned levels, unsigned d3dfmt);
int natboot_tex_upload(void *img, unsigned level, const void *data, unsigned pitch);
int natboot_tex_download(void *img, unsigned level, void **out, unsigned *pitch, unsigned *rows);
int natboot_tex_info(void *img, unsigned *w, unsigned *h, unsigned *levels, unsigned *max_size, unsigned *fmt);
void natboot_tex_release(void *img);
#else
static inline int natboot_active(void) { return 0; } // the native renderer is 64-bit only
static inline void natboot_shot(const char *name) { (void)name; }
static inline int natboot_hud_begin(int view, const long rect[4]) { (void)view; (void)rect; return 0; }
static inline void natboot_hud_end(void) {}
static inline int natboot_grade(const long rect[4], const float k[12]) { (void)rect; (void)k; return 0; }
static inline int natboot_ssao(const long rect[4], const float k[8]) { (void)rect; (void)k; return 0; }
static inline void *natboot_tex_create(unsigned w, unsigned h, unsigned levels, unsigned d3dfmt) { (void)w; (void)h; (void)levels; (void)d3dfmt; return 0; }
static inline int natboot_tex_upload(void *img, unsigned level, const void *data, unsigned pitch) { (void)img; (void)level; (void)data; (void)pitch; return 0; }
static inline int natboot_tex_download(void *img, unsigned level, void **out, unsigned *pitch, unsigned *rows) { (void)img; (void)level; (void)out; (void)pitch; (void)rows; return 0; }
static inline int natboot_tex_info(void *img, unsigned *w, unsigned *h, unsigned *levels, unsigned *max_size, unsigned *fmt) { (void)img; (void)w; (void)h; (void)levels; (void)max_size; (void)fmt; return 0; }
static inline void natboot_tex_release(void *img) { (void)img; }
#endif
