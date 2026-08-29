#include <pspkernel.h>
#include <pspsysmem_kernel.h>

#include "memory.h"
#include "logger.h"
#include "util.h"

/*
 * Fallback bounds, used only if sceKernelQueryMemoryPartitionInfo() fails.
 *
 * Provenance: ARK-4 common/include/ark.h
 *     #define USER_BASE 0x08800000  // user partition (p2)
 *     #define USER_SIZE (24 * 1024 * 1024)
 *     #define KERNEL_BASE 0x88000000 // kernel partition (p1)
 *     #define KERNEL_SIZE (4 * 1024 * 1024)
 * and ARK-4 common/include/sdk.h
 *     #define GAME_MEMORY_START 0x08800000
 *     #define GAME_MEMORY_SIZE  0x1800000
 *
 * We prefer the runtime query because the layout changes with the "highmem"
 * setting on PSP-2000 and later, where the user partition can be grown beyond
 * 24 MB. Hardcoding it would break exactly the models we care about.
 */
#define RA_FALLBACK_USER_START 0x08800000u
#define RA_FALLBACK_USER_SIZE  0x01800000u

/* VRAM. 2 MB at 0x04000000, mirrored at 0x44000000. Not part of the main RAM
 * partitions, so it is not returned by the partition query. */
#define RA_VRAM_START 0x04000000u
#define RA_VRAM_SIZE  0x00200000u

#define RA_PARTITION_KERNEL 1
#define RA_PARTITION_USER   2

static ra_mem_region g_regions[RA_MEM_MAX_REGIONS];
static int           g_region_count;
static int           g_allow_nongame;
static int           g_cache_sync;

static void add_region(const char *name, u32 start, u32 size, int game_visible)
{
	if (g_region_count >= RA_MEM_MAX_REGIONS || size == 0)
		return;
	g_regions[g_region_count].name = name;
	g_regions[g_region_count].start = RA_MEM_NORMALIZE(start);
	g_regions[g_region_count].size = size;
	g_regions[g_region_count].game_visible = game_visible;
	g_region_count++;
}

static int query_partition(int pid, u32 *start, u32 *size)
{
	PspSysmemPartitionInfo info;

	memset(&info, 0, sizeof(info));
	info.size = sizeof(info);

	if (sceKernelQueryMemoryPartitionInfo(pid, &info) < 0)
		return 0;
	if (info.memsize == 0)
		return 0;

	*start = info.startaddr;
	*size = info.memsize;
	return 1;
}

int ra_mem_init(void)
{
	u32 start, size;

	g_region_count = 0;

	if (query_partition(RA_PARTITION_USER, &start, &size)) {
		add_region("user", start, size, 1);
	} else {
		ra_log_write("[RA-PSP] warn: partition query failed for user RAM, "
			     "using ARK-4 documented fallback\n");
		add_region("user", RA_FALLBACK_USER_START, RA_FALLBACK_USER_SIZE, 1);
	}

	add_region("vram", RA_VRAM_START, RA_VRAM_SIZE, 1);

	/* Kernel RAM is listed for diagnostics only. A game never owns it, so it
	 * is not game_visible and reads into it are refused unless explicitly
	 * allowed. */
	if (query_partition(RA_PARTITION_KERNEL, &start, &size))
		add_region("kernel", start, size, 0);

	return g_region_count;
}

int ra_mem_region_count(void)
{
	return g_region_count;
}

const ra_mem_region *ra_mem_region_at(int index)
{
	if (index < 0 || index >= g_region_count)
		return NULL;
	return &g_regions[index];
}

const ra_mem_region *ra_mem_region_of(u32 addr)
{
	u32 a = RA_MEM_NORMALIZE(addr);
	int i;

	for (i = 0; i < g_region_count; i++) {
		if (a >= g_regions[i].start &&
		    a - g_regions[i].start < g_regions[i].size)
			return &g_regions[i];
	}
	return NULL;
}

void ra_mem_allow_nongame(int enable)
{
	g_allow_nongame = enable ? 1 : 0;
}

void ra_mem_set_cache_sync(int enable)
{
	g_cache_sync = enable ? 1 : 0;
}

int ra_mem_valid(u32 addr, u32 size)
{
	u32 a = RA_MEM_NORMALIZE(addr);
	const ra_mem_region *r;

	if (size == 0)
		return 0;

	r = ra_mem_region_of(a);
	if (r == NULL)
		return 0;
	if (!r->game_visible && !g_allow_nongame)
		return 0;

	/* Range must not run past the end of its region, and must not wrap.
	 * The `size > r->size` test is not redundant: without it the subtraction
	 * below underflows and lets an oversized read through. */
	if (a + size < a)
		return 0;
	if (size > r->size)
		return 0;
	if (a - r->start > r->size - size)
		return 0;

	return 1;
}

u32 ra_mem_read(u32 addr, u8 *buffer, u32 num_bytes)
{
	const volatile u8 *src;
	u32 a;
	u32 i;

	if (buffer == NULL || num_bytes == 0)
		return 0;
	if (!ra_mem_valid(addr, num_bytes))
		return 0;

	a = RA_MEM_NORMALIZE(addr);

	if (g_cache_sync)
		sceKernelDcacheWritebackInvalidateRange((void *)a, num_bytes);

	src = (const volatile u8 *)a;
	for (i = 0; i < num_bytes; i++)
		buffer[i] = src[i];

	return num_bytes;
}

int ra_mem_read_u8(u32 addr, u8 *out)
{
	if (!ra_mem_valid(addr, 1))
		return 0;
	if (g_cache_sync)
		sceKernelDcacheWritebackInvalidateRange((void *)RA_MEM_NORMALIZE(addr), 1);
	*out = *(const volatile u8 *)RA_MEM_NORMALIZE(addr);
	return 1;
}

int ra_mem_read_u16(u32 addr, u16 *out)
{
	u32 a = RA_MEM_NORMALIZE(addr);

	if (a & 1u)
		return 0; /* an unaligned lh faults on MIPS */
	if (!ra_mem_valid(a, 2))
		return 0;
	if (g_cache_sync)
		sceKernelDcacheWritebackInvalidateRange((void *)a, 2);
	*out = *(const volatile u16 *)a;
	return 1;
}

int ra_mem_read_u32(u32 addr, u32 *out)
{
	u32 a = RA_MEM_NORMALIZE(addr);

	if (a & 3u)
		return 0; /* an unaligned lw faults on MIPS */
	if (!ra_mem_valid(a, 4))
		return 0;
	if (g_cache_sync)
		sceKernelDcacheWritebackInvalidateRange((void *)a, 4);
	*out = *(const volatile u32 *)a;
	return 1;
}

int ra_mem_read_value(u32 addr, u8 size, u32 *out)
{
	switch (size) {
	case 1: {
		u8 v;
		if (!ra_mem_read_u8(addr, &v))
			return 0;
		*out = v;
		return 1;
	}
	case 2: {
		u16 v;
		if (!ra_mem_read_u16(addr, &v))
			return 0;
		*out = v;
		return 1;
	}
	case 4:
		return ra_mem_read_u32(addr, out);
	default:
		return 0;
	}
}
