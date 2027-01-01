/* The HTML canvas, natively: surfaces (pixel buffers) and a 2D drawing context with the parts of
 * CanvasRenderingContext2D that MV's rpg_core.js and pixi.js's canvas renderer use.
 *
 * Pixels are premultiplied RGBA, one uint32 each, R in the lowest byte. Everything is drawn on the
 * CPU for now. Paths are filled without anti-aliasing; clip() keeps only the path's bounding box.
 *
 * The JS side (browser.js) wraps surfaces in HTMLCanvasElement / HTMLImageElement objects that
 * keep the native surface in their _surface property, and adds a few context methods in JS
 * (getImageData / putImageData) on top of the native helpers here. */

#include <3ds.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "quickjs.h"

#include "canvas.h"
#include "controls.h"
#include "host.h"
#include "log.h"

extern volatile const char* native_op;   /* js.c watchdog */

/* Time spent in each kind of drawing, for the slow-frame log (RT.canvasTimes() reads and resets). */
enum { PROF_FILL_RECT, PROF_CLEAR, PROF_DRAW_IMAGE, PROF_TEXT, PROF_FILL, PROF_STROKE, PROF_PIXELS, PROF_PRESENT, PROF_N };
static const char* const prof_names[PROF_N] = { "fillRect", "clearRect", "drawImage", "text", "fill", "stroke", "pixels", "screen" };
static u64 prof_ticks[PROF_N], period_ticks[PROF_N];
static u32 period_calls[PROF_N];
static int trace_left;   /* RT.traceCanvas(n): log the next n fillRect calls */
static int slow_logged;  /* drawImage/fillRect calls over 30 ms are logged, the first 60 of them */
#define SLOW_TICKS (SYSCLOCK_ARM11 / 1000 * 30)
static u32 prof_calls[PROF_N];
static u32 fills_dropped, fills_queued;   /* queued fills (see fill_queue) */
#define PROF(i, stmt) do { u64 prof_t0_ = svcGetSystemTick(); stmt; u64 prof_d_ = svcGetSystemTick() - prof_t0_; \
	prof_ticks[i] += prof_d_; prof_calls[i]++; period_ticks[i] += prof_d_; period_calls[i]++; } while (0)

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#include "stb_image.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

/* JS_ToInt32 wants an int32_t, which is a long on this compiler. */
static int to_int(JSContext* ctx, int* out, JSValueConst v)
{
	int32_t t = 0;
	int r = JS_ToInt32(ctx, &t, v);
	*out = (int)t;
	return r;
}

/* ------------------------------------------------------------------------------------------ */
/* Surfaces                                                                                    */

static JSClassID surface_class, context_class, gradient_class, pattern_class;

/* Pixel memory held by all surfaces, for the memory log. */
static size_t surf_count, surf_bytes, surf_since_gc;
static Surface* surf_list;

static void surf_link(Surface* s)
{
	s->prev = NULL;
	s->next = surf_list;
	if (surf_list) surf_list->prev = s;
	surf_list = s;
	surf_count++;
}

static void surf_unlink(Surface* s)
{
	if (s->prev) ((Surface*)s->prev)->next = s->next; else surf_list = s->next;
	if (s->next) ((Surface*)s->next)->prev = s->prev;
	surf_count--;
}

/* malloc/calloc that, when memory is short, collects JS garbage (unreachable canvases may still
 * hold pixels) and tries once more. */
void js_collect_garbage(void);   /* js.c */
void log_alloc_failure(const char* who, size_t n);   /* js.c */
static void scache_free(Surface* src);
static bool scache_drop_one(void);
static void* alloc_retry(size_t n, bool zero)
{
	void* p = zero ? calloc(n, 1) : malloc(n);
	int stage = 0;
	if (!p && n) log_alloc_failure("canvas", n);
	while (!p && n && canvas_make_room(&stage, n, true))
		p = zero ? calloc(n, 1) : malloc(n);
	return p;
}

static JSContext* canvas_ctx;
static uint32_t canvas_frame;   /* bumped by RT.present */
static size_t img_dropped, img_dropped_bytes, img_redecoded;
static u64 img_redecode_ms;

/* The bytes of an ArrayBuffer or Uint8Array, or NULL. */
static const uint8_t* buffer_bytes(JSContext* ctx, JSValueConst v, size_t* size)
{
	uint8_t* buf = JS_GetArrayBuffer(ctx, size, v);
	if (!buf) { JS_FreeValue(ctx, JS_GetException(ctx)); buf = JS_GetUint8Array(ctx, size, v); }
	if (!buf) JS_FreeValue(ctx, JS_GetException(ctx));
	return buf;
}

static bool image_droppable(const Surface* s) { return s->image && s->px && (s->src_path || !JS_IsUndefined(s->src_buf)); }

static void image_drop(Surface* s)
{
	size_t n = (size_t)s->w * s->h * 4;
	free(s->px);
	s->px = NULL;
	surf_bytes -= n;
	img_dropped++;
	img_dropped_bytes += n;
}

/* The droppable picture not drawn for at least idle frames: the least recently drawn, or with
 * lowest, the one lowest in memory (right above the heap, where freeing it lets the heap grow). */
static Surface* image_pick(uint32_t idle, bool lowest)
{
	Surface* best = NULL;
	for (Surface* s = surf_list; s; s = s->next)
	{
		if (!image_droppable(s) || canvas_frame - s->last_use < idle) continue;
		if (!best || (lowest ? (uintptr_t)s->px < (uintptr_t)best->px : (int32_t)(s->last_use - best->last_use) < 0)) best = s;
	}
	return best;
}

bool canvas_make_room(int* stage, size_t want, bool may_collect)
{
	bool small = want < 128 * 1024;   /* comes from the heap (pagealloc.c), which may only need room to grow */
	for (;;)
	{
		Surface* s;
		switch (*stage)
		{
		case 0:   /* scaled copies (drawImage caches), then pictures not drawn for a while */
			if (scache_drop_one()) return true;
			if ((s = image_pick(60, small))) { image_drop(s); return true; }
			(*stage)++;
			break;
		case 1:   /* unreachable canvases */
			(*stage)++;
			if (may_collect) { js_collect_garbage(); return true; }
			break;
		case 2:   /* any picture not drawn this frame */
			if ((s = image_pick(1, small))) { image_drop(s); return true; }
			(*stage)++;
			break;
		default:
			return false;
		}
	}
}

size_t canvas_drop_idle_images(uint32_t idle_frames, size_t enough, size_t (*avail)(void))
{
	size_t freed = 0;
	Surface* s;
	while (avail() < enough && (s = image_pick(idle_frames, false)))
	{
		freed += (size_t)s->w * s->h * 4;
		image_drop(s);
	}
	return freed;
}

static uint8_t* decode_from(JSContext* ctx, const char* path, JSValueConst buf_val, int* w, int* h)
{
	int n;
	if (path) return stbi_load(path, w, h, &n, 4);
	size_t size;
	const uint8_t* buf = buffer_bytes(ctx, buf_val, &size);
	return buf ? stbi_load_from_memory(buf, (int)size, w, h, &n, 4) : NULL;
}

static void premultiply(uint32_t* px, size_t n);

/* Decodes a dropped picture again. */
static bool image_redecode(Surface* s)
{
	u64 t0 = osGetTime();
	int w = 0, h = 0, stage = 0;
	uint8_t* data;
	while (!(data = decode_from(canvas_ctx, s->src_path, s->src_buf, &w, &h)) && canvas_make_room(&stage, (size_t)s->w * s->h * 8, true))
		;
	if (data && (w != s->w || h != s->h)) { stbi_image_free(data); data = NULL; }
	if (!data)
	{
		static int reported;
		if (reported++ < 10) log_printf("Can't decode a %dx%d picture again (%s): not drawn\n", s->w, s->h, stbi_failure_reason());
		return false;
	}
	s->px = (uint32_t*)data;
	premultiply(s->px, (size_t)w * h);
	surf_bytes += (size_t)w * h * 4;
	img_redecoded++;
	img_redecode_ms += osGetTime() - t0;
	return true;
}

static void surface_finalizer(JSRuntime* rt, JSValue val)
{
	Surface* s = JS_GetOpaque(val, surface_class);
	if (!s) return;
	surf_unlink(s);
	if (s->px) surf_bytes -= (size_t)s->w * s->h * 4;
	free(s->pending);
	free(s->px);
	free(s->src_path);
	JS_FreeValueRT(rt, s->src_buf);
	scache_free(s);
	free(s);
}

static void surface_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
	Surface* s = JS_GetOpaque(val, surface_class);
	if (s) JS_MarkValue(rt, s->src_buf, mark);
}

static JSClassDef surface_def = { "Surface", .finalizer = surface_finalizer, .gc_mark = surface_mark };

Surface* surface_get(JSValueConst v)
{
	Surface* s = JS_GetOpaque(v, surface_class);
	return s;
}

/* A canvas gets its pixel memory when something is first drawn on it, and gives it back when it is
 * cleared whole: until then it is transparent. Games make many full-screen canvases (one per
 * window) that stay empty or are cleared when their window closes. */
static void surface_drop_pending(Surface* s);
static void surface_flush(Surface* s);

static void surface_release(Surface* s)
{
	surface_drop_pending(s);
	if (!s->px) return;
	free(s->px);
	s->px = NULL;
	surf_bytes -= (size_t)s->w * s->h * 4;
}

/* Pixels to draw on or read: queued fills drawn first. */
static bool surface_alloc_px(Surface* s);
static bool surface_ensure(Surface* s)
{
	if (!surface_alloc_px(s)) return false;
	surface_flush(s);
	return true;
}

/* Pixel memory, without drawing queued fills (for queueing more). */
static bool surface_alloc_px(Surface* s)
{
	if (s->image)
	{
		s->last_use = canvas_frame;
		return s->px || image_redecode(s);
	}
	if (s->px) return true;
	if (!s->w || !s->h) return false;
	s->px = alloc_retry((size_t)s->w * s->h * 4, true);
	if (!s->px)
	{
		static int reported;
		if (reported++ < 10) log_printf("Out of memory for a %dx%d canvas: not drawn\n", s->w, s->h);
		return false;
	}
	surf_bytes += (size_t)s->w * s->h * 4;
	return true;
}

/* Canvas memory allocated since the last garbage collection: js.c collects after 24 MB, since QuickJS
 * doesn't see pixel memory and unreachable canvases would otherwise wait for its next collection. */
size_t canvas_bytes_since_gc(void) { return surf_since_gc; }
void canvas_gc_done(void) { surf_since_gc = 0; }

static bool surface_alloc(Surface* s, int w, int h)
{
	if (w < 0) w = 0;
	if (h < 0) h = 0;
	if (w > 8192 || h > 8192) return false;
	if ((size_t)w * h > (size_t)s->w * s->h) surf_since_gc += ((size_t)w * h - (size_t)s->w * s->h) * 4;   /* new canvas space */
	surface_release(s);
	s->w = w;
	s->h = h;
	s->version++;
	return true;
}

static JSValue surface_new_value(JSContext* ctx, int w, int h, Surface** out)
{
	Surface* s = calloc(1, sizeof(Surface));
	if (!s) return JS_ThrowOutOfMemory(ctx);
	s->src_buf = JS_UNDEFINED;
	if (!surface_alloc(s, w, h)) { free(s); return JS_ThrowRangeError(ctx, "can't make a %dx%d canvas (out of memory?)", w, h); }
	JSValue obj = JS_NewObjectClass(ctx, surface_class);
	if (JS_IsException(obj)) { free(s); return obj; }
	JS_SetOpaque(obj, s);
	surf_link(s);
	if (out) *out = s;
	return obj;
}

/* RT.createSurface(w, h) */
static JSValue js_create_surface(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	int w = 0, h = 0;
	to_int(ctx, &w, argv[0]);
	to_int(ctx, &h, argv[1]);
	return surface_new_value(ctx, w, h, NULL);
}

/* surface.resize(w, h): new size, cleared (what setting canvas.width/height does). */
static JSValue js_surface_resize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	Surface* s = JS_GetOpaque2(ctx, this_val, surface_class);
	if (!s) return JS_EXCEPTION;
	int w = 0, h = 0;
	to_int(ctx, &w, argv[0]);
	to_int(ctx, &h, argv[1]);
	if (!surface_alloc(s, w, h)) return JS_ThrowRangeError(ctx, "can't make a %dx%d canvas (out of memory?)", w, h);
	return JS_UNDEFINED;
}

static JSValue js_surface_width(JSContext* ctx, JSValueConst this_val)
{
	Surface* s = JS_GetOpaque2(ctx, this_val, surface_class);
	return s ? JS_NewInt32(ctx, s->w) : JS_EXCEPTION;
}

static JSValue js_surface_height(JSContext* ctx, JSValueConst this_val)
{
	Surface* s = JS_GetOpaque2(ctx, this_val, surface_class);
	return s ? JS_NewInt32(ctx, s->h) : JS_EXCEPTION;
}

static JSValue js_surface_version(JSContext* ctx, JSValueConst this_val)
{
	Surface* s = JS_GetOpaque2(ctx, this_val, surface_class);
	return s ? JS_NewInt32(ctx, (int32_t)s->version) : JS_EXCEPTION;
}

static const JSCFunctionListEntry surface_proto_funcs[] = {
	JS_CFUNC_DEF("resize", 2, js_surface_resize),
	JS_CGETSET_DEF("width", js_surface_width, NULL),
	JS_CGETSET_DEF("height", js_surface_height, NULL),
	JS_CGETSET_DEF("version", js_surface_version, NULL),
};

/* Premultiplies stb_image's RGBA in place. */
static void premultiply(uint32_t* px, size_t n)
{
	for (size_t i = 0; i < n; i++)
	{
		uint32_t c = px[i];
		uint32_t a = c >> 24;
		if (a == 255) continue;
		if (a == 0) { px[i] = 0; continue; }
		uint32_t r = (c & 0xFF) * a / 255, g = ((c >> 8) & 0xFF) * a / 255, b = ((c >> 16) & 0xFF) * a / 255;
		px[i] = r | g << 8 | b << 16 | a << 24;
	}
}

/* RT.decodeImage(pathOrArrayBuffer): a Surface with the picture, or null (the reason is logged).
 * The surface keeps the path or the bytes, to decode the picture again after dropping its pixels. */
static JSValue js_decode_image(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	int w = 0, h = 0, stage = 0;
	const char* path = NULL;
	size_t size = 0;
	if (JS_IsString(argv[0]))
	{
		path = JS_ToCString(ctx, argv[0]);
		if (!path) return JS_EXCEPTION;
	}
	else if (!buffer_bytes(ctx, argv[0], &size))
		return JS_ThrowTypeError(ctx, "decodeImage: expected a path or an ArrayBuffer");
	uint8_t* data;
	while (!(data = decode_from(ctx, path, argv[0], &w, &h)) && canvas_make_room(&stage, size * 8 + 1024 * 1024, true))
		;
	if (!data)
	{
		if (path) log_printf("Can't decode image %s: %s\n", path, stbi_failure_reason());
		else log_printf("Can't decode image from memory (%u bytes): %s\n", (unsigned)size, stbi_failure_reason());
	}
	Surface* s = data ? calloc(1, sizeof(Surface)) : NULL;
	char* keep_path = s && path ? strdup(path) : NULL;
	if (path) JS_FreeCString(ctx, path);
	if (!data) return JS_NULL;
	if (!s || (path && !keep_path)) { free(s); free(keep_path); stbi_image_free(data); return JS_ThrowOutOfMemory(ctx); }
	s->w = w;
	s->h = h;
	s->px = (uint32_t*)data;   /* stb_image allocates with malloc, so free() works */
	premultiply(s->px, (size_t)w * h);
	s->image = 1;
	s->last_use = canvas_frame;
	s->src_path = keep_path;
	s->src_buf = keep_path ? JS_UNDEFINED : JS_DupValue(ctx, argv[0]);
	JSValue obj = JS_NewObjectClass(ctx, surface_class);
	if (JS_IsException(obj)) { JS_FreeValue(ctx, s->src_buf); free(s->src_path); free(s->px); free(s); return obj; }
	JS_SetOpaque(obj, s);
	surf_link(s);
	surf_bytes += (size_t)w * h * 4;
	surf_since_gc += (size_t)w * h * 4;
	return obj;
}

/* Finds the surface behind a canvas/image element (its _surface) or a Surface itself. */
static Surface* source_surface(JSContext* ctx, JSValueConst v)
{
	Surface* s = JS_GetOpaque(v, surface_class);
	if (!s && JS_IsObject(v))
	{
		JSValue inner = JS_GetPropertyStr(ctx, v, "_surface");
		s = JS_GetOpaque(inner, surface_class);
		JS_FreeValue(ctx, inner);
	}
	if (s && s->image) surface_alloc_px(s);   /* marks it drawn this frame, and decodes it again if it was dropped */
	return s;
}

/* ------------------------------------------------------------------------------------------ */
/* Colours                                                                                     */

/* Non-premultiplied RGBA, R lowest. */
typedef uint32_t Rgba;

static const struct { const char* name; Rgba c; } named_colors[] = {
	{ "black", 0xFF000000 }, { "white", 0xFFFFFFFF }, { "red", 0xFF0000FF }, { "green", 0xFF008000 },
	{ "blue", 0xFFFF0000 }, { "yellow", 0xFF00FFFF }, { "cyan", 0xFFFFFF00 }, { "aqua", 0xFFFFFF00 },
	{ "magenta", 0xFFFF00FF }, { "fuchsia", 0xFFFF00FF }, { "gray", 0xFF808080 }, { "grey", 0xFF808080 },
	{ "silver", 0xFFC0C0C0 }, { "maroon", 0xFF000080 }, { "olive", 0xFF008080 }, { "lime", 0xFF00FF00 },
	{ "teal", 0xFF808000 }, { "navy", 0xFF800000 }, { "purple", 0xFF800080 }, { "orange", 0xFF00A5FF },
	{ "transparent", 0x00000000 },
};

static int clamp255(double v) { return v < 0 ? 0 : v > 255 ? 255 : (int)(v + 0.5); }

