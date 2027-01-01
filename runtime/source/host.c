/* The MV engine's side of the bottom-screen panels, the buttons and the notice (see host.h). */
#include "host.h"

#include <stdio.h>
#include <string.h>

#include "canvas.h"
#include "controls.h"
#include "ctlpanel.h"
#include "loadscreen.h"
#include "log.h"

/* ---------------------------------------------------------------- buttons */

#define SAMPLE_NS 10000000LL

static Thread thread;
static volatile bool running;
static LightLock lock;
static bool paused;
static u32 now_held, seen;         /* down at the last sample; down at any sample since the last frame */
static touchPosition last_touch;
static u32 frame_held;             /* what this frame sees */
static touchPosition frame_touch;
static u32 extra;                  /* held by autoplay.txt (boot.js) */

static void sample(void)
{
	hidScanInput();
	now_held = hidKeysHeld();
	seen |= now_held;
	if (now_held & KEY_TOUCH) hidTouchRead(&last_touch);
}

static void sampler(void* arg)
{
	(void)arg;
	while (running)
	{
		LightLock_Lock(&lock);
		if (!paused) sample();
		LightLock_Unlock(&lock);
		svcSleepThread(SAMPLE_NS);
	}
}

void host_input_start(void)
{
	LightLock_Init(&lock);
	running = true;
	/* More urgent than the main thread, which is busy for whole frames at a time. */
	thread = threadCreate(sampler, NULL, 4 * 1024, 0x19, -2, false);
	if (!thread) { running = false; log_printf("No thread for the buttons: quick taps may be missed\n"); }
}

void host_input_stop(void)
{
	if (!thread) return;
	running = false;
	threadJoin(thread, U64_MAX);
	threadFree(thread);
	thread = NULL;
}

void host_input_frame(void)
{
	LightLock_Lock(&lock);
	if (!thread) sample();
	frame_held = seen | now_held;
	frame_touch = last_touch;
	seen = 0;
	LightLock_Unlock(&lock);
}

u32 host_keys(void) { return paused ? hidKeysHeld() : frame_held | extra; }

bool host_touch(int* x, int* y)
{
	touchPosition t = frame_touch;
	if (!(host_keys() & KEY_TOUCH)) return false;
	if (paused) hidTouchRead(&t);
	*x = t.px;
	*y = t.py;
	return true;
}

void host_pause(bool on)
{
	LightLock_Lock(&lock);
	paused = on;
	if (!on) { now_held = frame_held = hidKeysHeld(); seen = 0; }
	LightLock_Unlock(&lock);
}

/* ---------------------------------------------------------------- top screen */

#define TOP_W 400
#define TOP_H 240

static int picture_w = 816, picture_h = 624;   /* MV's own size until a canvas has been shown */
static Surface* shown;                         /* the game's canvas, while js_controls runs */
static bool dirty;                             /* show the canvas again though it hasn't changed */

void host_picture_size(int w, int h) { picture_w = w; picture_h = h; }
int graphics_width(void) { return picture_w; }
int graphics_height(void) { return picture_h; }

/* Where the picture lands, centred: scaled to fit, stretched to fill, or half way between. */
void graphics_screen_rect(int size, int* x, int* y, int* w, int* h)
{
	float scale = (float)TOP_W / picture_w;
	if ((float)TOP_H / picture_h < scale) scale = (float)TOP_H / picture_h;
	float fw = picture_w * scale, fh = picture_h * scale;
	if (size == SCREEN_STRETCH) { fw = TOP_W; fh = TOP_H; }
	else if (size == SCREEN_WIDER) { fw = (fw + TOP_W) / 2; fh = (fh + TOP_H) / 2; }
	*w = (int)(fw + 0.5f);
	*h = (int)(fh + 0.5f);
	*x = (TOP_W - *w) / 2;
	*y = (TOP_H - *h) / 2;
}

void graphics_reshow(void)
{
	if (shown) canvas_present(shown);
	else dirty = true;
}

void graphics_wait_idle(void)
{
	/* The CPU draws the picture, so it is finished; the screen takes it at the next VBlank. */
	gspWaitForVBlank();
	gspWaitForVBlank();
}

static char notice[48];
static u64 notice_end;

void graphics_notice(const char* text, float seconds)
{
	snprintf(notice, sizeof(notice), "%s", text);
	notice_end = osGetTime() + (u64)(seconds * 1000);
	dirty = true;
}

