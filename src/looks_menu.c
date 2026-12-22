// The fitting room's menu (the looks add-on, src/looks.c), drawn by the DLL over each player's own view (owner, 2026-12-16: "Интерфейс примерочной
// доделывай, чтобы по красоте все было"): a panel at the left of the view with the title and the player's number, a row for the head, the body, the
// first-person hands (where the level has the players' copies of its hands) and (with weapons here) each weapon, the chosen row lit with its arrows, the place in the list, the partner's state, and the keys (a pad player's buttons as the
// game's own hints show them, src/padglyphs.c). While the room is open the level is held and its script time stands, so the script's hud elements could not
// follow the choice; this drawing is this PC's alone, no game state (lockstep-safe in a network game: each PC draws its own player's menu).
// After every cgame draw (native.c cg_draw_hook, main thread): in the split screen once for each player's view, in a network game once for this PC's player.
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game.h"
#include "localize.h"
#include "log.h"
#include "looks.h"
#include "native.h"
#include "netwatch.h"
#include "padglyphs.h"

#ifdef _WIN64
#define REF_TEXTDRAW 0xd2ce0	  // CL_DrawTextPhysical (text, max chars, font, x, y (the baseline), x scale, y scale, colour, style) (chat.c, markers.c)
#define REF_PICDRAW 0x0cd20	  // R_AddCmdDrawStretchPic (x, y, w, h, s0, t0, s1, t1, colour, material): render command 8, 0x38 bytes (material at +8, x y w h
				  // at +0x10, the texture's corners at +0x20, the colour packed at +0x30); NULL material: the default one
#define REF_SCRPLACE 0xdaf10	  // ScreenPlacement *(int local client): realViewportPosition [6..7], realViewportSize [8..9] (the drawn view's own)
#define REF_DB_FIND 0x0ef5d0	  // void *DB_FindXAssetHeader(int type, const char *name)
#define REF_KEY_CATCHERS 0x533cb0 // local client 0's key catchers (0x10: a menu has the keys)
#define FONT_HEIGHT 8 // Font_s: name, pixelHeight, glyphCount, material, glowMaterial, glyphs
#define FONT_COUNT 12
#define FONT_GLYPHS 32
#else // (the same functions and layouts, cdecl; chat.c has them too)
#define REF_TEXTDRAW 0xb8a70
#define REF_PICDRAW 0x10da70
#define REF_SCRPLACE 0x48a30
#define REF_DB_FIND 0x0f6f10
#define REF_KEY_CATCHERS 0x525bb8
#define FONT_HEIGHT 4
#define FONT_COUNT 8
#define FONT_GLYPHS 20
#endif
#define ASSET_MATERIAL 5
#define ASSET_FONT 24
#define GLYPH_SIZE 24 // Glyph: letter (u16, in the font's code page), x0 y0 (s8), dx (u8: the advance), ...
#define STYLE_SHADOWED 3

typedef void (*text_draw_t)(const char *text, int max_chars, void *font, float x, float y, float x_scale, float y_scale, const float *color, int style);
typedef void (*pic_draw_t)(float x, float y, float w, float h, float s0, float t0, float s1, float t1, const float *color, void *material);

static uint8_t *base;
static int ready, failed, pics;
static void *white, *fade; // the materials: plain, and a fade from one side to the other ("gradient_fadein": none when the zones have none)

typedef struct {
	void *font;
	int units;
	uint8_t adv[256];
	const char *name;
} mfont_t;
static mfont_t f_title, f_bold, f_norm;

// a font asset by name; NULL when the database gives another (its default font for a name it does not have)
static void *find_asset(int type, const char *name)
{
	void *a = ((void *(*)(int, const char *))(base + XR(REF_DB_FIND)))(type, name);
	if (!a || !game_mem_readable(a, 0x28))
		return NULL;
	const char *own = *(const char *const *)a;
	return own && game_string_readable(own, 64) && _stricmp(own, name) == 0 ? a : NULL;
}

