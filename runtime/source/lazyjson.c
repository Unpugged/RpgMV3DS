/* Lazy loading for big database files.
 *
 * MV parses every data/<name>.json file at boot and keeps all of it. Some games' files are far bigger
 * than the 3DS can hold once parsed (Fear & Hunger's Troops.json is 12 MB of text, ~30 MB as
 * objects). RT.lazyJson(path) returns the same array the game would get, but each entry's large
 * values (a troop's pages, a common event's list) are getters that read and parse their part of
 * the file the first time they are touched, then turn into plain properties. Small values (names,
 * triggers, notes) are parsed right away, so code that looks over every entry stays cheap.
 *
 * Game code sees normal arrays and objects: enumerating, JSON.stringify, assignment all work. */

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"

#include "log.h"

/* Values at least this long (bytes of JSON) are loaded on first use. */
#define LAZY_MIN 1024

#define MAX_FILES 32
static char* files[MAX_FILES];
static int file_count;

static int file_index(const char* path)
{
	for (int i = 0; i < file_count; i++) if (!strcmp(files[i], path)) return i;
	if (file_count == MAX_FILES) return -1;
	files[file_count] = strdup(path);
	return files[file_count] ? file_count++ : -1;
}

static size_t skip_ws(const char* b, size_t i, size_t n)
{
	while (i < n && (b[i] == ' ' || b[i] == '\n' || b[i] == '\r' || b[i] == '\t')) i++;
	return i;
}

/* Index just past the JSON value starting at i (assumes well-formed JSON). */
static size_t value_end(const char* b, size_t i, size_t n)
{
	if (i >= n) return n;
	char c = b[i];
	if (c == '"')
	{
		for (i++; i < n; i++)
		{
			if (b[i] == '\\') i++;
			else if (b[i] == '"') return i + 1;
		}
		return n;
	}
	if (c == '{' || c == '[')
	{
		int depth = 0;
		for (; i < n; i++)
		{
			char d = b[i];
			if (d == '"')
			{
				for (i++; i < n && b[i] != '"'; i++) if (b[i] == '\\') i++;
			}
			else if (d == '{' || d == '[') depth++;
			else if (d == '}' || d == ']') { if (--depth == 0) return i + 1; }
		}
		return n;
	}
	while (i < n && b[i] != ',' && b[i] != ']' && b[i] != '}' && b[i] != ' ' && b[i] != '\n' && b[i] != '\r' && b[i] != '\t') i++;
	return i;
}

/* Parses b[s..e) in place (QuickJS wants a NUL after the text). */
static JSValue parse_slice(JSContext* ctx, char* b, size_t s, size_t e)
{
	char saved = b[e];
	b[e] = 0;
	JSValue v = JS_ParseJSON(ctx, b + s, e - s, "<data>");
	b[e] = saved;
	return v;
}

/* The last data file read stays open: values of one file are usually read together. */
static FILE* open_file;
static int open_index = -1;

/* Timing, logged every 50 values: reading the card versus parsing. */
static int loaded_count;
static u64 read_ms, parse_ms;
static size_t loaded_bytes;

/* The getter of a lazy value: data = [file, offset, length, key]. */
static JSValue lazy_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* data)
{
	int32_t fi = 0, off = 0, len = 0;
	JS_ToInt32(ctx, &fi, data[0]);
	JS_ToInt32(ctx, &off, data[1]);
	JS_ToInt32(ctx, &len, data[2]);
	if (fi < 0 || fi >= file_count) return JS_ThrowInternalError(ctx, "lazy data: bad file");
	u64 t0 = osGetTime();
	if (open_index != fi)
	{
		if (open_file) fclose(open_file);
		open_file = fopen(files[fi], "rb");
		open_index = open_file ? fi : -1;
	}
	FILE* f = open_file;
	if (!f) return JS_ThrowInternalError(ctx, "lazy data: can't open %s", files[fi]);
	char* buf = malloc((size_t)len + 1);
	if (!buf) return JS_ThrowOutOfMemory(ctx);
	fseek(f, off, SEEK_SET);
	size_t got = 0;
	while (got < (size_t)len)
	{
		size_t n = fread(buf + got, 1, (size_t)len - got, f);
		if (n == 0) break;
		got += n;
	}
	if (got != (size_t)len) { free(buf); return JS_ThrowInternalError(ctx, "lazy data: short read in %s", files[fi]); }
	buf[len] = 0;
	u64 t1 = osGetTime();
	JSValue v = JS_ParseJSON(ctx, buf, len, files[fi]);
	free(buf);
	u64 t2 = osGetTime();
	read_ms += t1 - t0; parse_ms += t2 - t1; loaded_bytes += (size_t)len;
	if (++loaded_count % 50 == 0)
		log_printf("Lazy data: %d values loaded so far, %u KB; reading %llu ms, parsing %llu ms\n", loaded_count,
			(unsigned)(loaded_bytes / 1024), (unsigned long long)read_ms, (unsigned long long)parse_ms);
	if (JS_IsException(v)) return v;
	/* from now on a plain property */
	JSAtom key = JS_ValueToAtom(ctx, data[3]);
	JS_DefinePropertyValue(ctx, this_val, key, JS_DupValue(ctx, v), JS_PROP_C_W_E);
	JS_FreeAtom(ctx, key);
	return v;
}

