/* The controls and screen panels (see ctlpanel.h).
 *
 * Drawn by the CPU into a plain RGB565 picture that's copied to the bottom screen when something
 * changes, so it costs no GPU time and nothing at all while it's closed. All of its memory is
 * allocated when it opens and freed when it closes. */
#include "ctlpanel.h"

#include <3ds.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "controls.h"
#include "host.h"
#include "loadscreen.h"
#include "log.h"
#include "padart_bin.h"
#include "screenshot.h"
#include "stb_truetype.h"

#define W 320
#define H 240
#define COL(r, g, b) (u16)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))

#define C_BG      COL(24, 27, 34)
#define C_BAR     COL(36, 41, 51)
#define C_KEY     COL(50, 56, 69)
#define C_KEY_ON  COL(30, 92, 110)
#define C_LINE    COL(88, 97, 116)
#define C_LINE_ON COL(86, 196, 214)
#define C_TEXT    COL(232, 236, 242)
#define C_DIM     COL(150, 158, 174)
#define C_ACCENT  COL(255, 208, 92)
#define C_RED     COL(196, 66, 66)
#define C_WHITE   COL(255, 255, 255)
#define C_BLACK   COL(0, 0, 0)

typedef struct { int x, y, w, h; } Rect;

static u16* canvas;   /* W x H, row by row */

/* ---------------------------------------------------------------- drawing */

static inline void px(int x, int y, u16 c)
{
	if ((unsigned)x < W && (unsigned)y < H) canvas[y * W + x] = c;
}

static inline void blend(int x, int y, u16 c, int a)
{
	if ((unsigned)x >= W || (unsigned)y >= H) return;
	u16* p = &canvas[y * W + x];
	int r = *p >> 11, g = (*p >> 5) & 63, b = *p & 31;
	r += ((c >> 11) - r) * a / 255;
	g += (((c >> 5) & 63) - g) * a / 255;
	b += ((c & 31) - b) * a / 255;
	*p = (u16)(r << 11 | g << 5 | b);
}

static void fill(int x, int y, int w, int h, u16 c)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++) px(i, j, c);
}

/* A box with a 1-pixel border and clipped corners. */
static void box(Rect r, u16 inside, u16 border)
{
	fill(r.x + 1, r.y, r.w - 2, 1, border);
	fill(r.x + 1, r.y + r.h - 1, r.w - 2, 1, border);
	fill(r.x, r.y + 1, 1, r.h - 2, border);
	fill(r.x + r.w - 1, r.y + 1, 1, r.h - 2, border);
	fill(r.x + 1, r.y + 1, r.w - 2, r.h - 2, inside);
}

static void dim_all(void)
{
	for (int i = 0; i < W * H; i++) canvas[i] = (canvas[i] >> 1) & 0x7BEF;
}

/* dir: 0 up, 1 down, 2 left, 3 right; a filled triangle centred on (cx, cy), r pixels from centre to tip. */
static void arrow(int cx, int cy, int r, int dir, u16 c)
{
	for (int i = 0; i <= r; i++)
		for (int j = -i; j <= i; j++)
		{
			int along = i - r / 2;
			switch (dir)
			{
			case 0: px(cx + j, cy + along, c); break;
			case 1: px(cx + j, cy - along, c); break;
			case 2: px(cx + along, cy + j, c); break;
			default: px(cx - along, cy + j, c); break;
			}
		}
}

/* ---------------------------------------------------------------- text */

/* ASCII glyphs at the three sizes used, kept while the panel is open. */
enum { F_SMALL, F_MEDIUM, F_LARGE, F_COUNT };
static const float font_px[F_COUNT] = { 10, 13, 16 };
typedef struct { u8* bm; s16 w, h, xo, yo; float adv; bool ready; } Glyph;
static Glyph (*glyphs)[95];
static stbtt_fontinfo font;
static float font_scale[F_COUNT];
static int font_up[F_COUNT];

static bool text_open(void)
{
	glyphs = calloc(F_COUNT, sizeof(*glyphs));
	if (!glyphs || !stbtt_InitFont(&font, host_font, stbtt_GetFontOffsetForIndex(host_font, 0))) return false;
	for (int f = 0; f < F_COUNT; f++)
	{
		int x0, y0, x1, y1;
		font_scale[f] = stbtt_ScaleForMappingEmToPixels(&font, font_px[f]);
		stbtt_GetCodepointBitmapBox(&font, 'H', font_scale[f], font_scale[f], &x0, &y0, &x1, &y1);
		font_up[f] = -y0;   /* capital height: text is placed by the box its capitals fill */
	}
	return true;
}

static void text_close(void)
{
	if (glyphs)
		for (int f = 0; f < F_COUNT; f++)
			for (int i = 0; i < 95; i++)
				if (glyphs[f][i].bm) stbtt_FreeBitmap(glyphs[f][i].bm, NULL);
	free(glyphs);
	glyphs = NULL;
}

