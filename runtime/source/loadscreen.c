/* Bottom-screen loading banner (see loadscreen.h).
 *
 * The bottom console is split: rows 0-9 hold a banner, rows 10-29 keep the scrolling log. A small
 * thread redraws the elapsed time and a progress bar a few times a second, writing pixels straight
 * into the banner's part of the framebuffer; it never touches console state, so it can't race with
 * the log. The bar's length comes from how long the previous launch of this game took to load
 * (loadtime-<title id>.txt in HOST_DIR); the first launch shows a sliding block instead.
 *
 * Cost: one 4 KB thread stack and a few statics, and the thread exits once loading is done. */

#include <3ds.h>
#include <stdio.h>
#include <string.h>

#include "ctlpanel.h"
#include "host.h"
#include "loadscreen.h"
#include "log.h"

#ifdef HAVE_MRUBY
#include "prof.h"
#include "rgss/ruby.h"
void mrb_compat_cache_stats(unsigned* hits, unsigned* misses, uint64_t* compile_ms, uint64_t* load_ms);
#endif

/* Loading counts as done once the game runs this many frames in a row, each quickly. */
#define DONE_FRAMES   60
#define FAST_FRAME_MS 100.0

/* Banner layout, in pixels, on the 320x240 bottom screen (rows 0-9 of the console = y 0-79). */
#define TEXT_Y   40
#define BAR_X    16
#define BAR_Y    56
#define BAR_W    212   /* the Screenshot button is right of it (ctlpanel.c) */
#define BAR_H    12
#define RULE_Y   76

#define COL565(r, g, b) (u16)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
#define COL_BG     COL565(0, 0, 0)
#define COL_TEXT   COL565(200, 200, 200)
#define COL_BORDER COL565(120, 120, 120)
#define COL_FILL   COL565(80, 200, 120)
#define COL_RULE   COL565(70, 70, 70)

static PrintConsole banner;
static Thread thread;
static volatile bool running;
static bool active;            /* between start and done/stop */
static u64 t_start;            /* osGetTime() at start */
static LightLock draw_lock;     /* held while something else owns the bottom screen */
static u64 expected_ms;        /* 0 = no estimate yet */
static char time_path[64];
static int fast_frames;
static u64 streak_start;

static inline void put(u16* fb, int x, int y, u16 c)
{
	if ((unsigned)x < 320 && (unsigned)y < 240) fb[x * 240 + (239 - y)] = c;
}

static void fill(u16* fb, int x, int y, int w, int h, u16 c)
{
	for (int i = x; i < x + w; i++)
		for (int j = y; j < y + h; j++) put(fb, i, j, c);
}

/* Draw text with the console's own 8x8 font. */
static void text(u16* fb, int x, int y, const char* s, u16 c)
{
	const ConsoleFont* f = &banner.font;
	for (; *s; s++, x += 8)
	{
		int ch = (u8)*s - f->asciiOffset;
		if (ch < 0 || ch >= f->numChars) continue;
		const u8* g = f->gfx + 8 * ch;
		for (int row = 0; row < 8; row++)
			for (int col = 0; col < 8; col++)
				if (g[row] & (0x80 >> col)) put(fb, x + col, y + row, c);
	}
}

static void fmt_time(char* out, size_t n, u64 ms)
{
	u64 s = ms / 1000;
	snprintf(out, n, "%llu:%02llu", s / 60, s % 60);
}

/* Redraw the status line and bar. done_ms != 0 draws the finished state. */
static void draw(u64 done_ms)
{
	u16* fb = banner.frameBuffer;
	u64 now = osGetTime() - t_start;
	char line[96], a[24], b[24];

	fill(fb, 0, TEXT_Y, 320, 8, COL_BG);
	if (done_ms)
	{
		fmt_time(a, sizeof(a), done_ms);
		snprintf(line, sizeof(line), " Loaded in %s. Have fun!", a);
	}
	else if (!expected_ms)
	{
		fmt_time(a, sizeof(a), now);
		snprintf(line, sizeof(line), " %s elapsed (first run: timing it)", a);
	}
	else if (now < expected_ms)
	{
		fmt_time(a, sizeof(a), now);
		fmt_time(b, sizeof(b), expected_ms - now);
		snprintf(line, sizeof(line), " %s elapsed, about %s left", a, b);
	}
	else
	{
		fmt_time(a, sizeof(a), now);
		snprintf(line, sizeof(line), " %s, taking longer than last time", a);
	}
	text(fb, 0, TEXT_Y, line, COL_TEXT);

	/* Border, then the inside. */
	fill(fb, BAR_X, BAR_Y, BAR_W, BAR_H, COL_BORDER);
	fill(fb, BAR_X + 1, BAR_Y + 1, BAR_W - 2, BAR_H - 2, COL_BG);
	int iw = BAR_W - 4, ix = BAR_X + 2, iy = BAR_Y + 2, ih = BAR_H - 4;
	if (done_ms) fill(fb, ix, iy, iw, ih, COL_FILL);
	else if (expected_ms)
	{
		u64 w = now * iw / expected_ms;
		if (w > (u64)iw * 99 / 100) w = (u64)iw * 99 / 100;
		fill(fb, ix, iy, (int)w, ih, COL_FILL);
	}
	else
	{
		/* No estimate: a block slides across. */
		const int bw = 48;
		int pos = (int)((now / 8) % (u64)(iw + bw)) - bw;
		int x0 = pos < 0 ? 0 : pos, x1 = pos + bw > iw ? iw : pos + bw;
		if (x1 > x0) fill(fb, ix + x0, iy, x1 - x0, ih, COL_FILL);
	}

	fill(fb, 0, RULE_Y, 320, 2, COL_RULE);
	GSPGPU_FlushDataCache(fb, 320 * 240 * sizeof(u16));
}

