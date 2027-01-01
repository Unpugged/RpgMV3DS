#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <3ds/types.h>

/* Bytes currently mapped for big allocations, and the most ever mapped at once. */
size_t pagealloc_mapped(void);
size_t pagealloc_peak(void);
/* Address of the lowest mapped page (HEAP_AREA_END if none). */
u32 pagealloc_lowest(void);

/* Bytes in all live allocations, big and small. Cheap: a running count. */
size_t pagealloc_live(void);

/* For heap.c: the malloc heap has mapped (used) or given back the pages of [start, end), page-aligned. */
void pagealloc_heap_pages(u32 start, u32 end, bool used);
/* For heap.c: whether nothing is mapped in [start, end). */
bool pagealloc_pages_free(u32 start, u32 end);
/* For heap.c: the start of the biggest stretch of free pages above `above` that holds `bytes`, or 0. */
u32 pagealloc_free_run(u32 above, size_t bytes);
