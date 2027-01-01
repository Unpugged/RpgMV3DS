#pragma once
#include <stdbool.h>
#include <stddef.h>

/*
 * Where saves go. RpgPug writes romfs:/rpgcia.ini with a SavePath= line
 * (the same manifest the RPG Maker 2000/2003 CIAs use); without one, saves go to
 * sdmc:/rpgcia/saves. The folder is created if missing.
 * Returns false if it couldn't be created.
 */
bool savepath_resolve(char* out, size_t size);

/* mkdir -p for an sdmc:/ path. */
bool savepath_make_dirs(const char* path);

/* Value of Key= in the [RpgCia] section of romfs:/rpgcia.ini; false if absent. */
bool manifest_get(const char* key, char* out, size_t size);
