#include "log.h"

#include <3ds.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/iosupport.h>
#include <sys/stat.h>

static FILE* log_file;
static u64 log_start, last_flush;
static char log_dir[192];
static bool at_line_start = true;

/* Text waiting to be drawn on the bottom screen. A game can print thousands of lines while it loads,
 * and drawing one means scrolling the console's pixels, so the screen catches up a few times a second
 * and skips lines that would have scrolled away in between. */
#define SCREEN_MS    100
#define SCREEN_CHARS 800          /* the log console: 20 rows of 40 */
static char pending[2048];
static size_t pending_len;
static u64 last_screen;
static bool screen_on = true;
static LightLock screen_lock;

/* Before main: the first message is logged before log_init. */
static __attribute__((constructor)) void init_lock(void) { LightLock_Init(&screen_lock); }

static void screen_put(const char* s, size_t n)
{
	LightLock_Lock(&screen_lock);
	if (n > sizeof(pending) / 2) { s += n - sizeof(pending) / 2; n = sizeof(pending) / 2; }
	if (pending_len + n >= sizeof(pending))
	{
		size_t keep = SCREEN_CHARS < pending_len ? SCREEN_CHARS : pending_len;
		memmove(pending, pending + pending_len - keep, keep);
		pending_len = keep;
	}
	memcpy(pending + pending_len, s, n);
	pending_len += n;
	LightLock_Unlock(&screen_lock);
}

static void screen_draw(bool now)
{
	if (!pending_len || !screen_on) return;
	u64 t = osGetTime();
	if (!now && t - last_screen < SCREEN_MS) return;
	last_screen = t;
	LightLock_Lock(&screen_lock);
	pending[pending_len] = 0;
	const char* from = pending;
	if (pending_len > SCREEN_CHARS)
	{
		from = pending + pending_len - SCREEN_CHARS;
		const char* nl = strchr(from, '\n');   /* start on a whole line */
		if (nl && nl[1]) from = nl + 1;
	}
	fputs(from, stdout);
	pending_len = 0;
	LightLock_Unlock(&screen_lock);
}

void log_screen_update(void) { screen_draw(false); }

void log_screen(bool on) { screen_on = on; }

/* stderr goes to the log too: QuickJS and newlib print diagnostics there. */
static ssize_t stderr_write(struct _reent* r, void* fd, const char* ptr, size_t len)
{
	(void)r; (void)fd;
	log_printf("%.*s", (int)len, ptr);
	return len;
}

static const devoptab_t stderr_dev = { .name = "stderr", .write_r = stderr_write };

#define LOGS_ROOT "sdmc:/rpgcia/logs/"
#define KEEP_OLD  3          /* earlier launches kept */

/* The build label as a folder name: characters the SD card's file system refuses become '_'. */
static void set_log_dir(const char* label)
{
	char name[128];
	size_t n = 0;
	for (; *label && n < sizeof(name) - 1; label++)
		name[n++] = ((unsigned char)*label < 0x20 || strchr("\\/:*?\"<>|", *label)) ? '_' : *label;
	while (n && (name[n - 1] == '.' || name[n - 1] == ' ')) n--;
	name[n] = 0;
	snprintf(log_dir, sizeof(log_dir), LOGS_ROOT "%s", n ? name : "dev");
}

void log_path(char* out, size_t size, const char* name)
{
	snprintf(out, size, "%s/%s", log_dir, name);
}

/* <base>.txt becomes <base>-1.txt, <base>-1.txt becomes <base>-2.txt...; the oldest is dropped. */
static void keep_old(const char* base)
{
	char from[256], to[256];
	for (int i = KEEP_OLD; i >= 1; i--)
	{
		snprintf(to, sizeof(to), "%s/%s-%d.txt", log_dir, base, i);
		if (i > 1) snprintf(from, sizeof(from), "%s/%s-%d.txt", log_dir, base, i - 1);
		else snprintf(from, sizeof(from), "%s/%s.txt", log_dir, base);
		remove(to);          /* rename doesn't replace a file here */
		rename(from, to);
	}
}

bool log_init(const char* label)
{
	devoptab_list[STD_ERR] = &stderr_dev;
	setvbuf(stderr, NULL, _IONBF, 0);
	mkdir("sdmc:/rpgcia", 0777);
	mkdir("sdmc:/rpgcia/rpgmv3ds", 0777);
	set_log_dir(label);
	mkdir("sdmc:/rpgcia/logs", 0777);
	mkdir(log_dir, 0777);
	keep_old("log");
	keep_old("watchdog");
	char path[256];
	log_path(path, sizeof(path), "log.txt");
	log_file = fopen(path, "w");
	log_start = last_flush = osGetTime();
	return log_file != NULL;
}

void log_exit(void)
{
	if (log_file) fclose(log_file);
	log_file = NULL;
}

void log_flush(void)
{
	screen_draw(true);
	if (log_file) fflush(log_file);
	last_flush = osGetTime();
}

/* Each line in log.txt starts with the seconds since launch, to show where loading spends time.
 * The file is flushed at most four times a second (a flush per line is slow on SD); fatal
 * paths call log_flush before exiting. */
void log_printf(const char* fmt, ...)
{
	char buf[1024];
	va_list args;
	va_start(args, fmt);
	int n = vsnprintf(buf, sizeof buf, fmt, args);
	va_end(args);
	if (n < 0) return;
	if (n >= (int)sizeof buf) n = sizeof buf - 1;   /* longer messages are cut short */
	screen_put(buf, (size_t)n);
	screen_draw(false);

	if (!log_file) return;
	u64 now = osGetTime();
	for (const char* line = buf; *line;)
	{
		if (at_line_start)
		{
			u64 ms = now - log_start;
			fprintf(log_file, "[%4llu.%03llu] ", ms / 1000, ms % 1000);
		}
		const char* nl = strchr(line, '\n');
		size_t len = nl ? (size_t)(nl - line + 1) : strlen(line);
		fwrite(line, 1, len, log_file);
		at_line_start = nl != NULL;
		line += len;
	}
	if (now - last_flush >= 250) { fflush(log_file); last_flush = now; }
}
