/* QuickJS host: creates the engine, gives scripts a console and a small RT object for files,
 * timing and memory, and runs the boot script that is linked into the runtime. */

#include <3ds.h>
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"

#include "heap.h"
#include "js.h"
#include "heapcheck.h"
#include "log.h"
#include "perf.h"
#include "start.h"
#include "boot_js.h"
#include "browser_js.h"
#include "canvas.h"
#include "host.h"
#include "pagealloc.h"
extern u32 __ctru_heap_size;

void lazyjson_init(JSContext* ctx, JSValueConst rt_obj);

extern char game_root[256];   /* main.c */

static JSRuntime* rt;
static JSContext* ctx;
void js_collect_garbage(void);
void perf_quickjs_context(JSContext* ctx);   /* perf_quickjs.h */

/* Watchdog: when one frame runs long, say where. */
volatile const char* native_op = "";       /* canvas.c sets this around slow native work */
static volatile u64 frame_start;          /* ms, 0 outside a frame */
static u64 last_stack_report;
static u32 watchdog_ms = 5000;            /* 30 s while the page starts up (it takes ~10 s) */

/* QuickJS calls this every so often while running JS: after 5 s in one frame, log the JS stack
 * (every 5 s), without stopping anything. */
/* ---- Keeping the next garbage collection within free memory ----------------------------------
 * QuickJS collects when its heap reaches 1.5 times its size after the last collection, which can be
 * more memory than the 3DS has left. After each of its collections (seen as a new threshold, which it
 * sets to exactly 1.5 x the size) the threshold is brought down to the size plus half of what is free. */
static size_t gc_threshold_set;
static void fit_gc_threshold(void)
{
	size_t thr = JS_GetGCThreshold(rt);
	if (thr == gc_threshold_set) return;
	size_t size = thr / 3 * 2;   /* the heap at that collection */
	struct mallinfo mi = mallinfo();
	size_t avail = osGetMemRegionFree(MEMREGION_APPLICATION) + mi.fordblks / 2;
	size_t room = avail / 2;
	if (room < 2u * 1024 * 1024) room = 2u * 1024 * 1024;   /* don't collect on every allocation */
	if (room > size / 2) room = size / 2;
	gc_threshold_set = size + room;
	JS_SetGCThreshold(rt, gc_threshold_set);
	static int reported;
	if (reported++ < 20)
		log_printf("GC threshold %u KB (heap %u KB at the last collection, %u KB free)\n",
			(unsigned)(gc_threshold_set / 1024), (unsigned)(size / 1024), (unsigned)(avail / 1024));
}

/* ---- Sampling profiler (RT.profile(true) / RT.profile(false)) --------------------------------
 * A thread raises a flag every 2 ms; the next interrupt check in JS records the JS stack's top
 * frame ("self") and its top three frames ("path"). Native drawing is timed separately
 * (RT.canvasTimes), so a sample taken in JS right after one lands on the JS that called it. */
#define PROF_SLOTS 1024
typedef struct { char key[200]; u32 count; } ProfSlot;
static ProfSlot* prof_self;
static ProfSlot* prof_path;
static u32 prof_samples;
static volatile bool prof_flag, prof_run;
static Thread prof_thread;

static void prof_tick_main(void* arg)
{
	while (prof_run) { svcSleepThread(2000000LL); prof_flag = true; }
}

static void prof_add(ProfSlot* t, const char* key, size_t len)
{
	if (len >= sizeof(t[0].key)) len = sizeof(t[0].key) - 1;
	u32 h = 2166136261u;
	for (size_t i = 0; i < len; i++) h = (h ^ (uint8_t)key[i]) * 16777619u;
	for (u32 n = 0; n < PROF_SLOTS; n++)
	{
		ProfSlot* sl = &t[(h + n) % PROF_SLOTS];
		if (!sl->count) { memcpy(sl->key, key, len); sl->key[len] = 0; sl->count = 1; return; }
		if (strlen(sl->key) == len && !memcmp(sl->key, key, len)) { sl->count++; return; }
	}
}