static void thread_main(void* arg)
{
	(void)arg;
	while (running)
	{
		LightLock_Lock(&draw_lock);
		draw(0);
		LightLock_Unlock(&draw_lock);
		svcSleepThread(200 * 1000000LL);
	}
}

void loadscreen_start(void)
{
	/* consoleSelect returns the previously selected console: that's the log console. */
	PrintConsole* logc = consoleSelect(&banner);
	consoleSelect(logc);
	if (!logc || !logc->frameBuffer) return;

	banner = *logc;
	consoleSetWindow(&banner, 0, 0, 40, 10);
	consoleSetWindow(logc, 0, 10, 40, 20);

	log_flush();
	consoleSelect(&banner);
	printf("\x1b[2J");
	/* Short lines: the Controls, Screen and Screenshot buttons are on the right. */
	printf(" Loading all the files into\n");
	printf(" memory. This will take a\n");
	printf(" while, go grab a snack or\n");
	printf(" something.\n");
	consoleSelect(logc);
	printf("\x1b[2J");
	ctlpanel_draw_button();

	u64 tid = 0;
	APT_GetProgramID(&tid);
	snprintf(time_path, sizeof(time_path), HOST_DIR "/loadtime-%016llX.txt", tid);
	LightLock_Init(&draw_lock);
	expected_ms = 0;
	FILE* f = fopen(time_path, "r");
	if (f)
	{
		unsigned long long v = 0;
		if (fscanf(f, "%llu", &v) == 1) expected_ms = v;
		fclose(f);
	}

	t_start = osGetTime();
	fast_frames = 0;
	active = true;
	running = true;

	s32 prio = 0x30;
	svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
	/* One step more urgent than the main thread, so it gets to draw while the loader hogs the CPU. */
	thread = threadCreate(thread_main, NULL, 4 * 1024, prio > 0x18 ? prio - 1 : prio, -2, false);
	if (!thread) { running = false; draw(0); }
}

static void stop_thread(void)
{
	if (!thread) return;
	running = false;
	threadJoin(thread, U64_MAX);
	threadFree(thread);
	thread = NULL;
}

static void finish(u64 at)
{
	active = false;
	stop_thread();
	u64 took = at - t_start;
	if (took < 1000) took = 1000;
	draw(took);
	fill(banner.frameBuffer, 0, 0, 232, TEXT_Y, COL_BG);
	text(banner.frameBuffer, 0, 4, " Tap Controls to choose what", COL_TEXT);
	text(banner.frameBuffer, 0, 14, " each button does, or Screen", COL_TEXT);
	text(banner.frameBuffer, 0, 24, " to fill the top screen.", COL_TEXT);
	GSPGPU_FlushDataCache(banner.frameBuffer, 320 * 240 * sizeof(u16));
	log_printf("Loading took %.1f s\n", took / 1000.0);
#ifdef HAVE_MRUBY
	ruby_loading_done();
	prof_loading_done();
	uint64_t compile_ms = 0;
	mrb_compat_cache_stats(NULL, NULL, &compile_ms, NULL);
	log_printf("Compiling scripts took %.1f s\n", compile_ms / 1000.0);
#endif

	FILE* f = fopen(time_path, "w");
	if (f) { fprintf(f, "%llu\n", (unsigned long long)took); fclose(f); }
}

void loadscreen_frame(double script_ms)
{
	if (!active) return;
	if (script_ms >= FAST_FRAME_MS) { fast_frames = 0; return; }
	if (fast_frames++ == 0) streak_start = osGetTime();
	if (fast_frames >= DONE_FRAMES) finish(streak_start);
}

void loadscreen_done(void) { if (active) finish(osGetTime()); }

void loadscreen_pause(bool on)
{
	static u64 since;
	if (on) { LightLock_Lock(&draw_lock); since = osGetTime(); return; }
	if (active) t_start += osGetTime() - since;   /* the pause isn't loading time */
	LightLock_Unlock(&draw_lock);
}

void loadscreen_stop(void)
{
	active = false;
	stop_thread();
}
