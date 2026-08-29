/*
 * ra_psp - util.h
 *
 * Minimal freestanding helpers.
 *
 * The plugin is built with USE_KERNEL_LIBS=1, which makes build_prx.mak link
 * with -nostdlib (see pspsdk/lib/build_prx.mak). No newlib is linked in, so we
 * cannot rely on the host libc. libpspkernel.a does export SysclibForKernel
 * (memcpy/memset/strlen/snprintf/...), but SysclibForKernel does NOT export
 * vsnprintf, so the log formatter has to be written by hand anyway. To keep the
 * dependency surface uniform and auditable we implement the few routines we
 * need here.
 *
 * memcpy/memset are defined (not just declared) because GCC is allowed to
 * synthesise calls to them for struct copies and array initialisation even in
 * freestanding mode.
 */
#ifndef RA_PSP_UTIL_H
#define RA_PSP_UTIL_H

#include <psptypes.h>
#include <stddef.h> /* size_t; a compiler header, available in freestanding mode */

/* Provided for the compiler; see note above. Signatures must match the builtins
 * exactly or GCC warns and may not use them for its synthesised calls. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

unsigned int ra_strlen(const char *s);
/* Always NUL-terminates. Returns the number of characters copied. */
unsigned int ra_strlcpy(char *dst, const char *src, unsigned int dst_size);

/* Building strings without snprintf.
 *
 * The plugin links with -nostdlib, and SysclibForKernel exports snprintf but not
 * vsnprintf, so our own formatter lives in logger.c and writes to the log's
 * buffer, not to a caller's. For the few strings that have to be built outside
 * the log -- the mailbox lines -- these two helpers are enough, and easier to
 * check than another formatter.
 *
 * Both APPEND to an already NUL-terminated string, respect dst_size and return
 * the resulting length. If it does not fit they truncate and never overflow. */
unsigned int ra_append_str(char *dst, unsigned int dst_size, const char *s);
unsigned int ra_append_u32(char *dst, unsigned int dst_size, u32 v);
int          ra_strcmp(const char *a, const char *b);
/* Case-insensitive compare over at most n characters. */
int          ra_strncasecmp(const char *a, const char *b, unsigned int n);

/* Parses decimal, or hexadecimal when prefixed with 0x / 0X.
 * Returns 1 on success, 0 if the string does not start with a digit. */
int ra_parse_u32(const char *s, u32 *out);

/* Skips spaces and tabs. Never returns NULL. */
const char *ra_skip_ws(const char *s);

/* Extracts the device prefix of `path`, i.e. everything up to and including the
 * ':' and the '/' that follows it if there is one:
 * "ms0:/RA/logs/RA_PSP.LOG" -> "ms0:/". Returns 0 if there is no ':' or the
 * prefix would not fit, leaving `out` empty.
 *
 * This exists because deriving one project path from another by taking its
 * PARENT directory is fragile: the log moved from <dev>/RA/RA_PSP.LOG to
 * <dev>/RA/logs/RA_PSP.LOG and every path derived from its parent silently moved
 * with it. The device is the only part worth reusing; the rest is spelled out at
 * each site. */
int ra_device_prefix(const char *path, char *out, unsigned int out_size);

/* Replaces the trailing filename of `path` with `name`, e.g.
 * ("ms0:/SEPLUGINS/ra_psp.prx", "RA_PSP.TXT") -> "ms0:/SEPLUGINS/RA_PSP.TXT".
 * Returns 0 if `path` has no '/' or the result would not fit. */
int ra_sibling_path(const char *path, const char *name, char *out, unsigned int out_size);

#endif /* RA_PSP_UTIL_H */