static Glyph* glyph(int f, char ch)
{
	if (ch < 32 || ch > 126) ch = '?';
	Glyph* g = &glyphs[f][ch - 32];
	if (!g->ready)
	{
		int w = 0, h = 0, xo = 0, yo = 0, adv, lsb;
		g->bm = stbtt_GetCodepointBitmap(&font, font_scale[f], font_scale[f], ch, &w, &h, &xo, &yo);
		stbtt_GetCodepointHMetrics(&font, ch, &adv, &lsb);
		g->w = w; g->h = h; g->xo = xo; g->yo = yo;
		g->adv = adv * font_scale[f];
		g->ready = true;
	}
	return g;
}

static int text_w(int f, const char* s)
{
	float w = 0;
	for (; *s; s++) w += glyph(f, *s)->adv;
	return (int)(w + 0.5f);
}

/* (x, y) is the top left of the capitals. */
static void text(int f, int x, int y, const char* s, u16 c)
{
	float pen = x;
	for (; *s; s++)
	{
		Glyph* g = glyph(f, *s);
		int gx = (int)(pen + 0.5f) + g->xo, gy = y + font_up[f] + g->yo;
		for (int j = 0; g->bm && j < g->h; j++)
			for (int i = 0; i < g->w; i++)
			{
				/* Thin strokes fade out at these sizes, so push the coverage up a little. */
				int a = g->bm[j * g->w + i] * 5 / 4;
				if (a) blend(gx + i, gy + j, c, a > 255 ? 255 : a);
			}
		pen += g->adv;
	}
}

static void text_mid(int f, Rect r, const char* s, u16 c)
{
	text(f, r.x + (r.w - text_w(f, s)) / 2, r.y + (r.h - font_up[f]) / 2, s, c);
}

/* ---------------------------------------------------------------- button names */

static bool is_direction(int b) { return b >= BTN_DUP; }

/* A short picture of one button: its name, or a letter (D-pad, O = Circle Pad, C-stick) and an arrow. */
static int badge_w(int b)
{
	return text_w(F_SMALL, button_short_name(b)) + (is_direction(b) ? 7 : 0);
}

static void badge(int x, int y, int b, u16 c)
{
	const char* s = button_short_name(b);
	text(F_SMALL, x, y, s, c);
	if (is_direction(b)) arrow(x + text_w(F_SMALL, s) + 3, y + font_up[F_SMALL] / 2, 3, (b - BTN_DUP) & 3, c);
}

/* As many of a set's buttons as fit in max_w pixels, centred on cx; a + if there are more. */
static void badges(int cx, int y, int max_w, u32 set, u16 c)
{
	int list[BTN_COUNT], n = 0, shown = 0, w = 0;
	for (int b = 0; b < BTN_COUNT; b++) if (set & BIT(b)) list[n++] = b;
	for (; shown < n; shown++)
	{
		int bw = badge_w(list[shown]) + (shown ? 3 : 0), more = shown + 1 < n ? 6 : 0;
		if (shown && w + bw + more > max_w) break;
		w += bw;
	}
	if (shown < n) w += 6;
	int x = cx - w / 2;
	for (int i = 0; i < shown; i++)
	{
		badge(x, y, list[i], c);
		x += badge_w(list[i]) + 3;
	}
	if (shown < n) text(F_SMALL, x - 2, y, "+", c);
}

/* ---------------------------------------------------------------- layout */

#define HEAD_H  26
#define FOOT_Y  212
#define ROW_Y   31
#define ROW_H   30

static const Rect tab_rect[CTL_MODE_COUNT] = { { 2, 2, 104, 23 }, { 108, 2, 124, 23 } };
static const char* const tab_name[CTL_MODE_COUNT] = { "Keyboard", "Xbox controller" };
static const Rect close_rect = { 288, 2, 30, 23 };
static const Rect page_rect = { 2, FOOT_Y + 3, 76, 23 }, reset_rect = { 252, FOOT_Y + 3, 66, 23 };