/* "    at fn (sdmc:/.../www/js/plugins/X.js:12:5)" -> "fn (plugins/X.js:12)", appended to out */
static size_t prof_frame(const char* line, size_t n, char* out, size_t cap)
{
	while (n && (*line == ' ')) { line++; n--; }
	if (n >= 3 && !memcmp(line, "at ", 3)) { line += 3; n -= 3; }
	char tmp[256];
	size_t k = 0;
	for (size_t i = 0; i < n && k < sizeof(tmp) - 1; i++)
	{
		/* drop the folder up to www/js/ */
		if (line[i] == '(')
		{
			tmp[k++] = '(';
			const char* q = memchr(line + i, ')', n - i);
			size_t e = q ? (size_t)(q - line) : n;
			const char* f = line + i + 1;
			size_t fl = e - i - 1;
			for (size_t j = 0; j + 4 <= fl; j++) if (!memcmp(f + j, "/js/", 4)) { f += j + 4; fl -= j + 4; break; }
			/* drop the column */
			const char* c2 = NULL;
			for (size_t j = fl; j > 0; j--) if (f[j - 1] == ':') { c2 = f + j - 1; break; }
			if (c2) { const char* c1 = NULL; for (const char* x = f; x < c2; x++) if (*x == ':') c1 = x; if (c1) fl = (size_t)(c2 - f); }
			for (size_t j = 0; j < fl && k < sizeof(tmp) - 2; j++) tmp[k++] = f[j];
			tmp[k++] = ')';
			break;
		}
		tmp[k++] = line[i];
	}
	if (k > cap) k = cap;
	memcpy(out, tmp, k);
	return k;
}

static void prof_sample(void)
{
	JSValue err = JS_NewError(ctx);
	JSValue stack = JS_GetPropertyStr(ctx, err, "stack");
	const char* st = JS_ToCString(ctx, stack);
	if (st)
	{
		char path[600];
		size_t pl = 0;
		const char* p = st;
		for (int f = 0; f < 3 && *p; f++)
		{
			const char* e = strchr(p, '\n');
			size_t n = e ? (size_t)(e - p) : strlen(p);
			char one[256];
			size_t ol = prof_frame(p, n, one, sizeof(one));
			if (f == 0) prof_add(prof_self, one, ol);
			if (pl + ol + 4 < sizeof(path)) { if (pl) { memcpy(path + pl, " <- ", 4); pl += 4; } memcpy(path + pl, one, ol); pl += ol; }
			if (!e) break;
			p = e + 1;
		}
		prof_add(prof_path, path, pl);
		prof_samples++;
		JS_FreeCString(ctx, st);
	}
	JS_FreeValue(ctx, stack);
	JS_FreeValue(ctx, err);
}

static int cmp_slot(const void* a, const void* b)
{
	const ProfSlot* x = a; const ProfSlot* y = b;
	return x->count < y->count ? 1 : x->count > y->count ? -1 : 0;
}

static void prof_report(ProfSlot* t, const char* title, int top)
{
	qsort(t, PROF_SLOTS, sizeof(ProfSlot), cmp_slot);
	log_printf("Profile, %s (%u samples, 2 ms each):\n", title, (unsigned)prof_samples);
	for (int i = 0; i < top && t[i].count; i++)
		log_printf("  %5.1f%%  %s\n", 100.0 * t[i].count / (prof_samples ? prof_samples : 1), t[i].key);
}

