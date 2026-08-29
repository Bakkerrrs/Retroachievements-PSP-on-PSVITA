/*
 * ra_psp - memory.h
 *
 * Read-only view of the PSP address space.
 *
 * DESIGN NOTE (forward compatibility with rcheevos)
 * ------------------------------------------------
 * rcheevos drives everything through a single "peek" callback with the shape
 *
 *     uint32_t read(uint32_t address, uint8_t *buffer, uint32_t num_bytes, ...)
 *
 * returning the number of bytes actually read (0 when the address is not
 * mapped). ra_mem_read() is deliberately given that same shape so that the
 * eventual rc_client memory callback is a thin adapter over it and NOT a
 * rewrite. The `address` here is still a raw PSP address; translating from a
 * RetroAchievements address to a PSP address is a separate concern that belongs
 * in a later phase (see docs/devlog/02-risks-and-experiments.md).
 *
 * SAFETY
 * ------
 * This plugin runs in kernel mode, where a bad load faults the whole system
 * instead of just the plugin. PSPSDK exposes no "probe this address without
 * faulting" primitive, so the only defence is to validate every address against
 * region bounds discovered at runtime before dereferencing it. Everything in
 * this module goes through ra_mem_valid().
 */
#ifndef RA_PSP_MEMORY_H
#define RA_PSP_MEMORY_H

#include <psptypes.h>

#define RA_MEM_MAX_REGIONS 6

/* MIPS segment masking: kseg0 (0x8xxxxxxx), kseg1 (0xAxxxxxxx) and the PSP's
 * uncached user mirror (0x4xxxxxxx) all alias the same physical memory as the
 * cached user view (0x0xxxxxxx). Masking the top 3 bits collapses them.
 *   0x08800000 & 0x1FFFFFFF == 0x08800000
 *   0x48800000 & 0x1FFFFFFF == 0x08800000
 *   0x88800000 & 0x1FFFFFFF == 0x08800000
 *   0xA8800000 & 0x1FFFFFFF == 0x08800000
 * Reads are always issued through the cached view, which is the same view the
 * game's own code uses, so we observe its writes without extra synchronisation.
 */
#define RA_MEM_NORMALIZE(a) ((u32)(a) & 0x1FFFFFFFu)

typedef struct {
	const char *name;
	u32 start;         /* normalised start address */
	u32 size;
	int game_visible;  /* 1 = memory a PSP game can legitimately own */
} ra_mem_region;

/* Discovers the partition layout. Safe to call once, from the monitor thread. */
int ra_mem_init(void);

int                  ra_mem_region_count(void);
const ra_mem_region *ra_mem_region_at(int index);
/* Region containing addr, or NULL. */
const ra_mem_region *ra_mem_region_of(u32 addr);

/* When 0 (the default) only game_visible regions may be read. Turning it on
 * allows reads into kernel RAM; useful for debugging, dangerous otherwise. */
void ra_mem_allow_nongame(int enable);

/* When enabled, a dcache writeback+invalidate is issued for the range before
 * reading it. Off by default: the game and the plugin run on the same CPU and
 * share the same data cache, so plain reads are already coherent with the
 * game's stores. It matters only for memory written by the Media Engine or by
 * DMA. See docs/devlog/02-risks-and-experiments.md. */
void ra_mem_set_cache_sync(int enable);

int ra_mem_valid(u32 addr, u32 size);

/* rcheevos-shaped peek. Returns bytes read; 0 means "not mapped". */
u32 ra_mem_read(u32 addr, u8 *buffer, u32 num_bytes);

/* Convenience wrappers. Return 1 on success, 0 if the address is not readable
 * or is misaligned for the requested width. */
int ra_mem_read_u8(u32 addr, u8 *out);
int ra_mem_read_u16(u32 addr, u16 *out);
int ra_mem_read_u32(u32 addr, u32 *out);

/* Width-generic helper used by the watch list: size must be 1, 2 or 4. */
int ra_mem_read_value(u32 addr, u8 size, u32 *out);

#endif /* RA_PSP_MEMORY_H */
