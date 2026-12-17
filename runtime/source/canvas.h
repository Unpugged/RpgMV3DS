#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "quickjs.h"

/* A canvas or decoded picture: premultiplied RGBA pixels, R in the lowest byte. */
typedef struct
{
	int w, h;
	uint32_t* px;
	uint32_t version;   /* bumped on every change, so copies (e.g. GPU textures later) know when to refresh */
	void *prev, *next;  /* list of all surfaces, for the memory report */
	void* pending;      /* rectangle fills not drawn yet (canvas.c), drawn before anything reads or draws */
	int npending;
	/* A decoded picture (an <img>): never drawn on, so its pixels can be dropped when memory is short
	 * and decoded again from the file or the bytes when something draws it, as browsers do. */
	uint8_t image;
	uint32_t last_use;  /* frame it was last drawn from */
	char* src_path;     /* decoded from this file, */
	JSValue src_buf;    /* or from these bytes (an ArrayBuffer or Uint8Array) */
	void* scache;       /* a scaled copy for drawImage calls that repeat (canvas.c) */
} Surface;

/* Registers Surface, CanvasRenderingContext2D, CanvasGradient, CanvasPattern, and adds
 * createSurface / decodeImage / registerFont / present / screenshot / contextPrototype to RT. */
void canvas_init(JSContext* ctx, JSValueConst rt_obj);

/* Scales a canvas onto the top screen (the Screen panel's size) and shows it. */
void canvas_present(Surface* s);

/* The Surface behind a JS value, or NULL. */
Surface* surface_get(JSValueConst v);

/* Canvas pixel memory allocated since canvas_gc_done() (called after each garbage collection). */
size_t canvas_bytes_since_gc(void);
void canvas_gc_done(void);

/* After an allocation failed: frees some memory (drops the pixels of pictures not drawn lately; with
 * may_collect, also collects JS garbage once). *stage starts at 0; false when nothing is left to try.
 * may_collect must be false inside QuickJS's allocator. */
bool canvas_make_room(int* stage, size_t want, bool may_collect);
/* Drops pictures not drawn for idle_frames frames, least recently drawn first, until avail() says
 * enough is free. Returns bytes dropped. */
size_t canvas_drop_idle_images(uint32_t idle_frames, size_t enough, size_t (*avail)(void));
