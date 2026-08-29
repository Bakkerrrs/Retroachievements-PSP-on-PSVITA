/*
 * ra_psp - mailbox.h
 *
 * The PSP -> Vita channel. One line of text per event, appended to a file on the
 * memory stick.
 *
 * WHY THIS CROSSES THE SANDBOX
 * ----------------------------
 * The `ms0:` the PSP sees under Adrenaline is NOT an emulated FAT image. From
 * reading Adrenaline/user/msfs.c: every sceIoOpen/sceIoWrite/sceIoClose on the
 * PSP side travels over KERMIT to Adrenaline's user module, which performs the
 * NATIVE Vita sceIo* on a real file:
 *
 *     buildPspemuMsfsPath()  ->  "<ms_location>/<path>"
 *     ScePspemuMsfsOpen()    ->  sceIoOpen(msfs_path, ...)   // native Vita
 *
 * The consequences are what make this design workable:
 *
 *   - There is no sandbox write cache to flush. By the time the PSP's sceIoClose
 *     returns, the Vita's sceIoClose has already run.
 *   - The mapping is direct: PSP ms0:/RA/MAILBOX.TXT -> Vita ux0:pspemu/RA/MAILBOX.TXT
 *   - The location is CONFIGURABLE. getPspemuMemoryStickLocation() returns ux0:,
 *     ur0:, imc0:, xmc0: or uma0: depending on a setting in Adrenaline's menu.
 *     That matters to the Vita side, which has to try all five; from here it is
 *     always ms0: and the question does not arise.
 *
 * THE RISK THAT REMAINS: ATOMICITY
 * --------------------------------
 * The Vita-side consumer can read the mailbox exactly when this side has opened
 * it and not yet written, or halfway through a write. Hence the protocol:
 *
 *   - Append only, never truncate. Truncating from the PSP goes through the
 *     __TRUNC__ dance in msfs.c, which is unverified.
 *   - One write per event, with the '\n' included in the SAME sceIoWrite call,
 *     so the state "line without a terminator" never exists between two writes.
 *   - The Vita side consumes only complete lines: if what it read does not end
 *     in '\n', it leaves the remainder for the next pass.
 *
 * That does not make the write atomic at the filesystem level, but it narrows
 * the window to a single call and makes a partial read detectable and
 * retryable instead of silent.
 */
#ifndef RA_PSP_MAILBOX_H
#define RA_PSP_MAILBOX_H

#include <psptypes.h>

/* Enables the mailbox. `log_path` is the full log path already resolved by the
 * logger; the directory is taken from it, so the mailbox always ends up on the
 * same device as the log and there is no second probe. Creates the directory.
 * Returns 1 if the mailbox came out usable. */
int ra_mailbox_open(const char *log_path);

/* Appends a line. The '\n' is added by this function, in the same write.
 * Does nothing if the mailbox is not open. Returns 1 if it was written. */
int ra_mailbox_send(const char *text);

/* The resolved path, or "" if there is no mailbox. For the log to record. */
const char *ra_mailbox_path(void);

/* How many lines have been sent. */
u32 ra_mailbox_count(void);

#endif /* RA_PSP_MAILBOX_H */
