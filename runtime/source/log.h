#pragma once
#include <stdbool.h>

/* Log to the bottom-screen console (when shown) and to sdmc:/rpgcia/rpgmv3ds/log.txt. */
/* Returns false if log.txt couldn't be opened (the console still works). */
bool log_init(void);
void log_exit(void);
void log_flush(void);
/* Draw what has been logged on the bottom screen; does nothing if it was drawn a moment ago. */
void log_screen_update(void);
/* Off: the log leaves the bottom screen alone (the controls panel is using it). */
void log_screen(bool on);
void log_printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