// the first of the fonts that has the letters of the game's language (the Russian game's fonts are Windows-1251: "П" 0xcf, "я" 0xff)
static int font_load(mfont_t *f, const char *const *names)
{
	const int ru = localize_is_russian();
	for (int i = 0; names[i]; i++) {
		void *a = find_asset(ASSET_FONT, names[i]);
		if (!a)
			continue;
		const int count = *(const int *)((const uint8_t *)a + FONT_COUNT), units = *(const int *)((const uint8_t *)a + FONT_HEIGHT);
		const uint8_t *glyphs = *(const uint8_t *const *)((const uint8_t *)a + FONT_GLYPHS);
		if (!glyphs || count <= 0 || count > 4096 || units <= 0 || !game_mem_readable(glyphs, (size_t)count * GLYPH_SIZE))
			continue;
		memset(f->adv, 0, sizeof(f->adv));
		for (int g = 0; g < count; g++) {
			const uint16_t letter = *(const uint16_t *)(glyphs + (size_t)g * GLYPH_SIZE);
			if (letter < 256)
				f->adv[letter] = glyphs[(size_t)g * GLYPH_SIZE + 4];
		}
		if (ru && (!f->adv[0xcf] || !f->adv[0xff])) {
			log_printf("looks: menu: font %s has no Russian letters", names[i]);
			continue;
		}
		f->font = a, f->units = units, f->name = names[i];
		return 1;
	}
	return 0;
}

static int load(void)
{
	if (ready)
		return 1;
	if (failed)
		return 0;
	base = (uint8_t *)GetModuleHandleA(NULL);
	static const char *const title[] = {"fonts/hudBigFont", "fonts/objectiveFont", "fonts/boldFont", "fonts/normalFont", NULL};
	static const char *const bold[] = {"fonts/boldFont", "fonts/normalFont", NULL};
	static const char *const norm[] = {"fonts/normalFont", "fonts/boldFont", NULL};
	if (!font_load(&f_title, title) || !font_load(&f_bold, bold) || !font_load(&f_norm, norm)) {
		failed = 1;
		log_printf("looks: menu: the game's fonts were not found: no menu is drawn");
		return 0;
	}
	// the picture command's first bytes (MOV RAX,[RSP+0x50]; MOV RCX,[rip+...]; 32 bits: MOV EDX,[...]; PUSH ESI; PUSH EDI): on another build the panel is
	// not drawn, the texts are
#ifdef _WIN64
	static const uint8_t head[] = {0x48, 0x8b, 0x44, 0x24, 0x50, 0x48, 0x8b, 0x0d};
#else
	uint8_t head[] = {0x8b, 0x15, 0, 0, 0, 0, 0x56, 0x57}; // (the variable at 0x1c8bf2c; the iw4x-sp client's exe has it elsewhere)
	const uint32_t var = XV(0x1c8bf2c);
	memcpy(head + 2, &var, 4);
#endif
	pics = memcmp(base + XR(REF_PICDRAW), head, sizeof(head)) == 0;
	white = pics ? find_asset(ASSET_MATERIAL, "white") : NULL;
	fade = pics ? find_asset(ASSET_MATERIAL, "gradient_fadein") : NULL;
	pics = pics && white;
	ready = 1;
	log_printf("looks: menu: fonts %s, %s, %s (%d, %d, %d units high); %s%s", f_title.name, f_bold.name, f_norm.name, f_title.units, f_bold.units, f_norm.units,
		   pics ? "the panel drawn with the \"white\" material" : "no panel (the picture command or \"white\" is not there)", fade ? ", fades with \"gradient_fadein\"" : "");
	return 1;
}

// ---- drawing, in the view's real pixels

static float alpha_all; // the menu's fade in

static void rect(float x, float y, float w, float h, float r, float g, float b, float a)
{
	if (!pics || a <= 0.0f || w <= 0.0f || h <= 0.0f)
		return;
	const float c[4] = {r, g, b, a * alpha_all};
	((pic_draw_t)(void *)(base + XR(REF_PICDRAW)))(x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, c, white);
}

// a band that fades out to the right ("gradient_fadein" is clear at its left, s 0, and full at its right: drawn mirrored); plain when there is none
static void band(float x, float y, float w, float h, float r, float g, float b, float a)
{
	if (!pics || a <= 0.0f)
		return;
	if (!fade) {
		rect(x, y, w, h, r, g, b, a * 0.6f);
		return;
	}
	const float c[4] = {r, g, b, a * alpha_all};
	((pic_draw_t)(void *)(base + XR(REF_PICDRAW)))(x, y, w, h, 1.0f, 0.0f, 0.0f, 1.0f, c, fade);
}

static int is_marker(const char *s)
{
	return (unsigned char)s[0] == 0x1b && s[1] >= 'a' && s[1] <= 'z';
}