static JSValue js_rt_profile(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	bool on = argc > 0 && JS_ToBool(c, argv[0]);
	if (on && !prof_run)
	{
		if (!prof_self) prof_self = calloc(PROF_SLOTS, sizeof(ProfSlot));
		if (!prof_path) prof_path = calloc(PROF_SLOTS, sizeof(ProfSlot));
		if (!prof_self || !prof_path) return JS_ThrowOutOfMemory(c);
		memset(prof_self, 0, PROF_SLOTS * sizeof(ProfSlot));
		memset(prof_path, 0, PROF_SLOTS * sizeof(ProfSlot));
		prof_samples = 0;
		prof_run = true;
		prof_thread = threadCreate(prof_tick_main, NULL, 8 * 1024, 0x18, -2, false);
		log_printf("Profiling started\n");
	}
	else if (!on && prof_run)
	{
		prof_run = false;
		if (prof_thread) { threadJoin(prof_thread, U64_MAX); threadFree(prof_thread); prof_thread = NULL; }
		prof_report(prof_self, "time by function", 40);
		prof_report(prof_path, "time by call path", 30);
		free(prof_self); free(prof_path);
		prof_self = prof_path = NULL;
		log_flush();
	}
	return JS_UNDEFINED;
}

static int interrupt_handler(JSContext* c, void* opaque)
{
	if (prof_flag) { prof_flag = false; if (prof_run) prof_sample(); }
	u64 now = osGetTime();
	if (!frame_start || now - frame_start < watchdog_ms || now - last_stack_report < 5000) return 0;
	last_stack_report = now;
	JSValue err = JS_NewError(ctx);
	JSValue stack = JS_GetPropertyStr(ctx, err, "stack");
	const char* st = JS_ToCString(ctx, stack);
	log_printf("Watchdog: %s has run %llu ms; JS is at:\n%s\n", watchdog_ms > 5000 ? "start-up" : "this frame", (unsigned long long)(now - frame_start), st ? st : "?");
	if (st) JS_FreeCString(ctx, st);
	JS_FreeValue(ctx, stack);
	JS_FreeValue(ctx, err);
	log_flush();
	return 0;
}

/* A thread that wakes every 5 s and, if a frame is stuck in native code, writes what it is doing
 * to watchdog.txt (separate from log.txt, which the main thread owns). */
static volatile bool watchdog_run;
static Thread watchdog_thread;
static void watchdog_main(void* arg)
{
	while (watchdog_run)
	{
		svcSleepThread(5000000000LL);
		u64 fs = frame_start, now = osGetTime();
		if (!fs || now - fs < 5000) continue;
		char path[256];
		log_path(path, sizeof(path), "watchdog.txt");
		FILE* f = fopen(path, "a");
		if (f)
		{
			fprintf(f, "frame running %llu ms, native: %s\n", (unsigned long long)(now - fs), native_op);
			fclose(f);
		}
	}
}

/* Milliseconds since boot, with sub-millisecond precision (the ARM11 tick counter). */
static double now_ms(void) { return (double)svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000.0); }

/* Reads a whole file into a NUL-terminated buffer (QuickJS wants one). Strips a UTF-8 BOM. */
static char* read_file(const char* path, size_t* out_len)
{
	FILE* f = fopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (size < 0) { fclose(f); return NULL; }
	char* buf = malloc((size_t)size + 1);
	if (!buf) { fclose(f); return NULL; }
	size_t got = 0;
	while (got < (size_t)size)
	{
		size_t n = fread(buf + got, 1, (size_t)size - got, f);
		if (n == 0) break;
		got += n;
	}
	fclose(f);
	if (got != (size_t)size) { free(buf); return NULL; }
	buf[got] = 0;
	if (got >= 3 && (u8)buf[0] == 0xEF && (u8)buf[1] == 0xBB && (u8)buf[2] == 0xBF)
	{
		memmove(buf, buf + 3, got - 2);
		got -= 3;
	}
	*out_len = got;
	return buf;
}

/* Logs a pending exception with its stack trace. */
static void log_exception(const char* where)
{
	JSValue ex = JS_GetException(ctx);
	const char* msg = JS_ToCString(ctx, ex);
	log_printf("JS error in %s: %s\n", where, msg ? msg : "(unprintable)");
	if (msg) JS_FreeCString(ctx, msg);
	if (JS_IsError(ex))
	{
		JSValue stack = JS_GetPropertyStr(ctx, ex, "stack");
		if (!JS_IsUndefined(stack))
		{
			const char* s = JS_ToCString(ctx, stack);
			if (s) { log_printf("%s\n", s); JS_FreeCString(ctx, s); }
		}
		JS_FreeValue(ctx, stack);
	}
	JS_FreeValue(ctx, ex);
	log_flush();
}