/* The controller picture, and the list of inputs on each side of it. */
#define ART_W 164
#define ART_H 116
#define ART_X 78
#define ART_Y 40
#define LIST_ROWS 12
#define LIST_H 15
#define LIST_W 74
static const struct { u8 input; const char* label; s8 arrow; } pad_list[2][LIST_ROWS] =
{
	{ { XB_LT, "LT", -1 }, { XB_LB, "LB", -1 }, { XB_LUP, "LS", 0 }, { XB_LDOWN, "LS", 1 }, { XB_LLEFT, "LS", 2 }, { XB_LRIGHT, "LS", 3 },
	  { XB_LS, "LS in", -1 }, { XB_DUP, "Pad", 0 }, { XB_DDOWN, "Pad", 1 }, { XB_DLEFT, "Pad", 2 }, { XB_DRIGHT, "Pad", 3 }, { XB_BACK, "Back", -1 } },
	{ { XB_RT, "RT", -1 }, { XB_RB, "RB", -1 }, { XB_Y, "Y", -1 }, { XB_X, "X", -1 }, { XB_B, "B", -1 }, { XB_A, "A", -1 },
	  { XB_RUP, "RS", 0 }, { XB_RDOWN, "RS", 1 }, { XB_RLEFT, "RS", 2 }, { XB_RRIGHT, "RS", 3 }, { XB_RS, "RS in", -1 }, { XB_START, "Start", -1 } },
};

/* Where the inputs are on the picture (tools/make_pad_art.py): centre and half size. */
static const struct { u8 input; s16 x, y; s8 rx, ry; } pad_spots[] =
{
	{ XB_LT, 36, 8, 12, 6 }, { XB_RT, 128, 8, 12, 6 }, { XB_LB, 36, 20, 18, 5 }, { XB_RB, 128, 20, 18, 5 },
	{ XB_A, 126, 58, 6, 6 }, { XB_B, 137, 47, 6, 6 }, { XB_X, 115, 47, 6, 6 }, { XB_Y, 126, 36, 6, 6 },
	{ XB_BACK, 71, 47, 5, 5 }, { XB_START, 93, 47, 5, 5 }, { XB_LS, 38, 47, 5, 5 }, { XB_RS, 102, 69, 5, 5 },
	{ XB_DUP, 62, 61, 4, 4 }, { XB_DDOWN, 62, 77, 4, 4 }, { XB_DLEFT, 54, 69, 4, 4 }, { XB_DRIGHT, 70, 69, 4, 4 },
	{ XB_LUP, 38, 38, 5, 4 }, { XB_LDOWN, 38, 56, 5, 4 }, { XB_LLEFT, 29, 47, 4, 5 }, { XB_LRIGHT, 47, 47, 4, 5 },
	{ XB_RUP, 102, 60, 5, 4 }, { XB_RDOWN, 102, 78, 5, 4 }, { XB_RLEFT, 93, 69, 4, 5 }, { XB_RRIGHT, 111, 69, 4, 5 },
};

static int page;              /* keyboard page shown */

