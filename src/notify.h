/*
 * ra_psp - notify.h
 *
 * Decides WHICH memory change deserves a banner and WHEN it goes out.
 *
 * WHY THIS IS ITS OWN MODULE
 * --------------------------
 * The first version of this was twenty lines inside main.c: one global clock and
 * a `return` if the last banner was too recent. It ran on hardware and the
 * result was unambiguous -- of 24 candidate changes, 15 made it out, but the 9
 * dropped were not a random sample:
 *
 *     health         16 changes -> 10 banners,  6 dropped
 *     stage_id        3 changes ->  3 banners,  0 dropped
 *     lives           2 changes ->  1 banner,   1 dropped  <- the death
 *     player_status   3 changes ->  0 banners,  3 dropped  <- ALL of them
 *
 * The cause, read off the console log:
 *
 *     t=93632 health        2 -> 0
 *     t=93632 player_status 1 -> 3
 *     t=93642 notify player_status dropped (10 ms since the previous one)
 *
 * Both change in the same poll, `health` comes first in the list, takes the
 * slot, and the death is lost by 10 ms. A global brake makes the noisiest watch
 * systematically kill the rarest ones -- exactly backwards. For real
 * achievements it would be worse: the instant an achievement triggers almost
 * always coincides with some counter moving.
 *
 * And there was an aggravating factor: the drop was PERMANENT. A watch updates
 * its last value as soon as the notice returns, so the event was never retried.
 * "Dropped" did not mean "later", it meant "lost".
 *
 * It lives apart from main.c, and does not include <pspkernel.h>, so the logic
 * can be tested on the host. It is the only piece in the project with a timer
 * that decides what the player sees, and not having it under test is how the bug
 * above got in.
 *
 * THE MODEL
 * ---------
 *   - Each LABEL has its own clock (`min_ms`). health rate-limits itself without
 *     touching player_status.
 *   - A global gap (`gap_ms`) separates consecutive banners so they do not stack
 *     on screen. It is much shorter than min_ms.
 *   - What cannot go out is KEPT, not thrown away, and goes out as soon as there
 *     is room.
 *   - If a label changes again while pending, it is MERGED: the original old
 *     value is kept and the newest value adopted, so 28->26->24 comes out as a
 *     single "health 28 -> 24". If the merge returns to the starting value
 *     (28->26->28) there is nothing left to announce and it is dropped.
 *   - Among several pending, the one waiting longest wins, so a noisy label
 *     cannot leave another queued indefinitely.
 */
#ifndef RA_PSP_NOTIFY_H
#define RA_PSP_NOTIFY_H

#include <psptypes.h>

/* One slot per distinct label. RA_WATCH_MAX is 16, so 16 is enough that no watch
 * is left without a slot even in the worst case. */
#define RA_NOTIFY_MAX_LABELS 16
#define RA_NOTIFY_LABEL_SIZE 24

/* The banner's hard limit is 63 characters (SCE_NOTIFICATIONUTIL_TEXT_MAX,
 * measured on hardware; see docs/devlog/vita-findings.md). The longest possible
 * line is 23 + 1 + 10 + 4 + 10 = 48, so 64 is plenty and the ra_append_* helpers
 * truncate without overflowing should it ever stop being plenty. */
#define RA_NOTIFY_LINE_SIZE 64

/* Returns != 0 if the line went out. A 0 leaves the event pending for the next
 * attempt instead of losing it. */
typedef int (*ra_notify_send_fn)(const char *line);

/* min_ms: minimum separation BETWEEN BANNERS OF THE SAME LABEL.
 * gap_ms:  minimum separation between any two banners.
 * budget:  cap on banners for the session. 0xFFFFFFFF = no cap.
 * Also clears all state, including pending events and counters. */
void ra_notify_init(u32 min_ms, u32 gap_ms, u32 budget);
void ra_notify_set_sender(ra_notify_send_fn fn);

/* A change from a watch marked with `notify`. Never sends: it only records.
 * Separating recording from sending is what allows merging and retrying. */
void ra_notify_event(u32 now_ms, const char *label, u32 old_value, u32 new_value);

/* Call once per poll. Sends at most ONE banner. */
void ra_notify_pump(u32 now_ms);

u32 ra_notify_sent(void);       /* banners that went out */
u32 ra_notify_pending(void);    /* waiting for room right now */
u32 ra_notify_merged(void);     /* events absorbed by a pending one */
u32 ra_notify_lost(void);       /* out of budget, out of slots, or null merge */
u32 ra_notify_failed(void);     /* send attempts that returned 0 */
u32 ra_notify_budget_left(void);

#endif /* RA_PSP_NOTIFY_H */