// a text's width in pixels at px pixels high (a pad button's marker: its picture, ~1.2 of the height, src/padglyphs.c ICON_SIZE)
static float width(const mfont_t *f, const char *s, float px)
{
	const float scale = px / (float)f->units;
	float w = 0.0f;
	for (; *s; s++) {
		if (s[0] == '^' && s[1] >= '0' && s[1] <= '9') {
			s++;
			continue;
		}
		if (is_marker(s)) {
			w += px * 1.2f;
			s++;
			continue;
		}
		w += f->adv[(unsigned char)*s] * scale;
	}
	return w;
}

static void text(const mfont_t *f, const char *s, float x, float y, float px, float r, float g, float b, float a)
{
	if (!s || !s[0] || a <= 0.0f)
		return;
	const float c[4] = {r, g, b, a * alpha_all}, scale = px / (float)f->units;
	((text_draw_t)(void *)(base + XR(REF_TEXTDRAW)))(s, 0x7fffffff, f->font, x, y, scale, scale, c, STYLE_SHADOWED);
}

// a text cut to `room` pixels, "..." at its end when it was longer
static void fit(const mfont_t *f, const char *s, float px, float room, char *out, int size)
{
	lstrcpynA(out, s, size);
	if (width(f, out, px) <= room)
		return;
	const float dots = width(f, "...", px);
	int n = (int)strlen(out);
	while (n > 0 && width(f, out, px) + dots > room)
		out[--n] = 0;
	while (n > 0 && out[n - 1] == ' ')
		out[--n] = 0;
	if (n + 4 <= size)
		memcpy(out + n, "...", 4);
}

// capitals in the game's code page (Windows-1251 in the Russian game, 1252 in the others)
static void upper(char *s)
{
	const int ru = localize_is_russian();
	for (; *s; s++) {
		const unsigned char c = (unsigned char)*s;
		if (c >= 'a' && c <= 'z')
			*s = (char)(c - 32);
		else if (c >= 0xe0 && (ru || (c != 0xf7 && c != 0xff)))
			*s = (char)(c - 32);
		else if (ru && c == 0xb8) // (ё)
			*s = (char)0xa8;
	}
}

static const char *mod_text(const char *name, const char *english)
{
	const char *t = localize_mod_text(name);
	return t && t[0] ? t : english;
}

// the key bound to a command as the game's hints show it: a letter in capitals, or a pad player's button marker (a picture when drawn)
static void key_of(const char *cmd, char *out, int size)
{
	out[0] = 0;
	if (!padglyphs_key(0, cmd, out, size))
		return;
	if (!is_marker(out) && strlen(out) <= 2)
		upper(out);
}

// a key cap: a plain key's name on a small plate, a pad button's picture as it is. Returns its width.
static float key_cap(const char *key, float x, float base_y, float px)
{
	if (!key[0])
		return 0.0f;
	if (is_marker(key)) {
		text(&f_bold, key, x, base_y + px * 0.18f, px * 1.1f, 1.0f, 1.0f, 1.0f, 1.0f);
		return px * 1.1f * 1.2f;
	}
	const float tw = width(&f_bold, key, px * 0.82f), h = px * 1.45f, w = tw + px * 0.9f > h ? tw + px * 0.9f : h;
	const float top = base_y - px * 1.12f;
	rect(x, top, w, h, 1.0f, 1.0f, 1.0f, 0.16f);
	rect(x, top + h - px * 0.1f, w, px * 0.1f, 1.0f, 1.0f, 1.0f, 0.28f);
	text(&f_bold, key, x + (w - tw) * 0.5f, base_y - px * 0.04f, px * 0.82f, 1.0f, 1.0f, 1.0f, 1.0f);
	return w;
}

// ---- the menu

static int menu_open(void)
{
	return (*(volatile unsigned *)(base + XR(REF_KEY_CATCHERS)) & 0x10) != 0;
}

static struct {
	DWORD open_at, last_at, nudge_at, ready_at;
	float hl_y;
	int row_was, nudge_dir, nudge_row, state_was, index_was[LOOKS_MENU_ROWS];
} st[2];

#define ACC_R 1.0f // the accent: a warm amber (the game's own yellow, softer)
#define ACC_G 0.76f
#define ACC_B 0.26f
#define OK_R 0.45f // ready: green
#define OK_G 0.86f
#define OK_B 0.42f

