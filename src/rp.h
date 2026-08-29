/*
 * ra_psp - rich presence
 *
 * The "playing X, on stage Y with 3 lives" line that shows on a
 * RetroAchievements profile. It is the ping's `m=` parameter, and it comes from
 * evaluating a script the server itself ships with the set.
 *
 *
 * WHERE THE SCRIPT COMES FROM
 * ===========================
 * From the `RichPresencePatch` field of the `r=patch` response, which the Vita
 * side stores separately in `<DISCID>.RP.TXT`. It gets its own file rather than
 * living inside the set's `.TXT` because it is 5 KB with newlines in it, and the
 * set format is one definition per line.
 *
 *
 * WHY THIS WAS "DOES NOT FIT" AND NO LONGER IS
 * ============================================
 * For a while the conclusion was that it missed fitting in the arena by 4 KB.
 * True about the number and false about the cause: nobody had looked at WHERE
 * that memory went. Measured block by block (`tests/churn_bench.c`):
 *
 *     rc_richpresence_size()   38400 bytes   pre-parse, dead on return
 *     the live buffer          17968 bytes   the only part that survives
 *     parse churn              59904 bytes   dead once parsing ends
 *                             ------
 *                             116272 bytes
 *
 * 85% is already dead by the time the end is reached. Rewinding those two spans
 * -- and only those two, each for its own reason, see ra_rp_load_file() -- the
 * real cost is 17968 bytes and ~94 KB of arena is left over.
 *
 *
 * WHAT THIS MODULE DOES NOT DO
 * ============================
 * It sends nothing anywhere. It evaluates and returns text; what sends it is the
 * Vita side, which is the side with the network. Here it is only written to the
 * mailbox.
 */
#ifndef RA_PSP_RP_H
#define RA_PSP_RP_H

/*
 * Cap on the script in memory. The two measured are 5292 and 5222 bytes; 12 KB
 * leaves plenty of room without the buffer being noticeable in a kernel module.
 * A longer script is NOT truncated: it is rejected and reported, because half a
 * script parses without error and produces silently wrong text.
 */
#define RA_RP_SCRIPT_MAX 12288

/* Cap on the evaluated text. RetroAchievements cuts presence well before this;
 * the generous buffer keeps a long Lookup from truncating it mid-word. */
#define RA_RP_TEXT_MAX 256

/* Puts the module in a known state. Call this before anything else. */
void ra_rp_init(void);

/*
 * Loads and parses `path`. Returns 1 if it ended up ready to evaluate.
 *
 * Logs the script's size, what it cost in arena and what was recovered. If it
 * does not fit, it says so and returns 0: the rest of the plugin carries on
 * unchanged and there simply will be no `m=`.
 */
int ra_rp_load_file(const char *path);

/* 1 if there is a parsed script and it can be evaluated. */
int ra_rp_active(void);

/*
 * Evaluates and leaves the text in `out`. Returns 1 if the text CHANGED since
 * the last call -- which is the only time it needs sending.
 */
int ra_rp_eval(char *out, unsigned int out_size);

/* Bytes of arena the script kept, for the log. */
unsigned int ra_rp_arena_used(void);

#endif /* RA_PSP_RP_H */
