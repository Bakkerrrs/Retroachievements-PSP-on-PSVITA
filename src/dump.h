/*
 * ra_psp - dump.h
 *
 * Writes a range of PSP memory to a file on the memory stick.
 *
 * WHY A DUMP AND NOT AN ON-SCREEN RAM VIEWER
 * ------------------------------------------
 * The question this answers is "does this address hold the value I expect?",
 * and for that a file beats a viewer:
 *
 *   - it is diffable, so one dump validates a whole range at once instead of
 *     one address at a time;
 *   - it is reproducible and can be archived next to the log;
 *   - it needs no graphics, no controller input and no display hook, so it does
 *     not perturb the game and does not pull in the overlay work we deliberately
 *     postponed.
 *
 * The intended workflow for risk R1b (docs/devlog/03-address-mapping.md):
 *   1. dump a range on real hardware with this,
 *   2. dump the same range from PPSSPP via its WebSocket debugger
 *      ("memory.read", Core/Debugger/WebSocket/MemorySubscriber.cpp:37),
 *   3. diff the two files.
 *
 * Everything here is read-only with respect to game memory.
 */
#ifndef RA_PSP_DUMP_H
#define RA_PSP_DUMP_H

#include <psptypes.h>

#define RA_DUMP_MAX_QUEUED 4
#define RA_DUMP_NAME_SIZE  12

/* Hard ceiling per dump, so a typo in the config cannot try to write 24 MB to a
 * memory stick mid-game. */
#define RA_DUMP_MAX_BYTES (4u * 1024u * 1024u)

/* Queues an explicit range. Returns 1 if it was queued. */
int ra_dump_queue(u32 addr, u32 size, const char *name);

/* When enabled, the main module's data+bss is dumped as well. That range is
 * game-owned by construction, which makes it the natural thing to compare
 * against PPSSPP without assuming any address. */
void ra_dump_set_auto(int enable);

/* Milliseconds to wait after the game module appears before dumping, so the
 * console can be brought to a known, reproducible state (a title screen, a
 * loaded save) first. */
void ra_dump_set_delay(u32 delay_ms);
u32  ra_dump_delay(void);

int  ra_dump_pending(void);

/* Performs the queued dumps plus the automatic one. `data_start`/`data_size`
 * describe the main module's data+bss; pass 0/0 if it was not found. */
void ra_dump_run(u32 data_start, u32 data_size);

#endif /* RA_PSP_DUMP_H */
