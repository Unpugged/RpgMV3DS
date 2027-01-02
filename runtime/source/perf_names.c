/* Names for a recording's functions (PugRpgRuntime's perf.h). MV's scripts say "Game_Map.prototype.update = function", which
 * leaves the function itself without a name, so the name is taken from that line of the script once the recording is over. */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "perf.h"

extern char game_root[256];   /* main.c */

typedef struct { u32 index, line; const char* file; size_t file_len; } Want;

static int by_place(const void* a, const void* b)
{
	const Want *x = a, *y = b;
	size_t n = x->file_len < y->file_len ? x->file_len : y->file_len;
	int c = memcmp(x->file, y->file, n);
	if (c) return c;
	if (x->file_len != y->file_len) return x->file_len < y->file_len ? -1 : 1;
	return x->line < y->line ? -1 : x->line > y->line;
}

static bool name_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '.'; }

/* "    Game_Map.prototype.update = function(x) {" or "update: function" -> "Game_Map.update" */
static bool name_in(const char* text, char* out, size_t size)
{
	const char* f = strstr(text, "function");
	if (!f) return false;
	while (f > text && (f[-1] == ' ' || f[-1] == '\t')) f--;
	if (f == text || (f[-1] != '=' && f[-1] != ':')) return false;
	f--;
	while (f > text && (f[-1] == ' ' || f[-1] == '\t')) f--;
	const char* from = f;
	while (from > text && name_char(from[-1])) from--;
	if (from == f) return false;
	size_t n = 0;
	for (const char* p = from; p < f && n + 1 < size;)
	{
		if (f - p > 10 && !strncmp(p, ".prototype", 10)) { p += 10; continue; }
		out[n++] = *p++;
	}
	out[n] = 0;
	return n > 0;
}

void host_perf_finish(u32 count, const char* (*name)(u32 i), void (*rename)(u32 i, const char* name))
{
	u32 n = 0;
	for (u32 i = 0; i < count; i++) if (!strncmp(name(i), "anonymous\t", 10)) n++;
	Want* want = n ? malloc(n * sizeof(Want)) : NULL;
	char* line = malloc(1024);
	n = 0;
	for (u32 i = 0; want && line && i < count; i++)
	{
		const char* s = name(i);
		if (strncmp(s, "anonymous\t", 10)) continue;
		const char* tab = strchr(s + 10, '\t');
		if (tab) want[n++] = (Want){ i, (u32)atoi(tab + 1), s + 10, (size_t)(tab - s - 10) };
	}
	if (n) qsort(want, n, sizeof(Want), by_place);

	FILE* f = NULL;
	u32 at = 0;
	for (u32 i = 0; i < n; i++)
	{
		const Want* w = &want[i];
		bool same = i && w->file_len == want[i - 1].file_len && !memcmp(w->file, want[i - 1].file, w->file_len);
		if (!same)
		{
			char path[512];
			if (f) fclose(f);
			snprintf(path, sizeof(path), "%s%.*s", game_root, (int)w->file_len, w->file);
			f = fopen(path, "rb");
			if (f) setvbuf(f, NULL, _IOFBF, 16 * 1024);
			at = 0;
		}
		if (!f) continue;
		while (at < w->line)
		{
			bool start = true, end = false;   /* of a line; a long one comes in pieces, and the first is kept */
			char rest[256];
			while (!end)
			{
				char* to = start ? line : rest;
				if (!fgets(to, start ? 1024 : sizeof(rest), f)) break;
				end = strchr(to, '\n') != NULL;
				start = false;
			}
			if (start) { fclose(f); f = NULL; break; }
			at++;
		}
		char found[128], full[256];
		if (f && at == w->line && name_in(line, found, sizeof(found)))
		{
			snprintf(full, sizeof(full), "%s%s", found, name(w->index) + 9);
			rename(w->index, full);
		}
	}
	if (f) fclose(f);
	free(line);
	free(want);
}
