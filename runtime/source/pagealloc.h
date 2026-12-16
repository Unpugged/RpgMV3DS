#pragma once
#include <stddef.h>
#include <3ds/types.h>

/* Bytes currently mapped for big allocations, and the most ever mapped at once. */
size_t pagealloc_mapped(void);
size_t pagealloc_peak(void);
/* Address of the lowest mapped page (HEAP_AREA_END if none). */
u32 pagealloc_lowest(void);

/* Bytes in all live allocations, big and small. Cheap: a running count. */
size_t pagealloc_live(void);
