/*
 * ra_psp - ra_map.h
 *
 * Translation between RetroAchievements addresses and real PSP addresses.
 *
 * This layer sits strictly ON TOP of memory.c. memory.c knows nothing about
 * RetroAchievements and must stay that way: it deals in PSP addresses only.
 *
 * THE MAPPING
 * -----------
 * RetroAchievements PSP sets are authored against PPSSPP. PPSSPP hands rcheevos
 * a flat window whose origin is the base of PSP main memory, so an RA address
 * is a PSP address minus 0x08000000.
 *
 * Evidence, PPSSPP Core/RetroAchievements.cpp:174 and :272 --
 *
 *     #define PSP_MEMORY_OFFSET 0x08000000
 *
 *     static uint32_t read_memory_callback(uint32_t address, uint8_t *buffer,
 *                                          uint32_t num_bytes, rc_client_t *client) {
 *         // Achievements are traditionally defined relative to the base of main
 *         // memory of the emulated console. This is some kind of RetroArch-related
 *         // legacy. In the PSP's case, this is simply a straight offset of 0x08000000.
 *         const uint32_t realAddress = address + PSP_MEMORY_OFFSET;
 *
 * So the translation is a single addition, with no per-game component.
 *
 * WHAT THIS DOES NOT SETTLE
 * -------------------------
 * The address *arithmetic* is now known. Whether a given RA set's addresses
 * point at the same game data on real hardware as they do under PPSSPP is a
 * separate question, because PPSSPP emulates the firmware's allocator rather
 * than being it. See risk R1b in docs/devlog/02-risks-and-experiments.md.
 */
#ifndef RA_PSP_RA_MAP_H
#define RA_PSP_RA_MAP_H

#include <psptypes.h>

/* PPSSPP Core/RetroAchievements.cpp:174 */
#define RA_MAP_PSP_MEMORY_OFFSET 0x08000000u

/* RA address -> PSP address. Always succeeds; whether the result is readable is
 * ra_mem_valid()'s business. */
u32 ra_map_to_psp(u32 ra_address);

/* PSP address -> RA address. Returns 0 if the PSP address is below the offset
 * (VRAM and scratchpad have no RA representation under this mapping). */
int ra_map_from_psp(u32 psp_address, u32 *ra_address);

/* Writes the mapping and the RA window that corresponds to the real user
 * partition into the log. Call once, after ra_mem_init(). */
void ra_map_log_summary(void);

#endif /* RA_PSP_RA_MAP_H */