/* console.log / warn / error: arguments joined by spaces, one line in log.txt. */
static JSValue js_console_log(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
	static const char* const prefix[] = { "", "warning: ", "error: " };
	char line[1024];
	size_t len = 0;
	for (int i = 0; i < argc && len < sizeof(line) - 1; i++)
	{
		size_t n;
		const char* s = JS_ToCStringLen(c, &n, argv[i]);
		if (!s) { JS_FreeValue(c, JS_GetException(c)); s = NULL; n = 0; }
		if (i > 0) line[len++] = ' ';
		if (n > sizeof(line) - 1 - len) n = sizeof(line) - 1 - len;
		if (s) { memcpy(line + len, s, n); JS_FreeCString(c, s); }
		len += n;
	}
	line[len] = 0;
	log_printf("%s%s\n", prefix[magic], line);
	return JS_UNDEFINED;
}

static JSValue js_rt_now(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	return JS_NewFloat64(c, now_ms());
}

static JSValue js_rt_exists(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	const char* path = JS_ToCString(c, argv[0]);
	if (!path) return JS_EXCEPTION;
	FILE* f = fopen(path, "rb");
	JS_FreeCString(c, path);
	if (f) fclose(f);
	return JS_NewBool(c, f != NULL);
}

/* RT.readText(path): the file as a string, or null if it can't be read. */
static JSValue js_rt_read_text(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	const char* path = JS_ToCString(c, argv[0]);
	if (!path) return JS_EXCEPTION;
	size_t len;
	char* buf = read_file(path, &len);
	JS_FreeCString(c, path);
	if (!buf) return JS_NULL;
	JSValue str = JS_NewStringLen(c, buf, len);
	free(buf);
	return str;
}

/* RT.readBinary(path): the file as an ArrayBuffer, or null. */
static JSValue js_rt_read_binary(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	const char* path = JS_ToCString(c, argv[0]);
	if (!path) return JS_EXCEPTION;
	FILE* f = fopen(path, "rb");
	JS_FreeCString(c, path);
	if (!f) return JS_NULL;
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* buf = size > 0 ? malloc(size) : NULL;
	int stage = 0;
	while (size > 0 && !buf && canvas_make_room(&stage, (size_t)size, true)) buf = malloc(size);
	if (size > 0 && !buf) log_printf("Out of memory reading a %ld byte file\n", size);
	size_t got = 0;
	while (buf && got < (size_t)size)
	{
		size_t n = fread(buf + got, 1, (size_t)size - got, f);
		if (n == 0) break;
		got += n;
	}
	fclose(f);
	if (size > 0 && (!buf || got != (size_t)size)) { free(buf); return JS_NULL; }
	JSValue ab = JS_NewArrayBufferCopy(c, buf, got);
	free(buf);
	return ab;
}

/* RT.writeText(path, text): replaces the file; false if it can't be written. */
static JSValue js_rt_write_text(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	const char* path = JS_ToCString(c, argv[0]);
	size_t len;
	const char* text = JS_ToCStringLen(c, &len, argv[1]);
	bool ok = false;
	if (path && text)
	{
		FILE* f = fopen(path, "wb");
		if (f) { ok = fwrite(text, 1, len, f) == len; fclose(f); }
	}
	if (path) JS_FreeCString(c, path);
	if (text) JS_FreeCString(c, text);
	return JS_NewBool(c, ok);
}

/* RT.compile(path[, run]): compiles a script file, and runs it at global scope if run is true.
 * Returns { bytes, compileMs, runMs }. A syntax or run-time error is thrown to the caller. */