/* A dark box along the bottom of the top screen with the text centred, in the console's 8x8 font. */
void host_draw_notice(u8* fb)
{
	if (!notice_end) return;
	const ConsoleFont* f = &consoleGetDefault()->font;
	const int w = (int)strlen(notice) * 8 + 12, h = 20, x0 = (TOP_W - w) / 2, y0 = TOP_H - h - 8;
	for (int x = 0; x < w; x++)
		for (int y = 0; y < h; y++)
		{
			u8* p = fb + ((x0 + x) * TOP_H + (TOP_H - 1 - y0 - y)) * 3;
			int tx = x - 6, ty = y - 6, ch = tx >= 0 && tx < w - 12 ? (u8)notice[tx / 8] - f->asciiOffset : -1;
			bool on = ch >= 0 && ch < f->numChars && ty >= 0 && ty < 8 && (f->gfx[8 * ch + ty] & (0x80 >> (tx & 7)));
			p[0] = on ? 0x60 : p[0] / 5;
			p[1] = on ? 0xE0 : p[1] / 5;
			p[2] = on ? 0xFF : p[2] / 5;
		}
}

/* ---------------------------------------------------------------- JavaScript */

/* RT.controls(buttons, surface): once per frame. Opens a panel if its button was tapped (the game
 * stands still meanwhile), then returns the keyboard keys that are down, as an array of key codes, or
 * undefined if they are the same as last time. buttons: more 3DS buttons to hold (autoplay). */
static JSValue js_controls(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	static u8 last[256];
	JS_ToUint32(ctx, &extra, argv[0]);
	shown = surface_get(argv[1]);
	ctlpanel_update();
	shown = NULL;
	controls_update();
	const u8* vk = controls_vk_state();
	if (memcmp(vk, last, sizeof(last)) == 0) return JS_UNDEFINED;
	memcpy(last, vk, sizeof(last));
	JSValue keys = JS_NewArray(ctx);
	uint32_t n = 0;
	for (int k = 0; k < 256; k++)
		if (vk[k] && !(k >= 0xA0 && k <= 0xA5))   /* left/right Shift, Ctrl, Alt: browsers report only the plain key */
			JS_SetPropertyUint32(ctx, keys, n++, JS_NewInt32(ctx, k));
	return keys;
}

/* RT.gamepad(): [buttons (XInput bits), left trigger, right trigger, left x, left y, right x, right y],
 * or null when the controls are set to a keyboard. */
static JSValue js_gamepad(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	u8 st[16];
	if (!controls_xinput_state(st)) return JS_NULL;
	u16 bits;
	s16 ax[4];
	memcpy(&bits, st + 4, 2);
	memcpy(ax, st + 8, 8);
	JSValue a = JS_NewArray(ctx);
	JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, bits));
	for (int i = 0; i < 2; i++) JS_SetPropertyUint32(ctx, a, 1 + i, JS_NewFloat64(ctx, st[6 + i] / 255.0));
	for (int i = 0; i < 4; i++) JS_SetPropertyUint32(ctx, a, 3 + i, JS_NewFloat64(ctx, ax[i] / 32767.0));
	return a;
}

/* RT.needPresent(): the canvas must be shown again though it hasn't changed (a notice came or went). */
static JSValue js_need_present(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	if (notice_end && osGetTime() >= notice_end) { notice_end = 0; dirty = true; }
	bool need = dirty;
	dirty = false;
	return JS_NewBool(ctx, need);
}

/* RT.loaded(): the game is past its loading scene. */
static JSValue js_loaded(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	loadscreen_done();
	return JS_UNDEFINED;
}

void host_js_init(JSContext* ctx, JSValueConst rt_obj)
{
	JS_SetPropertyStr(ctx, rt_obj, "controls", JS_NewCFunction(ctx, js_controls, "controls", 2));
	JS_SetPropertyStr(ctx, rt_obj, "gamepad", JS_NewCFunction(ctx, js_gamepad, "gamepad", 0));
	JS_SetPropertyStr(ctx, rt_obj, "needPresent", JS_NewCFunction(ctx, js_need_present, "needPresent", 0));
	JS_SetPropertyStr(ctx, rt_obj, "loaded", JS_NewCFunction(ctx, js_loaded, "loaded", 0));
}
