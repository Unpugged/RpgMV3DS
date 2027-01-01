/* RpgMV3DS's part of starting and closing; main() is in PugRpgRuntime's start.c. */
#include <3ds.h>
#include <stdio.h>

#include "js.h"
#include "loadscreen.h"
#include "log.h"
#include "savepath.h"
#include "start.h"

/* Where the game is: romfs:/<GameRoot>/ (RpgPug stages an MV game's www folder there). */
char game_root[256] = "romfs:/www/";
/* A game copied here runs when the runtime has no packaged game (testing without a CIA). */
#define DEV_GAME_ROOT "sdmc:/rpgcia/rpgmv3ds/dev/www/"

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

void engine_run(bool is_new3ds)
{
	log_cpu_speed();
	char root[200];
	if (manifest_get("GameRoot", root, sizeof(root)))
		snprintf(game_root, sizeof(game_root), "romfs:/%s/", root);
	else
	{
		/* Development: without a packaged game, run the one copied to the SD card (Azahar's, in testing). */
		FILE* dev = fopen(DEV_GAME_ROOT "index.html", "rb");
		if (dev) { fclose(dev); snprintf(game_root, sizeof(game_root), "%s", DEV_GAME_ROOT); }
	}
	log_printf("Game: %s\n", game_root);

	boot_step("Starting JavaScript...");
	loadscreen_start();
	if (!js_init())
		log_printf("QuickJS failed to start (out of memory?).\n");
	else
	{
		js_run_boot();
		log_closing("scripts");
		js_exit();
	}
	log_closing("loading screen");
	loadscreen_stop();
	if (aptMainLoop()) wait_for_button();
}