static JSValue js_rt_compile(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	const char* path = JS_ToCString(c, argv[0]);
	if (!path) return JS_EXCEPTION;
	bool run = argc > 1 && JS_ToBool(c, argv[1]);
	size_t len;
	char* buf = read_file(path, &len);
	if (!buf)
	{
		JSValue err = JS_ThrowReferenceError(c, "can't read %s", path);
		JS_FreeCString(c, path);
		return err;
	}
	double t0 = now_ms();
	JSValue fn = JS_Eval(c, buf, len, path, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
	double t1 = now_ms();
	free(buf);
	JS_FreeCString(c, path);
	if (JS_IsException(fn)) return fn;
	double t2 = t1;
	if (run)
	{
		JSValue r = JS_EvalFunction(c, fn);   /* takes ownership of fn */
		t2 = now_ms();
		if (JS_IsException(r)) return r;
		JS_FreeValue(c, r);
	}
	else
		JS_FreeValue(c, fn);
	JSValue res = JS_NewObject(c);
	JS_SetPropertyStr(c, res, "bytes", JS_NewInt64(c, (int64_t)len));
	JS_SetPropertyStr(c, res, "compileMs", JS_NewFloat64(c, t1 - t0));
	JS_SetPropertyStr(c, res, "runMs", JS_NewFloat64(c, t2 - t1));
	return res;
}

/* RT.memory(): what the engine holds, and the C heap as a whole. */
static JSValue js_rt_memory(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	JSMemoryUsage mu;
	JS_ComputeMemoryUsage(rt, &mu);
	JSValue res = JS_NewObject(c);
	JS_SetPropertyStr(c, res, "jsMalloc", JS_NewInt64(c, mu.malloc_size));
	JS_SetPropertyStr(c, res, "jsObjects", JS_NewInt64(c, mu.obj_count));
	JS_SetPropertyStr(c, res, "jsStrings", JS_NewInt64(c, mu.str_size));
	JS_SetPropertyStr(c, res, "strCount", JS_NewInt64(c, mu.str_count));
	JS_SetPropertyStr(c, res, "objSize", JS_NewInt64(c, mu.obj_size));
	JS_SetPropertyStr(c, res, "propSize", JS_NewInt64(c, mu.prop_size));
	JS_SetPropertyStr(c, res, "shapeSize", JS_NewInt64(c, mu.shape_size));
	JS_SetPropertyStr(c, res, "atomSize", JS_NewInt64(c, mu.atom_size));
	JS_SetPropertyStr(c, res, "funcCount", JS_NewInt64(c, mu.js_func_count));
	JS_SetPropertyStr(c, res, "funcSize", JS_NewInt64(c, mu.js_func_size));
	JS_SetPropertyStr(c, res, "funcCode", JS_NewInt64(c, mu.js_func_code_size));
	JS_SetPropertyStr(c, res, "pc2line", JS_NewInt64(c, mu.js_func_pc2line_size));
	JS_SetPropertyStr(c, res, "arrays", JS_NewInt64(c, mu.array_count));
	JS_SetPropertyStr(c, res, "arrayElems", JS_NewInt64(c, mu.fast_array_elements));
	JS_SetPropertyStr(c, res, "binarySize", JS_NewInt64(c, mu.binary_object_size));
	JS_SetPropertyStr(c, res, "heapUsed", JS_NewInt64(c, (int64_t)heap_used()));
	struct mallinfo mi = mallinfo();
	JS_SetPropertyStr(c, res, "heapFree", JS_NewInt64(c, (int64_t)mi.fordblks));   /* gaps inside the heap */
	JS_SetPropertyStr(c, res, "heapTop", JS_NewInt64(c, (int64_t)heap_top()));
	uint32_t shapes, epoch;
	JS_GetPropCacheStats(&shapes, &epoch);
	JS_SetPropertyStr(c, res, "shapesMade", JS_NewInt64(c, shapes));
	JS_SetPropertyStr(c, res, "protoChanges", JS_NewInt64(c, epoch));
	JS_SetPropertyStr(c, res, "pagesLowest", JS_NewInt64(c, (int64_t)pagealloc_lowest()));
	JS_SetPropertyStr(c, res, "mapsRefused", JS_NewInt64(c, (int64_t)heap_refused.count));
	JS_SetPropertyStr(c, res, "pagesMapped", JS_NewInt64(c, (int64_t)pagealloc_mapped()));
	JS_SetPropertyStr(c, res, "appFree", JS_NewInt64(c, (int64_t)osGetMemRegionFree(MEMREGION_APPLICATION)));
	return res;
}

/* RT.linearFree(): KB of GPU (linear) memory left. */
static JSValue js_rt_linear_free(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	return JS_NewInt64(c, (int64_t)(linearSpaceFree() / 1024));
}

static JSValue js_rt_gc(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	js_collect_garbage();
	return JS_UNDEFINED;
}

/* RT.flush(): write the log to the SD card now (milestones, before a likely crash). */
static JSValue js_rt_flush(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	log_flush();
	return JS_UNDEFINED;
}

/* Frees unreachable objects now (called when memory runs short). */
static u64 last_gc_ms;
void js_collect_garbage(void)
{
	if (!rt) return;
	JS_RunGC(rt);
	canvas_gc_done();
	last_gc_ms = osGetTime();
}

/* After a frame: collect when canvases have taken another 24 MB, or when memory is short (at most
 * every 3 s; a collection of a big game's heap takes ~0.4 s in Azahar). */
static size_t mem_avail(void) { return osGetMemRegionFree(MEMREGION_APPLICATION) + mallinfo().fordblks; }

static void collect_if_needed(void)
{
	const char* why = NULL;
	/* Memory short: first pictures not drawn for 2 seconds or so give up their pixels (they're
	 * decoded again when drawn), as a browser drops decoded images it isn't showing. */
	if (mem_avail() < 12u * 1024 * 1024)
	{
		size_t freed = canvas_drop_idle_images(60, 16u * 1024 * 1024, mem_avail);
		static int reported;
		if (freed && reported++ < 30) log_printf("Memory short: dropped %u KB of pictures not drawn lately; %u KB free\n",
			(unsigned)(freed / 1024), (unsigned)(mem_avail() / 1024));
	}
	if (canvas_bytes_since_gc() >= 24u * 1024 * 1024) why = "24 MB of new canvases";
	else if (osGetTime() - last_gc_ms > 3000 && mem_avail() < 8u * 1024 * 1024) why = "memory low";
	if (!why) return;
	u64 t0 = osGetTime();
	js_collect_garbage();
	static int reported;
	if (reported++ < 30)
		log_printf("GC (%s): %llu ms, %u KB free after\n", why, (unsigned long long)(osGetTime() - t0),
			(unsigned)((osGetMemRegionFree(MEMREGION_APPLICATION) + mallinfo().fordblks) / 1024));
}

static void define_globals(void)
{
	JSValue global = JS_GetGlobalObject(ctx);

	JSValue console = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, console, "log", JS_NewCFunctionMagic(ctx, js_console_log, "log", 1, JS_CFUNC_generic_magic, 0));
	JS_SetPropertyStr(ctx, console, "info", JS_NewCFunctionMagic(ctx, js_console_log, "info", 1, JS_CFUNC_generic_magic, 0));
	JS_SetPropertyStr(ctx, console, "warn", JS_NewCFunctionMagic(ctx, js_console_log, "warn", 1, JS_CFUNC_generic_magic, 1));
	JS_SetPropertyStr(ctx, console, "error", JS_NewCFunctionMagic(ctx, js_console_log, "error", 1, JS_CFUNC_generic_magic, 2));
	JS_SetPropertyStr(ctx, global, "console", console);

	JSValue rto = JS_NewObject(ctx);
	JS_SetPropertyStr(ctx, rto, "now", JS_NewCFunction(ctx, js_rt_now, "now", 0));
	JS_SetPropertyStr(ctx, rto, "exists", JS_NewCFunction(ctx, js_rt_exists, "exists", 1));
	JS_SetPropertyStr(ctx, rto, "readText", JS_NewCFunction(ctx, js_rt_read_text, "readText", 1));
	JS_SetPropertyStr(ctx, rto, "compile", JS_NewCFunction(ctx, js_rt_compile, "compile", 2));
	JS_SetPropertyStr(ctx, rto, "memory", JS_NewCFunction(ctx, js_rt_memory, "memory", 0));
	JS_SetPropertyStr(ctx, rto, "gc", JS_NewCFunction(ctx, js_rt_gc, "gc", 0));
	JS_SetPropertyStr(ctx, rto, "linearFree", JS_NewCFunction(ctx, js_rt_linear_free, "linearFree", 0));
	JS_SetPropertyStr(ctx, rto, "profile", JS_NewCFunction(ctx, js_rt_profile, "profile", 1));
	JS_SetPropertyStr(ctx, rto, "flush", JS_NewCFunction(ctx, js_rt_flush, "flush", 0));
	JS_SetPropertyStr(ctx, rto, "readBinary", JS_NewCFunction(ctx, js_rt_read_binary, "readBinary", 1));
	JS_SetPropertyStr(ctx, rto, "writeText", JS_NewCFunction(ctx, js_rt_write_text, "writeText", 2));
	JS_SetPropertyStr(ctx, rto, "version", JS_NewString(ctx, JS_GetVersion()));
	canvas_init(ctx, rto);
	host_js_init(ctx, rto);
	lazyjson_init(ctx, rto);
	JS_SetPropertyStr(ctx, rto, "gameRoot", JS_NewString(ctx, game_root));
	JS_SetPropertyStr(ctx, rto, "saveDir", JS_NewString(ctx, save_dir));
	JS_SetPropertyStr(ctx, global, "RT", rto);

	JS_FreeValue(ctx, global);
}

