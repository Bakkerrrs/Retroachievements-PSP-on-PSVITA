/*
 * ra_psp - logger.h
 *
 * Crash-tolerant log. Everything the plugin observes has to survive the game
 * being closed (the PSP reboots the whole kernel when you return to the XMB),
 * so the log is flushed to storage with an open/write/close cycle rather than
 * kept in an open file handle.
 *
 * Threading contract: only the plugin's monitor thread calls into this module.
 * There is no locking. If a second writer is ever added, add a semaphore first.
 */
#ifndef RA_PSP_LOGGER_H
#define RA_PSP_LOGGER_H

#include <psptypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <limits.h>

/*
 * PSPSDK's u32 is uint32_t, which psp-gcc maps to `long unsigned int`, while the
 * host compiler used for tests/ maps it to `unsigned int`. A fixed "%08X" trips
 * -Wformat on one and a fixed "%08lX" breaks varargs on the other, so the length
 * modifier has to follow the target. This is what <inttypes.h> PRIX32 would give
 * us, except this toolchain's newlib does not provide a usable C inttypes.h
 * (PRIX32 expands to nothing), so we derive it ourselves.
 *
 * Use as:  ra_log_printf("addr 0x%08" RA_PRIX32 "\n", some_u32);
 */
#if UINT32_MAX == ULONG_MAX
#  define RA_PRIX32 "lX"
#  define RA_PRIu32 "lu"
#else
#  define RA_PRIX32 "X"
#  define RA_PRIu32 "u"
#endif

/* Preferred device prefix, e.g. "ms0:/" or "ef0:/". Returns 1 if accepted, 0 if
 * it was NULL, empty or too long to store; in that case the logger keeps
 * probing ms0: and then ef0: instead of using a truncated prefix. */
int ra_log_set_device(const char *device_prefix);

/* Buffers are usable before this succeeds: writes go to RAM and are flushed as
 * soon as a writable device shows up. Returns 1 once the file is open-able. */
int ra_log_open(void);

/* Start this session's log from empty instead of appending to what is there.
 *
 * The log appends by default, so a file can hold several sessions. That is not
 * a fault -- it costs a few tens of KB and the sessions are separated by the
 * "plugin started" banner and its build stamp -- but it has one sharp edge:
 * timestamps restart at zero every session, so a multi-session file has no
 * single timeline, and it is easy to read the wrong session's lines. That
 * already happened once during development.
 *
 * Must be called BEFORE the first ra_log_flush(). The truncation happens on the
 * first physical write, not here, so the banner already sitting in the RAM
 * buffer survives. */
void ra_log_set_reset(int enable);

/* 1 if log_reset was requested but the truncation failed and the log was
 * appended to instead. Under Adrenaline a PSP-side truncation goes through the
 * __TRUNC__ path in Adrenaline/user/msfs.c, which is unverified. */
int ra_log_reset_failed(void);

void ra_log_write(const char *text);

/* Supports %s %c %d %i %u %x %X %p %% with optional zero padding, width and an
 * 'l' length modifier, e.g. %08lX. Deliberately hand-written: SysclibForKernel
 * exports snprintf but not vsnprintf, and no libc is linked.
 * For u32 arguments use the RA_PRIX32 / RA_PRIu32 macros above. */
void ra_log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ra_log_vprintf(const char *fmt, va_list ap);

/* Writes the RAM buffer out to storage. Cheap no-op when nothing is pending. */
void ra_log_flush(void);

/* Full path of the log file, or "" if no device has been found yet. */
const char *ra_log_path(void);

/* Number of bytes dropped because no device was available and the RAM buffer
 * filled up. Reported into the log once storage becomes writable. */
u32 ra_log_dropped(void);

#endif /* RA_PSP_LOGGER_H */
