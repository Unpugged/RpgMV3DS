/* Big allocations get their own pages.
 *
 * newlib's malloc carves everything out of one contiguous heap. A game churns through
 * multi-megabyte image buffers among millions of small script objects, and after a while the heap
 * is half empty yet has no hole big enough for the next image. So malloc, calloc, realloc and free
 * are wrapped (the linker's --wrap): blocks of BIG_MIN bytes or more get pages of their own
 * (heap_map_range), and freeing one returns its pages to the system, so physical memory never
 * fragments. Addresses can: a block goes in the smallest free stretch that holds it, from the top of
 * the heap's address space down, and heap.c's malloc heap grows up from the bottom and moves on to a
 * free stretch when a block is in its way. Small blocks, and big ones when no pages are left, still
 * come from the heap. */

#include <3ds.h>
#include <malloc.h>
#include <stdint.h>
#include <string.h>

#include "heap.h"
#include "pagealloc.h"

void* __real_malloc(size_t size);
void* __real_calloc(size_t n, size_t size);
void* __real_realloc(void* p, size_t size);
void __real_free(void* p);

#define PAGE 0x1000u
#define BIG_MIN (128u * 1024)
#define HEADER 16u              /* keeps the 8-byte alignment malloc promises, and then some */
#define AREA_PAGES ((HEAP_AREA_END - OS_HEAP_AREA_BEGIN) / PAGE)

static uint32_t used_map[AREA_PAGES / 32];   /* one bit per page of address space: taken by a big block or the heap */
static uint32_t big_map[AREA_PAGES / 32];    /* taken by a big block */
static size_t mapped_bytes, peak_bytes;
static int live_small;   /* bytes in heap (not page) blocks; strdup and friends skip the wrappers, so it drifts a little */
static LightLock lock;
static bool ready;

static bool page_used(u32 i) { return used_map[i >> 5] & (1u << (i & 31)); }
static void set_bits(uint32_t* map, u32 first, u32 n, bool on)
{
	for (u32 i = first; i < first + n; i++)
		if (on) map[i >> 5] |= 1u << (i & 31);
		else map[i >> 5] &= ~(1u << (i & 31));
}
static void mark(u32 first, u32 n, bool used)
{
	set_bits(used_map, first, n, used);
	set_bits(big_map, first, n, used);
}

static void init(void)
{
	if (ready) return;
	LightLock_Init(&lock);
	ready = true;
}

static bool in_area(const void* p)
{
	u32 a = (u32)(uintptr_t)p;
	if (!ready || a < OS_HEAP_AREA_BEGIN || a >= HEAP_AREA_END) return false;
	u32 i = (a - OS_HEAP_AREA_BEGIN) / PAGE;
	return big_map[i >> 5] & (1u << (i & 31));
}

/* The best run of n free pages: the smallest free stretch that holds them (so that a small block
 * doesn't split a big hole), and of those the highest; the block goes at the stretch's top end.
 * Returns the first page, or -1. */
static int find_run(u32 n)
{
	int best = -1;
	u32 best_len = 0, run = 0;
	for (int i = AREA_PAGES - 1; i >= -1; i--)
	{
		if (i >= 0 && (i & 31) == 31 && run == 0 && used_map[i >> 5] == 0xFFFFFFFFu) { i -= 31; continue; }
		if (i >= 0 && !page_used((u32)i)) { run++; continue; }
		/* a free stretch from i + 1 up to i + run just ended */
		if (run >= n && (best < 0 || run < best_len))
		{
			best_len = run;
			best = i + 1 + (int)(run - n);
			if (run == n) break;
		}
		run = 0;
	}
	return best;
}

static bool map_pages(u32 first, u32 n)
{
	if (!heap_map_range(OS_HEAP_AREA_BEGIN + first * PAGE, n * PAGE)) return false;
	mark(first, n, true);
	mapped_bytes += n * PAGE;
	if (mapped_bytes > peak_bytes) peak_bytes = mapped_bytes;
	return true;
}

static void unmap_pages(u32 first, u32 n)
{
	heap_unmap_range(OS_HEAP_AREA_BEGIN + first * PAGE, n * PAGE);
	mark(first, n, false);
	mapped_bytes -= n * PAGE;
}

static u32 pages_for(size_t size) { return (u32)((size + HEADER + PAGE - 1) / PAGE); }

/* The header holds the block's page count. */
static u32* header_of(void* p) { return (u32*)((uint8_t*)p - HEADER); }
static u32 first_page_of(void* p) { return ((u32)(uintptr_t)p - HEADER - OS_HEAP_AREA_BEGIN) / PAGE; }

static void* big_alloc(size_t size)
{
	init();
	if (size > HEAP_AREA_END - OS_HEAP_AREA_BEGIN) return NULL;
	u32 n = pages_for(size);
	LightLock_Lock(&lock);
	void* r = NULL;
	int first = find_run(n);
	if (first >= 0 && map_pages((u32)first, n))
	{
		u32* h = (u32*)(uintptr_t)(OS_HEAP_AREA_BEGIN + (u32)first * PAGE);
		h[0] = n;
		r = (uint8_t*)h + HEADER;
	}
	LightLock_Unlock(&lock);
	return r;
}

