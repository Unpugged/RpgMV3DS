/* A malloc heap that grows on demand.
 *
 * libctru maps the whole malloc heap at boot, so its size has to be fixed up front, and so does
 * what is left for pagealloc.c's big blocks. Neither split works for an RPG Maker game: preloading maps
 * needs lots of small Ruby objects, while drawing characters needs lots of big pixel buffers, and
 * a fixed split runs out on one side while the other side has memory to spare.
 *
 * So the heap maps physical pages as sbrk grows up from OS_HEAP_AREA_BEGIN, and pagealloc places its
 * blocks from the top of the same 126 MB of addresses down. Both draw on the same physical memory, and
 * whichever needs it gets it. When one of pagealloc's blocks is in the way, sbrk carries on in the
 * biggest free stretch above it: newlib's malloc takes a heap in pieces (it fences off the end of the
 * last piece), so free gaps among the big blocks still serve small ones. When there is no memory left,
 * malloc fails and the caller can evict cached bitmaps and retry. */

#include <3ds.h>
#include <errno.h>
#include <malloc.h>
#include <reent.h>
#include <stdint.h>
#include <stdlib.h>

#include "heap.h"
#include "pagealloc.h"

#define CHUNK (512u * 1024)        /* grow in steps this size when possible */
#define INITIAL (4u * 1024 * 1024) /* covers the main thread's stack and argv, carved out at boot */
#define KEEP (1u * 1024 * 1024)    /* mapped-but-unused slack kept when the heap shrinks */
#define PAGE 0x1000u

extern char* fake_heap_start;
extern char* fake_heap_end;
extern u32 __ctru_heap, __ctru_heap_size, __ctru_linear_heap, __ctru_linear_heap_size;

void mappableInit(u32 addrMin, u32 addrMax);

u32 heap_linear_wanted;
HeapRaise heap_raise;

#define FULL_APP (124u * 1024 * 1024)

HeapRefused heap_refused;

static bool map_part(u32 start, u32 size)
{
	u32 tmp;
	Result rc = svcControlMemory(&tmp, start, 0, size, MEMOP_ALLOC, MEMPERM_READ | MEMPERM_WRITE);
	if (R_SUCCEEDED(rc)) return true;
	if (osGetMemRegionFree(MEMREGION_APPLICATION) >= size && heap_refused.count++ == 0)
	{
		heap_refused.start = start;
		heap_refused.size = size;
		heap_refused.rc = rc;
	}
	return false;
}

static void unmap_part(u32 start, u32 size)
{
	u32 tmp;
	svcControlMemory(&tmp, start, 0, size, MEMOP_FREE, 0);
}

bool heap_map_range(u32 start, u32 size)
{
	if (start >= OS_HEAP_AREA_END || start + size <= OS_HEAP_AREA_END) return map_part(start, size);
	u32 below = OS_HEAP_AREA_END - start;
	if (!map_part(start, below)) return false;
	if (map_part(OS_HEAP_AREA_END, size - below)) return true;
	unmap_part(start, below);
	return false;
}

void heap_unmap_range(u32 start, u32 size)
{
	if (start >= OS_HEAP_AREA_END || start + size <= OS_HEAP_AREA_END) { unmap_part(start, size); return; }
	u32 below = OS_HEAP_AREA_END - start;
	unmap_part(start, below);
	unmap_part(OS_HEAP_AREA_END, size - below);
}

/* On a New 3DS, Luma's process manager starts apps that ask for the 124 MB mode (memory type 6)
 * in that kernel layout, but when Home Menu launches them with its "Old 3DS app memory" flag it
 * caps the application resource limit at 64 MB, and the other 60 MB of the region sit unused.
 * The app may set its own resource limit (SetResourceLimitValues is in the RSF's SVC list), the
 * same call pm makes: the low half of the value is the commit limit, the high half is what Luma
 * writes to the shared config's application memory size. This runs here, before the linear heap
 * is allocated, so that the linear heap can be sized from the result. Memory types 6-8 only exist
 * on a New 3DS, so no service (APT) is needed to tell. */
static void raise_app_memory(void)
{
	if (osGetApplicationMemType() != 6) return;
	u32 before = osGetMemRegionSize(MEMREGION_APPLICATION);
	if (before >= FULL_APP) return;
	heap_raise.tried = true;
	heap_raise.region_before = before;

	Handle limit;
	heap_raise.rc = svcGetResourceLimit(&limit, CUR_PROCESS_HANDLE);
	if (R_FAILED(heap_raise.rc)) return;
	ResourceLimitType type = RESLIMIT_COMMIT;
	s64 old_limit = 0, new_limit = 0, value = (s64)(FULL_APP | ((u64)FULL_APP << 32));
	svcGetResourceLimitLimitValues(&old_limit, limit, &type, 1);
	heap_raise.rc = svcSetResourceLimitValues(limit, &type, &value, 1);
	svcGetResourceLimitLimitValues(&new_limit, limit, &type, 1);
	svcCloseHandle(limit);
	heap_raise.old_limit = (u32)old_limit;
	heap_raise.new_limit = (u32)new_limit;
	heap_raise.region_after = osGetMemRegionSize(MEMREGION_APPLICATION);
}

static u32 mapped_end;   /* first unmapped address after the heap's current piece */
static u32 piece_start;  /* where that piece starts (0: the first piece, from __ctru_heap) */
static u32 mapped_bytes; /* in all pieces */
static char* brk;

#define GROW_FREELY (24u * 1024 * 1024)   /* heap_grew: from here, */
#define GROW_STEP (4u * 1024 * 1024)      /* every this much */
static u32 grow_mark = OS_HEAP_AREA_BEGIN + GROW_FREELY;