static int hexval(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static double hue2rgb(double p, double q, double t)
{
	if (t < 0) t += 1;
	if (t > 1) t -= 1;
	if (t < 1.0 / 6) return p + (q - p) * 6 * t;
	if (t < 0.5) return q;
	if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
	return p;
}

/* CSS colour -> RGBA. False if it isn't one (the canvas then keeps its previous colour). */
static bool parse_color(const char* s, Rgba* out)
{
	while (*s == ' ') s++;
	if (*s == '#')
	{
		const char* h = s + 1;
		size_t n = strlen(h);
		while (n && h[n - 1] == ' ') n--;
		int v[8];
		for (size_t i = 0; i < n && i < 8; i++) if ((v[i] = hexval(h[i])) < 0) return false;
		int r, g, b, a = 255;
		if (n == 3 || n == 4) { r = v[0] * 17; g = v[1] * 17; b = v[2] * 17; if (n == 4) a = v[3] * 17; }
		else if (n == 6 || n == 8) { r = v[0] * 16 + v[1]; g = v[2] * 16 + v[3]; b = v[4] * 16 + v[5]; if (n == 8) a = v[6] * 16 + v[7]; }
		else return false;
		*out = (Rgba)r | (Rgba)g << 8 | (Rgba)b << 16 | (Rgba)a << 24;
		return true;
	}
	if (!strncasecmp(s, "rgb", 3) || !strncasecmp(s, "hsl", 3))
	{
		bool hsl = (s[0] | 32) == 'h';
		const char* p = strchr(s, '(');
		if (!p) return false;
		p++;
		double v[4] = { 0, 0, 0, 1 };
		bool pct[4] = { false };
		int n = 0;
		while (n < 4)
		{
			char* end;
			double d = strtod(p, &end);
			if (end == p) break;
			p = end;
			while (*p == ' ') p++;
			if (*p == '%') { pct[n] = true; p++; }
			v[n++] = d;
			while (*p == ' ' || *p == ',' || *p == '/') p++;
		}
		if (n < 3) return false;
		double a = pct[3] ? v[3] / 100 : v[3];
		int r, g, b;
		if (hsl)
		{
			double hh = fmod(v[0], 360) / 360, ss = v[1] / 100, ll = v[2] / 100;
			if (hh < 0) hh += 1;
			double q = ll < 0.5 ? ll * (1 + ss) : ll + ss - ll * ss, pp = 2 * ll - q;
			r = clamp255(hue2rgb(pp, q, hh + 1.0 / 3) * 255);
			g = clamp255(hue2rgb(pp, q, hh) * 255);
			b = clamp255(hue2rgb(pp, q, hh - 1.0 / 3) * 255);
		}
		else
		{
			r = clamp255(pct[0] ? v[0] * 2.55 : v[0]);
			g = clamp255(pct[1] ? v[1] * 2.55 : v[1]);
			b = clamp255(pct[2] ? v[2] * 2.55 : v[2]);
		}
		*out = (Rgba)r | (Rgba)g << 8 | (Rgba)b << 16 | (Rgba)clamp255(a * 255) << 24;
		return true;
	}
	for (size_t i = 0; i < sizeof(named_colors) / sizeof(named_colors[0]); i++)
		if (!strcasecmp(s, named_colors[i].name)) { *out = named_colors[i].c; return true; }
	return false;
}

static inline uint32_t premul(Rgba c, int alpha /* 0..256 */)
{
	uint32_t a = ((c >> 24) * alpha) >> 8;
	uint32_t r = (c & 0xFF) * a / 255, g = ((c >> 8) & 0xFF) * a / 255, b = ((c >> 16) & 0xFF) * a / 255;
	return r | g << 8 | b << 16 | a << 24;
}

/* ------------------------------------------------------------------------------------------ */
/* Gradients and patterns                                                                       */

typedef struct
{
	bool radial;
	double x0, y0, r0, x1, y1, r1;
	int nstops;
	double pos[16];
	Rgba col[16];
	bool lut_ok;
	Rgba lut[256];
} Gradient;

static void gradient_finalizer(JSRuntime* rt, JSValue val) { free(JS_GetOpaque(val, gradient_class)); }
static JSClassDef gradient_def = { "CanvasGradient", .finalizer = gradient_finalizer };

static JSValue js_gradient_add_stop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	Gradient* g = JS_GetOpaque2(ctx, this_val, gradient_class);
	if (!g) return JS_EXCEPTION;
	double pos;
	if (JS_ToFloat64(ctx, &pos, argv[0])) return JS_EXCEPTION;
	const char* cs = JS_ToCString(ctx, argv[1]);
	if (!cs) return JS_EXCEPTION;
	Rgba c = 0;
	bool ok = parse_color(cs, &c);
	JS_FreeCString(ctx, cs);
	if (!ok || g->nstops >= 16) return JS_UNDEFINED;
	if (pos < 0) pos = 0;
	if (pos > 1) pos = 1;
	/* keep sorted by position (stable for equal positions) */
	int i = g->nstops++;
	while (i > 0 && g->pos[i - 1] > pos) { g->pos[i] = g->pos[i - 1]; g->col[i] = g->col[i - 1]; i--; }
	g->pos[i] = pos;
	g->col[i] = c;
	g->lut_ok = false;
	return JS_UNDEFINED;
}

static const JSCFunctionListEntry gradient_proto_funcs[] = {
	JS_CFUNC_DEF("addColorStop", 2, js_gradient_add_stop),
};

static void gradient_build_lut(Gradient* g)
{
	for (int i = 0; i < 256; i++)
	{
		double t = i / 255.0;
		Rgba c = 0;
		if (g->nstops == 0) c = 0;
		else if (t <= g->pos[0]) c = g->col[0];
		else if (t >= g->pos[g->nstops - 1]) c = g->col[g->nstops - 1];
		else
		{
			int k = 1;
			while (k < g->nstops && g->pos[k] < t) k++;
			double span = g->pos[k] - g->pos[k - 1];
			double f = span > 0 ? (t - g->pos[k - 1]) / span : 0;
			Rgba a = g->col[k - 1], b = g->col[k];
			c = 0;
			for (int ch = 0; ch < 32; ch += 8)
			{
				double va = (a >> ch) & 0xFF, vb = (b >> ch) & 0xFF;
				c |= (Rgba)clamp255(va + (vb - va) * f) << ch;
			}
		}
		g->lut[i] = c;
	}
	g->lut_ok = true;
}

typedef struct
{
	JSValue surf_obj;   /* keeps the surface alive */
	Surface* s;
	bool rx, ry;
} Pattern;

static void pattern_finalizer(JSRuntime* rt, JSValue val)
{
	Pattern* p = JS_GetOpaque(val, pattern_class);
	if (!p) return;
	JS_FreeValueRT(rt, p->surf_obj);
	free(p);
}

static void pattern_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
	Pattern* p = JS_GetOpaque(val, pattern_class);
	if (p) JS_MarkValue(rt, p->surf_obj, mark);
}

static JSClassDef pattern_def = { "CanvasPattern", .finalizer = pattern_finalizer, .gc_mark = pattern_mark };

/* ------------------------------------------------------------------------------------------ */
/* Fonts                                                                                       */

typedef struct
{
	char family[64];   /* lowercase */
	uint8_t* data;
	stbtt_fontinfo info;
	int ascent, descent, gap;
} Font;

#define MAX_FONTS 16
static Font fonts[MAX_FONTS];
static int font_count;

static void lower_copy(char* dst, size_t size, const char* src, size_t len)
{
	size_t i = 0;
	for (; i < len && i + 1 < size; i++) dst[i] = (src[i] >= 'A' && src[i] <= 'Z') ? src[i] + 32 : src[i];
	dst[i] = 0;
}

/* RT.registerFont(family, path): loads a TrueType/OpenType font for canvas text. */
static JSValue js_register_font(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	const char* family = JS_ToCString(ctx, argv[0]);
	const char* path = JS_ToCString(ctx, argv[1]);
	bool ok = false;
	if (family && path && font_count < MAX_FONTS)
	{
		FILE* f = fopen(path, "rb");
		if (f)
		{
			fseek(f, 0, SEEK_END);
			long size = ftell(f);
			fseek(f, 0, SEEK_SET);
			uint8_t* data = size > 0 ? malloc(size) : NULL;
			if (data && fread(data, 1, size, f) == (size_t)size)
			{
				Font* ft = &fonts[font_count];
				int off = stbtt_GetFontOffsetForIndex(data, 0);
				if (off >= 0 && stbtt_InitFont(&ft->info, data, off))
				{
					lower_copy(ft->family, sizeof(ft->family), family, strlen(family));
					ft->data = data;
					stbtt_GetFontVMetrics(&ft->info, &ft->ascent, &ft->descent, &ft->gap);
					font_count++;
					ok = true;
					log_printf("Font: \"%s\" from %s\n", family, path);
				}
			}
			if (!ok) free(data);
			fclose(f);
		}
		if (!ok) log_printf("Can't load font %s from %s\n", family, path);
	}
	if (family) JS_FreeCString(ctx, family);
	if (path) JS_FreeCString(ctx, path);
	return JS_NewBool(ctx, ok);
}

typedef struct
{
	int font;         /* index into fonts, -1 if none loaded */
	float size;       /* px */
	bool bold, italic;
	char css[128];    /* as set, returned by the getter */
} FontSpec;

/* "[italic] [bold] 28px Family, Family2, sans-serif" -> FontSpec. False if it doesn't parse. */
static bool parse_font(const char* css, FontSpec* out)
{
	FontSpec f = *out;
	f.bold = f.italic = false;
	const char* p = css;
	double size = -1;
	while (*p)
	{
		while (*p == ' ') p++;
		const char* w = p;
		while (*p && *p != ' ') p++;
		size_t n = p - w;
		if (!n) break;
		if (n == 6 && !strncasecmp(w, "italic", 6)) { f.italic = true; continue; }
		if (n == 7 && !strncasecmp(w, "oblique", 7)) { f.italic = true; continue; }
		if (n == 4 && !strncasecmp(w, "bold", 4)) { f.bold = true; continue; }
		if (n == 6 && !strncasecmp(w, "normal", 6)) continue;
		if (n == 3 && !strncmp(w, "700", 3)) { f.bold = true; continue; }
		char* end;
		double d = strtod(w, &end);
		if (end != w && end <= p)
		{
			if (!strncmp(end, "px", 2)) size = d;
			else if (!strncmp(end, "pt", 2)) size = d * 4.0 / 3.0;
			else if (!strncmp(end, "em", 2)) size = d * 16;
			else if (end == p) continue;   /* a bare number: font weight */
			else size = d;
			/* "28px/1.2": skip a line height */
			p = end;
			while (*p && *p != ' ') p++;
			break;
		}
	}
	if (size <= 0) return false;
	f.size = (float)size;
	/* families, comma separated, maybe quoted: the first loaded one wins */
	f.font = -1;
	while (*p && f.font < 0)
	{
		while (*p == ' ' || *p == ',' || *p == '"' || *p == '\'') p++;
		const char* w = p;
		while (*p && *p != ',') p++;
		const char* e = p;
		while (e > w && (e[-1] == ' ' || e[-1] == '"' || e[-1] == '\'')) e--;
		char fam[64];
		lower_copy(fam, sizeof(fam), w, e - w);
		for (int i = 0; i < font_count; i++)
			if (!strcmp(fonts[i].family, fam)) { f.font = i; break; }
	}
	if (f.font < 0 && font_count > 0) f.font = 0;   /* sans-serif etc.: the game's font */
	snprintf(f.css, sizeof(f.css), "%s", css);
	*out = f;
	return true;
}

/* Glyph coverage, cached. */
typedef struct
{
	int font, cp;
	uint16_t size_x, size_y;   /* 1/16 px */
	uint8_t stroke;           /* outline radius in 1/4 px, 0 for the plain glyph */
	bool bold, used;
	int w, h, xoff, yoff;
	uint8_t* cov;
} Glyph;

#define GLYPH_CACHE 512
static Glyph glyphs[GLYPH_CACHE];

static Glyph* glyph_get(int fi, int cp, float sx, float sy, float stroke, bool bold)
{
	uint16_t kx = (uint16_t)(sx * 16 + 0.5f), ky = (uint16_t)(sy * 16 + 0.5f);
	uint8_t ks = (uint8_t)(stroke * 4 + 0.5f);
	uint32_t hash = ((uint32_t)cp * 2654435761u) ^ (kx * 31u) ^ (ky * 131u) ^ (ks * 7919u) ^ (fi * 17u) ^ (bold ? 0x5bd1e995 : 0);
	Glyph* g = &glyphs[hash % GLYPH_CACHE];
	if (g->used && g->font == fi && g->cp == cp && g->size_x == kx && g->size_y == ky && g->stroke == ks && g->bold == bold)
		return g;
	free(g->cov);
	memset(g, 0, sizeof(*g));
	Font* f = &fonts[fi];
	float scale_y = stbtt_ScaleForMappingEmToPixels(&f->info, ky / 16.0f);
	float scale_x = scale_y * (kx / (float)ky);
	int x0, y0, x1, y1;
	stbtt_GetCodepointBitmapBox(&f->info, cp, scale_x, scale_y, &x0, &y0, &x1, &y1);
	int pad = (ks + 3) / 4 + (bold ? 1 : 0);
	int gw = x1 - x0, gh = y1 - y0;
	int w = gw + pad * 2, h = gh + pad * 2;
	g->used = true;
	g->font = fi; g->cp = cp; g->size_x = kx; g->size_y = ky; g->stroke = ks; g->bold = bold;
	g->xoff = x0 - pad;
	g->yoff = y0 - pad;
	g->w = w; g->h = h;
	if (w <= 0 || h <= 0 || gw <= 0 || gh <= 0) { g->w = g->h = 0; return g; }
	uint8_t* base = calloc((size_t)w * h, 1);
	if (!base) { g->w = g->h = 0; return g; }
	stbtt_MakeCodepointBitmap(&f->info, base + pad * w + pad, gw, gh, w, scale_x, scale_y, cp);
	if (bold)
	{
		/* fake bold: spread one pixel to the right */
		for (int y = 0; y < h; y++)
			for (int x = w - 1; x > 0; x--)
			{
				int v = base[y * w + x] + base[y * w + x - 1];
				base[y * w + x] = v > 255 ? 255 : v;
			}
	}
	if (ks)
	{
		/* outline: the glyph spread by the stroke radius (max over a disc) */
		float r = ks / 4.0f;
		int ri = (int)ceilf(r);
		uint8_t* out = calloc((size_t)w * h, 1);
		if (!out) { free(base); g->w = g->h = 0; return g; }
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++)
			{
				int m = 0;
				for (int dy = -ri; dy <= ri && m < 255; dy++)
				{
					int yy = y + dy;
					if (yy < 0 || yy >= h) continue;
					for (int dx = -ri; dx <= ri; dx++)
					{
						int xx = x + dx;
						if (xx < 0 || xx >= w) continue;
						float d = sqrtf((float)(dx * dx + dy * dy));
						if (d > r + 0.5f) continue;
						int v = base[yy * w + xx];
						if (d > r - 0.5f) v = (int)(v * (r + 0.5f - d));
						if (v > m) m = v;
					}
				}
				out[y * w + x] = (uint8_t)m;
			}
		free(base);
		base = out;
	}
	g->cov = base;
	return g;
}

/* ------------------------------------------------------------------------------------------ */
/* The 2D context                                                                              */

enum { PAINT_COLOR, PAINT_GRADIENT, PAINT_PATTERN };

typedef struct
{
	int type;
	Rgba color;
	JSValue obj;       /* the gradient/pattern object, or the colour string as set */
} Paint;

enum
{
	OP_SOURCE_OVER, OP_COPY, OP_LIGHTER, OP_MULTIPLY, OP_SCREEN, OP_DEST_OUT, OP_DEST_IN, OP_SOURCE_ATOP,
	OP_DEST_OVER, OP_SOURCE_IN, OP_SOURCE_OUT, OP_DEST_ATOP, OP_XOR, OP_DARKEN, OP_LIGHTEN, OP_DIFFERENCE,
	OP_OVERLAY, OP_COUNT
};
static const char* const op_names[OP_COUNT] = {
	"source-over", "copy", "lighter", "multiply", "screen", "destination-out", "destination-in", "source-atop",
	"destination-over", "source-in", "source-out", "destination-atop", "xor", "darken", "lighten", "difference",
	"overlay",
};

enum { ALIGN_START, ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT, ALIGN_END };
static const char* const align_names[] = { "start", "left", "center", "right", "end" };
enum { BASE_ALPHABETIC, BASE_TOP, BASE_HANGING, BASE_MIDDLE, BASE_IDEOGRAPHIC, BASE_BOTTOM };
static const char* const baseline_names[] = { "alphabetic", "top", "hanging", "middle", "ideographic", "bottom" };

typedef struct
{
	double a, b, c, d, e, f;
	double alpha;
	int op;
	Paint fill, stroke;
	double line_width;
	FontSpec font;
	int align, baseline;
	bool smoothing;
	int cx0, cy0, cx1, cy1;   /* clip rectangle, device pixels, exclusive end */
} State;

typedef struct { float x, y; } Pt;

typedef struct
{
	Pt* pts;
	int n, cap;
	int* starts;       /* index where each subpath starts */
	int nsub, subcap;
	bool closed_last;
} Path;

#define MAX_SAVE 32

typedef struct
{
	JSValue surf_obj;
	State st;
	State stack[MAX_SAVE];
	int depth;
	Path path;
	JSContext* ctx;
} Ctx;

static void paint_free(JSRuntime* rt, Paint* p) { JS_FreeValueRT(rt, p->obj); p->obj = JS_UNDEFINED; }

static void context_finalizer(JSRuntime* rt, JSValue val)
{
	Ctx* c = JS_GetOpaque(val, context_class);
	if (!c) return;
	JS_FreeValueRT(rt, c->surf_obj);
	paint_free(rt, &c->st.fill);
	paint_free(rt, &c->st.stroke);
	for (int i = 0; i < c->depth; i++) { paint_free(rt, &c->stack[i].fill); paint_free(rt, &c->stack[i].stroke); }
	free(c->path.pts);
	free(c->path.starts);
	free(c);
}

static void context_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
	Ctx* c = JS_GetOpaque(val, context_class);
	if (!c) return;
	JS_MarkValue(rt, c->surf_obj, mark);
	JS_MarkValue(rt, c->st.fill.obj, mark);
	JS_MarkValue(rt, c->st.stroke.obj, mark);
	for (int i = 0; i < c->depth; i++) { JS_MarkValue(rt, c->stack[i].fill.obj, mark); JS_MarkValue(rt, c->stack[i].stroke.obj, mark); }
}

