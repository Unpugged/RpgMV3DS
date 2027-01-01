/* Screenshots of the top screen (see screenshot.h). */
#include "screenshot.h"

#include <3ds.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "host.h"
#include "log.h"
#include "savepath.h"

#define SHOT_DIR "sdmc:/rpgcia/screenshots"

static void put_le(uint8_t* p, uint32_t v, int bytes)
{
	for (int i = 0; i < bytes; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* One framebuffer pixel as B, G, R. */
static void to_bgr(const uint8_t* s, GSPGPU_FramebufferFormat fmt, uint8_t* out)
{
	unsigned r, g, b;
	if (fmt == GSP_RGBA8_OES) { out[0] = s[1]; out[1] = s[2]; out[2] = s[3]; return; }   /* bytes A B G R */
	if (fmt == GSP_BGR8_OES) { out[0] = s[0]; out[1] = s[1]; out[2] = s[2]; return; }
	unsigned c = s[0] | s[1] << 8;
	if (fmt == GSP_RGB565_OES)
	{
		r = (c >> 11) & 31; g = (c >> 5) & 63; b = c & 31;
		r = r << 3 | r >> 2; g = g << 2 | g >> 4; b = b << 3 | b >> 2;
	}
	else if (fmt == GSP_RGB5_A1_OES)
	{
		r = (c >> 11) & 31; g = (c >> 6) & 31; b = (c >> 1) & 31;
		r = r << 3 | r >> 2; g = g << 3 | g >> 2; b = b << 3 | b >> 2;
	}
	else   /* GSP_RGBA4_OES */
	{
		r = ((c >> 12) & 15) * 17; g = ((c >> 8) & 15) * 17; b = ((c >> 4) & 15) * 17;
	}
	out[0] = (uint8_t)b; out[1] = (uint8_t)g; out[2] = (uint8_t)r;
}

/* The top screen's display registers (3dbrew, "GPU/External Registers", LCD source framebuffer setup),
 * as offsets for GSPGPU_ReadHWRegs. They say which buffer the screen is reading right now, in what format,
 * and how far apart its columns are. */
#define TOP_REGS   0x400450
#define REG(off)   regs[((off) - 0x50) / 4]
enum { R_LEFT1 = 0x68, R_LEFT2 = 0x6C, R_FORMAT = 0x70, R_SELECT = 0x78, R_STRIDE = 0x90 };

/* The buffer the top screen shows, found from the display registers: the CPU address, format and the
 * bytes from one column to the next. False if the registers can't be read or don't make sense. */
static bool shown_buffer(const uint8_t** fb, GSPGPU_FramebufferFormat* fmt, u32* stride)
{
	u32 regs[0x50 / 4];
	if (R_FAILED(GSPGPU_ReadHWRegs(TOP_REGS, regs, sizeof(regs)))) { log_printf("Screenshot: can't read the display registers\n"); return false; }
	u32 phys = REG(R_SELECT) & 1 ? REG(R_LEFT2) : REG(R_LEFT1);
	log_printf("Screenshot: display registers: buffers %08lX %08lX, select %08lX, format %08lX, stride %lu\n",
	           REG(R_LEFT1), REG(R_LEFT2), REG(R_SELECT), REG(R_FORMAT), REG(R_STRIDE));
	/* Both of libctru's top buffers come from the same memory, so the one it hands out gives the
	 * distance between that memory's physical and CPU addresses. */
	const uint8_t* ours = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
	const uint8_t* virt = (const uint8_t*)(uintptr_t)(phys + ((u32)(uintptr_t)ours - osConvertVirtToPhys(ours)));
	if (osConvertVirtToPhys(virt) != phys) { log_printf("Screenshot: the shown buffer (%08lX) isn't in our memory\n", phys); return false; }
	unsigned f = REG(R_FORMAT) & 7;
	if (f > GSP_RGBA4_OES) { log_printf("Screenshot: unknown screen format %u\n", f); return false; }
	*fb = virt;
	*fmt = (GSPGPU_FramebufferFormat)f;
	*stride = REG(R_STRIDE);
	return true;
}

bool screenshot_take(char* name, size_t size)
{
	u64 t0 = osGetTime();
	graphics_wait_idle();   /* nothing is redrawn: the picture is the one already on the screen */

	/* The screen is turned on its side in memory: each column of the picture is a run of 240 pixels,
	 * from the bottom of the screen up, and columns go left to right. */
	const int w = gfxIsWide() ? 800 : 400, h = 240, fw = 240;
	const uint8_t* fb;
	GSPGPU_FramebufferFormat fmt;
	u32 stride;
	const char* source = "the shown buffer";
	if (!shown_buffer(&fb, &fmt, &stride))
	{
		/* Next best: the buffer libctru draws into, which was on the screen a frame ago. */
		fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
		fmt = gfxGetScreenFormat(GFX_TOP);
		stride = fw * gspGetBytesPerPixel(fmt);
		source = "libctru's buffer";
	}
	const unsigned bpp = gspGetBytesPerPixel(fmt);
	if (!fb || stride < fw * bpp) { log_printf("Screenshot: no usable top-screen buffer\n"); return false; }
	GSPGPU_InvalidateDataCache(fb, stride * w);   /* the GPU wrote it, not the CPU */

	if (!savepath_make_dirs(SHOT_DIR)) { log_printf("Screenshot: couldn't make %s (errno %d)\n", SHOT_DIR, errno); return false; }
	u64 tid = 0;
	APT_GetProgramID(&tid);
	time_t now = time(NULL);
	struct tm* tm = gmtime(&now);   /* the 3DS clock is local time already */
	char path[160];
	for (int n = 1; n < 100; n++)
	{
		int len = snprintf(name, size, "%016llX-%04d%02d%02d-%02d%02d%02d", tid, tm->tm_year + 1900, tm->tm_mon + 1,
		                   tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
		if (n > 1 && len > 0 && (size_t)len < size) snprintf(name + len, size - len, "-%d", n);
		strncat(name, ".bmp", size - strlen(name) - 1);
		snprintf(path, sizeof(path), SHOT_DIR "/%s", name);
		struct stat st;
		if (stat(path, &st) != 0) break;
	}

	FILE* f = fopen(path, "wb");
	if (!f) { log_printf("Screenshot: couldn't create %s (errno %d)\n", path, errno); return false; }
	char* io = malloc(32 * 1024);   /* fewer, bigger writes: the SD card is slow at small ones */
	if (io) setvbuf(f, io, _IOFBF, 32 * 1024);

	const uint32_t row = (uint32_t)w * 3;   /* 400 or 800 pixels: already a multiple of 4 */
	uint8_t head[54] = { 'B', 'M' };
	put_le(head + 2, 54 + row * h, 4);
	put_le(head + 10, 54, 4);
	put_le(head + 14, 40, 4);
	put_le(head + 18, w, 4);
	put_le(head + 22, h, 4);   /* positive: rows go bottom to top */
	put_le(head + 26, 1, 2);
	put_le(head + 28, 24, 2);
	put_le(head + 34, row * h, 4);
	put_le(head + 38, 2835 * w / 400, 4);   /* 800-pixel mode: pixels half as wide */
	put_le(head + 42, 2835, 4);
	bool ok = fwrite(head, sizeof(head), 1, f) == 1;

	uint8_t line[800 * 3];
	for (int y = h - 1; y >= 0 && ok; y--)
	{
		const int col = fw - 1 - y;
		for (int x = 0; x < w; x++) to_bgr(fb + (size_t)x * stride + (size_t)col * bpp, fmt, line + x * 3);
		ok = fwrite(line, row, 1, f) == 1;
	}
	if (fclose(f) != 0) ok = false;
	free(io);
	if (!ok) { log_printf("Screenshot: writing %s failed\n", path); remove(path); return false; }
	log_printf("Screenshot: %s (%dx%d, format %d, from %s, %llu ms)\n", path, w, h, (int)fmt, source, osGetTime() - t0);
	return true;
}