static void draw_menu(int seat, const looks_menu_t *m)
{
	// the view: in the split screen each player's frame draws from his view's top left corner, its size his half; else the screen's placement
	float vx = 0.0f, vy = 0.0f, vw, vh;
	const int split = native_split_active();
	if (!split || !native_split_view_px(seat, &vw, &vh)) {
		const float *pl = ((const float *(*)(int))(base + XR(REF_SCRPLACE)))(0);
		if (!pl || !game_mem_readable(pl, 10 * sizeof(float)))
			return;
		vx = pl[6], vy = pl[7], vw = pl[8], vh = pl[9];
	}
	if (vw < 200.0f || vh < 120.0f)
		return;
	const DWORD now = GetTickCount();
	if (!st[seat].open_at || now - st[seat].last_at > 1000) { // (a room just opened: the menu fades in, the light on its row)
		st[seat].open_at = now, st[seat].hl_y = -1.0f, st[seat].row_was = m->row, st[seat].nudge_at = 0, st[seat].state_was = m->state, st[seat].ready_at = 0;
		for (int r = 0; r < LOOKS_MENU_ROWS; r++)
			st[seat].index_was[r] = m->index[r];
	}
	const float dt = (float)(now - st[seat].last_at) / 1000.0f;
	st[seat].last_at = now;
	const float t_open = (float)(now - st[seat].open_at) / 220.0f;
	alpha_all = t_open >= 1.0f ? 1.0f : t_open * t_open * (3.0f - 2.0f * t_open);
	// a changed value: its arrow nudges that way; a change of the row: the light slides there
	for (int r = 0; r < m->rows; r++)
		if (m->index[r] != st[seat].index_was[r]) {
			const int n = m->count[r] + 1, d = ((m->index[r] - st[seat].index_was[r]) % n + n) % n;
			st[seat].nudge_dir = d <= n / 2 ? 1 : -1, st[seat].nudge_row = r, st[seat].nudge_at = now;
			st[seat].index_was[r] = m->index[r];
		}
	if (m->state == 2 && st[seat].state_was != 2)
		st[seat].ready_at = now;
	st[seat].state_was = m->state;

	// sizes in units of a 720 rows high view (the split screen's half: larger, it has the width for it); the panel at most 36% of a whole screen's width
	const float u = vh / 720.0f * (split ? 1.4f : 1.0f);
	const float pw = vw * (split ? 0.42f : 0.36f) < 540.0f * u ? vw * (split ? 0.42f : 0.36f) : 540.0f * u;
	const float x0 = vx + (vw * 0.035f > 30.0f * u ? vw * 0.035f : 30.0f * u);
	const float head_h = 48.0f * u, pad = 10.0f * u, row_h = 58.0f * u, status_h = 40.0f * u, foot_h = m->state == 1 ? 46.0f * u : 0.0f;
	const float total = head_h + pad + m->rows * row_h + pad + status_h + foot_h + pad;
	const float y0 = vy + (vh - total) * 0.46f;
	const float tx = x0 + 32.0f * u, right = x0 + pw - 22.0f * u;
	char buf[256], cut[256];

	// the panel: a dark header, a lighter body, a frame of shadow
	rect(x0 - 2.0f * u, y0 - 2.0f * u, pw + 4.0f * u, total + 4.0f * u, 0.0f, 0.0f, 0.0f, 0.28f);
	rect(x0, y0, pw, head_h, 0.015f, 0.017f, 0.02f, 0.9f);
	rect(x0, y0 + head_h, pw, total - head_h, 0.03f, 0.035f, 0.04f, 0.74f);
	rect(x0, y0, 5.0f * u, head_h, ACC_R, ACC_G, ACC_B, 1.0f);
	band(x0, y0 + head_h - 2.0f * u, pw, 2.0f * u, ACC_R, ACC_G, ACC_B, 0.9f);
	lstrcpynA(buf, mod_text("MW2COOP_LOOKS_TITLE", "Fitting room"), sizeof(buf));
	upper(buf);
	text(&f_title, buf, tx, y0 + head_h * 0.5f + 9.0f * u, 25.0f * u, 1.0f, 1.0f, 1.0f, 1.0f);
	snprintf(buf, sizeof(buf), "%s %d", mod_text("MW2COOP_LOOKS_PLAYER", "Player"), seat + 1);
	upper(buf);
	text(&f_bold, buf, right - width(&f_bold, buf, 14.0f * u), y0 + head_h * 0.5f + 5.0f * u, 14.0f * u, ACC_R, ACC_G, ACC_B, 1.0f);

	// the rows: a label in capitals with the place in its list, the value under it; the chosen row lit, with its arrows
	static const char *const labels[5] = {"MW2COOP_LOOKS_HEAD", "MW2COOP_LOOKS_BODY", "MW2COOP_LOOKS_HANDS", "MW2COOP_LOOKS_PRIMARY", "MW2COOP_LOOKS_SECONDARY"};
	static const char *const english[5] = {"Head", "Body", "First-person hands", "Primary weapon", "Secondary weapon"};
	const float rows_y = y0 + head_h + pad, choosing = m->state == 1 ? 1.0f : 0.0f;
	const float target = rows_y + m->row * row_h;
	if (st[seat].hl_y < 0.0f)
		st[seat].hl_y = target;
	st[seat].hl_y += (target - st[seat].hl_y) * (dt * 22.0f > 1.0f ? 1.0f : dt * 22.0f);
	if (choosing > 0.0f) {
		band(x0, st[seat].hl_y + 2.0f * u, pw, row_h - 4.0f * u, ACC_R, ACC_G, ACC_B, 0.30f);
		rect(x0, st[seat].hl_y + 2.0f * u, 5.0f * u, row_h - 4.0f * u, ACC_R, ACC_G, ACC_B, 1.0f);
	}
	for (int r = 0; r < m->rows; r++) {
		const float top = rows_y + r * row_h;
		const int on = r == m->row && choosing > 0.0f;
		const float dim = m->state == 2 ? 0.5f : 1.0f;
		const int kind = m->kind[r] >= 0 && m->kind[r] < 5 ? m->kind[r] : 0;
		lstrcpynA(buf, mod_text(labels[kind], english[kind]), sizeof(buf));
		upper(buf);
		if (on)
			text(&f_bold, buf, tx, top + 21.0f * u, 13.0f * u, ACC_R, ACC_G, ACC_B, 1.0f);
		else
			text(&f_bold, buf, tx, top + 21.0f * u, 13.0f * u, 0.62f, 0.64f, 0.66f, dim);
		const float label_w = width(&f_bold, buf, 13.0f * u);
		if (m->index[r] > 0)
			snprintf(buf, sizeof(buf), "%d / %d", m->index[r], m->count[r]);
		else
			snprintf(buf, sizeof(buf), "- / %d", m->count[r]);
		const float place_w = width(&f_norm, buf, 13.0f * u);
		text(&f_norm, buf, right - place_w, top + 21.0f * u, 13.0f * u, 0.6f, 0.62f, 0.64f, dim);
		if (m->later[r]) { // hands this PC has not built yet (looks.c, hands_later): the mission's own are worn until the next level load builds them
			const float nx = tx + label_w + 10.0f * u;
			fit(&f_norm, mod_text("MW2COOP_LOOKS_LATER", "from the next level load"), 13.0f * u, right - place_w - 10.0f * u - nx, cut, sizeof(cut));
			text(&f_norm, cut, nx, top + 21.0f * u, 13.0f * u, 0.95f, 0.78f, 0.35f, dim);
		}
		fit(&f_bold, m->value[r], 20.0f * u, right - tx - 10.0f * u, cut, sizeof(cut));
		text(&f_bold, cut, tx, top + 46.0f * u, 20.0f * u, on ? 1.0f : 0.88f, on ? 1.0f : 0.89f, on ? 1.0f : 0.9f, dim);
		if (on) { // the arrows, the one of the last step nudged its way for 160 ms
			float nl = 0.0f, nr = 0.0f;
			const DWORD since = now - st[seat].nudge_at;
			if (st[seat].nudge_at && st[seat].nudge_row == r && since < 160) {
				const float k = (1.0f - (float)since / 160.0f) * 5.0f * u;
				if (st[seat].nudge_dir < 0)
					nl = -k;
				else
					nr = k;
			}
			text(&f_bold, "<", x0 + 13.0f * u + nl, top + 46.0f * u, 20.0f * u, ACC_R, ACC_G, ACC_B, 1.0f);
			text(&f_bold, ">", right + 6.0f * u + nr, top + 46.0f * u, 20.0f * u, ACC_R, ACC_G, ACC_B, 1.0f);
		}
	}

	// the state: ready (a green band), or the partner's
	const float sy = rows_y + m->rows * row_h + pad;
	const float pulse = 0.55f + 0.45f * (float)sin((double)(now % 100000) / 1000.0 * 4.0);
	if (m->state == 2) {
		const float t = st[seat].ready_at ? (float)(now - st[seat].ready_at) / 250.0f : 1.0f, in = t >= 1.0f ? 1.0f : t;
		band(x0, sy, pw, status_h, OK_R, OK_G, OK_B, 0.32f * in);
		rect(x0, sy, 5.0f * u, status_h, OK_R, OK_G, OK_B, in);
		lstrcpynA(buf, mod_text("MW2COOP_LOOKS_READY", "Ready"), sizeof(buf));
		upper(buf);
		text(&f_bold, buf, tx, sy + status_h * 0.5f + 6.0f * u, 17.0f * u, OK_R, OK_G, OK_B, in);
		const float w = width(&f_bold, buf, 17.0f * u);
		if (m->partner == 1) {
			snprintf(cut, sizeof(cut), "%s...", mod_text("MW2COOP_LOOKS_WAITING", "waiting for your partner"));
			text(&f_norm, cut, tx + w + 14.0f * u, sy + status_h * 0.5f + 6.0f * u, 16.0f * u, 0.86f, 0.88f, 0.9f, in * (0.7f + 0.3f * pulse));
		}
	} else if (m->partner) {
		const int ok = m->partner == 2;
		const float d = 9.0f * u;
		rect(tx, sy + (status_h - d) * 0.5f, d, d, ok ? OK_R : ACC_R, ok ? OK_G : ACC_G, ok ? OK_B : ACC_B, ok ? 1.0f : pulse);
		const char *s = ok ? mod_text("MW2COOP_LOOKS_PARTNER_READY", "Your partner is ready") : mod_text("MW2COOP_LOOKS_PARTNER_CHOOSING", "Your partner is choosing");
		text(&f_norm, s, tx + d + 12.0f * u, sy + status_h * 0.5f + 6.0f * u, 16.0f * u, 0.8f, 0.82f, 0.85f, 1.0f);
	}

	// the keys: the row, the choice, ready
	if (m->state == 1) {
		const float fy = sy + status_h, kb = fy + foot_h * 0.5f + 9.0f * u, kp = 15.0f * u;
		rect(x0 + 18.0f * u, fy + 2.0f * u, pw - 36.0f * u, 1.0f * u > 1.0f ? 1.0f * u : 1.0f, 1.0f, 1.0f, 1.0f, 0.12f);
		char k1[64], k2[64];
		float x = tx;
		static const char *const pairs[3][2] = {{"+forward", "+back"}, {"+moveleft", "+moveright"}, {"+activate", NULL}};
		static const char *const words[3] = {"MW2COOP_LOOKS_KEY_ROW", "MW2COOP_LOOKS_KEY_CHANGE", "MW2COOP_LOOKS_KEY_READY"};
		static const char *const words_en[3] = {"Row", "Change", "Done"};
		for (int i = 0; i < 3; i++) {
			key_of(pairs[i][0], k1, sizeof(k1));
			k2[0] = 0;
			if (pairs[i][1])
				key_of(pairs[i][1], k2, sizeof(k2));
			if (!k1[0] && !k2[0])
				continue;
			x += key_cap(k1, x, kb, kp);
			if (k2[0] && strcmp(k1, k2)) // (a pad's stick: both directions are one picture)
				x += 4.0f * u + key_cap(k2, x + 4.0f * u, kb, kp);
			const char *w = mod_text(words[i], words_en[i]);
			text(&f_norm, w, x + 8.0f * u, kb, 15.0f * u, 0.82f, 0.84f, 0.86f, 1.0f);
			x += 8.0f * u + width(&f_norm, w, 15.0f * u) + 26.0f * u;
		}
	}
	static int logged[2];
	if (!logged[seat]++)
		log_printf("looks: menu: player %d's drawn in a view at %.0f %.0f, %.0fx%.0f (%s), the panel %.0fx%.0f at %.0f %.0f", seat + 1, vx, vy, vw, vh,
			   split ? "the split screen" : "this PC's", pw, total, x0, y0);
}

void looks_menu_draw_view(int seat)
{
	if (!looks_active())
		return;
	looks_menu_t m;
	if (!looks_menu_get(seat, &m)) {
		st[seat].open_at = 0;
		return;
	}
	if (!load())
		return;
	if (menu_open()) {
		st[seat].last_at = GetTickCount();
		return;
	}
	draw_menu(seat, &m);
}
// after a cgame draw: in a network game this PC's player's menu (in the split screen native.c draws each player's in his own frame while his context is live,
// looks_menu_draw_view: the keys a text names are his, a pad's buttons for a pad player)
void looks_menu_draw(void)
{
	if (!looks_active() || native_split_active())
		return;
	looks_menu_draw_view(netwatch_this_pc_hosts() ? 0 : 1);
}