/* QuickJS's memory: when an allocation fails, pictures not drawn this frame give up their pixels
 * (canvas.c decodes them again when drawn) and it is tried again. No garbage collection here: this
 * runs inside QuickJS's allocator. */
void log_alloc_failure(const char* who, size_t n)
{
	static int reported;
	if (reported++ >= 40) return;
	struct mallinfo mi = mallinfo();
	log_printf("allocation failed (%s): %u bytes; app free %u KB, heap gaps %u KB (largest?), heap up to %08lx, big blocks from %08lx (%u KB mapped), %lu maps refused\n",
		who, (unsigned)n, (unsigned)(osGetMemRegionFree(MEMREGION_APPLICATION) / 1024), (unsigned)(mi.fordblks / 1024),
		(unsigned long)heap_top(), (unsigned long)pagealloc_lowest(), (unsigned)(pagealloc_mapped() / 1024), (unsigned long)heap_refused.count);
}

static void* js_mem_malloc(void* opaque, size_t n)
{
	void* p = malloc(n);
	int stage = 0;
	if (!p && n) log_alloc_failure("js malloc", n);
	while (!p && n && canvas_make_room(&stage, n, false)) p = malloc(n);
	return p;
}
static void* js_mem_calloc(void* opaque, size_t count, size_t n)
{
	void* p = calloc(count, n);
	int stage = 0;
	if (!p && count && n) log_alloc_failure("js calloc", count * n);
	while (!p && count && n && canvas_make_room(&stage, count * n, false)) p = calloc(count, n);
	return p;
}
/* (GCC warns that old is used after realloc: only when realloc failed, and then old is still valid.) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wuse-after-free"
static void* js_mem_realloc(void* opaque, void* old, size_t n)
{
	void* p = realloc(old, n);
	int stage = 0;
	if (!p && n) log_alloc_failure("js realloc", n);
	while (!p && n && canvas_make_room(&stage, n, false)) p = realloc(old, n);
	return p;
}
#pragma GCC diagnostic pop
static void js_mem_free(void* opaque, void* p) { free(p); }
static size_t js_mem_usable_size(const void* p) { return 0; }
static const JSMallocFunctions js_mem = { js_mem_calloc, js_mem_malloc, js_mem_free, js_mem_realloc, js_mem_usable_size };

bool js_init(void)
{
	rt = JS_NewRuntime2(&js_mem, NULL);
	if (!rt) return false;
	/* main.c gives the main thread a 1 MB stack; leave room for the C code under the scripts. */
	JS_SetMaxStackSize(rt, 768 * 1024);
	JS_SetInterruptHandler(rt, interrupt_handler, NULL);
	ctx = JS_NewContext(rt);
	if (!ctx) { JS_FreeRuntime(rt); rt = NULL; return false; }
	define_globals();
	return true;
}

