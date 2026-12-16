#pragma once
#include <stdbool.h>

/* The QuickJS engine that runs the game's JavaScript. */
bool js_init(void);
/* Runs the runtime's boot script (source/js/boot.js), which drives everything after start-up. */
void js_run_boot(void);
void js_exit(void);