static JSClassDef context_def = { "CanvasRenderingContext2D", .finalizer = context_finalizer, .gc_mark = context_mark };

static inline Ctx* ctx_get(JSContext* ctx, JSValueConst v) { return JS_GetOpaque2(ctx, v, context_class); }
static inline Surface* ctx_surface(Ctx* c) { return JS_GetOpaque(c->surf_obj, surface_class); }

static void state_reset(State* s, Surface* surf)
{
	s->a = 1; s->b = 0; s->c = 0; s->d = 1; s->e = 0; s->f = 0;
	s->alpha = 1;
	s->op = OP_SOURCE_OVER;
	s->fill.type = PAINT_COLOR; s->fill.color = 0xFF000000; s->fill.obj = JS_UNDEFINED;
	s->stroke.type = PAINT_COLOR; s->stroke.color = 0xFF000000; s->stroke.obj = JS_UNDEFINED;
	s->line_width = 1;
	memset(&s->font, 0, sizeof(s->font));
	s->font.font = font_count ? 0 : -1;
	s->font.size = 10;
	strcpy(s->font.css, "10px sans-serif");
	s->align = ALIGN_START;
	s->baseline = BASE_ALPHABETIC;
	s->smoothing = true;
	s->cx0 = 0; s->cy0 = 0; s->cx1 = 1 << 20; s->cy1 = 1 << 20;
}

/* surface.getContext2d(): the context for this surface (browser.js caches one per canvas). */
static JSValue js_surface_context(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	Surface* s = JS_GetOpaque2(ctx, this_val, surface_class);
	if (!s) return JS_EXCEPTION;
	Ctx* c = calloc(1, sizeof(Ctx));
	if (!c) return JS_ThrowOutOfMemory(ctx);
	c->surf_obj = JS_DupValue(ctx, this_val);
	c->ctx = ctx;
	state_reset(&c->st, s);
	JSValue obj = JS_NewObjectClass(ctx, context_class);
	if (JS_IsException(obj)) { JS_FreeValue(ctx, c->surf_obj); free(c); return obj; }
	JS_SetOpaque(obj, c);
	return obj;
}

/* --- pixel compositing ------------------------------------------------------------------- */

static inline uint32_t div255(uint32_t x) { return (x + 1 + (x >> 8)) >> 8; }

