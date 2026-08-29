/*
 * ra_psp - rc_shim.h
 *
 * The thin layer that lets rcheevos run inside the kernel module. See rc_shim.c
 * for why each piece exists, and docs/devlog/09-rcheevos-viability.md for the
 * measurement showing these three things are all that is missing.
 */
#ifndef RA_PSP_RC_SHIM_H
#define RA_PSP_RC_SHIM_H

#include <stddef.h> /* size_t; a compiler header, present in freestanding */

/* Size of the rcheevos arena.
 *
 * MEASURED with the REAL Mega Man: Powered Up set, 144 official achievements
 * downloaded from the Connect API (docs/devlog/10-real-definitions.md):
 *
 *     memrefs per trigger              403,264 bytes   (2,800 per achievement)
 *     one shared rc_memrefs_t          240,080 bytes   (1,667 per achievement)
 *
 * cheevos.c shares, so the figure that governs is 235 KB. 320 KB leaves 35%
 * margin -- which is needed, because the distribution is very uneven: the most
 * expensive achievement in the set takes 40,104 bytes on its own.
 *
 * Overridable with -D so it can be measured without editing this file.
 *
 * The pool is static on purpose, so the memory cost shows up in the .prx's size
 * instead of appearing by surprise at runtime. Actual usage is logged at
 * startup.
 *
 * NOTED RISK: this lives in the kernel partition, which is 3 MB shared with the
 * ~42 system modules. If the plugin ever stops loading after raising this, that
 * is the cause. */
#ifndef RA_RC_ARENA_SIZE
#define RA_RC_ARENA_SIZE (320 * 1024)
#endif

/* Builds the ctype table and zeroes the arena. Must be called BEFORE any
 * rc_parse_*, or the parser sees an empty ctype table and does not recognise
 * even a digit. */
void ra_rc_shim_init(void);

/* The ctype table built by ra_rc_shim_init(): 257 bytes, slot 0 being the EOF
 * cell. Exposed so it can be checked on the host. */
const char *ra_rc_ctype_table(void);

/* The allocator and modulo logic, under their own names. The libc-named aliases
 * (malloc, calloc, realloc, free, fmod) are defined in rc_shim.c unless it is
 * compiled with RA_RC_SHIM_NO_LIBC_NAMES. */
void  *ra_rc_alloc(size_t n);
void  *ra_rc_calloc(size_t count, size_t size);
void  *ra_rc_realloc(void *ptr, size_t n);
double ra_rc_fmod(double x, double y);

/*
 * C's strtoul, because the firmware's is NOT: it treats "0b" as a binary prefix
 * and returns 0. That broke the rich presence script at the `0x0b=` key and
 * would have silently broken any achievement address starting with `0b`. See
 * the long comment in src/rc_shim.c.
 */
unsigned long ra_rc_strtoul(const char *nptr, char **endptr, int base);

unsigned ra_rc_arena_used(void);
unsigned ra_rc_arena_peak(void);
unsigned ra_rc_arena_size(void);
/* Number of allocations refused for lack of room. Non-zero means some
 * definitions were not parsed. */
unsigned ra_rc_arena_failed(void);

/*
 * Mark the arena and rewind it. DANGEROUS: dropping memory that is still
 * referenced is silent corruption in kernel mode.
 *
 * This is used ONLY in src/rp.c, in two places, and in both there is a measured
 * reason why it is safe. Before adding a third use, read the comment next to
 * ra_rc_arena_mark() in src/rc_shim.c: the question is not whether it looks
 * safe, it is where the measurement saying so is.
 */
unsigned ra_rc_arena_mark(void);
void     ra_rc_arena_rewind(unsigned mark);

#endif /* RA_PSP_RC_SHIM_H */
