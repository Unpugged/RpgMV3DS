#include <3ds.h>
#include <stdio.h>
#include <string.h>

#include "controls.h"
#include "heap.h"
#include "js.h"
#include "loadscreen.h"
#include "log.h"
#include "savepath.h"

/* Linear (GPU) memory: drawing is on the CPU for now, so it only needs the screen buffers (heap.c). */
u32 __ctru_linear_heap_size = 6 * 1024 * 1024;
const u32 heap_big_linear = 6 * 1024 * 1024;

/* The malloc heap is mapped on demand (heap.c); this is only its initial value. */
u32 __ctru_heap_size = 0;

/* QuickJS recurses in C for nested calls and deep data (JSON, the parser); js.c caps scripts below this. */
u32 __stacksize__ = 1024 * 1024;

/* Where the game is: romfs:/<GameRoot>/ (RpgPug stages an MV game's www folder there). */
char game_root[256] = "romfs:/www/";
/* A game copied here runs when the runtime has no packaged game (testing without a CIA). */
#define DEV_GAME_ROOT "sdmc:/rpgcia/rpgmv3ds/dev/www/"
/* Where saves go (sdmc:/...). */
char save_dir[256];

/* Roughly how fast the CPU runs: a loop of 5 simple instructions per pass (two adds, the counter,
 * compare, branch: about 5 cycles on the ARM11), timed with the tick counter. Shows whether the 804 MHz mode is on (and what an emulator gives). */
static void log_cpu_speed(void)
{
	const u32 passes = 4000000;
	u32 x = 0;
	u64 t0 = svcGetSystemTick();
	for (u32 i = 0; i < passes; i++) __asm__ volatile("add %0, %0, #1\n\tadd %0, %0, #1" : "+r"(x));
	u64 ticks = svcGetSystemTick() - t0;
	double ms = ticks / (SYSCLOCK_ARM11 / 1000.0);
	log_printf("CPU check: %.1f ms for %lu loop passes, about %.0f MHz\n", ms, (unsigned long)passes,
		passes * 5.0 / (ms * 1000.0));
}

/* Leave errors readable on the bottom screen until the player presses a button. */
static void wait_for_button(void)
{
	log_printf("\nPress any button to exit.\n");
	log_flush();
	while (aptMainLoop())
	{
		hidScanInput();
		if (hidKeysDown()) break;
		gspWaitForVBlank();
	}
}

/* Fill the top screen with one colour (both buffers) and show it, so a console that never
 * reaches the game still shows how far it got. */
static void boot_colour(u8 r, u8 g, u8 b)
{
	for (int pass = 0; pass < 2; pass++)
	{
		u16 w, h;
		u8* fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &w, &h);
		for (u32 i = 0; i < (u32)w * h; i++) { fb[i * 3] = b; fb[i * 3 + 1] = g; fb[i * 3 + 2] = r; }
		gfxFlushBuffers();
		gfxSwapBuffers();
		gspWaitForVBlank();
	}
}

/* Print a start-up step and put it on screen right away. */
static void boot_step(const char* what)
{
	log_printf("%s\n", what);
	log_flush();
	gfxFlushBuffers();
	gfxSwapBuffers();
}

int main(int argc, char** argv)
{
	osSetSpeedupEnable(true);   /* 804 MHz + L2 cache on New 3DS */
	gfxInitDefault();
	boot_colour(0x20, 0x40, 0x20);   /* dark green top screen: main() is running */
	consoleInit(GFX_BOTTOM, NULL);
	boot_step("RpgMV3DS starting...");

	/* RomFS first: the build label (RpgPug writes Build= into rpgcia.ini) names the log's folder and is on line 1. */
	Result rc = romfsInit();
	char build[128] = "", packaged[32] = "?", elf_md5[40] = "?";
	manifest_get("Build", build, sizeof(build));
	manifest_get("Packaged", packaged, sizeof(packaged));
	manifest_get("RuntimeMd5", elf_md5, sizeof(elf_md5));
	bool logging = log_init(build);
	log_printf("BUILD: %s | packaged %s | runtime git " RUNTIME_GIT ", md5 %.8s\n", build[0] ? build : "(no label)", packaged, elf_md5);
	log_printf("RpgMV3DS runtime (built " __DATE__ " " __TIME__ ")\n");
	if (!logging) boot_step("Warning: can't write the log in sdmc:/rpgcia/logs");
	if (__ctru_linear_heap_size < heap_linear_wanted)
		log_printf("Warning: only %lu KB of linear memory (wanted %lu KB)\n",
			__ctru_linear_heap_size / 1024, heap_linear_wanted / 1024);

	bool is_new = false;
	APT_CheckNew3DS(&is_new);
	if (!is_new) log_printf("Warning: this is not a New 3DS. MV games will run very slowly.\n");

	log_cpu_speed();

	if (heap_raise.tried)
		log_printf("Memory raise: result 0x%08lX, commit limit %lu -> %lu KB, region %lu -> %lu KB\n",
			heap_raise.rc, (unsigned long)(heap_raise.old_limit / 1024), (unsigned long)(heap_raise.new_limit / 1024),
			(unsigned long)(heap_raise.region_before / 1024), (unsigned long)(heap_raise.region_after / 1024));
	log_printf("Memory: heap %lu KB mapped (grows on demand), linear %lu KB, %lu KB free\n",
		(unsigned long)(heap_mapped() / 1024), __ctru_linear_heap_size / 1024,
		(unsigned long)(osGetMemRegionFree(MEMREGION_APPLICATION) / 1024));
	log_printf("Memory mode %lu: application region %lu KB (system %lu KB, base %lu KB)\n",
		(unsigned long)osGetApplicationMemType(),
		(unsigned long)(osGetMemRegionSize(MEMREGION_APPLICATION) / 1024),
		(unsigned long)(osGetMemRegionSize(MEMREGION_SYSTEM) / 1024),
		(unsigned long)(osGetMemRegionSize(MEMREGION_BASE) / 1024));

	char root[200];
	if (manifest_get("GameRoot", root, sizeof(root)))
		snprintf(game_root, sizeof(game_root), "romfs:/%s/", root);
	else
	{
		/* Development: without a packaged game, run the one copied to the SD card (Azahar's, in testing). */
		FILE* dev = fopen(DEV_GAME_ROOT "index.html", "rb");
		if (dev) { fclose(dev); snprintf(game_root, sizeof(game_root), "%s", DEV_GAME_ROOT); }
		else if (R_FAILED(rc)) log_printf("No RomFS (0x%08lX): running without game data.\n", rc);
	}
	log_printf("Game: %s\n", game_root);

	if (savepath_resolve(save_dir, sizeof(save_dir))) log_printf("Saves: %s\n", save_dir);
	else log_printf("Warning: couldn't create save folder %s\n", save_dir);

	controls_init();

	boot_step("Starting JavaScript...");
	loadscreen_start();
	if (!js_init())
		log_printf("QuickJS failed to start (out of memory?).\n");
	else
	{
		js_run_boot();
		js_exit();
	}
	loadscreen_stop();
	if (aptMainLoop()) wait_for_button();

	if (R_SUCCEEDED(rc)) romfsExit();
	log_exit();
	gfxExit();
	return 0;
}