static u32 round_page(u32 n) { return (n + PAGE - 1) & ~(PAGE - 1); }

void __system_allocateHeaps(void)
{
	u32 tmp;
	raise_app_memory();
	/* With the full 124 MB (raised or given), graphics memory can be much bigger than the size
	 * main.c sets for the 64 MB mode. */
	if (osGetMemRegionSize(MEMREGION_APPLICATION) >= 100u * 1024 * 1024 && __ctru_linear_heap_size < heap_big_linear)
		__ctru_linear_heap_size = heap_big_linear;

	__ctru_heap = OS_HEAP_AREA_BEGIN;
	if (R_FAILED(svcControlMemory(&tmp, __ctru_heap, 0, INITIAL, MEMOP_ALLOC, MEMPERM_READ | MEMPERM_WRITE)))
		svcBreak(USERBREAK_PANIC);
	mapped_end = __ctru_heap + INITIAL;
	mapped_bytes = INITIAL;
	pagealloc_heap_pages(__ctru_heap, mapped_end, true);
	/* __ctru_heap_size is what libctru frees at exit, so it always says how much is mapped. */
	__ctru_heap_size = INITIAL;

	/* If the linear heap can't be had at full size, take less and say so on screen (main.c)
	 * instead of stopping here, where a failure leaves nothing but a black screen. */
	u32 want = __ctru_linear_heap_size;
	while (R_FAILED(svcControlMemory(&__ctru_linear_heap, 0, 0, __ctru_linear_heap_size,
			MEMOP_ALLOC_LINEAR, MEMPERM_READ | MEMPERM_WRITE)))
	{
		if (__ctru_linear_heap_size <= 4u * 1024 * 1024) svcBreak(USERBREAK_PANIC);
		__ctru_linear_heap_size /= 2;
	}
	heap_linear_wanted = want;

	mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);

	fake_heap_start = (char*)__ctru_heap;
	fake_heap_end = (char*)HEAP_AREA_END;
}

/* __ctru_heap_size is what libctru frees at exit: the first piece. */
static void note_size(void) { if (!piece_start) __ctru_heap_size = mapped_end - __ctru_heap; }

static bool grow_to(u32 end)
{
	u32 want = round_page(end);
	u32 chunked = (end + CHUNK - 1) & ~(CHUNK - 1);
	u32 limit = (u32)(uintptr_t)fake_heap_end;
	if (chunked > limit) chunked = limit;
	/* Never into a big block: the map says where they are, so a refusal below is always a real one. */
	if (!pagealloc_pages_free(mapped_end, want)) return false;
	if (chunked > want && pagealloc_pages_free(mapped_end, chunked) && heap_map_range(mapped_end, chunked - mapped_end))
		want = chunked;
	else if (!heap_map_range(mapped_end, want - mapped_end))
		return false;
	pagealloc_heap_pages(mapped_end, want, true);
	mapped_bytes += want - mapped_end;
	mapped_end = want;
	note_size();
	return true;
}

static void unmap_from(u32 keep)
{
	if (keep >= mapped_end) return;
	heap_unmap_range(keep, mapped_end - keep);
	pagealloc_heap_pages(keep, mapped_end, false);
	mapped_bytes -= mapped_end - keep;
	mapped_end = keep;
	note_size();
}

static void shrink_to(u32 end) { unmap_from(round_page(end + KEEP)); }

/* A big block is in the way: start a new piece of at least `incr` bytes in the biggest free
 * stretch above. The current piece keeps what it has handed out and gives back the rest. */
static bool jump(ptrdiff_t incr)
{
	u32 at = pagealloc_free_run(mapped_end, (size_t)incr + CHUNK);
	if (!at) at = pagealloc_free_run(mapped_end, (size_t)incr);
	if (!at) return false;
	u32 old_start = piece_start;
	char* old_brk = brk;
	unmap_from(round_page((u32)(uintptr_t)brk));
	u32 left = mapped_end;
	mapped_end = at;
	piece_start = at;
	brk = (char*)(uintptr_t)at;
	if (grow_to(at + (u32)incr)) return true;
	/* The kernel said no after all (no memory): stay where we were. */
	mapped_end = left;
	piece_start = old_start;
	brk = old_brk;
	return false;
}

void* _sbrk_r(struct _reent* r, ptrdiff_t incr)
{
	/* fake_heap_start has moved past the stack and argv by now. */
	if (!brk) brk = fake_heap_start;
	char* next = brk + incr;
	char* floor = piece_start ? (char*)(uintptr_t)piece_start : fake_heap_start;
	if (next > fake_heap_end || next < floor)
	{
		r->_errno = ENOMEM;
		return (void*)-1;
	}
	u32 end = (u32)(uintptr_t)next;
	if (end > mapped_end && !grow_to(end))
	{
		if (incr <= 0 || !jump(incr))
		{
			r->_errno = ENOMEM;
			return (void*)-1;
		}
		next = brk + incr;
	}
	char* old = brk;
	if (incr < 0) shrink_to(end);
	brk = next;
	return old;
}

bool heap_grew(void)
{
	if (heap_top() < grow_mark) return false;
	grow_mark = heap_top() + GROW_STEP;
	return true;
}

bool heap_would_grow(size_t bytes)
{
	struct mallinfo mi = mallinfo();
	if (mi.fordblks >= bytes) return false;
	u32 end = heap_top() + (bytes - mi.fordblks);
	if (end <= grow_mark) return false;
	grow_mark = end + GROW_STEP;
	return true;
}

u32 heap_top(void) { return (u32)(uintptr_t)(brk ? brk : fake_heap_start); }
size_t heap_mapped(void) { return mapped_bytes; }
size_t heap_used(void) { return (u32)(uintptr_t)(brk ? brk : fake_heap_start) - __ctru_heap; }
