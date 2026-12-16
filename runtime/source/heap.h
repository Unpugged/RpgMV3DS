#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <3ds/types.h>
#include <3ds/os.h>

/* The malloc heap grows up from OS_HEAP_AREA_BEGIN, pagealloc.c's blocks fill the same area from here down.
 * The program's stack is at the end of the 128 MB, so this stops a little short of that. */
#define HEAP_AREA_END 0x0FE00000u

/* Bytes of the heap mapped right now, and how far sbrk has handed out. */
size_t heap_mapped(void);
size_t heap_used(void);

/* The end of what sbrk has handed out: every malloc block is below it, every pagealloc.c block above. */
u32 heap_top(void);

/* The linear heap size main.c asked for; __ctru_linear_heap_size is smaller if boot had to settle for less. */
extern u32 heap_linear_wanted;

/* What the heap once covered stays taken (its free space ends up in small holes), so a pile of garbage costs
 * memory for good. True once the heap has grown by a few MB since the last time this said so: time to collect. */
bool heap_grew(void);

/* Whether `bytes` more of small blocks would make the heap grow that much. */
bool heap_would_grow(size_t bytes);

/* The New 3DS memory raise done at boot (heap.c), for main.c to log once logging is up. */
typedef struct
{
	bool tried;           /* New 3DS memory type 6 with a capped region: the raise was attempted */
	Result rc;
	u32 old_limit, new_limit;   /* commit resource limit, bytes */
	u32 region_before, region_after;
} HeapRaise;
extern HeapRaise heap_raise;
