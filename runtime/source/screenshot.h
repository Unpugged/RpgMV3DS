#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Saves what the top screen shows as a BMP in sdmc:/rpgcia/screenshots, named after the game's title
 * ID and the time. The picture is read back from the screen's own memory, so it's exactly what the
 * console showed: 400x240, or 800x240 when the top screen is in its 800-pixel mode. Puts the file's
 * name (without the folder) in name; false if it couldn't be saved. */
bool screenshot_take(char* name, size_t size);