/* ARMv6 saturating add of four bytes: 'lighter' on premultiplied pixels, in one instruction. */
static inline uint32_t uqadd8(uint32_t a, uint32_t b)
{
	uint32_t r;
	__asm__("uqadd8 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
	return r;
}

/* Saturating subtract of four bytes: max(a - b, 0) in each. */
static inline uint32_t uqsub8(uint32_t a, uint32_t b)
{
	uint32_t r;
	__asm__("uqsub8 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
	return r;
}

/* Composites premultiplied src over dst with the given operation. */
/* source-over on premultiplied pixels, inline in every loop */
static inline __attribute__((always_inline)) uint32_t over(uint32_t s, uint32_t d)
{
	uint32_t sa = s >> 24;
	if (sa == 255) return s;
	if (sa == 0) return d;
	uint32_t inv = 255 - sa;
	uint32_t rb = (d & 0x00FF00FF) * inv, ag = ((d >> 8) & 0x00FF00FF) * inv;
	rb = ((rb + 0x00800080 + ((rb >> 8) & 0x00FF00FF)) >> 8) & 0x00FF00FF;
	ag = ((ag + 0x00800080 + ((ag >> 8) & 0x00FF00FF))) & 0xFF00FF00;
	return s + (rb | ag);
}

static uint32_t blend_other(int op, uint32_t s, uint32_t d) __attribute__((noinline));

/* Compositing one pixel. The common operations are inline (with op constant in a loop the compiler
 * keeps just one); the rest go through blend_other. */
static inline __attribute__((always_inline)) uint32_t blend(int op, uint32_t s, uint32_t d)
{
	if (op == OP_SOURCE_OVER) return over(s, d);
	if (op == OP_COPY) return s;
	if (op == OP_LIGHTER) return uqadd8(s, d);
	if (op == OP_MULTIPLY && (s >> 24) == 255 && (d >> 24) == 255)
		return div255((s & 0xFF) * (d & 0xFF)) | div255(((s >> 8) & 0xFF) * ((d >> 8) & 0xFF)) << 8 |
			div255(((s >> 16) & 0xFF) * ((d >> 16) & 0xFF)) << 16 | 0xFF000000u;
	return blend_other(op, s, d);
}

static uint32_t blend_other(int op, uint32_t s, uint32_t d)
{
	uint32_t sa = s >> 24, da = d >> 24;
	switch (op)
	{
	case OP_SOURCE_OVER: return over(s, d);
	case OP_COPY: return s;
	case OP_LIGHTER: return uqadd8(s, d);
	case OP_MULTIPLY:
		if (sa == 255 && da == 255)   /* both opaque: plain channel product */
			return div255((s & 0xFF) * (d & 0xFF)) | div255(((s >> 8) & 0xFF) * ((d >> 8) & 0xFF)) << 8 |
				div255(((s >> 16) & 0xFF) * ((d >> 16) & 0xFF)) << 16 | 0xFF000000u;
		break;
	/* both opaque: per-byte |s - d|, min and max (ToneSprite inverts the screen with 'difference') */
	case OP_DIFFERENCE: if (sa == 255 && da == 255) return uqsub8(s, d) | uqsub8(d, s) | 0xFF000000u; break;
	case OP_DARKEN: if (sa == 255 && da == 255) return s - uqsub8(s, d); break;
	case OP_LIGHTEN: if (sa == 255 && da == 255) return d + uqsub8(s, d); break;
	default: break;
	}
	uint32_t out = 0;
	for (int sh = 0; sh < 32; sh += 8)
	{
		uint32_t sc = (s >> sh) & 0xFF, dc = (d >> sh) & 0xFF, v;
		bool is_a = sh == 24;
		switch (op)
		{
		case OP_LIGHTER: v = sc + dc; if (v > 255) v = 255; break;
		case OP_MULTIPLY: v = is_a ? sa + da - div255(sa * da) : div255(sc * dc) + div255(sc * (255 - da)) + div255(dc * (255 - sa)); break;
		case OP_SCREEN: v = sc + dc - div255(sc * dc); break;
		case OP_DEST_OUT: v = div255(dc * (255 - sa)); break;
		case OP_DEST_IN: v = div255(dc * sa); break;
		case OP_SOURCE_ATOP: v = is_a ? da : div255(sc * da) + div255(dc * (255 - sa)); break;
		case OP_DEST_OVER: v = dc + div255(sc * (255 - da)); break;
		case OP_SOURCE_IN: v = div255(sc * da); break;
		case OP_SOURCE_OUT: v = div255(sc * (255 - da)); break;
		case OP_DEST_ATOP: v = is_a ? sa : div255(dc * sa) + div255(sc * (255 - da)); break;
		case OP_XOR: v = div255(sc * (255 - da)) + div255(dc * (255 - sa)); break;
		case OP_DARKEN: case OP_LIGHTEN:
		{
			if (is_a) { v = sa + da - div255(sa * da); break; }
			uint32_t x = div255(sc * da), y = div255(dc * sa);
			uint32_t m = (op == OP_DARKEN) ? (x < y ? x : y) : (x > y ? x : y);
			v = m + div255(sc * (255 - da)) + div255(dc * (255 - sa));
			break;
		}
		case OP_DIFFERENCE:
		{
			if (is_a) { v = sa + da - div255(sa * da); break; }
			uint32_t x = div255(sc * da), y = div255(dc * sa);
			v = sc + dc - 2 * (x < y ? x : y);
			break;
		}
		default: /* overlay and anything unknown: source-over */
			v = sc + div255(dc * (255 - sa));
			break;
		}
		if (v > 255) v = 255;
		out |= v << sh;
	}
	return out;
}

/* Scales a premultiplied pixel by k/256. */
static inline uint32_t scale_px(uint32_t p, uint32_t k)
{
	if (k >= 256) return p;
	uint32_t rb = ((p & 0x00FF00FF) * k >> 8) & 0x00FF00FF;
	uint32_t ag = (((p >> 8) & 0x00FF00FF) * k) & 0xFF00FF00;
	return rb | ag;
}

/* --- row loops for 1:1 drawImage: small functions so each loop keeps everything in registers -- */
static void __attribute__((noinline)) row_over(uint32_t* restrict d, const uint32_t* restrict s, int n)
{
	for (int i = 0; i < n; i++)
	{
		uint32_t p = s[i], a = p >> 24;
		if (a == 255) d[i] = p;
		else if (a) d[i] = over(p, d[i]);
	}
}

static void __attribute__((noinline)) row_over_alpha(uint32_t* restrict d, const uint32_t* restrict s, int n, uint32_t ga)
{
	for (int i = 0; i < n; i++)
	{
		uint32_t p = s[i];
		if (p) d[i] = over(scale_px(p, ga), d[i]);
	}
}

static void __attribute__((noinline)) row_lighter(uint32_t* restrict d, const uint32_t* restrict s, int n)
{
	for (int i = 0; i < n; i++) d[i] = uqadd8(s[i], d[i]);
}

static void __attribute__((noinline)) row_lighter_alpha(uint32_t* restrict d, const uint32_t* restrict s, int n, uint32_t ga)
{
	for (int i = 0; i < n; i++)
	{
		uint32_t p = s[i];
		if (p) d[i] = uqadd8(scale_px(p, ga), d[i]);
	}
}

static void __attribute__((noinline)) row_multiply(uint32_t* restrict d, const uint32_t* restrict s, int n)
{
	for (int i = 0; i < n; i++) d[i] = blend(OP_MULTIPLY, s[i], d[i]);
}

/* --- paint sampling ------------------------------------------------------------------------ */

typedef struct
{
	int type;
	uint32_t color;        /* premultiplied, alpha applied */
	Gradient* g;
	Pattern* pat;
	uint32_t alpha;        /* 0..256, for gradients and patterns */
	/* inverse transform: device -> user space */
	float ia, ib, ic, id, ie, iff;
	/* gradients: premultiplied colours with alpha applied, and the geometry in float */
	uint32_t plut[256];
	float gx0, gy0, gdx, gdy, ginv_len2, gr0, ginv_span, gx1, gy1;
	float th2[256];   /* radial: squared distance where step k+1 starts (th2[255] = infinity) */
	bool radial;      /* copied from the gradient: a queued fill must not need the gradient object */
} Sampler;

static void sampler_init(Sampler* sm, const State* st, const Paint* p, JSContext* ctx)
{
	uint32_t ga = (uint32_t)(st->alpha * 256 + 0.5);
	if (ga > 256) ga = 256;
	sm->type = p->type;
	sm->alpha = ga;
	sm->g = NULL;
	sm->pat = NULL;
	if (p->type == PAINT_COLOR) { sm->color = premul(p->color, (int)ga); return; }
	double det = st->a * st->d - st->b * st->c;
	if (fabs(det) < 1e-12) det = 1e-12;
	sm->ia = (float)(st->d / det); sm->ib = (float)(-st->b / det); sm->ic = (float)(-st->c / det); sm->id = (float)(st->a / det);
	sm->ie = (float)((st->c * st->f - st->d * st->e) / det);
	sm->iff = (float)((st->b * st->e - st->a * st->f) / det);
	if (p->type == PAINT_GRADIENT)
	{
		sm->g = JS_GetOpaque(p->obj, gradient_class);
		if (sm->g && !sm->g->lut_ok) gradient_build_lut(sm->g);
		if (!sm->g) { sm->type = PAINT_COLOR; sm->color = 0; return; }
		const Gradient* g = sm->g;
		sm->radial = g->radial;
		for (int i = 0; i < 256; i++) sm->plut[i] = premul(g->lut[i], (int)ga);
		double dx = g->x1 - g->x0, dy = g->y1 - g->y0, len2 = dx * dx + dy * dy;
		sm->gx0 = (float)g->x0; sm->gy0 = (float)g->y0; sm->gdx = (float)dx; sm->gdy = (float)dy;
		sm->ginv_len2 = len2 > 0 ? (float)(1.0 / len2) : 0;
		sm->gx1 = (float)g->x1; sm->gy1 = (float)g->y1; sm->gr0 = (float)g->r0;
		double span = g->r1 - g->r0;
		sm->ginv_span = span != 0 ? (float)(1.0 / span) : 0;
		if (g->radial && span > 0)
		{
			/* step i = round(t * 255) = how many k satisfy d >= r0 + span * (k + 0.5) / 255 */
			for (int k = 0; k < 255; k++)
			{
				double dk = g->r0 + span * (k + 0.5) / 255.0;
				sm->th2[k] = dk > 0 ? (float)(dk * dk) : 0;
			}
			sm->th2[255] = INFINITY;
		}
	}
	else
	{
		sm->pat = JS_GetOpaque(p->obj, pattern_class);
		if (sm->pat)
		{
			Surface* ps = JS_GetOpaque(sm->pat->surf_obj, surface_class);
			if (ps && ps->image) surface_alloc_px(ps);   /* a dropped picture is decoded again */
			else if (ps) surface_flush(ps);   /* the pattern's picture as drawn so far */
		}
		if (!sm->pat || !JS_GetOpaque(sm->pat->surf_obj, surface_class)) { sm->type = PAINT_COLOR; sm->color = 0; }
	}
}

/* The paint's premultiplied colour at device pixel (x, y). */
static inline uint32_t sample(const Sampler* sm, int x, int y)
{
	if (sm->type == PAINT_COLOR) return sm->color;
	float px = x + 0.5f, py = y + 0.5f;
	float ux = sm->ia * px + sm->ic * py + sm->ie, uy = sm->ib * px + sm->id * py + sm->iff;
	if (sm->type == PAINT_GRADIENT)
	{
		float t;
		if (!sm->radial)
			t = ((ux - sm->gx0) * sm->gdx + (uy - sm->gy0) * sm->gdy) * sm->ginv_len2;
		else
		{
			/* concentric approximation: distance from the end circle's centre */
			float dx = ux - sm->gx1, dy = uy - sm->gy1;
			t = sm->ginv_span != 0 ? (sqrtf(dx * dx + dy * dy) - sm->gr0) * sm->ginv_span : 1;
		}
		int i = t <= 0 ? 0 : t >= 1 ? 255 : (int)(t * 255 + 0.5f);
		return sm->plut[i];
	}
	const Surface* s = JS_GetOpaque(sm->pat->surf_obj, surface_class);
	if (!s || !s->px) return 0;
	int sx = (int)floor(ux), sy = (int)floor(uy);
	if (sm->pat->rx) { sx %= s->w; if (sx < 0) sx += s->w; } else if (sx < 0 || sx >= s->w) return 0;
	if (sm->pat->ry) { sy %= s->h; if (sy < 0) sy += s->h; } else if (sy < 0 || sy >= s->h) return 0;
	return scale_px(s->px[sy * s->w + sx], sm->alpha);
}

/* --- rectangles ---------------------------------------------------------------------------- */

static bool is_axis_aligned(const State* st) { return fabs(st->b) < 1e-9 && fabs(st->c) < 1e-9; }

/* Device-space clip intersected with the surface. */
static void clip_box(const State* st, const Surface* s, int* x0, int* y0, int* x1, int* y1)
{
	*x0 = st->cx0 > 0 ? st->cx0 : 0;
	*y0 = st->cy0 > 0 ? st->cy0 : 0;
	*x1 = st->cx1 < s->w ? st->cx1 : s->w;
	*y1 = st->cy1 < s->h ? st->cy1 : s->h;
}

static void path_reset(Path* p) { p->n = 0; p->nsub = 0; }

static bool path_push(Path* p, float x, float y)
{
	if (p->n == p->cap)
	{
		int cap = p->cap ? p->cap * 2 : 64;
		Pt* np = realloc(p->pts, cap * sizeof(Pt));
		if (!np) return false;
		p->pts = np;
		p->cap = cap;
	}
	p->pts[p->n].x = x;
	p->pts[p->n].y = y;
	p->n++;
	return true;
}

static bool path_new_sub(Path* p)
{
	if (p->nsub == p->subcap)
	{
		int cap = p->subcap ? p->subcap * 2 : 8;
		int* ns = realloc(p->starts, cap * sizeof(int));
		if (!ns) return false;
		p->starts = ns;
		p->subcap = cap;
	}
	p->starts[p->nsub++] = p->n;
	return true;
}

static void fill_polygons(Ctx* c, const Path* p, const Paint* paint);

/* Fills a rectangle given in user space with the paint (or clears it). */
/* Fills n pixels with one colour, eight stores per pass. */
static inline void fill32(uint32_t* p, int n, uint32_t c)
{
	while (n >= 8) { p[0] = c; p[1] = c; p[2] = c; p[3] = c; p[4] = c; p[5] = c; p[6] = c; p[7] = c; p += 8; n -= 8; }
	while (n-- > 0) *p++ = c;
}

/* 'lighter' with one colour over n pixels. */
static inline void add32(uint32_t* p, int n, uint32_t c)
{
	if (c == 0) return;
	while (n >= 4)
	{
		uint32_t a = p[0], b = p[1], d = p[2], e = p[3];
		p[0] = uqadd8(a, c); p[1] = uqadd8(b, c); p[2] = uqadd8(d, c); p[3] = uqadd8(e, c);
		p += 4; n -= 4;
	}
	while (n-- > 0) { *p = uqadd8(*p, c); p++; }
}

static inline uint32_t apply_op(int op, uint32_t src, uint32_t dst)
{
	return op == OP_LIGHTER ? uqadd8(src, dst) : blend(op, src, dst);
}

/* A radial gradient under a transform without rotation (lights, glows): per row, only the span inside
 * the outer circle needs a distance; the rest is the end colour. Same result as sample(). */
static void fill_radial_rows(Surface* s, const Sampler* sm, int op, int x0, int y0, int x1, int y1)
{
	const float r1 = sm->gr0 + 1.0f / sm->ginv_span;   /* outer radius: t reaches 1 there */
	const uint32_t outside = sm->plut[255];
	for (int yy = y0; yy < y1; yy++)
	{
		uint32_t* row = s->px + yy * s->w;
		float uy = sm->id * (yy + 0.5f) + sm->iff;
		float dy = uy - sm->gy1, dy2 = dy * dy;
		int xa = x1, xb = x1;   /* the span to sample: [xa, xb) */
		if (dy2 < r1 * r1)
		{
			float hw = sqrtf(r1 * r1 - dy2);
			/* device x where ux = gx1 -/+ hw (ux = ia * (x + 0.5) + ie), one pixel wider for rounding */
			float xl = (sm->gx1 - hw - sm->ie) / sm->ia - 0.5f, xr = (sm->gx1 + hw - sm->ie) / sm->ia - 0.5f;
			if (xl > xr) { float t = xl; xl = xr; xr = t; }
			xa = (int)floorf(xl) - 1;
			xb = (int)ceilf(xr) + 2;
			if (xa < x0) xa = x0;
			if (xb > x1) xb = x1;
			if (xa > xb) xa = xb;
		}
		else xa = xb = x0;
		if (op == OP_LIGHTER) { add32(row + x0, xa - x0, outside); add32(row + xb, x1 - xb, outside); }
		else
		{
			for (int xx = x0; xx < xa; xx++) row[xx] = apply_op(op, outside, row[xx]);
			for (int xx = xb; xx < x1; xx++) row[xx] = apply_op(op, outside, row[xx]);
		}
		if (xa >= xb) continue;
		/* walk the step table instead of taking a square root per pixel */
		float ux = sm->ia * (xa + 0.5f) + sm->ie;
		float dx0 = ux - sm->gx1;
		float t0 = (sqrtf(dx0 * dx0 + dy2) - sm->gr0) * sm->ginv_span;
		int i = t0 <= 0 ? 0 : t0 >= 1 ? 255 : (int)(t0 * 255 + 0.5f);
		const float* th2 = sm->th2;
		const float step = sm->ia;
		if (op == OP_LIGHTER)
			for (int xx = xa; xx < xb; xx++, ux += step)
			{
				float dx = ux - sm->gx1, d2 = dx * dx + dy2;
				while (d2 >= th2[i]) i++;
				while (i > 0 && d2 < th2[i - 1]) i--;
				row[xx] = uqadd8(sm->plut[i], row[xx]);
			}
		else
			for (int xx = xa; xx < xb; xx++, ux += step)
			{
				float dx = ux - sm->gx1, d2 = dx * dx + dy2;
				while (d2 >= th2[i]) i++;
				while (i > 0 && d2 < th2[i - 1]) i--;
				row[xx] = apply_op(op, sm->plut[i], row[xx]);
			}
	}
}

static void fill_exec(Surface* s, const Sampler* smp, int op, int x0, int y0, int x1, int y1);
static void fill_queue(Surface* s, const Sampler* sm, int op, int x0, int y0, int x1, int y1);
static void surface_flush(Surface* s);

static void fill_rect(Ctx* c, double x, double y, double w, double h, const Paint* paint, bool clear)
{
	native_op = "fillRect";
	Surface* s = ctx_surface(c);
	State* st = &c->st;
	if (!s || w == 0 || h == 0) return;
	if (clear ? !s->px : !surface_alloc_px(s)) return;
	if (w < 0) { x += w; w = -w; }
	if (h < 0) { y += h; h = -h; }
	if (!is_axis_aligned(st))
	{
		Path tmp = { 0 };
		double xs[4] = { x, x + w, x + w, x }, ys[4] = { y, y, y + h, y + h };
		path_new_sub(&tmp);
		for (int i = 0; i < 4; i++) path_push(&tmp, (float)(st->a * xs[i] + st->c * ys[i] + st->e), (float)(st->b * xs[i] + st->d * ys[i] + st->f));
		if (clear)
		{
			Paint black = { PAINT_COLOR, 0xFF000000, JS_UNDEFINED };
			int op = st->op;
			double al = st->alpha;
			st->op = OP_DEST_OUT; st->alpha = 1;
			fill_polygons(c, &tmp, &black);
			st->op = op; st->alpha = al;
		}
		else fill_polygons(c, &tmp, paint);
		free(tmp.pts);
		free(tmp.starts);
		return;
	}
	double dx0 = st->a * x + st->e, dx1 = st->a * (x + w) + st->e;
	double dy0 = st->d * y + st->f, dy1 = st->d * (y + h) + st->f;
	if (dx0 > dx1) { double t = dx0; dx0 = dx1; dx1 = t; }
	if (dy0 > dy1) { double t = dy0; dy0 = dy1; dy1 = t; }
	int x0 = (int)floor(dx0 + 0.5), x1 = (int)floor(dx1 + 0.5), y0 = (int)floor(dy0 + 0.5), y1 = (int)floor(dy1 + 0.5);
	int cx0, cy0, cx1, cy1;
	clip_box(st, s, &cx0, &cy0, &cx1, &cy1);
	if (x0 < cx0) x0 = cx0;
	if (y0 < cy0) y0 = cy0;
	if (x1 > cx1) x1 = cx1;
	if (y1 > cy1) y1 = cy1;
	if (x0 >= x1 || y0 >= y1) return;
	s->version++;
	if (clear)
	{
		if (x0 == 0 && y0 == 0 && x1 == s->w && y1 == s->h) { surface_release(s); return; }
		surface_flush(s);
		for (int yy = y0; yy < y1; yy++) memset(s->px + yy * s->w + x0, 0, (x1 - x0) * 4);
		return;
	}
	Sampler sm;
	sampler_init(&sm, st, paint, c->ctx);
	if (sm.type == PAINT_PATTERN) { surface_flush(s); fill_exec(s, &sm, st->op, x0, y0, x1, y1); }
	else fill_queue(s, &sm, st->op, x0, y0, x1, y1);
}

/* A pattern moved but not scaled or turned (pixi's tiling sprites): each row is the pattern's row,
 * copied in runs, with the pixels sample() would pick. False if the offset isn't constant along a row
 * (float rounding), to sample pixel by pixel instead. */
static bool fill_pattern_rows(Surface* s, const Sampler* sm, int op, int x0, int y0, int x1, int y1)
{
	const Surface* ps = JS_GetOpaque(sm->pat->surf_obj, surface_class);
	if (!ps || !ps->px || !ps->w || !ps->h) return true;   /* transparent: over/lighter change nothing */
	/* sample()'s arithmetic at both ends of a row */
	float ux0 = sm->ia * (x0 + 0.5f) + sm->ic * (y0 + 0.5f) + sm->ie;
	float ux1 = sm->ia * (x1 - 1 + 0.5f) + sm->ic * (y0 + 0.5f) + sm->ie;
	int sx0 = (int)floor(ux0);
	if ((int)floor(ux1) - sx0 != x1 - 1 - x0) return false;
	for (int yy = y0; yy < y1; yy++)
	{
		float uy = sm->ib * (x0 + 0.5f) + sm->id * (yy + 0.5f) + sm->iff;
		int sy = (int)floor(uy);
		if (sm->pat->ry) { sy %= ps->h; if (sy < 0) sy += ps->h; } else if (sy < 0 || sy >= ps->h) continue;
		const uint32_t* prow = ps->px + sy * ps->w;
		uint32_t* row = s->px + yy * s->w;
		int xx = x0, sx = sx0;
		if (sm->pat->rx) { sx %= ps->w; if (sx < 0) sx += ps->w; }
		else
		{
			/* only the pattern's own columns */
			if (sx < 0) { xx -= sx; sx = 0; }
			int end = x0 + (ps->w - sx0);
			if (end < x1) x1 = end;
		}
		while (xx < x1)
		{
			int n = x1 - xx;
			if (n > ps->w - sx) n = ps->w - sx;
			if (n > 0)
			{
				if (op == OP_LIGHTER) row_lighter(row + xx, prow + sx, n);
				else if (sm->alpha >= 256) row_over(row + xx, prow + sx, n);
				else row_over_alpha(row + xx, prow + sx, n, sm->alpha);
			}
			xx += n;
			sx = 0;
			if (!sm->pat->rx) break;
		}
	}
	return true;
}

/* Draws one rectangle fill (device pixels, clipped). */
static void fill_exec(Surface* s, const Sampler* smp, int op, int x0, int y0, int x1, int y1)
{
	const Sampler sm = *smp;   /* the loops read it often: keep the fields within reach */
	if (sm.type == PAINT_COLOR && (op == OP_COPY || (op == OP_SOURCE_OVER && (sm.color >> 24) == 255)))
	{
		for (int yy = y0; yy < y1; yy++) fill32(s->px + yy * s->w + x0, x1 - x0, sm.color);
		return;
	}
	if (sm.type == PAINT_COLOR)
	{
		uint32_t c0 = sm.color;
		for (int yy = y0; yy < y1; yy++)
		{
			uint32_t* row = s->px + yy * s->w;
			if (op == OP_SOURCE_OVER) for (int xx = x0; xx < x1; xx++) row[xx] = blend(OP_SOURCE_OVER, c0, row[xx]);
			else if (op == OP_LIGHTER) add32(row + x0, x1 - x0, c0);
			/* an opaque colour over opaque pixels: the per-byte forms of blend(), one op per loop */
#define OPAQUE_LOOP(OPC, EXPR) \
			else if (op == OPC && (c0 >> 24) == 255) \
				for (int xx = x0; xx < x1; xx++) { uint32_t d = row[xx]; row[xx] = (d >> 24) == 255 ? (EXPR) : blend(OPC, c0, d); }
			OPAQUE_LOOP(OP_DIFFERENCE, uqsub8(c0, d) | uqsub8(d, c0) | 0xFF000000u)
			OPAQUE_LOOP(OP_DARKEN, c0 - uqsub8(c0, d))
			OPAQUE_LOOP(OP_LIGHTEN, d + uqsub8(c0, d))
			OPAQUE_LOOP(OP_MULTIPLY, blend(OP_MULTIPLY, c0, d))
#undef OPAQUE_LOOP
			else for (int xx = x0; xx < x1; xx++) row[xx] = blend(op, c0, row[xx]);
		}
		return;
	}
	if (sm.type == PAINT_GRADIENT && sm.radial && sm.ib == 0 && sm.ic == 0 && sm.ia != 0 && sm.ginv_span > 0)
	{
		fill_radial_rows(s, &sm, op, x0, y0, x1, y1);
		return;
	}
	if (sm.type == PAINT_PATTERN && sm.ia == 1 && sm.ib == 0 && sm.ic == 0 && sm.id == 1 &&
		(op == OP_SOURCE_OVER || (op == OP_LIGHTER && sm.alpha >= 256)))
	{
		bool done = fill_pattern_rows(s, &sm, op, x0, y0, x1, y1);
		if (done) return;
	}
	for (int yy = y0; yy < y1; yy++)
	{
		uint32_t* row = s->px + yy * s->w;
		if (op == OP_LIGHTER) for (int xx = x0; xx < x1; xx++) row[xx] = uqadd8(sample(&sm, xx, yy), row[xx]);
		else if (op == OP_SOURCE_OVER) for (int xx = x0; xx < x1; xx++) row[xx] = blend(OP_SOURCE_OVER, sample(&sm, xx, yy), row[xx]);
		else for (int xx = x0; xx < x1; xx++) row[xx] = blend(op, sample(&sm, xx, yy), row[xx]);
	}
}

/* --- queued fills -------------------------------------------------------------------------------
 * Rectangle fills with a colour or gradient wait in a short queue on their canvas, and are drawn in
 * order as soon as anything reads the canvas or draws on it another way. A fill that covers the whole
 * canvas with an opaque colour hides everything before it, so the fills queued before it are dropped
 * unseen. Games that redraw a canvas on every logic update but show it once per frame (light masks,
 * with several updates per frame when behind) then draw it once. The pixels are the same. */
#define MAX_PENDING 32
typedef struct { Sampler sm; int op, x0, y0, x1, y1; } FillRec;

static void surface_drop_pending(Surface* s)
{
	fills_dropped += (u32)s->npending;
	free(s->pending);
	s->pending = NULL;
	s->npending = 0;
}

static void surface_flush(Surface* s)
{
	if (!s->npending) return;
	FillRec* r = s->pending;
	int n = s->npending;
	s->pending = NULL;   /* (fill_exec doesn't queue, but keep the queue out of reach while drawing) */
	s->npending = 0;
	if (s->px) for (int i = 0; i < n; i++)
	{
		u64 t0 = svcGetSystemTick();
		fill_exec(s, &r[i].sm, r[i].op, r[i].x0, r[i].y0, r[i].x1, r[i].y1);
		if (trace_left > 0)
			log_printf("  queued fill on %dx%d: %d,%d-%d,%d type %d op %d color %08lx: %.2f ms\n", s->w, s->h, r[i].x0, r[i].y0, r[i].x1, r[i].y1,
				r[i].sm.type, r[i].op, (unsigned long)r[i].sm.color, (double)(svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000.0));
	}
	free(r);
}

static void fill_queue(Surface* s, const Sampler* sm, int op, int x0, int y0, int x1, int y1)
{
	bool covers = x0 == 0 && y0 == 0 && x1 == s->w && y1 == s->h &&
		sm->type == PAINT_COLOR && (op == OP_COPY || (op == OP_SOURCE_OVER && (sm->color >> 24) == 255));
	if (covers) surface_drop_pending(s);
	if (s->npending == MAX_PENDING) surface_flush(s);
	if (!s->pending)
	{
		s->pending = malloc(sizeof(FillRec) * MAX_PENDING);
		if (!s->pending) { fill_exec(s, sm, op, x0, y0, x1, y1); return; }
	}
	FillRec* r = (FillRec*)s->pending + s->npending++;
	r->sm = *sm;
	r->op = op; r->x0 = x0; r->y0 = y0; r->x1 = x1; r->y1 = y1;
	fills_queued++;
}

/* --- polygon fill (non-zero winding, one sample per pixel) --------------------------------- */

typedef struct { float x0, y0, x1, y1; int dir; } Edge;

static int cmp_float(const void* a, const void* b)
{
	float x = *(const float*)a, y = *(const float*)b;
	return x < y ? -1 : x > y;
}

static void fill_polygons(Ctx* c, const Path* p, const Paint* paint)
{
	native_op = "fill (path)";
	Surface* s = ctx_surface(c);
	if (!s || p->n < 2 || !surface_ensure(s)) return;
	State* st = &c->st;
	int ne = 0;
	Edge* edges = malloc(sizeof(Edge) * (p->n + p->nsub + 1));
	if (!edges) return;
	float miny = 1e30f, maxy = -1e30f;
	for (int si = 0; si < p->nsub; si++)
	{
		int a = p->starts[si], b = si + 1 < p->nsub ? p->starts[si + 1] : p->n;
		for (int i = a; i < b; i++)
		{
			Pt p0 = p->pts[i], p1 = p->pts[i + 1 < b ? i + 1 : a];
			if (p0.y == p1.y) continue;
			Edge* e = &edges[ne++];
			if (p0.y < p1.y) { e->x0 = p0.x; e->y0 = p0.y; e->x1 = p1.x; e->y1 = p1.y; e->dir = 1; }
			else { e->x0 = p1.x; e->y0 = p1.y; e->x1 = p0.x; e->y1 = p0.y; e->dir = -1; }
			if (e->y0 < miny) miny = e->y0;
			if (e->y1 > maxy) maxy = e->y1;
		}
	}
	int cx0, cy0, cx1, cy1;
	clip_box(st, s, &cx0, &cy0, &cx1, &cy1);
	int y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
	if (y0 < cy0) y0 = cy0;
	if (y1 > cy1) y1 = cy1;
	Sampler sm;
	sampler_init(&sm, st, paint, c->ctx);
	typedef struct { float x; int dir; } Cross;
	Cross* xs = malloc(sizeof(Cross) * (ne + 1));
	if (!xs) { free(edges); return; }
	s->version++;
	for (int y = y0; y < y1; y++)
	{
		float sy = y + 0.5f;
		int nx = 0;
		for (int i = 0; i < ne; i++)
		{
			Edge* e = &edges[i];
			if (sy < e->y0 || sy >= e->y1) continue;
			xs[nx].x = e->x0 + (sy - e->y0) * (e->x1 - e->x0) / (e->y1 - e->y0);
			xs[nx].dir = e->dir;
			nx++;
		}
		/* sort crossings by x (insertion sort: few per row) */
		for (int i = 1; i < nx; i++)
		{
			Cross t = xs[i];
			int j = i - 1;
			while (j >= 0 && xs[j].x > t.x) { xs[j + 1] = xs[j]; j--; }
			xs[j + 1] = t;
		}
		int wind = 0;
		uint32_t* row = s->px + y * s->w;
		for (int i = 0; i + 1 <= nx; i++)
		{
			wind += xs[i].dir;
			if (wind == 0 || i + 1 >= nx) continue;
			int xa = (int)floorf(xs[i].x + 0.5f), xb = (int)floorf(xs[i + 1].x + 0.5f);
			if (xa < cx0) xa = cx0;
			if (xb > cx1) xb = cx1;
			for (int x = xa; x < xb; x++) row[x] = blend(st->op, sample(&sm, x, y), row[x]);
		}
	}
	free(xs);
	free(edges);
	(void)cmp_float;
}

/* --- drawImage ----------------------------------------------------------------------------- */

static inline uint32_t bilinear(const Surface* src, double u, double v, int sx0, int sy0, int sx1, int sy1)
{
	u -= 0.5; v -= 0.5;
	int x0 = (int)floor(u), y0 = (int)floor(v);
	uint32_t fx = (uint32_t)((u - x0) * 256), fy = (uint32_t)((v - y0) * 256);
	int x1 = x0 + 1, y1 = y0 + 1;
	if (x0 < sx0) x0 = sx0;
	if (y0 < sy0) y0 = sy0;
	if (x1 > sx1 - 1) x1 = sx1 - 1;
	if (y1 > sy1 - 1) y1 = sy1 - 1;
	if (x0 > sx1 - 1) x0 = sx1 - 1;
	if (y0 > sy1 - 1) y0 = sy1 - 1;
	uint32_t p00 = src->px[y0 * src->w + x0], p10 = src->px[y0 * src->w + x1];
	uint32_t p01 = src->px[y1 * src->w + x0], p11 = src->px[y1 * src->w + x1];
	uint32_t top = scale_px(p00, 256 - fx) + scale_px(p10, fx);
	uint32_t bot = scale_px(p01, 256 - fx) + scale_px(p11, fx);
	return scale_px(top, 256 - fy) + scale_px(bot, fy);
}

/* How a drawImage maps device pixels into the source picture. */
typedef struct
{
	const Surface* src;
	int op;
	uint32_t ga;
	bool smooth;
	double ia, ib, ic, id, ie, iff;   /* device -> user */
	double sx, sy, sw, sh, dx, dy, inv_kx, inv_ky;
	int isx0, isy0, isx1, isy1;
} DrawMap;

/* Any transform: each device pixel mapped back into the source. */
static void draw_general_rows(Surface* s, const DrawMap* m, int x0, int y0, int x1, int y1)
{
	const Surface* src = m->src;
	for (int y = y0; y < y1; y++)
	{
		uint32_t* drow = s->px + y * s->w;
		double py = y + 0.5;
		for (int x = x0; x < x1; x++)
		{
			double px = x + 0.5;
			double uxx = m->ia * px + m->ic * py + m->ie, uyy = m->ib * px + m->id * py + m->iff;   /* user space */
			double u = m->sx + (uxx - m->dx) * m->inv_kx, v = m->sy + (uyy - m->dy) * m->inv_ky;      /* source space */
			if (u < m->sx || v < m->sy || u >= m->sx + m->sw || v >= m->sy + m->sh) continue;
			uint32_t p;
			if (m->smooth) p = bilinear(src, u, v, m->isx0, m->isy0, m->isx1, m->isy1);
			else
			{
				int iu = (int)u, iv = (int)v;
				if (iu >= src->w) iu = src->w - 1;
				if (iv >= src->h) iv = src->h - 1;
				p = src->px[iv * src->w + iu];
			}
			drow[x] = blend(m->op, scale_px(p, m->ga), drow[x]);
		}
	}
}

/* One row of a scaled drawImage: vrow holds the source row already blended vertically (indexed by
 * source column); each pixel blends two of its columns. */
static void __attribute__((noinline)) row_scaled_over(uint32_t* restrict d, const uint32_t* restrict vrow, const int32_t* restrict c0,
	const int32_t* restrict c1, const int32_t* restrict cf, int n, uint32_t ga)
{
	for (int i = 0; i < n; i++)
	{
		int32_t f = cf[i];
		if (f < 0) continue;
		uint32_t p = f ? scale_px(vrow[c0[i]], 256 - (uint32_t)f) + scale_px(vrow[c1[i]], (uint32_t)f) : vrow[c0[i]];
		if (ga < 256) p = scale_px(p, ga);
		uint32_t a = p >> 24;
		if (a == 255) d[i] = p;
		else if (p) d[i] = over(p, d[i]);
	}
}

static void __attribute__((noinline)) row_scaled_op(uint32_t* restrict d, const uint32_t* restrict vrow, const int32_t* restrict c0,
	const int32_t* restrict c1, const int32_t* restrict cf, int n, uint32_t ga, int op)
{
	for (int i = 0; i < n; i++)
	{
		int32_t f = cf[i];
		if (f < 0) continue;
		uint32_t p = f ? scale_px(vrow[c0[i]], 256 - (uint32_t)f) + scale_px(vrow[c1[i]], (uint32_t)f) : vrow[c0[i]];
		d[i] = blend(op, scale_px(p, ga), d[i]);
	}
}

/* Scaled but not rotated: the source column depends only on x and the row only on y, so both are
 * worked out once per column and per row (with draw_general_rows' arithmetic). With smoothing, the
 * two source rows are blended once per row and then each pixel blends two columns: bilinear like
 * draw_general_rows' but vertical first, so a channel can differ by a level or two. False if out of
 * memory for the tables. */
static bool draw_axis_rows(Surface* s, const DrawMap* m, int x0, int y0, int x1, int y1, int ox, int oy)
{
	const Surface* src = m->src;
	const bool smooth = m->smooth;
	const int sw = src->w;
	int n = x1 - x0;
	int32_t* tab = malloc((size_t)n * 3 * sizeof(int32_t) + (size_t)sw * sizeof(uint32_t));
	if (!tab) return false;
	int32_t *c0 = tab, *c1 = tab + n, *cf = tab + 2 * n;   /* left and right source column, weight of the right (-1: outside) */
	uint32_t* vbuf = (uint32_t*)(tab + 3 * n);              /* the vertically blended source row */
	int cmin = sw, cmax = -1;
	double py0 = y0 + 0.5;
	for (int i = 0; i < n; i++)
	{
		double px = x0 + i + 0.5;
		double uxx = m->ia * px + m->ic * py0 + m->ie;
		double u = m->sx + (uxx - m->dx) * m->inv_kx;
		if (u < m->sx || u >= m->sx + m->sw) { cf[i] = -1; continue; }
		int a, b, f;
		if (smooth)
		{
			double uu = u - 0.5;
			a = (int)floor(uu);
			f = (int)((uu - a) * 256);
			b = a + 1;
			if (a < m->isx0) a = m->isx0;
			if (b > m->isx1 - 1) b = m->isx1 - 1;
			if (a > m->isx1 - 1) a = m->isx1 - 1;
		}
		else
		{
			a = (int)u;
			if (a >= sw) a = sw - 1;
			b = a;
			f = 0;
		}
		c0[i] = a; c1[i] = b; cf[i] = f;
		if (a < cmin) cmin = a;
		if (b > cmax) cmax = b;
	}
	if (cmax < 0) { free(tab); return true; }
	double px0 = x0 + 0.5;
	int last_a = -1, last_b = -1;
	uint32_t last_fy = 0;
	for (int y = y0; y < y1; y++)
	{
		double py = y + 0.5;
		double uyy = m->ib * px0 + m->id * py + m->iff;
		double v = m->sy + (uyy - m->dy) * m->inv_ky;
		if (v < m->sy || v >= m->sy + m->sh) continue;
		int a, b;
		uint32_t fy;
		if (smooth)
		{
			double vv = v - 0.5;
			a = (int)floor(vv);
			fy = (uint32_t)((vv - a) * 256);
			b = a + 1;
			if (a < m->isy0) a = m->isy0;
			if (b > m->isy1 - 1) b = m->isy1 - 1;
			if (a > m->isy1 - 1) a = m->isy1 - 1;
		}
		else
		{
			a = (int)v;
			if (a >= src->h) a = src->h - 1;
			b = a;
			fy = 0;
		}
		const uint32_t* vrow;
		if (fy == 0 || a == b) vrow = src->px + a * sw;
		else
		{
			if (a != last_a || b != last_b || fy != last_fy)
			{
				const uint32_t *r0 = src->px + a * sw, *r1 = src->px + b * sw;
				for (int c = cmin; c <= cmax; c++) vbuf[c] = scale_px(r0[c], 256 - fy) + scale_px(r1[c], fy);
				last_a = a; last_b = b; last_fy = fy;
			}
			vrow = vbuf;
		}
		uint32_t* drow = s->px + (y - oy) * s->w + (x0 - ox);   /* (ox, oy: where s sits on the device) */
		if (m->op == OP_SOURCE_OVER) row_scaled_over(drow, vrow, c0, c1, cf, n, m->ga);
		else row_scaled_op(drow, vrow, c0, c1, cf, n, m->ga, m->op);
	}
	free(tab);
	return true;
}

/* A scaled drawImage that repeats unchanged (a fog layer, a stretched background) keeps its scaled
 * pixels: the second identical draw (same picture version, mapping and device rectangle) stores
 * them, and later ones blend them 1:1. Only for source-over and lighter, where the pixels outside
 * the picture (0 here) change nothing. The source surface owns the cache. */
typedef struct
{
	DrawMap m;           /* with src cleared and op/ga set to 0: what the pixels depend on */
	int x0, y0, x1, y1;
	uint32_t version;
} ScaleKey;
typedef struct
{
	ScaleKey key;
	bool built;
	uint32_t px[];
} ScaleCache;

static size_t scache_bytes, scache_hits, scache_builds;
#define SCACHE_MAX (12u * 1024 * 1024)

static size_t scache_size(const ScaleCache* c) { return c->built ? (size_t)(c->key.x1 - c->key.x0) * (c->key.y1 - c->key.y0) * 4 : 0; }

static void scache_free(Surface* src)
{
	ScaleCache* c = src->scache;
	if (!c) return;
	scache_bytes -= scache_size(c);
	free(c);
	src->scache = NULL;
}

/* Drops one cache to free memory (canvas_make_room). */
static bool scache_drop_one(void)
{
	for (Surface* it = surf_list; it; it = it->next)
		if (it->scache && ((ScaleCache*)it->scache)->built) { scache_free(it); return true; }
	return false;
}

static bool draw_scaled_cached(Surface* s, const DrawMap* m, int x0, int y0, int x1, int y1)
{
	Surface* src = (Surface*)m->src;
	int n = x1 - x0, rows = y1 - y0;
	if ((size_t)n * rows < 32 * 1024) return false;   /* small draws: not worth the memory */
	ScaleKey key;
	memset(&key, 0, sizeof(key));   /* padding too: compared with memcmp */
	key.m.smooth = m->smooth;
	key.m.ia = m->ia; key.m.ib = m->ib; key.m.ic = m->ic; key.m.id = m->id; key.m.ie = m->ie; key.m.iff = m->iff;
	key.m.sx = m->sx; key.m.sy = m->sy; key.m.sw = m->sw; key.m.sh = m->sh; key.m.dx = m->dx; key.m.dy = m->dy;
	key.m.inv_kx = m->inv_kx; key.m.inv_ky = m->inv_ky;
	key.m.isx0 = m->isx0; key.m.isy0 = m->isy0; key.m.isx1 = m->isx1; key.m.isy1 = m->isy1;
	key.x0 = x0; key.y0 = y0; key.x1 = x1; key.y1 = y1;
	key.version = src->version;
	ScaleCache* c = src->scache;
	if (!c || memcmp(&c->key, &key, sizeof(key)))
	{
		/* first sight of this draw: remember it */
		scache_free(src);
		c = malloc(sizeof(ScaleCache));
		if (!c) return false;
		c->key = key;
		c->built = false;
		src->scache = c;
		return false;
	}
	if (!c->built)
	{
		/* the second identical draw: keep the scaled pixels */
		size_t bytes = (size_t)n * rows * 4;
		if (scache_bytes + bytes > SCACHE_MAX) return false;
		ScaleCache* b = calloc(1, sizeof(ScaleCache) + bytes);
		if (!b) return false;
		b->key = key;
		Surface tmp;
		memset(&tmp, 0, sizeof(tmp));
		tmp.w = n; tmp.h = rows; tmp.px = b->px;
		DrawMap mm = *m;
		mm.op = OP_SOURCE_OVER; mm.ga = 256;   /* over transparent: the scaled pixels themselves */
		if (!draw_axis_rows(&tmp, &mm, x0, y0, x1, y1, x0, y0)) { free(b); return false; }
		b->built = true;
		free(c);
		src->scache = c = b;
		scache_bytes += bytes;
		scache_builds++;
	}
	else scache_hits++;
	uint32_t ga = m->ga;
	for (int y = 0; y < rows; y++)
	{
		uint32_t* d = s->px + (y0 + y) * s->w + x0;
		const uint32_t* p = c->px + (size_t)y * n;
		if (m->op == OP_LIGHTER) { if (ga >= 256) row_lighter(d, p, n); else row_lighter_alpha(d, p, n, ga); }
		else if (ga >= 256) row_over(d, p, n);
		else row_over_alpha(d, p, n, ga);
	}
	return true;
}

static void draw_image(Ctx* c, Surface* src, double sx, double sy, double sw, double sh,
	double dx, double dy, double dw, double dh)
{
	native_op = "drawImage";
	Surface* s = ctx_surface(c);
	State* st = &c->st;
	if (!s || !src || sw == 0 || sh == 0 || dw == 0 || dh == 0) return;
	/* an empty canvas draws nothing, except with the operations where transparent source pixels erase */
	if (!src->px && (st->op == OP_SOURCE_OVER || st->op == OP_LIGHTER || st->op == OP_DEST_OVER || st->op == OP_DEST_OUT ||
		st->op == OP_SOURCE_ATOP || st->op == OP_XOR || st->op == OP_MULTIPLY || st->op == OP_SCREEN)) return;
	if (!surface_ensure(s) || !surface_ensure(src)) return;
	/* negative sizes flip the rectangle the other way */
	if (sw < 0) { sx += sw; sw = -sw; }
	if (sh < 0) { sy += sh; sh = -sh; }
	if (dw < 0) { dx += dw; dw = -dw; }
	if (dh < 0) { dy += dh; dh = -dh; }
	/* clip the source rectangle to the source picture, adjusting the destination to match */
	double kx = dw / sw, ky = dh / sh;
	if (sx < 0) { dx -= sx * kx; dw += sx * kx; sw += sx; sx = 0; }
	if (sy < 0) { dy -= sy * ky; dh += sy * ky; sh += sy; sy = 0; }
	if (sx + sw > src->w) { double cut = sx + sw - src->w; sw -= cut; dw -= cut * kx; }
	if (sy + sh > src->h) { double cut = sy + sh - src->h; sh -= cut; dh -= cut * ky; }
	if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;

	uint32_t ga = (uint32_t)(st->alpha * 256 + 0.5);
	if (ga > 256) ga = 256;
	if (ga == 0 && st->op != OP_COPY) return;
	int op = st->op;
	int cx0, cy0, cx1, cy1;
	clip_box(st, s, &cx0, &cy0, &cx1, &cy1);

	/* the destination quad in device space */
	double qx[4], qy[4];
	double ux[4] = { dx, dx + dw, dx + dw, dx }, uy[4] = { dy, dy, dy + dh, dy + dh };
	double minx = 1e30, miny = 1e30, maxx = -1e30, maxy = -1e30;
	for (int i = 0; i < 4; i++)
	{
		qx[i] = st->a * ux[i] + st->c * uy[i] + st->e;
		qy[i] = st->b * ux[i] + st->d * uy[i] + st->f;
		if (qx[i] < minx) minx = qx[i];
		if (qx[i] > maxx) maxx = qx[i];
		if (qy[i] < miny) miny = qy[i];
		if (qy[i] > maxy) maxy = qy[i];
	}
	int x0 = (int)floor(minx + 0.5), x1 = (int)floor(maxx + 0.5), y0 = (int)floor(miny + 0.5), y1 = (int)floor(maxy + 0.5);
	if (x0 < cx0) x0 = cx0;
	if (y0 < cy0) y0 = cy0;
	if (x1 > cx1) x1 = cx1;
	if (y1 > cy1) y1 = cy1;
	if (x0 >= x1 || y0 >= y1) return;
	s->version++;

	int isx0 = (int)floor(sx), isy0 = (int)floor(sy);
	int isx1 = (int)ceil(sx + sw), isy1 = (int)ceil(sy + sh);
	if (isx1 > src->w) isx1 = src->w;
	if (isy1 > src->h) isy1 = src->h;

	/* fast path: no scaling, no rotation, whole-pixel position */
	bool axis = is_axis_aligned(st);
	double scale_x = st->a * kx, scale_y = st->d * ky;
	if (axis && fabs(scale_x - 1) < 1e-9 && fabs(scale_y - 1) < 1e-9)
	{
		double ox = st->a * dx + st->e - sx, oy = st->d * dy + st->f - sy;   /* device = source + o */
		if (fabs(ox - floor(ox + 0.5)) < 1e-6 && fabs(oy - floor(oy + 0.5)) < 1e-6)
		{
			int iox = (int)floor(ox + 0.5), ioy = (int)floor(oy + 0.5);
			for (int y = y0; y < y1; y++)
			{
				int syy = y - ioy;
				if (syy < isy0 || syy >= isy1) continue;
				uint32_t* drow = s->px + y * s->w;
				const uint32_t* srow = src->px + syy * src->w;
				int xa = x0, xb = x1;
				if (xa - iox < isx0) xa = isx0 + iox;
				if (xb - iox > isx1) xb = isx1 + iox;
				if (op == OP_COPY && ga == 256) { if (xb > xa) memcpy(drow + xa, srow + xa - iox, (xb - xa) * 4); continue; }
				if (xb <= xa) continue;
				if (op == OP_SOURCE_OVER && ga == 256) { row_over(drow + xa, srow + xa - iox, xb - xa); continue; }
				if (op == OP_SOURCE_OVER) { row_over_alpha(drow + xa, srow + xa - iox, xb - xa, ga); continue; }
				if (ga == 256 && op == OP_MULTIPLY) { row_multiply(drow + xa, srow + xa - iox, xb - xa); continue; }
				if (ga == 256 && op == OP_LIGHTER) { row_lighter(drow + xa, srow + xa - iox, xb - xa); continue; }
				if (op == OP_LIGHTER) { row_lighter_alpha(drow + xa, srow + xa - iox, xb - xa, ga); continue; }
				for (int x = xa; x < xb; x++) drow[x] = blend(op, scale_px(srow[x - iox], ga), drow[x]);
			}
			return;
		}
	}

	/* general case: map each device pixel back into the source */
	/* device -> user: inverse of the current transform */
	double det = st->a * st->d - st->b * st->c;
	if (fabs(det) < 1e-12) return;
	double ia = st->d / det, ib = -st->b / det, ic = -st->c / det, id = st->a / det;
	double ie = (st->c * st->f - st->d * st->e) / det, iff = (st->b * st->e - st->a * st->f) / det;
	bool smooth = st->smoothing && !(axis && fabs(fabs(scale_x) - 1) < 1e-9 && fabs(fabs(scale_y) - 1) < 1e-9);
	DrawMap m = { src, op, ga, smooth, ia, ib, ic, id, ie, iff, sx, sy, sw, sh, dx, dy, sw / dw, sh / dh, isx0, isy0, isx1, isy1 };
	if (axis)
	{
		if ((op == OP_SOURCE_OVER || op == OP_LIGHTER) && draw_scaled_cached(s, &m, x0, y0, x1, y1)) return;
		if (draw_axis_rows(s, &m, x0, y0, x1, y1, 0, 0)) return;
	}
	draw_general_rows(s, &m, x0, y0, x1, y1);
}

/* --- text ---------------------------------------------------------------------------------- */

static int utf8_next(const char** sp, const char* end)
{
	const uint8_t* s = (const uint8_t*)*sp;
	int c = *s++;
	if (c >= 0x80)
	{
		int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
		c &= n == 3 ? 0x07 : n == 2 ? 0x0F : 0x1F;
		while (n-- > 0 && (const char*)s < end && (*s & 0xC0) == 0x80) c = (c << 6) | (*s++ & 0x3F);
	}
	*sp = (const char*)s;
	return c;
}

/* Width of a string in px at the given size (no transform). */
static double text_width(const FontSpec* fs, const char* str, size_t len)
{
	if (fs->font < 0) return len * fs->size * 0.5;
	Font* f = &fonts[fs->font];
	float scale = stbtt_ScaleForMappingEmToPixels(&f->info, fs->size);
	const char* p = str, *end = str + len;
	double w = 0;
	int prev = 0;
	while (p < end)
	{
		int cp = utf8_next(&p, end);
		int adv, lsb;
		stbtt_GetCodepointHMetrics(&f->info, cp, &adv, &lsb);
		if (prev) w += stbtt_GetCodepointKernAdvance(&f->info, prev, cp) * scale;
		w += adv * scale + (fs->bold ? 1 : 0);
		prev = cp;
	}
	return w;
}

static void draw_text(Ctx* c, const char* str, size_t len, double x, double y, double max_width, bool stroke)
{
	native_op = "text";
	Surface* s = ctx_surface(c);
	State* st = &c->st;
	if (!s || st->font.font < 0 || !len || !surface_ensure(s)) return;
	Font* f = &fonts[st->font.font];
	const FontSpec* fs = &st->font;
	double width = text_width(fs, str, len);
	double squeeze = 1;
	if (max_width > 0 && width > max_width) { squeeze = max_width / width; width = max_width; }
	/* alignment (start/end are left/right: MV only draws left-to-right text) */
	if (st->align == ALIGN_CENTER) x -= width / 2;
	else if (st->align == ALIGN_RIGHT || st->align == ALIGN_END) x -= width;
	float scale = stbtt_ScaleForMappingEmToPixels(&f->info, fs->size);
	double asc = f->ascent * scale, desc = f->descent * scale;   /* desc is negative */
	switch (st->baseline)
	{
	case BASE_TOP: case BASE_HANGING: y += asc; break;
	case BASE_MIDDLE: y += (asc + desc) / 2; break;
	case BASE_BOTTOM: case BASE_IDEOGRAPHIC: y += desc; break;
	default: break;
	}
	/* only translation and scale are honoured for text */
	double tsx = sqrt(st->a * st->a + st->b * st->b), tsy = sqrt(st->c * st->c + st->d * st->d);
	double ox = st->a * x + st->c * y + st->e, oy = st->b * x + st->d * y + st->f;
	float size_y = (float)(fs->size * tsy), size_x = (float)(fs->size * tsx * squeeze);
	if (size_y < 1 || size_x < 0.5f) return;
	float stroke_r = stroke ? (float)(st->line_width * tsy / 2) : 0;
	if (stroke && stroke_r <= 0) return;
	float dscale_x = scale * (float)(tsx * squeeze);

	Sampler sm;
	sampler_init(&sm, st, stroke ? &st->stroke : &st->fill, c->ctx);
	int cx0, cy0, cx1, cy1;
	clip_box(st, s, &cx0, &cy0, &cx1, &cy1);
	s->version++;
	double pen = ox;
	int prev = 0;
	const char* p = str, *end = str + len;
	while (p < end)
	{
		int cp = utf8_next(&p, end);
		if (prev) pen += stbtt_GetCodepointKernAdvance(&f->info, prev, cp) * dscale_x;
		int adv, lsb;
		stbtt_GetCodepointHMetrics(&f->info, cp, &adv, &lsb);
		Glyph* g = glyph_get(st->font.font, cp, size_x, size_y, stroke_r, fs->bold);
		if (g->cov)
		{
			int gx = (int)floor(pen + 0.5) + g->xoff, gy = (int)floor(oy + 0.5) + g->yoff;
			for (int yy = 0; yy < g->h; yy++)
			{
				int dy = gy + yy;
				if (dy < cy0 || dy >= cy1) continue;
				uint32_t* row = s->px + dy * s->w;
				const uint8_t* cov = g->cov + yy * g->w;
				for (int xx = 0; xx < g->w; xx++)
				{
					int dx = gx + xx;
					if (dx < cx0 || dx >= cx1 || !cov[xx]) continue;
					row[dx] = blend(st->op, scale_px(sample(&sm, dx, dy), cov[xx] + (cov[xx] >> 7)), row[dx]);
				}
			}
		}
		pen += adv * dscale_x + (fs->bold ? tsx : 0);
		prev = cp;
	}
}

/* --- JS bindings ---------------------------------------------------------------------------- */

static double arg_num(JSContext* ctx, JSValueConst v)
{
	double d = 0;
	JS_ToFloat64(ctx, &d, v);
	return d;
}

#define CTX_OR_THROW Ctx* c = ctx_get(ctx, this_val); if (!c) return JS_EXCEPTION

static JSValue js_ctx_save(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	if (c->depth >= MAX_SAVE) return JS_UNDEFINED;
	State* sv = &c->stack[c->depth++];
	*sv = c->st;
	sv->fill.obj = JS_DupValue(ctx, c->st.fill.obj);
	sv->stroke.obj = JS_DupValue(ctx, c->st.stroke.obj);
	return JS_UNDEFINED;
}

static JSValue js_ctx_restore(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	if (c->depth <= 0) return JS_UNDEFINED;
	paint_free(JS_GetRuntime(ctx), &c->st.fill);
	paint_free(JS_GetRuntime(ctx), &c->st.stroke);
	c->st = c->stack[--c->depth];
	return JS_UNDEFINED;
}

static JSValue js_ctx_set_transform(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	if (argc < 6)
	{
		/* setTransform() / setTransform(DOMMatrix-like) */
		if (argc == 1 && JS_IsObject(argv[0]))
		{
			const char* k[6] = { "a", "b", "c", "d", "e", "f" };
			double* dst[6] = { &c->st.a, &c->st.b, &c->st.c, &c->st.d, &c->st.e, &c->st.f };
			for (int i = 0; i < 6; i++) { JSValue v = JS_GetPropertyStr(ctx, argv[0], k[i]); *dst[i] = arg_num(ctx, v); JS_FreeValue(ctx, v); }
		}
		else { c->st.a = 1; c->st.b = 0; c->st.c = 0; c->st.d = 1; c->st.e = 0; c->st.f = 0; }
		return JS_UNDEFINED;
	}
	c->st.a = arg_num(ctx, argv[0]); c->st.b = arg_num(ctx, argv[1]); c->st.c = arg_num(ctx, argv[2]);
	c->st.d = arg_num(ctx, argv[3]); c->st.e = arg_num(ctx, argv[4]); c->st.f = arg_num(ctx, argv[5]);
	return JS_UNDEFINED;
}

static void mul_transform(State* st, double a, double b, double cc, double d, double e, double f)
{
	double na = st->a * a + st->c * b, nb = st->b * a + st->d * b;
	double nc = st->a * cc + st->c * d, nd = st->b * cc + st->d * d;
	double ne = st->a * e + st->c * f + st->e, nf = st->b * e + st->d * f + st->f;
	st->a = na; st->b = nb; st->c = nc; st->d = nd; st->e = ne; st->f = nf;
}

static JSValue js_ctx_transform(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	if (argc < 6) return JS_UNDEFINED;
	mul_transform(&c->st, arg_num(ctx, argv[0]), arg_num(ctx, argv[1]), arg_num(ctx, argv[2]),
		arg_num(ctx, argv[3]), arg_num(ctx, argv[4]), arg_num(ctx, argv[5]));
	return JS_UNDEFINED;
}

static JSValue js_ctx_translate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	mul_transform(&c->st, 1, 0, 0, 1, arg_num(ctx, argv[0]), arg_num(ctx, argv[1]));
	return JS_UNDEFINED;
}

static JSValue js_ctx_scale(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	mul_transform(&c->st, arg_num(ctx, argv[0]), 0, 0, arg_num(ctx, argv[1]), 0, 0);
	return JS_UNDEFINED;
}

static JSValue js_ctx_rotate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	double r = arg_num(ctx, argv[0]), cs = cos(r), sn = sin(r);
	mul_transform(&c->st, cs, sn, -sn, cs, 0, 0);
	return JS_UNDEFINED;
}