static bool inside(Rect r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

static Rect key_rect(const KeyDef* k)
{
	if (k->page == 0)
	{
		int x0 = 2 + k->x * 316 / 60, x1 = 2 + (k->x + k->w) * 316 / 60;
		return (Rect){ x0, ROW_Y + k->y * ROW_H, x1 - x0 - 1, ROW_H - 2 };
	}
	int x0 = 4 + k->x * 39 / 4, x1 = 4 + (k->x + k->w) * 39 / 4;
	return (Rect){ x0, ROW_Y + k->y * 36, x1 - x0 - 2, 34 };
}

static Rect list_rect(int side, int row) { return (Rect){ side ? W - LIST_W - 2 : 2, HEAD_H + 4 + row * LIST_H, LIST_W, LIST_H - 1 }; }

/* ---------------------------------------------------------------- main view */

static void draw_button_box(Rect r, const char* s, u16 c) { box(r, c, C_LINE); text_mid(F_SMALL, r, s, C_TEXT); }

static void draw_keyboard(void)
{
	for (int i = 0; i < control_key_count; i++)
	{
		const KeyDef* k = &control_keys[i];
		if (k->page != page) continue;
		Rect r = key_rect(k);
		u32 set = controls_get(CTL_KEYBOARD, i);
		box(r, set ? C_KEY_ON : C_KEY, set ? C_LINE_ON : C_LINE);
		Rect top = r;
		if (set) top.h = r.h / 2 + 1;
		int dir = k->vk == 0x26 ? 0 : k->vk == 0x28 ? 1 : k->vk == 0x25 ? 2 : k->vk == 0x27 ? 3 : -1;
		u16 tc = set ? C_WHITE : C_DIM;
		if (dir >= 0) arrow(top.x + top.w / 2, top.y + top.h / 2, 4, dir, tc);
		else text_mid(strlen(k->label) == 1 ? F_MEDIUM : F_SMALL, top, k->label, tc);
		if (set) badges(r.x + r.w / 2, r.y + r.h - font_up[F_SMALL] - 4, r.w - 2, set, C_ACCENT);
	}
	if (page == 1)
	{
		text(F_SMALL, 10, ROW_Y + 84, "Letters on a key:", C_DIM);
		text(F_SMALL, 10, ROW_Y + 100, "D = D-Pad", C_DIM);
		text(F_SMALL, 10, ROW_Y + 114, "O = Circle Pad", C_DIM);
		text(F_SMALL, 10, ROW_Y + 128, "C = C-Stick", C_DIM);
	}
}

static void draw_xbox(int highlight)
{
	const u16* art = (const u16*)padart_bin;
	for (int y = 0; y < ART_H; y++) memcpy(&canvas[(ART_Y + y) * W + ART_X], &art[y * ART_W], ART_W * 2);
	for (int side = 0; side < 2; side++)
		for (int i = 0; i < LIST_ROWS; i++)
		{
			int t = pad_list[side][i].input;
			Rect r = list_rect(side, i);
			u32 set = controls_get(CTL_XBOX, t);
			box(r, set ? C_KEY_ON : C_KEY, t == highlight ? C_ACCENT : set ? C_LINE_ON : C_LINE);
			int ty = r.y + (r.h - font_up[F_SMALL]) / 2;
			text(F_SMALL, r.x + 4, ty, pad_list[side][i].label, set ? C_WHITE : C_DIM);
			if (pad_list[side][i].arrow >= 0)
				arrow(r.x + 8 + text_w(F_SMALL, pad_list[side][i].label), r.y + r.h / 2, 3, pad_list[side][i].arrow, set ? C_WHITE : C_DIM);
			if (set) badges(r.x + 54, ty, 36, set, C_ACCENT);
		}
	for (size_t i = 0; i < sizeof(pad_spots) / sizeof(pad_spots[0]); i++)
		if (pad_spots[i].input == highlight)
			for (int g = 1; g <= 2; g++)
			{
				int x = ART_X + pad_spots[i].x - pad_spots[i].rx - g, y = ART_Y + pad_spots[i].y - pad_spots[i].ry - g;
				int w = 2 * (pad_spots[i].rx + g) + 1, h = 2 * (pad_spots[i].ry + g) + 1;
				fill(x, y, w, 1, C_ACCENT); fill(x, y + h - 1, w, 1, C_ACCENT);
				fill(x, y, 1, h, C_ACCENT); fill(x + w - 1, y, 1, h, C_ACCENT);
			}
	static const char* const lines[] = { "Yellow: the 3DS button", "D D-Pad   O Circle Pad", "C C-Stick" };
	for (int i = 0; i < 3; i++) text_mid(F_SMALL, (Rect){ ART_X, 163 + i * 15, ART_W, 12 }, lines[i], i ? C_DIM : C_ACCENT);
}

static void draw_main(int highlight)
{
	ControlMode m = controls_mode();
	fill(0, 0, W, H, C_BG);
	fill(0, 0, W, HEAD_H + 1, C_BAR);
	for (int i = 0; i < CTL_MODE_COUNT; i++)
	{
		box(tab_rect[i], i == (int)m ? C_KEY_ON : C_BAR, i == (int)m ? C_LINE_ON : C_LINE);
		text_mid(F_MEDIUM, tab_rect[i], tab_name[i], i == (int)m ? C_WHITE : C_DIM);
	}
	box(close_rect, C_RED, C_WHITE);
	for (int i = -5; i <= 5; i++)
		for (int t = 0; t < 2; t++)
		{
			px(close_rect.x + 14 + i + t, close_rect.y + 11 + i, C_WHITE);
			px(close_rect.x + 14 + i + t, close_rect.y + 11 - i, C_WHITE);
		}
	if (m == CTL_XBOX) draw_xbox(highlight); else draw_keyboard();

	fill(0, FOOT_Y, W, H - FOOT_Y, C_BAR);
	Rect hint = { 4, FOOT_Y, 246, H - FOOT_Y };
	if (m == CTL_KEYBOARD)
	{
		draw_button_box(page_rect, page ? "Main keys" : "Numpad...", C_KEY);
		hint.x = 80; hint.w = 170;
	}
	text_mid(F_SMALL, hint, m == CTL_XBOX ? "Tap an input to choose its 3DS buttons" : "Tap a key to set its buttons", C_DIM);
	draw_button_box(reset_rect, "Defaults", C_KEY);
}

/* ---------------------------------------------------------------- dialogs */

typedef enum { D_NONE, D_TARGET, D_CONFLICT, D_RESET } Dialog;
static Dialog dialog;
static int target;            /* key or input being changed */
static int new_button;        /* D_CONFLICT: the button that was pressed */
static bool changed;

static const Rect dlg = { 24, 46, 272, 150 };
static const Rect dlg_btn[3] = { { 34, 164, 80, 25 }, { 120, 164, 80, 25 }, { 206, 164, 80, 25 } };

static void draw_frame(const char* title)
{
	dim_all();
	box(dlg, C_BAR, C_LINE_ON);
	text_mid(F_LARGE, (Rect){ dlg.x, dlg.y + 6, dlg.w, 18 }, title, C_WHITE);
}

/* One removable row per button mapped to the target. */
#define CHIP_ROWS 3
static Rect chip_rect(int i) { return (Rect){ 34 + (i % 2) * 128, 92 + (i / 2) * 22, 124, 20 }; }

static void line(int y, u16 c, const char* fmt, ...)
{
	char buf[96];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	text_mid(F_SMALL, (Rect){ dlg.x, y, dlg.w, 12 }, buf, c);
}

static void draw_dialog(void)
{
	ControlMode m = controls_mode();
	char title[64];
	if (dialog == D_TARGET)
	{
		snprintf(title, sizeof(title), m == CTL_XBOX ? "Xbox: %s" : "Key: %s", controls_target_name(m, target));
		draw_frame(title);
		line(dlg.y + 28, C_ACCENT, "Press a 3DS button to add it");
		u32 set = controls_get(m, target);
		int n = 0;
		for (int b = 0; b < BTN_COUNT; b++)
		{
			if (!(set & BIT(b)) || n >= CHIP_ROWS * 2) continue;
			Rect r = chip_rect(n++);
			box(r, C_KEY_ON, C_LINE_ON);
			text(F_SMALL, r.x + 6, r.y + (r.h - font_up[F_SMALL]) / 2, button_name(b), C_WHITE);
			text(F_SMALL, r.x + r.w - 14, r.y + (r.h - font_up[F_SMALL]) / 2, "x", C_ACCENT);
		}
		if (!n) line(106, C_DIM, "No button does this yet");
		else if (n <= 4) line(144, C_DIM, "Tap a button above to remove it");
		if (n) draw_button_box(dlg_btn[0], "Remove all", C_RED);
		draw_button_box(dlg_btn[2], "Done", C_KEY_ON);
	}
	else if (dialog == D_CONFLICT)
	{
		snprintf(title, sizeof(title), "%s is already used", button_name(new_button));
		draw_frame(title);
		line(dlg.y + 32, C_DIM, "It does this now:");
		char list[96] = "";
		for (int t = 0; t < controls_target_count(m); t++)
		{
			if (!(controls_get(m, t) & BIT(new_button))) continue;
			size_t len = strlen(list);
			if (len > 40) { snprintf(list + len, sizeof(list) - len, ", ..."); break; }
			snprintf(list + len, sizeof(list) - len, "%s%s", len ? ", " : "", controls_target_name(m, t));
		}
		line(dlg.y + 48, C_ACCENT, "%s", list);
		line(dlg.y + 72, C_TEXT, "Use it only for %s,", controls_target_name(m, target));
		line(dlg.y + 86, C_TEXT, "or for both?");
		draw_button_box(dlg_btn[0], "Only this", C_KEY_ON);
		draw_button_box(dlg_btn[1], "Both", C_KEY_ON);
		draw_button_box(dlg_btn[2], "Cancel", C_KEY);
	}
	else if (dialog == D_RESET)
	{
		draw_frame("Go back to the defaults?");
		line(dlg.y + 46, C_TEXT, "This clears your %s buttons.", m == CTL_XBOX ? "Xbox controller" : "keyboard");
		line(dlg.y + 62, C_DIM, "The other tab isn't changed.");
		draw_button_box(dlg_btn[0], "Reset", C_RED);
		draw_button_box(dlg_btn[2], "Cancel", C_KEY);
	}
}

/* ---------------------------------------------------------------- input */

static void open_target(int t) { target = t; dialog = D_TARGET; }

static void add_button(int b, bool only)
{
	ControlMode m = controls_mode();
	if (only)
		for (int t = 0; t < controls_target_count(m); t++) controls_set(m, t, controls_get(m, t) & ~BIT(b));
	controls_set(m, target, controls_get(m, target) | BIT(b));
	changed = true;
	dialog = D_TARGET;
}

/* A 3DS button was pressed while the panel is open. */
static void on_button(int b)
{
	if (dialog != D_TARGET && dialog != D_CONFLICT) return;
	ControlMode m = controls_mode();
	if (controls_get(m, target) & BIT(b)) { dialog = D_TARGET; return; }
	for (int t = 0; t < controls_target_count(m); t++)
		if (controls_get(m, t) & BIT(b)) { new_button = b; dialog = D_CONFLICT; return; }
	add_button(b, false);
}

/* Returns false when the panel should close. */
static bool on_tap(int x, int y)
{
	ControlMode m = controls_mode();
	switch (dialog)
	{
	case D_TARGET:
		if (inside(dlg_btn[2], x, y) || !inside(dlg, x, y)) { dialog = D_NONE; return true; }
		if (inside(dlg_btn[0], x, y)) { controls_set(m, target, 0); changed = true; return true; }
		for (int b = 0, n = 0; b < BTN_COUNT; b++)
		{
			u32 set = controls_get(m, target);
			if (!(set & BIT(b)) || n >= CHIP_ROWS * 2) continue;
			if (inside(chip_rect(n++), x, y)) { controls_set(m, target, set & ~BIT(b)); changed = true; return true; }
		}
		return true;
	case D_CONFLICT:
		if (inside(dlg_btn[0], x, y)) add_button(new_button, true);
		else if (inside(dlg_btn[1], x, y)) add_button(new_button, false);
		else if (inside(dlg_btn[2], x, y)) dialog = D_TARGET;
		return true;
	case D_RESET:
		if (inside(dlg_btn[0], x, y)) { controls_reset(m); changed = true; dialog = D_NONE; }
		else if (inside(dlg_btn[2], x, y) || !inside(dlg, x, y)) dialog = D_NONE;
		return true;
	default:
		break;
	}

	if (inside(close_rect, x, y)) return false;
	for (int i = 0; i < CTL_MODE_COUNT; i++)
		if (inside(tab_rect[i], x, y) && i != (int)m) { controls_set_mode(i); changed = true; return true; }
	if (inside(reset_rect, x, y)) { dialog = D_RESET; return true; }
	if (m == CTL_KEYBOARD)
	{
		if (inside(page_rect, x, y)) { page = !page; return true; }
		for (int i = 0; i < control_key_count; i++)
		{
			Rect r = key_rect(&control_keys[i]);
			r.w += 2; r.h += 2;   /* no dead gaps between keys */
			if (control_keys[i].page == page && inside(r, x, y)) { open_target(i); return true; }
		}
		return true;
	}
	for (int side = 0; side < 2; side++)
		for (int i = 0; i < LIST_ROWS; i++)
		{
			Rect r = list_rect(side, i);
			r.h = LIST_H;
			if (inside(r, x, y)) { open_target(pad_list[side][i].input); return true; }
		}
	/* On the picture: the nearest input, if one is close. */
	int best = -1, best_d = 8 * 8;
	for (size_t i = 0; i < sizeof(pad_spots) / sizeof(pad_spots[0]); i++)
	{
		int dx = abs(x - ART_X - pad_spots[i].x) - pad_spots[i].rx / 2, dy = abs(y - ART_Y - pad_spots[i].y) - pad_spots[i].ry / 2;
		if (dx < 0) dx = 0;
		if (dy < 0) dy = 0;
		int dist = dx * dx + dy * dy;
		if (dist < best_d) { best_d = dist; best = pad_spots[i].input; }
	}
	if (best >= 0) open_target(best);
	return true;
}

/* ---------------------------------------------------------------- screen panel */

static const Rect size_rect[SCREEN_SIZE_COUNT] = { { 6, 36, 100, 130 }, { 110, 36, 100, 130 }, { 214, 36, 100, 130 } };
static const char* const size_name[SCREEN_SIZE_COUNT] = { "Fit", "Wider", "Stretch" };
static const char* const size_text[SCREEN_SIZE_COUNT][2] =
{
	{ "Keeps its shape,", "black bars" }, { "A little wider,", "thinner bars" }, { "Fills the screen,", "most stretched" },
};

/* Map zoom, under the sizes (engines with HOST_ZOOM). */
static const Rect zoom_bar = { 92, 186, 172, 6 };   /* what the knob's middle moves along */
static const Rect zoom_area = { 80, 171, 196, 36 };   /* where a touch takes hold of it */
#define KNOB_W 14
#define KNOB_H 26

/* The top screen at a fifth of its size, with where the picture goes and a circle from the game's
 * picture, which shows how much it gets stretched. */
#define MINI_W 80
#define MINI_H 48
static void draw_mini(int x0, int y0, ScreenSize size, bool on)
{
	box((Rect){ x0 - 1, y0 - 1, MINI_W + 2, MINI_H + 2 }, C_BLACK, on ? C_LINE_ON : C_LINE);
	int gx, gy, gw, gh;
	graphics_screen_rect(size, &gx, &gy, &gw, &gh);
	fill(x0 + gx / 5, y0 + gy / 5, (gw + 4) / 5, (gh + 4) / 5, on ? C_KEY_ON : C_KEY);
	/* A circle as tall as 6/10 of the game's picture, through the same scaling. */
	int sw = graphics_width(), sh = graphics_height();
	float r = sh * 0.3f, rx = r * gw / sw / 5, ry = r * gh / sh / 5;
	float cx = x0 + (gx + gw / 2.0f) / 5, cy = y0 + (gy + gh / 2.0f) / 5;
	for (int y = (int)(cy - ry) - 1; y <= (int)(cy + ry) + 1; y++)
		for (int x = (int)(cx - rx) - 1; x <= (int)(cx + rx) + 1; x++)
		{
			float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry;
			if (dx * dx + dy * dy <= 1.0f) px(x, y, on ? C_ACCENT : C_DIM);
		}
}

static void draw_screen_panel(void)
{
	ScreenSize now = controls_screen_size();
	fill(0, 0, W, H, C_BG);
	fill(0, 0, W, HEAD_H + 1, C_BAR);
	text(F_MEDIUM, 10, 2 + (23 - font_up[F_MEDIUM]) / 2, "Top screen size", C_WHITE);
	box(close_rect, C_RED, C_WHITE);
	for (int i = -5; i <= 5; i++)
		for (int t = 0; t < 2; t++)
		{
			px(close_rect.x + 14 + i + t, close_rect.y + 11 + i, C_WHITE);
			px(close_rect.x + 14 + i + t, close_rect.y + 11 - i, C_WHITE);
		}

	for (int z = 0; z < SCREEN_SIZE_COUNT; z++)
	{
		Rect r = size_rect[z];
		bool on = z == (int)now;
		box(r, on ? C_KEY_ON : C_KEY, on ? C_LINE_ON : C_LINE);
		draw_mini(r.x + (r.w - MINI_W) / 2, r.y + 10, z, on);
		text_mid(F_LARGE, (Rect){ r.x, r.y + 66, r.w, 20 }, size_name[z], on ? C_WHITE : C_TEXT);
		for (int l = 0; l < 2; l++) text_mid(F_SMALL, (Rect){ r.x, r.y + 92 + l * 15, r.w, 12 }, size_text[z][l], on ? C_WHITE : C_DIM);
	}

	int fx, fy, fw, fh, sx, sy, sw, sh;
	graphics_screen_rect(SCREEN_FIT, &fx, &fy, &fw, &fh);
	graphics_screen_rect(SCREEN_STRETCH, &sx, &sy, &sw, &sh);
	char info[96];
	if (fw == sw && fh == sh) snprintf(info, sizeof(info), "This game's picture already fills the screen.");
	else snprintf(info, sizeof(info), "Game picture %dx%d, top screen 400x240", graphics_width(), graphics_height());
	if (HOST_ZOOM)
	{
		int zoom = controls_map_zoom(), at = zoom_bar.x + zoom_bar.w * zoom / ZOOM_MAX, mid = zoom_bar.y + zoom_bar.h / 2;
		text(F_MEDIUM, 8, mid - font_up[F_MEDIUM] / 2, "Map zoom", C_WHITE);
		box((Rect){ zoom_bar.x - 1, zoom_bar.y - 1, zoom_bar.w + 2, zoom_bar.h + 2 }, C_BLACK, C_LINE);
		fill(zoom_bar.x, zoom_bar.y, at - zoom_bar.x, zoom_bar.h, C_ACCENT);
		box((Rect){ at - KNOB_W / 2, mid - KNOB_H / 2, KNOB_W, KNOB_H }, C_KEY_ON, C_LINE_ON);
		char times[16];
		if (zoom) snprintf(times, sizeof(times), "%.1fx", host_zoom_factor(zoom));
		text_mid(F_MEDIUM, (Rect){ 276, mid - 12, 40, 24 }, zoom ? times : "Off", zoom ? C_WHITE : C_TEXT);
	}
	else text_mid(F_SMALL, (Rect){ 0, 176, W, 24 }, info, C_DIM);

	fill(0, FOOT_Y, W, H - FOOT_Y, C_BAR);
	text_mid(F_SMALL, (Rect){ 0, FOOT_Y, W, H - FOOT_Y }, HOST_ZOOM ? "Drag to make the map bigger; windows stay as they are" : "Tap a size: the top screen shows it right away", C_DIM);
}

/* The knob follows the stylus; near the left end it snaps to off. True if that changed anything. */
static bool on_zoom_drag(int x)
{
	int zoom = ((x - zoom_bar.x) * ZOOM_MAX + zoom_bar.w / 2) / zoom_bar.w;
	if (zoom < 4) zoom = 0;
	int before = controls_map_zoom();
	controls_set_map_zoom(zoom);
	if (controls_map_zoom() == before) return false;
	changed = true;
	graphics_reshow();
	return true;
}

/* Returns false when the panel should close. */
static bool on_screen_tap(int x, int y)
{
	if (inside(close_rect, x, y)) return false;
	for (int z = 0; z < SCREEN_SIZE_COUNT; z++)
		if (inside(size_rect[z], x, y) && z != (int)controls_screen_size())
		{
			controls_set_screen_size(z);
			changed = true;
			graphics_reshow();
		}
	return true;
}

/* ---------------------------------------------------------------- panel */

/* The bottom screen's memory runs up each column, from the left. */
static void show(u16* fb)
{
	for (int x = 0; x < W; x++)
		for (int y = 0; y < H; y++) fb[x * H + (H - 1 - y)] = canvas[y * W + x];
	GSPGPU_FlushDataCache(fb, W * H * sizeof(u16));
}

typedef enum { P_CONTROLS, P_SCREEN } Panel;

static void run_panel(Panel which)
{
	host_pause(true);
	u16* fb = (u16*)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
	const size_t size = W * H * sizeof(u16);
	/* GPU memory has room to spare; the main heap may not. */
	u16* saved = linearAlloc(size);
	canvas = linearAlloc(size);
	if (!saved || !canvas || !text_open())
	{
		log_printf("Not enough memory to open the %s screen\n", which == P_SCREEN ? "screen size" : "controls");
		goto out;
	}

	loadscreen_pause(true);
	log_screen(false);
	memcpy(saved, fb, size);
	dialog = D_NONE;
	changed = false;

	bool redraw = true, touching = true;   /* the tap that opened the panel is still down */
	bool dragging = false;
	u32 held = ~0u;
	while (aptMainLoop())
	{
		if (redraw)
		{
			if (which == P_SCREEN) draw_screen_panel();
			else
			{
				draw_main(dialog == D_TARGET || dialog == D_CONFLICT ? target : -1);
				draw_dialog();
			}
			show(fb);
			redraw = false;
		}
		gspWaitForVBlank();
		hidScanInput();

		u32 now = buttons_held(), pressed = now & ~held;
		held = now;
		for (int b = 0; b < BTN_COUNT; b++)
			if ((pressed & BIT(b)) && which == P_CONTROLS) { on_button(b); redraw = true; break; }

		int tx = 0, ty = 0;
		bool touch = controls_touch(&tx, &ty);
		bool tap = touch && !touching;
		touching = touch;
		if (tap && HOST_ZOOM && which == P_SCREEN && inside(zoom_area, tx, ty)) dragging = true;
		if (!touch) dragging = false;
		if (dragging) { redraw = on_zoom_drag(tx); continue; }
		if (!tap) continue;
		redraw = true;
		if (!(which == P_SCREEN ? on_screen_tap(tx, ty) : on_tap(tx, ty))) break;
	}
	if (changed) controls_save();
	controls_ignore_held();
	memcpy(fb, saved, size);
	GSPGPU_FlushDataCache(fb, size);
	log_screen(true);
	loadscreen_pause(false);

out:
	text_close();
	linearFree(saved);
	linearFree(canvas);
	canvas = NULL;
	host_pause(false);
}

/* ---------------------------------------------------------------- corner buttons */

/* Two buttons, one above the other, right of the loading banner's text, and a third right of its
 * progress bar (loadscreen.c keeps the status line above it and the bar left of it). */
enum { CORNER_COUNT = 3 };
static const Rect corner[CORNER_COUNT] = { { 236, 2, 82, 17 }, { 236, 21, 82, 17 }, { 236, 54, 82, 17 } };
static const char* const corner_name[CORNER_COUNT] = { "Controls", "Screen", "Screenshot" };

/* Straight to the screen, with the console's font: no memory needed. */
void ctlpanel_draw_button(void)
{
	u16* fb = (u16*)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
	const ConsoleFont* f = &consoleGetDefault()->font;
	for (int i = 0; i < CORNER_COUNT; i++)
	{
		Rect c = corner[i];
		for (int y = c.y; y < c.y + c.h; y++)
			for (int x = c.x; x < c.x + c.w; x++)
			{
				bool edge = y == c.y || y == c.y + c.h - 1 || x == c.x || x == c.x + c.w - 1;
				fb[x * H + (H - 1 - y)] = edge ? C_LINE_ON : C_KEY_ON;
			}
		int x0 = c.x + (c.w - 8 * (int)strlen(corner_name[i])) / 2, y0 = c.y + (c.h - 8) / 2;
		for (const char* s = corner_name[i]; *s; s++, x0 += 8)
			for (int row = 0; row < 8; row++)
				for (int col = 0; col < 8; col++)
					if (f->gfx[8 * (*s - f->asciiOffset) + row] & (0x80 >> col)) fb[(x0 + col) * H + (H - 1 - y0 - row)] = C_WHITE;
	}
	GSPGPU_FlushDataCache(fb, W * H * sizeof(u16));
}

bool ctlpanel_update(void)
{
	static bool was_touching;
	int x = 0, y = 0;
	bool touch = controls_touch(&x, &y), tap = touch && !was_touching;
	was_touching = touch;
	if (!tap) return false;
	if (inside(corner[0], x, y)) run_panel(P_CONTROLS);
	else if (inside(corner[1], x, y)) run_panel(P_SCREEN);
	else if (inside(corner[2], x, y))
	{
		char name[64];
		graphics_notice(screenshot_take(name, sizeof(name)) ? "Screenshot saved in rpgcia/screenshots"
		                                                    : "Couldn't save the screenshot (see the log)", 3.0f);
	}
	else return false;
	was_touching = true;
	return true;
}