static void run_jobs(void)
{
	JSContext* job_ctx;
	int r;
	while ((r = JS_ExecutePendingJob(rt, &job_ctx)) != 0)
		if (r < 0) log_exception("a promise job");
}

/* Runs one of the scripts linked into the runtime. The data isn't NUL-terminated; JS_Eval needs it to be. */
static bool run_linked(const char* name, const uint8_t* data, size_t size)
{
	char* src = malloc(size + 1);
	if (!src) { log_printf("Out of memory loading %s\n", name); return false; }
	memcpy(src, data, size);
	src[size] = 0;
	JSValue r = JS_Eval(ctx, src, size, name, JS_EVAL_TYPE_GLOBAL);
	free(src);
	bool ok = !JS_IsException(r);
	if (!ok) log_exception(name);
	JS_FreeValue(ctx, r);
	run_jobs();
	return ok;
}

/* The game loop: once per screen refresh, the browser layer's __rtFrame runs input, timers and
 * animation frames, and shows the game canvas when it changed. */
static void main_loop(void)
{
	JSValue global = JS_GetGlobalObject(ctx);
	JSValue frame = JS_GetPropertyStr(ctx, global, "__rtFrame");
	if (!JS_IsFunction(ctx, frame))
	{
		log_printf("No game loop (__rtFrame): nothing to run.\n");
		JS_FreeValue(ctx, frame);
		JS_FreeValue(ctx, global);
		return;
	}
	int errors = 0;
	perf_quickjs_context(ctx);
	host_input_start();
	watchdog_run = true;
	watchdog_thread = threadCreate(watchdog_main, NULL, 32 * 1024, 0x18, -2, false);
	while (aptMainLoop())
	{
		host_input_frame();
		frame_start = osGetTime();
		u64 t0 = svcGetSystemTick();
		JSValue r = JS_Call(ctx, frame, global, 0, NULL);
		frame_start = 0;
		collect_if_needed();
		fit_gc_threshold();
		if (JS_IsException(r))
		{
			log_exception("the game loop");
			if (++errors >= 20) { log_printf("Too many errors in the game loop: stopping.\n"); break; }
		}
		JS_FreeValue(ctx, r);
		run_jobs();
		log_screen_update();
		heapcheck("at the end of a frame");
		u64 t1 = svcGetSystemTick();
		perf_where = "(waiting for the screen)";
		gspWaitForVBlank();
		perf_where = NULL;
		perf_frame(&(PerfFrame){ .script = t1 - t0, .wait = svcGetSystemTick() - t1 });
	}
	perf_exit();
	perf_quickjs_context(NULL);
	host_input_stop();
	log_flush();
	watchdog_run = false;
	if (watchdog_thread) { threadJoin(watchdog_thread, U64_MAX); threadFree(watchdog_thread); }
	JS_FreeValue(ctx, frame);
	JS_FreeValue(ctx, global);
}

void js_run_boot(void)
{
	if (!run_linked("browser.js", browser_js, browser_js_size)) return;
	frame_start = osGetTime();   /* the watchdog also covers start-up (the page's scripts run here) */
	watchdog_ms = 30000;
	bool booted = run_linked("boot.js", boot_js, boot_js_size);
	frame_start = 0;
	watchdog_ms = 5000;
	if (!booted) return;
	main_loop();
}

void js_exit(void)
{
	if (ctx) JS_FreeContext(ctx);
	if (rt) JS_FreeRuntime(rt);
	ctx = NULL;
	rt = NULL;
}
