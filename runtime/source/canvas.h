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
} Surface;

/* Registers Surface, CanvasRenderingContext2D, CanvasGradient, CanvasPattern, and adds
 * createSurface / decodeImage / registerFont / present / screenshot / contextPrototype to RT. */
void canvas_init(JSContext* ctx, JSValueConst rt_obj);

/* The Surface behind a JS value, or NULL. */
Surface* surface_get(JSValueConst v);
