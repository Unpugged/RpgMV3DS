#include <3ds.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "savepath.h"

#define MANIFEST "romfs:/rpgcia.ini"
#define DEFAULT_SAVE_PATH "sdmc:/rpgcia/saves"

/* Reads Key= from the [RpgCia] section of romfs:/rpgcia.ini. */
bool manifest_get(const char* key, char* out, size_t size)
{
	size_t klen = strlen(key);
	FILE* f = fopen(MANIFEST, "r");
	if (!f) return false;

	char line[512];
	bool in_section = false, found = false;
	while (!found && fgets(line, sizeof(line), f))
	{
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') { in_section = strcmp(line, "[RpgCia]") == 0; continue; }
		if (!in_section || strncmp(line, key, klen) != 0 || line[klen] != '=') continue;

		const char* value = line + klen + 1;
		if (strlen(value) < size)
		{
			strcpy(out, value);
			found = true;
		}
	}
	fclose(f);
	return found;
}

/* mkdir -p for an sdmc:/ path. */
bool savepath_make_dirs(const char* path)
{
	char buf[512];
	if (strlen(path) >= sizeof(buf)) return false;
	strcpy(buf, path);

	for (char* p = buf + 6; *p; p++)
	{
		if (*p != '/') continue;
		*p = 0;
		if (mkdir(buf, 0777) != 0 && errno != EEXIST) return false;
		*p = '/';
	}
	return mkdir(buf, 0777) == 0 || errno == EEXIST;
}

bool savepath_resolve(char* out, size_t size)
{
	/* Only sdmc:/ paths are accepted. */
	if (!manifest_get("SavePath", out, size) || strncmp(out, "sdmc:/", 6) != 0)
		snprintf(out, size, "%s", DEFAULT_SAVE_PATH);

	size_t len = strlen(out);
	while (len > 6 && out[len - 1] == '/') out[--len] = 0;
	return savepath_make_dirs(out);
}