static JSValue js_ctx_reset_transform(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	c->st.a = 1; c->st.b = 0; c->st.c = 0; c->st.d = 1; c->st.e = 0; c->st.f = 0;
	return JS_UNDEFINED;
}

static JSValue js_ctx_fill_rect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	u64 tr0 = svcGetSystemTick();
	PROF(PROF_FILL_RECT, fill_rect(c, arg_num(ctx, argv[0]), arg_num(ctx, argv[1]), arg_num(ctx, argv[2]), arg_num(ctx, argv[3]), &c->st.fill, false));
	bool slow = svcGetSystemTick() - tr0 > SLOW_TICKS && slow_logged < 60;
	if (trace_left > 0 || slow)
	{
		if (slow) slow_logged++; else trace_left--;
		const Gradient* g = c->st.fill.type == PAINT_GRADIENT ? JS_GetOpaque(c->st.fill.obj, gradient_class) : NULL;
		log_printf("fillRect %.0f,%.0f %.0fx%.0f paint %d%s op %d alpha %.2f transform %.2f %.2f %.2f %.2f: %.2f ms%s\n",
			arg_num(ctx, argv[0]), arg_num(ctx, argv[1]), arg_num(ctx, argv[2]), arg_num(ctx, argv[3]), c->st.fill.type,
			g ? (g->radial ? " radial" : " linear") : "", c->st.op, c->st.alpha, c->st.a, c->st.b, c->st.c, c->st.d,
			(double)(svcGetSystemTick() - tr0) / (SYSCLOCK_ARM11 / 1000.0), "");
		if (g) log_printf("   gradient %.1f,%.1f r%.1f -> %.1f,%.1f r%.1f\n", g->x0, g->y0, g->r0, g->x1, g->y1, g->r1);
	}
	return JS_UNDEFINED;
}