/* The setter: assigning replaces the lazy value with a plain property. */
static JSValue lazy_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* data)
{
	JSAtom key = JS_ValueToAtom(ctx, data[3]);
	JS_DefinePropertyValue(ctx, this_val, key, JS_DupValue(ctx, argc > 0 ? argv[0] : JS_UNDEFINED), JS_PROP_C_W_E);
	JS_FreeAtom(ctx, key);
	return JS_UNDEFINED;
}

static int lazy_props;

/* An object whose large values are lazy. b[s] == '{'. */
static JSValue lazy_object(JSContext* ctx, char* b, size_t s, size_t e, int fi)
{
	JSValue obj = JS_NewObject(ctx);
	size_t i = s + 1;
	for (;;)
	{
		i = skip_ws(b, i, e);
		if (i >= e || b[i] == '}') break;
		size_t ks = i, ke = value_end(b, i, e);
		JSValue keyv = parse_slice(ctx, b, ks, ke);
		if (JS_IsException(keyv)) { JS_FreeValue(ctx, obj); return keyv; }
		JSAtom key = JS_ValueToAtom(ctx, keyv);
		i = skip_ws(b, ke, e);
		if (i < e && b[i] == ':') i++;
		i = skip_ws(b, i, e);
		size_t vs = i, ve = value_end(b, i, e);
		if (ve - vs >= LAZY_MIN)
		{
			JSValue d[4] = { JS_NewInt32(ctx, fi), JS_NewInt32(ctx, (int32_t)vs), JS_NewInt32(ctx, (int32_t)(ve - vs)), JS_DupValue(ctx, keyv) };
			JSValue getter = JS_NewCFunctionData(ctx, lazy_get, 0, 0, 4, d);
			JSValue setter = JS_NewCFunctionData(ctx, lazy_set, 1, 0, 4, d);
			JS_FreeValue(ctx, d[3]);
			JS_DefinePropertyGetSet(ctx, obj, key, getter, setter, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
			lazy_props++;
		}
		else
		{
			JSValue v = parse_slice(ctx, b, vs, ve);
			if (JS_IsException(v)) { JS_FreeAtom(ctx, key); JS_FreeValue(ctx, keyv); JS_FreeValue(ctx, obj); return v; }
			JS_DefinePropertyValue(ctx, obj, key, v, JS_PROP_C_W_E);
		}
		JS_FreeAtom(ctx, key);
		JS_FreeValue(ctx, keyv);
		i = skip_ws(b, ve, e);
		if (i < e && b[i] == ',') i++;
	}
	return obj;
}

/* RT.lazyJson(path): the file's top-level array with large entry values loaded on demand.
 * Anything that isn't an array of objects is parsed normally. */
static JSValue js_lazy_json(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	const char* path = JS_ToCString(ctx, argv[0]);
	if (!path) return JS_EXCEPTION;
	FILE* f = fopen(path, "rb");
	if (!f)
	{
		JSValue err = JS_ThrowReferenceError(ctx, "can't read %s", path);
		JS_FreeCString(ctx, path);
		return err;
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* b = malloc((size_t)size + 1);
	size_t got = 0;
	while (b && got < (size_t)size)
	{
		size_t n = fread(b + got, 1, (size_t)size - got, f);
		if (n == 0) break;
		got += n;
	}
	fclose(f);
	if (!b || got != (size_t)size)
	{
		free(b);
		JSValue err = JS_ThrowInternalError(ctx, "can't read all of %s", path);
		JS_FreeCString(ctx, path);
		return err;
	}
	b[size] = 0;
	size_t n = (size_t)size, i = 0;
	if (n >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF) i = 3;
	i = skip_ws(b, i, n);
	int fi = file_index(path);
	JSValue result;
	if (i >= n || b[i] != '[' || fi < 0)
		result = JS_ParseJSON(ctx, b + i, n - i, path);
	else
	{
		lazy_props = 0;
		result = JS_NewArray(ctx);
		uint32_t index = 0;
		i++;
		for (;;)
		{
			i = skip_ws(b, i, n);
			if (i >= n || b[i] == ']') break;
			size_t s = i, e = value_end(b, i, n);
			JSValue el = (b[s] == '{' && e - s >= LAZY_MIN) ? lazy_object(ctx, b, s, e, fi) : parse_slice(ctx, b, s, e);
			if (JS_IsException(el)) { JS_FreeValue(ctx, result); result = el; break; }
			JS_SetPropertyUint32(ctx, result, index++, el);
			i = skip_ws(b, e, n);
			if (i < n && b[i] == ',') i++;
		}
		if (!JS_IsException(result))
			log_printf("Lazy data: %s, %u entries, %d values load on first use\n", path, (unsigned)index, lazy_props);
	}
	free(b);
	JS_FreeCString(ctx, path);
	return result;
}

/* RT.fileSize(path): bytes, or -1 if missing. */
static JSValue js_file_size(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
	const char* path = JS_ToCString(ctx, argv[0]);
	if (!path) return JS_EXCEPTION;
	FILE* f = fopen(path, "rb");
	JS_FreeCString(ctx, path);
	if (!f) return JS_NewInt32(ctx, -1);
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fclose(f);
	return JS_NewInt64(ctx, size);
}

void lazyjson_init(JSContext* ctx, JSValueConst rt_obj)
{
	JS_SetPropertyStr(ctx, rt_obj, "lazyJson", JS_NewCFunction(ctx, js_lazy_json, "lazyJson", 1));
	JS_SetPropertyStr(ctx, rt_obj, "fileSize", JS_NewCFunction(ctx, js_file_size, "fileSize", 1));
}
