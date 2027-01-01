#pragma once
/* What the shared code (the PugRpgRuntime repo, PUG_DIR in the Makefile) needs from the engine it runs in. */
#include <3ds.h>
#include <stdbool.h>

#include "panelfont_bin.h"   /* VL Gothic, cut down to ASCII */
#include "quickjs.h"

#define HOST_NAME "RpgMV3DS"
#define HOST_GAMES "MV"
#define HOST_DIR "sdmc:/rpgcia/rpgmv3ds"   /* loading times, autoinput.txt */
#define HOST_SECOND_LOG "watchdog"   /* kept from earlier launches like log.txt */
/* Linear (GPU) memory (start.c): drawing is on the CPU for now, so it only needs the screen buffers. */
#define HOST_LINEAR     (6 * 1024 * 1024)   /* 64 MB memory mode */
#define HOST_LINEAR_BIG (6 * 1024 * 1024)   /* 124 MB */
#define host_font panelfont_bin
#define HOST_ZOOM 0                        /* no map zoom here: the map and the windows end up in one canvas */
static inline float host_zoom_factor(int zoom) { (void)zoom; return 1; }

/* Buttons. MV games can run at a few frames a second here, so a quick tap would fall between two
 * frames: a small thread reads the buttons 100 times a second, and each frame gets everything that
 * was down at any time since the last one. */
void host_input_start(void);
void host_input_stop(void);
void host_input_frame(void);                /* once per frame, before anything reads the buttons */
u32 host_keys(void);                        /* hidKeysHeld bits down this frame */
bool host_touch(int* x, int* y);
void host_pause(bool on);                   /* a panel opens (it then scans the buttons itself) or closes */

/* The top screen: the game's canvas, scaled (canvas.c). */
int graphics_width(void);
int graphics_height(void);
void graphics_screen_rect(int size, int* x, int* y, int* w, int* h);
void graphics_reshow(void);
void graphics_notice(const char* text, float seconds);
void graphics_wait_idle(void);

/* For canvas.c: the size of the canvas being shown, and the notice drawn over it (fb: the top screen's
 * 24-bit buffer). */
void host_picture_size(int w, int h);
void host_draw_notice(u8* fb);

/* Adds controls / gamepad / needPresent / loaded to RT (browser.js calls them). */
void host_js_init(JSContext* ctx, JSValueConst rt_obj);

/* The loading screen is over. */
static inline void host_loading_done(void) {}