static JSValue js_ctx_clear_rect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	PROF(PROF_CLEAR, fill_rect(c, arg_num(ctx, argv[0]), arg_num(ctx, argv[1]), arg_num(ctx, argv[2]), arg_num(ctx, argv[3]), NULL, true));
	return JS_UNDEFINED;
}

static JSValue js_ctx_stroke_rect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	double x = arg_num(ctx, argv[0]), y = arg_num(ctx, argv[1]), w = arg_num(ctx, argv[2]), h = arg_num(ctx, argv[3]);
	double lw = c->st.line_width, hw = lw / 2;
	fill_rect(c, x - hw, y - hw, w + lw, lw, &c->st.stroke, false);
	fill_rect(c, x - hw, y + h - hw, w + lw, lw, &c->st.stroke, false);
	fill_rect(c, x - hw, y + hw, lw, h - lw, &c->st.stroke, false);
	fill_rect(c, x + w - hw, y + hw, lw, h - lw, &c->st.stroke, false);
	return JS_UNDEFINED;
}

static JSValue js_ctx_draw_image(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	Surface* src = source_surface(ctx, argv[0]);
	if (!src) return JS_UNDEFINED;   /* an image that hasn't loaded draws nothing */
	double sx = 0, sy = 0, sw = src->w, sh = src->h, dx, dy, dw = src->w, dh = src->h;
	if (argc >= 9)
	{
		sx = arg_num(ctx, argv[1]); sy = arg_num(ctx, argv[2]); sw = arg_num(ctx, argv[3]); sh = arg_num(ctx, argv[4]);
		dx = arg_num(ctx, argv[5]); dy = arg_num(ctx, argv[6]); dw = arg_num(ctx, argv[7]); dh = arg_num(ctx, argv[8]);
	}
	else if (argc >= 5)
	{
		dx = arg_num(ctx, argv[1]); dy = arg_num(ctx, argv[2]); dw = arg_num(ctx, argv[3]); dh = arg_num(ctx, argv[4]);
	}
	else if (argc >= 3) { dx = arg_num(ctx, argv[1]); dy = arg_num(ctx, argv[2]); }
	else return JS_UNDEFINED;
	u64 tr0 = svcGetSystemTick();
	int pend = src->npending;
	Surface* ds0 = ctx_surface(c);
	int dpend = ds0 ? ds0->npending : 0;
	PROF(PROF_DRAW_IMAGE, draw_image(c, src, sx, sy, sw, sh, dx, dy, dw, dh));
	bool slow = svcGetSystemTick() - tr0 > SLOW_TICKS && slow_logged < 60;
	if (trace_left > 0 || slow)
	{
		if (slow) slow_logged++; else trace_left--;
		Surface* ds = ctx_surface(c);
		log_printf("drawImage %dx%d (%d queued) %.0f,%.0f %.0fx%.0f -> %dx%d (%d queued) at %.0f,%.0f %.0fx%.0f op %d alpha %.2f transform %.2f %.2f %.2f %.2f %.1f %.1f: %.2f ms\n",
			src->w, src->h, pend, sx, sy, sw, sh, ds ? ds->w : 0, ds ? ds->h : 0, dpend, dx, dy, dw, dh, c->st.op, c->st.alpha,
			c->st.a, c->st.b, c->st.c, c->st.d, c->st.e, c->st.f, (double)(svcGetSystemTick() - tr0) / (SYSCLOCK_ARM11 / 1000.0));
	}
	return JS_UNDEFINED;
}

static JSValue text_common(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, bool stroke)
{
	CTX_OR_THROW;
	size_t len;
	const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
	if (!s) return JS_EXCEPTION;
	double mw = argc > 3 && !JS_IsUndefined(argv[3]) ? arg_num(ctx, argv[3]) : 0;
	PROF(PROF_TEXT, draw_text(c, s, len, arg_num(ctx, argv[1]), arg_num(ctx, argv[2]), mw, stroke));
	JS_FreeCString(ctx, s);
	return JS_UNDEFINED;
}

static JSValue js_ctx_fill_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return text_common(ctx, this_val, argc, argv, false); }
static JSValue js_ctx_stroke_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return text_common(ctx, this_val, argc, argv, true); }

static JSValue js_ctx_measure_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	size_t len;
	const char* s = JS_ToCStringLen(ctx, &len, argv[0]);
	if (!s) return JS_EXCEPTION;
	double w = text_width(&c->st.font, s, len);
	JS_FreeCString(ctx, s);
	JSValue res = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, res, "width", JS_NewFloat64(ctx, w));
	if (c->st.font.font >= 0)
	{
		Font* f = &fonts[c->st.font.font];
		float scale = stbtt_ScaleForMappingEmToPixels(&f->info, c->st.font.size);
		JS_SetPropertyStr(ctx, res, "actualBoundingBoxAscent", JS_NewFloat64(ctx, f->ascent * scale));
		JS_SetPropertyStr(ctx, res, "actualBoundingBoxDescent", JS_NewFloat64(ctx, -f->descent * scale));
		JS_SetPropertyStr(ctx, res, "fontBoundingBoxAscent", JS_NewFloat64(ctx, f->ascent * scale));
		JS_SetPropertyStr(ctx, res, "fontBoundingBoxDescent", JS_NewFloat64(ctx, -f->descent * scale));
	}
	return res;
}

/* paths */
static void ctx_point(Ctx* c, double x, double y, float* ox, float* oy)
{
	*ox = (float)(c->st.a * x + c->st.c * y + c->st.e);
	*oy = (float)(c->st.b * x + c->st.d * y + c->st.f);
}

static JSValue js_ctx_begin_path(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	path_reset(&c->path);
	return JS_UNDEFINED;
}

static JSValue js_ctx_move_to(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	float x, y;
	ctx_point(c, arg_num(ctx, argv[0]), arg_num(ctx, argv[1]), &x, &y);
	path_new_sub(&c->path);
	path_push(&c->path, x, y);
	return JS_UNDEFINED;
}

static JSValue js_ctx_line_to(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	float x, y;
	ctx_point(c, arg_num(ctx, argv[0]), arg_num(ctx, argv[1]), &x, &y);
	if (c->path.nsub == 0) path_new_sub(&c->path);
	path_push(&c->path, x, y);
	return JS_UNDEFINED;
}

static JSValue js_ctx_close_path(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	/* subpaths are always closed when filled; a stroke of a closed path is drawn closed too */
	CTX_OR_THROW;
	c->path.closed_last = true;
	return JS_UNDEFINED;
}

static JSValue js_ctx_rect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	double x = arg_num(ctx, argv[0]), y = arg_num(ctx, argv[1]), w = arg_num(ctx, argv[2]), h = arg_num(ctx, argv[3]);
	double xs[4] = { x, x + w, x + w, x }, ys[4] = { y, y, y + h, y + h };
	path_new_sub(&c->path);
	for (int i = 0; i < 4; i++) { float px, py; ctx_point(c, xs[i], ys[i], &px, &py); path_push(&c->path, px, py); }
	return JS_UNDEFINED;
}

static JSValue js_ctx_arc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	double x = arg_num(ctx, argv[0]), y = arg_num(ctx, argv[1]), r = arg_num(ctx, argv[2]);
	double a0 = arg_num(ctx, argv[3]), a1 = arg_num(ctx, argv[4]);
	bool ccw = argc > 5 && JS_ToBool(ctx, argv[5]);
	if (r < 0) return JS_ThrowRangeError(ctx, "negative radius");
	double span = a1 - a0;
	if (!ccw) { if (span < 0) span = fmod(span, 2 * M_PI) + 2 * M_PI; if (a1 - a0 >= 2 * M_PI) span = 2 * M_PI; }
	else { if (span > 0) span = fmod(span, 2 * M_PI) - 2 * M_PI; if (a0 - a1 >= 2 * M_PI) span = -2 * M_PI; }
	double scale = sqrt(fabs(c->st.a * c->st.d - c->st.b * c->st.c));
	int n = (int)(fabs(span) * r * scale / 2) + 8;
	if (n > 512) n = 512;
	if (c->path.nsub == 0) path_new_sub(&c->path);
	for (int i = 0; i <= n; i++)
	{
		double t = a0 + span * i / n;
		float px, py;
		ctx_point(c, x + cos(t) * r, y + sin(t) * r, &px, &py);
		path_push(&c->path, px, py);
	}
	return JS_UNDEFINED;
}

