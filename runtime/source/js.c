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
#include "log.h"
#include "boot_js.h"
#include "browser_js.h"
#include "canvas.h"

void lazyjson_init(JSContext* ctx, JSValueConst rt_obj);

extern char game_root[256], save_dir[256];   /* main.c */

static JSRuntime* rt;
static JSContext* ctx;

/* Watchdog: when one frame runs long, say where. */
volatile const char* native_op = "";       /* canvas.c sets this around slow native work */
static volatile u64 frame_start;          /* ms, 0 outside a frame */
static u64 last_stack_report;

/* QuickJS calls this every so often while running JS: after 5 s in one frame, log the JS stack
 * (every 5 s), without stopping anything. */
static int interrupt_handler(JSContext* c, void* opaque)
{
	u64 now = osGetTime();
	if (!frame_start || now - frame_start < 5000 || now - last_stack_report < 5000) return 0;
	last_stack_report = now;
	JSValue err = JS_NewError(ctx);
	JSValue stack = JS_GetPropertyStr(ctx, err, "stack");
	const char* st = JS_ToCString(ctx, stack);
	log_printf("Watchdog: this frame has run %llu ms; JS is at:\n%s\n", (unsigned long long)(now - frame_start), st ? st : "?");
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
		FILE* f = fopen("sdmc:/rpgcia/rpgmv3ds/watchdog.txt", "a");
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
	if (size > 0 && !buf) { JS_RunGC(rt); buf = malloc(size); }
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
	JS_RunGC(rt);
	return JS_UNDEFINED;
}

/* RT.flush(): write the log to the SD card now (milestones, before a likely crash). */
static JSValue js_rt_flush(JSContext* c, JSValueConst this_val, int argc, JSValueConst* argv)
{
	log_flush();
	return JS_UNDEFINED;
}

/* Frees unreachable objects now (called when memory runs short). */
void js_collect_garbage(void)
{
	if (rt) JS_RunGC(rt);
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
	JS_SetPropertyStr(ctx, rto, "flush", JS_NewCFunction(ctx, js_rt_flush, "flush", 0));
	JS_SetPropertyStr(ctx, rto, "readBinary", JS_NewCFunction(ctx, js_rt_read_binary, "readBinary", 1));
	JS_SetPropertyStr(ctx, rto, "writeText", JS_NewCFunction(ctx, js_rt_write_text, "writeText", 2));
	JS_SetPropertyStr(ctx, rto, "version", JS_NewString(ctx, JS_GetVersion()));
	canvas_init(ctx, rto);
	lazyjson_init(ctx, rto);
	JS_SetPropertyStr(ctx, rto, "gameRoot", JS_NewString(ctx, game_root));
	JS_SetPropertyStr(ctx, rto, "saveDir", JS_NewString(ctx, save_dir));
	JS_SetPropertyStr(ctx, global, "RT", rto);

	JS_FreeValue(ctx, global);
}

bool js_init(void)
{
	rt = JS_NewRuntime();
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
 * animation frames, and shows the game canvas when it changed. START + SELECT quits. */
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
	watchdog_run = true;
	remove("sdmc:/rpgcia/rpgmv3ds/watchdog.txt");
	watchdog_thread = threadCreate(watchdog_main, NULL, 32 * 1024, 0x18, -2, false);
	while (aptMainLoop())
	{
		hidScanInput();
		u32 held = hidKeysHeld();
		if ((held & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT)) { log_printf("START + SELECT: quitting.\n"); break; }
		JSValue arg = JS_NewInt64(ctx, held);
		frame_start = osGetTime();
		JSValue r = JS_Call(ctx, frame, global, 1, &arg);
		frame_start = 0;
		if (JS_IsException(r))
		{
			log_exception("the game loop");
			if (++errors >= 20) { log_printf("Too many errors in the game loop: stopping.\n"); break; }
		}
		JS_FreeValue(ctx, r);
		run_jobs();
		log_screen_update();
		gspWaitForVBlank();
	}
	log_flush();
	watchdog_run = false;
	if (watchdog_thread) { threadJoin(watchdog_thread, U64_MAX); threadFree(watchdog_thread); }
	JS_FreeValue(ctx, frame);
	JS_FreeValue(ctx, global);
}

void js_run_boot(void)
{
	if (!run_linked("browser.js", browser_js, browser_js_size)) return;
	if (!run_linked("boot.js", boot_js, boot_js_size)) return;
	main_loop();
}

void js_exit(void)
{
	if (ctx) JS_FreeContext(ctx);
	if (rt) JS_FreeRuntime(rt);
	ctx = NULL;
	rt = NULL;
}
