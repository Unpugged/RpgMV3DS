#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Log to the bottom-screen console (when shown) and to log.txt in this build's own folder,
 * sdmc:/rpgcia/logs/<build label>/, so one game's log never replaces another's. The logs of the last
 * few launches stay there as log-1.txt (the launch before this one), log-2.txt and so on. */
/* label: the CIA's build label, or "" when there is none (the folder is then "dev").
 * Returns false if log.txt couldn't be opened (the console still works). */
bool log_init(const char* label);
/* Full path of a file in this build's log folder. */
void log_path(char* out, size_t size, const char* name);
void log_exit(void);
void log_flush(void);
/* Draw what has been logged on the bottom screen; does nothing if it was drawn a moment ago. */
void log_screen_update(void);
/* Off: the log leaves the bottom screen alone (the controls panel is using it). */
void log_screen(bool on);
void log_printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