static JSValue js_ctx_quadratic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	if (c->path.n == 0) return JS_UNDEFINED;
	Pt p0 = c->path.pts[c->path.n - 1];
	float cx, cy, x, y;
	ctx_point(c, arg_num(ctx, argv[0]), arg_num(ctx, argv[1]), &cx, &cy);
	ctx_point(c, arg_num(ctx, argv[2]), arg_num(ctx, argv[3]), &x, &y);
	for (int i = 1; i <= 16; i++)
	{
		float t = i / 16.0f, u = 1 - t;
		path_push(&c->path, u * u * p0.x + 2 * u * t * cx + t * t * x, u * u * p0.y + 2 * u * t * cy + t * t * y);
	}
	return JS_UNDEFINED;
}

static JSValue js_ctx_bezier(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	if (c->path.n == 0) return JS_UNDEFINED;
	Pt p0 = c->path.pts[c->path.n - 1];
	float c1x, c1y, c2x, c2y, x, y;
	ctx_point(c, arg_num(ctx, argv[0]), arg_num(ctx, argv[1]), &c1x, &c1y);
	ctx_point(c, arg_num(ctx, argv[2]), arg_num(ctx, argv[3]), &c2x, &c2y);
	ctx_point(c, arg_num(ctx, argv[4]), arg_num(ctx, argv[5]), &x, &y);
	for (int i = 1; i <= 20; i++)
	{
		float t = i / 20.0f, u = 1 - t;
		path_push(&c->path, u * u * u * p0.x + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * x,
			u * u * u * p0.y + 3 * u * u * t * c1y + 3 * u * t * t * c2y + t * t * t * y);
	}
	return JS_UNDEFINED;
}

static JSValue js_ctx_fill(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	PROF(PROF_FILL, fill_polygons(c, &c->path, &c->st.fill));
	return JS_UNDEFINED;
}

/* Strokes each segment as a filled quad (joins and caps are left square). */
static JSValue js_ctx_stroke(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	Path* p = &c->path;
	double scale = sqrt(fabs(c->st.a * c->st.d - c->st.b * c->st.c));
	float hw = (float)(c->st.line_width * scale / 2);
	if (hw < 0.5f) hw = 0.5f;
	Path quads = { 0 };
	for (int si = 0; si < p->nsub; si++)
	{
		int a = p->starts[si], b = si + 1 < p->nsub ? p->starts[si + 1] : p->n;
		bool closed = (si == p->nsub - 1) ? p->closed_last : true;
		int last = closed ? b : b - 1;
		for (int i = a; i < last; i++)
		{
			Pt p0 = p->pts[i], p1 = p->pts[i + 1 < b ? i + 1 : a];
			float dx = p1.x - p0.x, dy = p1.y - p0.y, len = sqrtf(dx * dx + dy * dy);
			if (len < 1e-4f) continue;
			float nx = -dy / len * hw, ny = dx / len * hw;
			float ex = dx / len * hw, ey = dy / len * hw;   /* extend ends so corners meet */
			path_new_sub(&quads);
			path_push(&quads, p0.x - ex + nx, p0.y - ey + ny);
			path_push(&quads, p1.x + ex + nx, p1.y + ey + ny);
			path_push(&quads, p1.x + ex - nx, p1.y + ey - ny);
			path_push(&quads, p0.x - ex - nx, p0.y - ey - ny);
		}
	}
	PROF(PROF_STROKE, fill_polygons(c, &quads, &c->st.stroke));
	free(quads.pts);
	free(quads.starts);
	return JS_UNDEFINED;
}

static JSValue js_ctx_clip(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	Path* p = &c->path;
	if (p->n == 0) { c->st.cx0 = c->st.cy0 = c->st.cx1 = c->st.cy1 = 0; return JS_UNDEFINED; }
	float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
	for (int i = 0; i < p->n; i++)
	{
		if (p->pts[i].x < minx) minx = p->pts[i].x;
		if (p->pts[i].x > maxx) maxx = p->pts[i].x;
		if (p->pts[i].y < miny) miny = p->pts[i].y;
		if (p->pts[i].y > maxy) maxy = p->pts[i].y;
	}
	int x0 = (int)floorf(minx + 0.5f), y0 = (int)floorf(miny + 0.5f), x1 = (int)floorf(maxx + 0.5f), y1 = (int)floorf(maxy + 0.5f);
	if (x0 > c->st.cx0) c->st.cx0 = x0;
	if (y0 > c->st.cy0) c->st.cy0 = y0;
	if (x1 < c->st.cx1) c->st.cx1 = x1;
	if (y1 < c->st.cy1) c->st.cy1 = y1;
	return JS_UNDEFINED;
}

static JSValue js_ctx_create_linear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	Gradient* g = calloc(1, sizeof(Gradient));
	if (!g) return JS_ThrowOutOfMemory(ctx);
	g->x0 = arg_num(ctx, argv[0]); g->y0 = arg_num(ctx, argv[1]); g->x1 = arg_num(ctx, argv[2]); g->y1 = arg_num(ctx, argv[3]);
	JSValue obj = JS_NewObjectClass(ctx, gradient_class);
	JS_SetOpaque(obj, g);
	return obj;
}

static JSValue js_ctx_create_radial(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	Gradient* g = calloc(1, sizeof(Gradient));
	if (!g) return JS_ThrowOutOfMemory(ctx);
	g->radial = true;
	g->x0 = arg_num(ctx, argv[0]); g->y0 = arg_num(ctx, argv[1]); g->r0 = arg_num(ctx, argv[2]);
	g->x1 = arg_num(ctx, argv[3]); g->y1 = arg_num(ctx, argv[4]); g->r1 = arg_num(ctx, argv[5]);
	JSValue obj = JS_NewObjectClass(ctx, gradient_class);
	JS_SetOpaque(obj, g);
	return obj;
}

static JSValue js_ctx_create_pattern(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	Surface* src = source_surface(ctx, argv[0]);
	if (!src) return JS_NULL;
	Pattern* p = calloc(1, sizeof(Pattern));
	if (!p) return JS_ThrowOutOfMemory(ctx);
	/* hold the surface object itself */
	JSValue so = JS_GetOpaque(argv[0], surface_class) ? JS_DupValue(ctx, argv[0]) : JS_GetPropertyStr(ctx, argv[0], "_surface");
	p->surf_obj = so;
	p->s = src;
	const char* rep = argc > 1 && JS_IsString(argv[1]) ? JS_ToCString(ctx, argv[1]) : NULL;
	p->rx = p->ry = true;
	if (rep)
	{
		if (!strcmp(rep, "repeat-x")) p->ry = false;
		else if (!strcmp(rep, "repeat-y")) p->rx = false;
		else if (!strcmp(rep, "no-repeat")) p->rx = p->ry = false;
		JS_FreeCString(ctx, rep);
	}
	JSValue obj = JS_NewObjectClass(ctx, pattern_class);
	JS_SetOpaque(obj, p);
	return obj;
}

/* ctx._getPixels(x, y, w, h): un-premultiplied RGBA as an ArrayBuffer (getImageData in browser.js). */
static JSValue js_ctx_get_pixels_impl(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
static JSValue js_ctx_get_pixels(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	JSValue r;
	PROF(PROF_PIXELS, r = js_ctx_get_pixels_impl(ctx, this_val, argc, argv));
	return r;
}

static JSValue js_ctx_get_pixels_impl(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	Surface* s = ctx_surface(c);
	int x, y, w, h;
	to_int(ctx, &x, argv[0]); to_int(ctx, &y, argv[1]); to_int(ctx, &w, argv[2]); to_int(ctx, &h, argv[3]);
	if (w <= 0 || h <= 0) return JS_ThrowRangeError(ctx, "getImageData: empty rectangle");
	uint8_t* out = alloc_retry((size_t)w * h * 4, true);
	if (!out) return JS_ThrowOutOfMemory(ctx);
	for (int yy = 0; yy < h; yy++)
	{
		int sy = y + yy;
		if (!s || !s->px || sy < 0 || sy >= s->h) continue;
		if (s->npending) surface_flush(s);
		for (int xx = 0; xx < w; xx++)
		{
			int sx = x + xx;
			if (sx < 0 || sx >= s->w) continue;
			uint32_t p = s->px[sy * s->w + sx];
			uint32_t a = p >> 24;
			uint8_t* o = out + ((size_t)yy * w + xx) * 4;
			if (a == 0) continue;
			o[0] = (uint8_t)((p & 0xFF) * 255 / a);
			o[1] = (uint8_t)(((p >> 8) & 0xFF) * 255 / a);
			o[2] = (uint8_t)(((p >> 16) & 0xFF) * 255 / a);
			o[3] = (uint8_t)a;
		}
	}
	JSValue buf = JS_NewArrayBufferCopy(ctx, out, (size_t)w * h * 4);
	free(out);
	return buf;
}

/* ctx._putPixels(uint8array, w, h, x, y[, dirtyX, dirtyY, dirtyW, dirtyH]) */
static JSValue js_ctx_put_pixels_impl(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
static JSValue js_ctx_put_pixels(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	JSValue r;
	PROF(PROF_PIXELS, r = js_ctx_put_pixels_impl(ctx, this_val, argc, argv));
	return r;
}

static JSValue js_ctx_put_pixels_impl(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	CTX_OR_THROW;
	Surface* s = ctx_surface(c);
	size_t size;
	uint8_t* in = JS_GetUint8Array(ctx, &size, argv[0]);
	if (!in) return JS_EXCEPTION;
	int w, h, x, y;
	to_int(ctx, &w, argv[1]); to_int(ctx, &h, argv[2]); to_int(ctx, &x, argv[3]); to_int(ctx, &y, argv[4]);
	int rx = 0, ry = 0, rw = w, rh = h;
	if (argc >= 9) { to_int(ctx, &rx, argv[5]); to_int(ctx, &ry, argv[6]); to_int(ctx, &rw, argv[7]); to_int(ctx, &rh, argv[8]); }
	if (!s || size < (size_t)w * h * 4 || !surface_ensure(s)) return JS_UNDEFINED;
	s->version++;
	for (int yy = ry; yy < ry + rh && yy < h; yy++)
	{
		if (yy < 0) continue;
		int dy = y + yy;
		if (dy < 0 || dy >= s->h) continue;
		for (int xx = rx; xx < rx + rw && xx < w; xx++)
		{
			if (xx < 0) continue;
			int dx = x + xx;
			if (dx < 0 || dx >= s->w) continue;
			const uint8_t* p = in + ((size_t)yy * w + xx) * 4;
			Rgba col = (Rgba)p[0] | (Rgba)p[1] << 8 | (Rgba)p[2] << 16 | (Rgba)p[3] << 24;
			s->px[dy * s->w + dx] = premul(col, 256);
		}
	}
	return JS_UNDEFINED;
}

/* --- properties ------------------------------------------------------------------------------ */

static void set_paint(JSContext* ctx, Paint* p, JSValueConst v)
{
	if (JS_IsString(v))
	{
		const char* s = JS_ToCString(ctx, v);
		Rgba col;
		if (s && parse_color(s, &col))
		{
			JS_FreeValue(ctx, p->obj);
			p->type = PAINT_COLOR;
			p->color = col;
			p->obj = JS_DupValue(ctx, v);
		}
		if (s) JS_FreeCString(ctx, s);
		return;
	}
	if (JS_GetOpaque(v, gradient_class)) { JS_FreeValue(ctx, p->obj); p->type = PAINT_GRADIENT; p->obj = JS_DupValue(ctx, v); }
	else if (JS_GetOpaque(v, pattern_class)) { JS_FreeValue(ctx, p->obj); p->type = PAINT_PATTERN; p->obj = JS_DupValue(ctx, v); }
}

static JSValue get_paint(JSContext* ctx, const Paint* p)
{
	if (!JS_IsUndefined(p->obj)) return JS_DupValue(ctx, p->obj);
	return JS_NewString(ctx, "#000000");
}

static JSValue js_get_fill(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return get_paint(ctx, &c->st.fill); }
static JSValue js_set_fill(JSContext* ctx, JSValueConst this_val, JSValueConst v) { CTX_OR_THROW; set_paint(ctx, &c->st.fill, v); return JS_UNDEFINED; }
static JSValue js_get_stroke(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return get_paint(ctx, &c->st.stroke); }
static JSValue js_set_stroke(JSContext* ctx, JSValueConst this_val, JSValueConst v) { CTX_OR_THROW; set_paint(ctx, &c->st.stroke, v); return JS_UNDEFINED; }

static JSValue js_get_alpha(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return JS_NewFloat64(ctx, c->st.alpha); }
static JSValue js_set_alpha(JSContext* ctx, JSValueConst this_val, JSValueConst v)
{
	CTX_OR_THROW;
	double a;
	if (JS_ToFloat64(ctx, &a, v) == 0 && a >= 0 && a <= 1) c->st.alpha = a;
	return JS_UNDEFINED;
}

static JSValue js_get_line_width(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return JS_NewFloat64(ctx, c->st.line_width); }
static JSValue js_set_line_width(JSContext* ctx, JSValueConst this_val, JSValueConst v)
{
	CTX_OR_THROW;
	double a;
	if (JS_ToFloat64(ctx, &a, v) == 0 && a > 0 && isfinite(a)) c->st.line_width = a;
	return JS_UNDEFINED;
}

static JSValue js_get_op(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return JS_NewString(ctx, op_names[c->st.op]); }
static JSValue js_set_op(JSContext* ctx, JSValueConst this_val, JSValueConst v)
{
	CTX_OR_THROW;
	const char* s = JS_ToCString(ctx, v);
	if (!s) return JS_EXCEPTION;
	for (int i = 0; i < OP_COUNT; i++) if (!strcmp(s, op_names[i])) { c->st.op = i; break; }
	if (!strcmp(s, "add")) c->st.op = OP_LIGHTER;
	JS_FreeCString(ctx, s);
	return JS_UNDEFINED;
}

static JSValue js_get_font(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return JS_NewString(ctx, c->st.font.css); }
static JSValue js_set_font(JSContext* ctx, JSValueConst this_val, JSValueConst v)
{
	CTX_OR_THROW;
	const char* s = JS_ToCString(ctx, v);
	if (!s) return JS_EXCEPTION;
	parse_font(s, &c->st.font);
	JS_FreeCString(ctx, s);
	return JS_UNDEFINED;
}

static int find_name(const char* const* names, int n, const char* s)
{
	for (int i = 0; i < n; i++) if (!strcmp(names[i], s)) return i;
	return -1;
}

static JSValue js_get_align(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return JS_NewString(ctx, align_names[c->st.align]); }
static JSValue js_set_align(JSContext* ctx, JSValueConst this_val, JSValueConst v)
{
	CTX_OR_THROW;
	const char* s = JS_ToCString(ctx, v);
	if (!s) return JS_EXCEPTION;
	int i = find_name(align_names, 5, s);
	if (i >= 0) c->st.align = i;
	JS_FreeCString(ctx, s);
	return JS_UNDEFINED;
}

static JSValue js_get_baseline(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return JS_NewString(ctx, baseline_names[c->st.baseline]); }
static JSValue js_set_baseline(JSContext* ctx, JSValueConst this_val, JSValueConst v)
{
	CTX_OR_THROW;
	const char* s = JS_ToCString(ctx, v);
	if (!s) return JS_EXCEPTION;
	int i = find_name(baseline_names, 6, s);
	if (i >= 0) c->st.baseline = i;
	JS_FreeCString(ctx, s);
	return JS_UNDEFINED;
}

static JSValue js_get_smoothing(JSContext* ctx, JSValueConst this_val) { CTX_OR_THROW; return JS_NewBool(ctx, c->st.smoothing); }
static JSValue js_set_smoothing(JSContext* ctx, JSValueConst this_val, JSValueConst v) { CTX_OR_THROW; c->st.smoothing = JS_ToBool(ctx, v); return JS_UNDEFINED; }

static const JSCFunctionListEntry context_proto_funcs[] = {
	JS_CFUNC_DEF("save", 0, js_ctx_save),
	JS_CFUNC_DEF("restore", 0, js_ctx_restore),
	JS_CFUNC_DEF("setTransform", 6, js_ctx_set_transform),
	JS_CFUNC_DEF("transform", 6, js_ctx_transform),
	JS_CFUNC_DEF("translate", 2, js_ctx_translate),
	JS_CFUNC_DEF("scale", 2, js_ctx_scale),
	JS_CFUNC_DEF("rotate", 1, js_ctx_rotate),
	JS_CFUNC_DEF("resetTransform", 0, js_ctx_reset_transform),
	JS_CFUNC_DEF("fillRect", 4, js_ctx_fill_rect),
	JS_CFUNC_DEF("clearRect", 4, js_ctx_clear_rect),
	JS_CFUNC_DEF("strokeRect", 4, js_ctx_stroke_rect),
	JS_CFUNC_DEF("drawImage", 9, js_ctx_draw_image),
	JS_CFUNC_DEF("fillText", 4, js_ctx_fill_text),
	JS_CFUNC_DEF("strokeText", 4, js_ctx_stroke_text),
	JS_CFUNC_DEF("measureText", 1, js_ctx_measure_text),
	JS_CFUNC_DEF("beginPath", 0, js_ctx_begin_path),
	JS_CFUNC_DEF("moveTo", 2, js_ctx_move_to),
	JS_CFUNC_DEF("lineTo", 2, js_ctx_line_to),
	JS_CFUNC_DEF("closePath", 0, js_ctx_close_path),
	JS_CFUNC_DEF("rect", 4, js_ctx_rect),
	JS_CFUNC_DEF("arc", 6, js_ctx_arc),
	JS_CFUNC_DEF("quadraticCurveTo", 4, js_ctx_quadratic),
	JS_CFUNC_DEF("bezierCurveTo", 6, js_ctx_bezier),
	JS_CFUNC_DEF("fill", 0, js_ctx_fill),
	JS_CFUNC_DEF("stroke", 0, js_ctx_stroke),
	JS_CFUNC_DEF("clip", 0, js_ctx_clip),
	JS_CFUNC_DEF("createLinearGradient", 4, js_ctx_create_linear),
	JS_CFUNC_DEF("createRadialGradient", 6, js_ctx_create_radial),
	JS_CFUNC_DEF("createPattern", 2, js_ctx_create_pattern),
	JS_CFUNC_DEF("_getPixels", 4, js_ctx_get_pixels),
	JS_CFUNC_DEF("_putPixels", 9, js_ctx_put_pixels),
	JS_CGETSET_DEF("fillStyle", js_get_fill, js_set_fill),
	JS_CGETSET_DEF("strokeStyle", js_get_stroke, js_set_stroke),
	JS_CGETSET_DEF("globalAlpha", js_get_alpha, js_set_alpha),
	JS_CGETSET_DEF("lineWidth", js_get_line_width, js_set_line_width),
	JS_CGETSET_DEF("globalCompositeOperation", js_get_op, js_set_op),
	JS_CGETSET_DEF("font", js_get_font, js_set_font),
	JS_CGETSET_DEF("textAlign", js_get_align, js_set_align),
	JS_CGETSET_DEF("textBaseline", js_get_baseline, js_set_baseline),
	JS_CGETSET_DEF("imageSmoothingEnabled", js_get_smoothing, js_set_smoothing),
};

/* ------------------------------------------------------------------------------------------ */
/* Showing a surface on the top screen, and screenshots                                       */

/* Scales the surface onto the 400x240 top screen (area averaging), centred, into the
 * framebuffer (BGR, stored in columns from the bottom). */
static JSValue js_present_impl(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
static JSValue js_present(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	JSValue r;
	PROF(PROF_PRESENT, r = js_present_impl(ctx, this_val, argc, argv));
	return r;
}

static JSValue js_present_impl(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	canvas_frame++;
	Surface* s = source_surface(ctx, argv[0]);
	if (s) canvas_present(s);
	return JS_UNDEFINED;
}

void canvas_present(Surface* s)
{
	if (!surface_ensure(s)) return;
	u16 fbw, fbh;
	u8* fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &fbw, &fbh);   /* fbw = 240 (rows), fbh = 400 (columns) */
	const int W = 400, H = 240;
	int ox, oy, ow, oh;
	host_picture_size(s->w, s->h);
	graphics_screen_rect(controls_screen_size(), &ox, &oy, &ow, &oh);
	const double step_x = (double)s->w / ow, step_y = (double)s->h / oh;
	/* black borders (only where the picture doesn't cover) */
	if (ox > 0) memset(fb, 0, (size_t)ox * H * 3);
	if (ox + ow < W) memset(fb + (size_t)(ox + ow) * H * 3, 0, (size_t)(W - ox - ow) * H * 3);
	if (oy > 0 || oy + oh < H)
		for (int x = ox; x < ox + ow; x++)
		{
			u8* col = fb + (size_t)x * H * 3;
			memset(col, 0, (size_t)(H - (oy + oh)) * 3);       /* bottom rows (stored first) */
			memset(col + (size_t)(H - oy) * 3, 0, (size_t)oy * 3);
		}
	/* each screen pixel is the average of its block of canvas pixels */
	static int xs0[400], xs1[400], ys0[240], ys1[240];
	static uint32_t recip[65];   /* ceil(2^24 / n): (sum * recip[n]) >> 24 == sum / n for sums up to 255 n */
	if (!recip[1]) for (int n = 1; n <= 64; n++) recip[n] = ((1u << 24) + n - 1) / n;
	for (int x = 0; x < ow; x++)
	{
		int a0 = (int)(x * step_x), a1 = (int)((x + 1) * step_x);
		if (a1 <= a0) a1 = a0 + 1;
		if (a1 > s->w) a1 = s->w;
		if (a1 - a0 > 8) a1 = a0 + 8;
		xs0[x] = a0; xs1[x] = a1;
	}
	for (int y = 0; y < oh; y++)
	{
		int a0 = (int)(y * step_y), a1 = (int)((y + 1) * step_y);
		if (a1 <= a0) a1 = a0 + 1;
		if (a1 > s->h) a1 = s->h;
		if (a1 - a0 > 8) a1 = a0 + 8;
		ys0[y] = a0; ys1[y] = a1;
	}
	for (int y = 0; y < oh; y++)
	{
		const int r0 = ys0[y], r1 = ys1[y];
		u8* o = fb + (size_t)ox * H * 3 + (size_t)(H - 1 - (oy + y)) * 3;
		for (int x = 0; x < ow; x++, o += H * 3)
		{
			const int c0 = xs0[x], c1 = xs1[x];
			uint32_t rb = 0, g = 0;   /* red and blue summed side by side (at most 64 * 255 each) */
			for (int yy = r0; yy < r1; yy++)
			{
				const uint32_t* row = s->px + yy * s->w;
				for (int xx = c0; xx < c1; xx++)
				{
					uint32_t p = row[xx];   /* premultiplied over black = the colour as shown */
					rb += p & 0x00FF00FF;
					g += (p >> 8) & 0xFF;
				}
			}
			uint64_t m = recip[(r1 - r0) * (c1 - c0)];
			o[0] = (u8)(((rb >> 16) * m) >> 24);
			o[1] = (u8)((g * m) >> 24);
			o[2] = (u8)(((rb & 0xFFFF) * m) >> 24);
		}
	}
	/* Until the game draws something that isn't black, the pug stays (bootpug.h). */
	static bool shown;
	if (!shown)
	{
		const u32 *p = (const u32*)fb, *end = p + (size_t)W * H * 3 / 4;
		while (p < end && !*p) p++;
		if (p == end) return;
		shown = true;
	}
	host_draw_notice(fb);
	gfxFlushBuffers();
	gfxSwapBuffers();
}

static uint32_t crc_table[256];

static uint32_t crc32_update(uint32_t crc, const uint8_t* p, size_t n)
{
	if (!crc_table[1])
		for (uint32_t i = 0; i < 256; i++)
		{
			uint32_t c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			crc_table[i] = c;
		}
	crc = ~crc;
	while (n--) crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
	return ~crc;
}

static void put_be32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static void png_chunk(FILE* f, const char* type, const uint8_t* data, uint32_t len)
{
	uint8_t hdr[8];
	put_be32(hdr, len);
	memcpy(hdr + 4, type, 4);
	fwrite(hdr, 1, 8, f);
	if (len) fwrite(data, 1, len, f);
	uint32_t crc = crc32_update(0, (const uint8_t*)type, 4);
	crc = crc32_update(crc, data, len);
	uint8_t c[4];
	put_be32(c, crc);
	fwrite(c, 1, 4, f);
}

/* The raw PNG stream (a filter byte, then RGB, per row) from byte k on, n bytes. */
static void raw_bytes(const Surface* s, size_t k, size_t n, uint8_t* out)
{
	size_t row = (size_t)s->w * 3 + 1;
	for (size_t i = 0; i < n; i++, k++)
	{
		size_t y = k / row, c = k % row;
		if (c == 0) { out[i] = 0; continue; }
		uint32_t p = s->px[y * s->w + (c - 1) / 3];
		out[i] = (p >> (((c - 1) % 3) * 8)) & 0xFF;
	}
}

/* RT.screenshot(canvasOrSurface, path): writes an uncompressed PNG (stored deflate blocks), streamed
 * in 64 KB pieces so it works when memory is short. */
static JSValue js_screenshot(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	static uint8_t block[65535];
	Surface* s = source_surface(ctx, argv[0]);
	const char* path = JS_ToCString(ctx, argv[1]);
	if (!s || !surface_ensure(s) || !path) { if (path) JS_FreeCString(ctx, path); return JS_FALSE; }
	FILE* f = fopen(path, "wb");
	JS_FreeCString(ctx, path);
	if (!f) return JS_FALSE;
	static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	fwrite(sig, 1, 8, f);
	uint8_t ihdr[13];
	put_be32(ihdr, s->w);
	put_be32(ihdr + 4, s->h);
	ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;   /* 8-bit RGB */
	png_chunk(f, "IHDR", ihdr, 13);

	size_t raw_len = ((size_t)s->w * 3 + 1) * s->h;
	size_t nblocks = (raw_len + 65534) / 65535;
	uint32_t zlen = (uint32_t)(2 + raw_len + nblocks * 5 + 4);
	uint8_t hdr[8];
	put_be32(hdr, zlen);
	memcpy(hdr + 4, "IDAT", 4);
	fwrite(hdr, 1, 8, f);
	uint32_t crc = crc32_update(0, (const uint8_t*)"IDAT", 4);
	uint8_t zh[2] = { 0x78, 0x01 };
	fwrite(zh, 1, 2, f);
	crc = crc32_update(crc, zh, 2);
	uint32_t a = 1, b2 = 0;
	for (size_t pos = 0; pos < raw_len; pos += 65535)
	{
		size_t n = raw_len - pos < 65535 ? raw_len - pos : 65535;
		uint8_t bh[5] = { (uint8_t)(pos + n >= raw_len ? 1 : 0), (uint8_t)(n & 0xFF), (uint8_t)(n >> 8),
			(uint8_t)(~n & 0xFF), (uint8_t)((~n >> 8) & 0xFF) };
		fwrite(bh, 1, 5, f);
		crc = crc32_update(crc, bh, 5);
		raw_bytes(s, pos, n, block);
		for (size_t i = 0; i < n; i++) { a = (a + block[i]) % 65521; b2 = (b2 + a) % 65521; }
		fwrite(block, 1, n, f);
		crc = crc32_update(crc, block, n);
	}
	uint8_t ad[4];
	put_be32(ad, (b2 << 16) | a);
	fwrite(ad, 1, 4, f);
	crc = crc32_update(crc, ad, 4);
	uint8_t c[4];
	put_be32(c, crc);
	fwrite(c, 1, 4, f);
	png_chunk(f, "IEND", NULL, 0);
	bool ok = !ferror(f);
	fclose(f);
	return JS_NewBool(ctx, ok);
}

/* ------------------------------------------------------------------------------------------ */

/* RT.canvasSlowReset(): log slow drawImage/fillRect calls again (the first 60 from now). */
static JSValue js_canvas_slow_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	slow_logged = 0;
	return JS_UNDEFINED;
}

/* RT.canvasFrameReset(): forget this frame's drawing times (a frame that isn't reported). */
static JSValue js_canvas_frame_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	memset(prof_ticks, 0, sizeof(prof_ticks));
	memset(prof_calls, 0, sizeof(prof_calls));
	return JS_UNDEFINED;
}