static void big_free(void* p)
{
	LightLock_Lock(&lock);
	unmap_pages(first_page_of(p), header_of(p)[0]);
	LightLock_Unlock(&lock);
}

/* Resize in place if the block already has room or the pages after it are free. */
static bool big_resize(void* p, size_t size)
{
	u32 have = header_of(p)[0], want = pages_for(size), first = first_page_of(p);
	if (want == have) return true;
	bool ok = true;
	LightLock_Lock(&lock);
	if (want < have) unmap_pages(first + want, have - want);
	else
	{
		for (u32 i = first + have; i < first + want; i++)
			if (i >= AREA_PAGES || page_used(i)) { ok = false; break; }
		ok = ok && map_pages(first + have, want - have);
	}
	if (ok) header_of(p)[0] = want;
	LightLock_Unlock(&lock);
	return ok;
}

static size_t usable(void* p) { return header_of(p)[0] * PAGE - HEADER; }

/* Keeps live_small up to date around the real allocator. Any thread may be here. */
static void* count_in(void* p)
{
	if (p) __atomic_fetch_add(&live_small, (int)malloc_usable_size(p), __ATOMIC_RELAXED);
	return p;
}
static void count_out(void* p) { __atomic_fetch_sub(&live_small, (int)malloc_usable_size(p), __ATOMIC_RELAXED); }

static void small_free(void* p)
{
	count_out(p);
	__real_free(p);
}

void* __wrap_malloc(size_t size)
{
	if (size >= BIG_MIN)
	{
		void* p = big_alloc(size);
		if (p) return p;
	}
	return count_in(__real_malloc(size));
}

void* __wrap_calloc(size_t n, size_t size)
{
	if (size && n > SIZE_MAX / size) return NULL;
	size_t bytes = n * size;
	if (bytes >= BIG_MIN)
	{
		void* p = big_alloc(bytes);
		if (p) { memset(p, 0, bytes); return p; }
	}
	return count_in(__real_calloc(n, size));
}

void __wrap_free(void* p)
{
	if (!p) return;
	if (in_area(p)) big_free(p);
	else small_free(p);
}

void* __wrap_realloc(void* p, size_t size)
{
	if (!p) return __wrap_malloc(size);
	if (size == 0) { __wrap_free(p); return NULL; }
	if (in_area(p))
	{
		if (size >= BIG_MIN && big_resize(p, size)) return p;
		void* r = __wrap_malloc(size);
		if (!r) return NULL;
		size_t keep = usable(p);
		memcpy(r, p, keep < size ? keep : size);
		big_free(p);
		return r;
	}
	if (size >= BIG_MIN)
	{
		/* Growing past the threshold: move to pages. */
		void* r = big_alloc(size);
		if (r)
		{
			size_t keep = malloc_usable_size(p);
			memcpy(r, p, keep < size ? keep : size);
			small_free(p);
			return r;
		}
	}
	int before = (int)malloc_usable_size(p);
	void* r = __real_realloc(p, size);
	if (r) __atomic_fetch_add(&live_small, (int)malloc_usable_size(r) - before, __ATOMIC_RELAXED);
	return r;
}

size_t pagealloc_mapped(void) { return mapped_bytes; }
size_t pagealloc_peak(void) { return peak_bytes; }
size_t pagealloc_live(void)
{
	int small = __atomic_load_n(&live_small, __ATOMIC_RELAXED);
	return mapped_bytes + (small > 0 ? (size_t)small : 0);
}

u32 pagealloc_lowest(void)
{
	for (u32 i = 0; i < AREA_PAGES; i++)
		if (big_map[i >> 5] & (1u << (i & 31))) return OS_HEAP_AREA_BEGIN + i * PAGE;
	return HEAP_AREA_END;
}

void pagealloc_heap_pages(u32 start, u32 end, bool used)
{
	init();
	if (end <= start) return;
	LightLock_Lock(&lock);
	set_bits(used_map, (start - OS_HEAP_AREA_BEGIN) / PAGE, (end - start) / PAGE, used);
	LightLock_Unlock(&lock);
}

bool pagealloc_pages_free(u32 start, u32 end)
{
	init();
	bool ok = true;
	LightLock_Lock(&lock);
	for (u32 i = (start - OS_HEAP_AREA_BEGIN) / PAGE; ok && i < (end - OS_HEAP_AREA_BEGIN + PAGE - 1) / PAGE; i++)
		ok = i < AREA_PAGES && !page_used(i);
	LightLock_Unlock(&lock);
	return ok;
}

u32 pagealloc_free_run(u32 above, size_t bytes)
{
	init();
	u32 need = (u32)((bytes + PAGE - 1) / PAGE), best_len = 0, run = 0;
	int lowest = (int)((above - OS_HEAP_AREA_BEGIN + PAGE - 1) / PAGE), best = -1;
	LightLock_Lock(&lock);
	for (int i = AREA_PAGES - 1; i >= lowest - 1; i--)
	{
		if (i >= lowest && !page_used((u32)i)) { run++; continue; }
		if (run >= need && run > best_len) { best_len = run; best = i + 1; }
		run = 0;
	}
	LightLock_Unlock(&lock);
	return best < 0 ? 0 : OS_HEAP_AREA_BEGIN + (u32)best * PAGE;
}
