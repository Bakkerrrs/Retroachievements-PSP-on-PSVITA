/*
 * ra_psp - watch.h
 *
 * Two complementary observers, both read-only:
 *
 *   1. A small list of explicit addresses ("watches"). This is the mechanism
 *      that a future rcheevos backend will actually resemble.
 *
 *   2. A strided change scanner over a region. This exists because of a real
 *      chicken-and-egg problem: on real hardware we do not yet know a single
 *      address that is known to hold a meaningful game value, so a watch list
 *      alone cannot prove anything. The scanner samples one word every `stride`
 *      bytes across the game's own data+bss and reports which ones change,
 *      which is enough to demonstrate "we are observing live game RAM".
 *
 * Neither ever writes to game memory.
 */
#ifndef RA_PSP_WATCH_H
#define RA_PSP_WATCH_H

#include <psptypes.h>

#define RA_WATCH_MAX        16
#define RA_WATCH_LABEL_SIZE 24

/* Number of sample slots the scanner can hold. The stride is derived from the
 * range size so that the whole range is covered by at most this many samples. */
#define RA_SCAN_MAX_SLOTS   2048

/* A poll is treated as a region sweep only if BOTH hold: more than this many
 * slots changed, and the changed slots span at least this many bytes.
 *
 * Both conditions are needed because the slot count alone is stride-dependent.
 * At the auto stride (9452 bytes on ULES00468) the observed arena fills moved
 * 38-301 slots covering 350 KB to 8 MB. At a fine stride -- 4 bytes, which is
 * what a narrow full-coverage scan uses -- a perfectly ordinary 64-byte struct
 * write is 16 consecutive slots, and counting slots alone would classify it as a
 * sweep and suppress exactly the detail we are looking for. The byte span
 * separates the two cleanly and does not depend on the stride: sweeps cover
 * hundreds of KB, a struct write covers tens of bytes. */
#define RA_SCAN_DEFAULT_BULK_THRESHOLD 8
#define RA_SCAN_DEFAULT_BULK_SPAN      4096

/* --------------------------------------------------------------- watch list */

/* size must be 1, 2 or 4. Returns 1 if the entry was added.
 *
 * `notify` marks the watch as worth an on-screen banner, not just a log line.
 * It is per-watch and not global because not all watches are worth the same: the
 * player's position changes four times a second and would be unbearable as a
 * banner, while health or the number of lives is exactly what you want to see.
 * The policy of what to announce lives in the config file, next to the address
 * it describes. */
int  ra_watch_add(u32 addr, u8 size, const char *label, int notify);
/* Same, but the address is resolved later as base + offset. Used so that the
 * default configuration never contains a bare magic address. */
int  ra_watch_add_relative(u32 offset, u8 size, const char *label, int notify);

/* Called for every change of a watch marked with `notify`. watch.c does not know
 * what is on the other side -- it may be the mailbox, or tomorrow rcheevos --
 * and that ignorance is deliberate: it keeps detection separate from
 * presentation. */
typedef void (*ra_watch_event_fn)(const char *label, u32 old_value,
				  u32 new_value, u8 size);
void ra_watch_set_event_sink(ra_watch_event_fn fn);
/* Resolves all relative watches against `base`. Call once the game module is
 * known. Relative watches that were never resolved are dropped. */
void ra_watch_resolve(u32 base);
int  ra_watch_count(void);
/* Reads initial values and logs them. */
void ra_watch_prime(void);
/* Returns the number of changes DETECTED this pass (which can exceed the number
 * logged, once the report budget is spent). now_ms is stamped on each event so
 * you can correlate with what you were doing. */
int  ra_watch_poll(u32 now_ms);

/* ------------------------------------------------------------- change scanner */

/* Range is [start, end). Pass stride == 0 to let the scanner pick the finest
 * stride that still fits RA_SCAN_MAX_SLOTS, which is what you want unless you
 * are deliberately sampling coarsely. Returns 1 if the scanner was armed. */
int  ra_scan_configure(u32 start, u32 end, u32 stride);

/* Collapse a poll in which more than `threshold` slots changed into a single
 * summary line instead of one event per slot.
 *
 * This exists because of what hardware showed twice. ULES00468 repeatedly fills
 * and clears a large arena (0x08C38000-0x08C70000 observed at t=27553 and again
 * at t=47162, the same slots going FFFFFFFF -> 00000000). Those sweeps ate the
 * whole 200-event budget in three instants and buried everything else. A game
 * value changing does not move a hundred widely-spaced slots in the same 250 ms
 * poll; an allocator memset does. So the count itself is the discriminator.
 *
 * The summary still records that the region moved and how wide it was, so no
 * information about WHERE activity happened is lost -- only the per-slot detail,
 * which was noise. threshold == 0 disables the collapse. */
void ra_scan_set_bulk_threshold(u32 threshold);
u32  ra_scan_bulk_threshold(void);
/* Minimum byte span for a many-slot poll to count as a sweep. See the comment on
 * RA_SCAN_DEFAULT_BULK_SPAN: without this a fine-stride scan would suppress
 * ordinary struct writes. 0 makes the span condition always true, i.e. reverts to
 * classifying by slot count alone. */
void ra_scan_set_bulk_span(u32 bytes);
u32  ra_scan_bulk_span(void);
/* How many polls were collapsed into a summary line. A high count next to a
 * near-untouched report budget is the signal that the scan range is dominated by
 * allocator churn and wants narrowing. */
u32  ra_scan_bulk_events(void);
int  ra_scan_is_armed(void);
void ra_scan_prime(void);
int  ra_scan_poll(u32 now_ms);
u32  ra_scan_slots(void);
u32  ra_scan_stride(void);

/* Shared budget so a noisy game cannot fill the memory stick. Once the budget
 * is spent both observers stop reporting (but keep tracking). */
void ra_watch_set_report_budget(u32 max_reports);
u32  ra_watch_reports_left(void);

/* Monotonic count of events actually written to the log. Use this, not the
 * budget, to decide whether a poll produced anything worth flushing: an
 * unlimited budget never decrements, so comparing the budget would report "no
 * writes" forever. */
u32  ra_watch_events_logged(void);

#endif /* RA_PSP_WATCH_H */