/* RT.canvasPeriod(frames): drawing time per frame, by kind, since the last call: "drawImage 12.3 ms (40), ..." */
static JSValue js_canvas_period(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	int frames = 1;
	if (argc > 0) to_int(ctx, &frames, argv[0]);
	if (frames < 1) frames = 1;
	char buf[512];
	size_t n = 0;
	buf[0] = 0;
	for (int i = 0; i < PROF_N; i++)
	{
		if (!period_calls[i]) continue;
		double ms = (double)period_ticks[i] / (SYSCLOCK_ARM11 / 1000.0) / frames;
		n += snprintf(buf + n, sizeof(buf) - n, "%s%s %.1f ms (%.0f)", n ? ", " : "", prof_names[i], ms, (double)period_calls[i] / frames);
		if (n >= sizeof(buf)) n = sizeof(buf) - 1;
	}
	memset(period_ticks, 0, sizeof(period_ticks));
	memset(period_calls, 0, sizeof(period_calls));
	return JS_NewString(ctx, buf);
}

static JSValue js_trace_canvas(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	to_int(ctx, &trace_left, argv[0]);
	return JS_UNDEFINED;
}

/* RT.canvasTimes(): "drawImage 812 ms (40), fillRect 3 ms (12), ..." since the last call, then resets. */
static JSValue js_canvas_times(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	char buf[512];
	size_t n = 0;
	buf[0] = 0;
	for (int i = 0; i < PROF_N; i++)
	{
		if (!prof_calls[i]) continue;
		unsigned ms = (unsigned)(prof_ticks[i] / (SYSCLOCK_ARM11 / 1000));
		n += snprintf(buf + n, sizeof(buf) - n, "%s%s %u ms (%u)", n ? ", " : "", prof_names[i], ms, (unsigned)prof_calls[i]);
		if (n >= sizeof(buf)) n = sizeof(buf) - 1;
		prof_ticks[i] = 0;
		prof_calls[i] = 0;
	}
	if (fills_queued && n < sizeof(buf) - 64)
		n += snprintf(buf + n, sizeof(buf) - n, "%sfills queued %u, %u of them hidden and skipped", n ? "; " : "", (unsigned)fills_queued, (unsigned)fills_dropped);
	fills_queued = fills_dropped = 0;
	return JS_NewString(ctx, buf);
}

/* RT.surfaceStats(): { count, bytes } of all live canvases and pictures. */
static JSValue js_surface_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	JSValue o = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, o, "count", JS_NewInt64(ctx, (int64_t)surf_count));
	int with_pixels = 0;
	for (Surface* it = surf_list; it; it = it->next) if (it->px) with_pixels++;
	JS_SetPropertyStr(ctx, o, "drawn", JS_NewInt64(ctx, with_pixels));
	JS_SetPropertyStr(ctx, o, "bytes", JS_NewInt64(ctx, (int64_t)surf_bytes));
	JS_SetPropertyStr(ctx, o, "imagesDropped", JS_NewInt64(ctx, (int64_t)img_dropped));
	JS_SetPropertyStr(ctx, o, "imagesDroppedBytes", JS_NewInt64(ctx, (int64_t)img_dropped_bytes));
	JS_SetPropertyStr(ctx, o, "imagesRedecoded", JS_NewInt64(ctx, (int64_t)img_redecoded));
	JS_SetPropertyStr(ctx, o, "imagesRedecodeMs", JS_NewInt64(ctx, (int64_t)img_redecode_ms));
	JS_SetPropertyStr(ctx, o, "scaledCacheBytes", JS_NewInt64(ctx, (int64_t)scache_bytes));
	JS_SetPropertyStr(ctx, o, "scaledCacheHits", JS_NewInt64(ctx, (int64_t)scache_hits));
	JS_SetPropertyStr(ctx, o, "scaledCacheBuilds", JS_NewInt64(ctx, (int64_t)scache_builds));
	/* sizes of the big ones, as "WxH" strings */
	if (argc > 0)
	{
		int min_bytes = 0;
		to_int(ctx, &min_bytes, argv[0]);
		JSValue big = JS_NewArray(ctx);
		uint32_t n = 0;
		for (Surface* it = surf_list; it; it = it->next)
			if (it->px && (int64_t)it->w * it->h * 4 >= min_bytes)
			{
				char buf[32];
				snprintf(buf, sizeof(buf), "%dx%d", it->w, it->h);
				JS_SetPropertyUint32(ctx, big, n++, JS_NewString(ctx, buf));
			}
		JS_SetPropertyStr(ctx, o, "big", big);
	}
	return o;
}

void canvas_init(JSContext* ctx, JSValueConst rt_obj)
{
	JSRuntime* rt = JS_GetRuntime(ctx);
	canvas_ctx = ctx;
	JS_NewClassID(rt, &surface_class);
	JS_NewClass(rt, surface_class, &surface_def);
	JS_NewClassID(rt, &context_class);
	JS_NewClass(rt, context_class, &context_def);
	JS_NewClassID(rt, &gradient_class);
	JS_NewClass(rt, gradient_class, &gradient_def);
	JS_NewClassID(rt, &pattern_class);
	JS_NewClass(rt, pattern_class, &pattern_def);

	JSValue sp = JS_NewObject(ctx);
	JS_SetPropertyFunctionList(ctx, sp, surface_proto_funcs, sizeof(surface_proto_funcs) / sizeof(surface_proto_funcs[0]));
	JS_SetPropertyStr(ctx, sp, "getContext2d", JS_NewCFunction(ctx, js_surface_context, "getContext2d", 0));
	JS_SetClassProto(ctx, surface_class, sp);

	JSValue cp = JS_NewObject(ctx);
	JS_SetPropertyFunctionList(ctx, cp, context_proto_funcs, sizeof(context_proto_funcs) / sizeof(context_proto_funcs[0]));
	JS_SetClassProto(ctx, context_class, JS_DupValue(ctx, cp));

	JSValue gp = JS_NewObject(ctx);
	JS_SetPropertyFunctionList(ctx, gp, gradient_proto_funcs, 1);
	JS_SetClassProto(ctx, gradient_class, gp);
	JS_SetClassProto(ctx, pattern_class, JS_NewObject(ctx));

	/* browser.js extends the context prototype (getImageData etc.) through this */
	JS_SetPropertyStr(ctx, rt_obj, "contextPrototype", cp);
	JS_SetPropertyStr(ctx, rt_obj, "createSurface", JS_NewCFunction(ctx, js_create_surface, "createSurface", 2));
	JS_SetPropertyStr(ctx, rt_obj, "decodeImage", JS_NewCFunction(ctx, js_decode_image, "decodeImage", 1));
	JS_SetPropertyStr(ctx, rt_obj, "registerFont", JS_NewCFunction(ctx, js_register_font, "registerFont", 2));
	JS_SetPropertyStr(ctx, rt_obj, "present", JS_NewCFunction(ctx, js_present, "present", 1));
	JS_SetPropertyStr(ctx, rt_obj, "screenshot", JS_NewCFunction(ctx, js_screenshot, "screenshot", 2));
	JS_SetPropertyStr(ctx, rt_obj, "surfaceStats", JS_NewCFunction(ctx, js_surface_stats, "surfaceStats", 0));
	JS_SetPropertyStr(ctx, rt_obj, "canvasTimes", JS_NewCFunction(ctx, js_canvas_times, "canvasTimes", 0));
	JS_SetPropertyStr(ctx, rt_obj, "traceCanvas", JS_NewCFunction(ctx, js_trace_canvas, "traceCanvas", 1));
	JS_SetPropertyStr(ctx, rt_obj, "canvasSlowReset", JS_NewCFunction(ctx, js_canvas_slow_reset, "canvasSlowReset", 0));
	JS_SetPropertyStr(ctx, rt_obj, "canvasFrameReset", JS_NewCFunction(ctx, js_canvas_frame_reset, "canvasFrameReset", 0));
	JS_SetPropertyStr(ctx, rt_obj, "canvasPeriod", JS_NewCFunction(ctx, js_canvas_period, "canvasPeriod", 1));
}
