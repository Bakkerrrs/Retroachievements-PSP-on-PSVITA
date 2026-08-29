/*
 * ra_psp - rc_shim.c
 *
 * What rcheevos is missing in order to live inside a PSP kernel module linked
 * with -nostdlib. See docs/devlog/09-rcheevos-viability.md for the measurement
 * showing this is all that is needed.
 *
 * After compiling the evaluation core with -DNDEBUG and linking with -lgcc
 * (which resolves all the soft-float and __udivdi3), exactly three gaps remain:
 *
 *     _ctype_                      the character classification table
 *     malloc/calloc/realloc/free   the allocator
 *     fmod                         the definitions' modulo operator
 *
 * All three are here. Nothing else from libc enters the plugin by this door.
 */

/* The newlib headers are included on purpose, even though the module links with
 * -nostdlib: the headers exist in the toolchain and declare malloc and fmod with
 * THEIR exact signatures. Defining them against the real declaration is what
 * guarantees they match what rcheevos sees when it includes <stdlib.h>. They
 * drag in no code: a header links nothing. */
#include <stdlib.h>
#include <math.h>
#include <limits.h>   /* ULONG_MAX, to saturate where each platform saturates */

#include "rc_shim.h"
#include "util.h"
#include "logger.h"

/* ------------------------------------------------------------------ ctype */
/*
 * newlib exposes the table as `const char _ctype_[]` and its macros index it
 * like this (psp/include/ctype.h:90):
 *
 *     #define __ctype_lookup(__c) ((__CTYPE_PTR + sizeof(""[__c]))[(int)(__c)])
 *
 * that is, `(_ctype_ + 1)[c]`: slot 0 is the EOF cell and characters 0..255 live
 * at indices 1..256. Hence the 257 bytes.
 *
 * WHY THIS TABLE IS BUILT AND NOT COPIED
 * --------------------------------------
 * The alternative was pasting a 257-byte blob taken from libc.a here. It is
 * shorter and it is worse: nobody can read it, and a mistyped byte is not
 * noticed until an achievement definition fails to parse on the console.
 *
 * In the viability test the table was left ALL ZEROS to measure the link. The
 * link closed perfectly and the parser would have been completely broken --
 * isdigit() always returning false. A clean link says nothing about this, which
 * is why there is a host test comparing all 256 characters against the host's
 * real <ctype.h>. See tests/host_test.c: test_ctype_table().
 *
 * The bits come from the header itself, not from memory:
 * psp/include/ctype.h:60-67
 */
#define SH_U 0001 /* uppercase */
#define SH_L 0002 /* lowercase */
#define SH_N 0004 /* digit */
#define SH_S 0010 /* whitespace */
#define SH_P 0020 /* punctuation */
#define SH_C 0040 /* control */
#define SH_X 0100 /* hex digit */
#define SH_B 0200 /* blank */

static char g_ctype[257];

const char *ra_rc_ctype_table(void)
{
	return g_ctype;
}

/* The libc names are defined only in the plugin. The host test links this very
 * file with RA_RC_SHIM_NO_LIBC_NAMES so the logic can be checked without
 * clobbering the host's malloc -- which is exactly what stopped this from being
 * tested, and why nobody would have caught the viability test's zeroed table. */
#ifndef RA_RC_SHIM_NO_LIBC_NAMES
const char *_ctype_ = g_ctype;
#endif

static void ctype_init(void)
{
	int c;

	/* g_ctype[0] is the EOF cell and stays 0. */
	for (c = 0; c < 256; c++) {
		int f = 0;

		if (c >= 'A' && c <= 'Z') f |= SH_U;
		if (c >= 'a' && c <= 'z') f |= SH_L;
		if (c >= '0' && c <= '9') f |= SH_N | SH_X;
		if ((c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))
			f |= SH_X;
		/* isspace: space, \t \n \v \f \r */
		if (c == ' ' || (c >= 0x09 && c <= 0x0D))
			f |= SH_S;
		/* isblank: space and tab only */
		if (c == ' ' || c == '\t')
			f |= SH_B;
		if (c < 0x20 || c == 0x7F)
			f |= SH_C;
		/* ispunct: printable, not alphanumeric, not space */
		if (c > 0x20 && c < 0x7F &&
		    !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
		    !(c >= '0' && c <= '9'))
			f |= SH_P;

		g_ctype[c + 1] = (char)f;
	}
}

/* -------------------------------------------------------------- allocator */
/*
 * A bump arena, with no real freeing.
 *
 * It fits how rcheevos allocates: it allocates while PARSING the definitions,
 * not per frame. So memory is asked for once at startup, used for the whole
 * session and never returned. A general-purpose allocator here would be more
 * code, more failure surface and no advantage -- and in kernel mode, where a bad
 * pointer takes the system down with it, that matters.
 *
 * The pool is static on purpose: sceKernelAllocPartitionMemory would depend on
 * the partition having room at that moment, and the plugin's memory cost is
 * better visible in the .prx's size than a surprise at runtime.
 *
 * free() really is a no-op. realloc() copies to a new block and abandons the old
 * one; rcheevos uses it when growing the memref lists while parsing, a handful
 * of times, so the waste is bounded and measured (see ra_rc_arena_used).
 */
static char     g_pool[RA_RC_ARENA_SIZE];
static unsigned g_used;
static unsigned g_peak;
static unsigned g_failed;

unsigned ra_rc_arena_used(void)  { return g_used; }
unsigned ra_rc_arena_peak(void)  { return g_peak; }
unsigned ra_rc_arena_size(void)  { return (unsigned)sizeof(g_pool); }
unsigned ra_rc_arena_failed(void){ return g_failed; }

void ra_rc_shim_init(void)
{
	ctype_init();
	g_used = 0;
	g_peak = 0;
	g_failed = 0;
}

void *ra_rc_alloc(size_t n)
{
	char *p;

	/* Aligned to 8: rc_memref_t and friends carry 64-bit fields, and MIPS does
	 * not forgive a misaligned access. */
	n = (n + 7u) & ~(size_t)7u;
	if (n == 0)
		n = 8;
	if (g_used + n > sizeof(g_pool)) {
		g_failed++;
		return 0;
	}
	p = g_pool + g_used;
	g_used += n;
	if (g_used > g_peak)
		g_peak = g_used;
	return p;
}

void *ra_rc_calloc(size_t count, size_t size)
{
	size_t n = count * size;
	char *p;

	/* Product overflow: with count and size coming from a parser, this is not
	 * gratuitous paranoia. */
	if (count != 0 && n / count != size) {
		g_failed++;
		return 0;
	}
	p = (char *)ra_rc_alloc(n);
	if (p != 0)
		memset(p, 0, n);
	return p;
}

void *ra_rc_realloc(void *ptr, size_t n)
{
	/* With no block header the old size is unknown, so the NEW size is copied.
	 * That is safe because the old block is still live (nothing is ever freed)
	 * and because n only grows in rcheevos' uses: the memref lists while
	 * parsing. Copying too much would read inside the pool itself, not outside.
	 * If the old block sat at the end of the pool, copying n bytes could run
	 * past it: hence the cap checked before copying. */
	char *p = (char *)ra_rc_alloc(n);

	if (p == 0 || ptr == 0)
		return p;

	{
		char *old = (char *)ptr;
		unsigned avail = (unsigned)(g_pool + sizeof(g_pool) - old);
		unsigned copy = (n < avail) ? n : avail;

		memcpy(p, old, copy);
	}
	return p;
}

/* --------------------------------------------------- mark and rewind */
/*
 * WHAT THIS IS FOR, AND WHY IT CANNOT BE USED JUST ANYWHERE.
 *
 * A bump arena is rewound by moving the pointer back. It is one instruction, and
 * it is dangerous: if anything being thrown away is still referenced, you do not
 * get an error -- you get silent corruption in kernel mode, i.e. a console that
 * powers off.
 *
 * It exists because of a specific measurement (tests/churn_bench.c,
 * docs/devlog/12-open-items.md). Parsing Mega Man's rich presence script costs
 * 116272 bytes with today's bump arena, and the free arena after loading the set
 * is ~112704: it did not fit. But of those 116272, 98304 are DEAD by the end:
 *
 *     rc_richpresence_size()   38400 bytes   pre-parse, dead on return
 *     the live buffer          17968 bytes   the only part that survives
 *     parse churn              59904 bytes   dead once parsing ends
 *
 * Rewinding the two dead spans, the cost drops to 17968 and ~94 KB is left over.
 *
 * THERE ARE ONLY TWO PLACES WHERE THIS IS CORRECT, and both are in src/rp.c:
 *
 *   1. Around `rc_richpresence_size()`. Safe BY CONSTRUCTION: the function
 *      returns an `int32_t`, and something whose only output is a scalar cannot
 *      leave anything live behind. There is no case to analyse.
 *
 *   2. After `rc_parse_richpresence()`, rewinding to the end of the buffer it
 *      was given. Safe BY COUNTING, not by argument: the bench tags every block
 *      with who asked for it and counts the ones still live above the buffer at
 *      the end. It comes to 0. Redo it with `make -C tests churn` if the
 *      rcheevos pin changes.
 *
 * It is NOT valid for the achievement path, and it is worth knowing why: that
 * path shares memrefs, which keeps the `rc_preparse_state_t` alive across the
 * buffer allocation. The pre-parse churn ends up BELOW live data and a bump
 * arena cannot reach it. On top of that rcheevos keeps 13232 bytes of its own --
 * the shared memref pool -- which a blind rewind would leave dangling.
 *
 * If a third call to this appears, the right question is not "is it probably
 * safe" but "where is the measurement that says so".
 */
unsigned ra_rc_arena_mark(void)
{
	return g_used;
}

void ra_rc_arena_rewind(unsigned mark)
{
	/* Never forwards: that would hand out uninitialised memory as if it had
	 * been allocated. A mark greater than g_used can only come from a usage
	 * error, and here it is ignored rather than propagated. */
	if (mark <= g_used)
		g_used = mark;
}



/* -------------------------------------------------------------------- fmod */
/*
 * Used only by the definitions' modulo operator (src/rcheevos/value.c).
 *
 * The viability test's version cast to long and broke on large values; this one
 * does the reduction by hand. The PSP has a single-precision FPU, so double
 * operations go through libgcc: it is slow, but this runs at most once per
 * condition per poll, not in a tight loop.
 */
double ra_rc_fmod(double x, double y)
{
	double a, b;
	int neg = 0;

	if (y == 0.0)
		return 0.0;

	a = x;
	if (a < 0.0) { a = -a; neg = 1; }
	b = y;
	if (b < 0.0) b = -b;

	if (a < b)
		return x;

	/* Binary subtraction: double b until it overshoots, then come back down
	 * subtracting. It terminates in O(log(a/b)) rounds and depends on no
	 * integer conversion, which is exactly what broke the previous version. */
	{
		double d = b;
		int shifts = 0;

		while (d <= a && shifts < 1024) { d = d * 2.0; shifts++; }
		while (shifts-- > 0) {
			d = d / 2.0;
			if (a >= d)
				a = a - d;
		}
	}

	return neg ? -a : a;
}

/* ------------------------------------------------------------------ strtoul */
/*
 * WHY THIS EXISTS, AND WHY IT IS NOT OPTIONAL
 * ===========================================
 * Because the firmware's `strtoul` is not C's, and that broke things SILENTLY.
 *
 * Diagnosed on hardware. Mega Man's rich presence script failed with
 * RC_DUPLICATED_VALUE (-11) on this line:
 *
 *     0x0b=Mega
 *
 * `richpresence.c` strips the "0x" itself and calls strtoul("0b=Mega", &e, 16),
 * which in C must return 11 and leave `e` at the '='. What the firmware did was
 * treat the "0b" as a BINARY prefix -- an extension, not C -- and return 0. With
 * that, `0x0b` came in as key 0, which `0x00=Mega Man` already held, hence the
 * duplicate.
 *
 * How it was pinned down: the file from the card parses without error on the
 * host, with the same 320 KB arena and the same occupancy as the console
 * (tests/rp_test.c). Content ruled out and memory ruled out, the only thing left
 * different was the freestanding libc. And the failing line was the only one in
 * the script with a "0b" in it.
 *
 * AND IT IS NOT JUST RICH PRESENCE. Achievements use the same strtoul: operand.c
 * and memref.c parse addresses in base 16. An address like `0xH0b1234` would
 * have read as 0, i.e. the achievement watching the wrong memory, without a
 * single error in any log. That we had not seen one yet is luck, not design.
 *
 * So it goes here, next to fmod and the allocator, which is what this file is:
 * the pieces of libc the plugin needs and cannot take for granted.
 * tests/host_test.c compares it against the system's strtoul.
 */
static int digit_of(int c, int base)
{
	int v;

	if (c >= '0' && c <= '9')
		v = c - '0';
	else if (c >= 'a' && c <= 'z')
		v = c - 'a' + 10;
	else if (c >= 'A' && c <= 'Z')
		v = c - 'A' + 10;
	else
		return -1;
	return v < base ? v : -1;
}

unsigned long ra_rc_strtoul(const char *nptr, char **endptr, int base)
{
	const char *s = nptr;
	unsigned long acc = 0;
	int neg = 0, any = 0, d;

	if (base != 0 && (base < 2 || base > 36)) {
		if (endptr)
			*endptr = (char *)nptr;
		return 0;
	}

	while (*s == ' ' || (*s >= '\t' && *s <= '\r'))
		s++;

	if (*s == '-') { neg = 1; s++; }
	else if (*s == '+') { s++; }

	/*
	 * The "0x" prefix ONLY with base 16 or 0, and ONLY if a real hex digit
	 * follows. Without that second check, a bare "0x" would eat both characters
	 * and return 0 having consumed text that was not its own.
	 *
	 * And NO "0b" prefix: it is an extension, not C, and it is exactly what
	 * broke the rich presence script.
	 */
	if ((base == 0 || base == 16) && s[0] == '0' &&
	    (s[1] == 'x' || s[1] == 'X') && digit_of((unsigned char)s[2], 16) >= 0) {
		s += 2;
		base = 16;
	} else if (base == 0) {
		base = (s[0] == '0') ? 8 : 10;
	}

	for (;;) {
		d = digit_of((unsigned char)*s, base);
		if (d < 0)
			break;
		/* Saturate at ULONG_MAX, which is what C says -- and not at a
		 * hand-written 0xFFFFFFFF: on the PSP they are the same, but the host
		 * test runs on 64 bits and the system oracle does not saturate there.
		 * What really matters is that an absurd number in a file downloaded
		 * from the internet does not turn into a small, plausible address. */
		if (acc > (ULONG_MAX - (unsigned long)d) / (unsigned long)base)
			acc = ULONG_MAX;
		else
			acc = acc * (unsigned long)base + (unsigned long)d;
		any = 1;
		s++;
	}

	/* With no conversion, endptr goes back to the start: the caller has to be
	 * able to tell "zero" from "there was no number here". */
	if (endptr)
		*endptr = (char *)(any ? s : nptr);
	if (!any)
		return 0;
	return neg ? (unsigned long)(0uL - acc) : acc;
}

/* ------------------------------------------------- the names libc sees */
/*
 * rcheevos includes <stdlib.h> and <math.h> and calls malloc/calloc/realloc/free
 * and fmod by name. These are the only libc-named symbols the plugin defines,
 * and they are one-line wrappers over the functions above: that way the logic
 * can be tested on the host without clobbering the host's malloc.
 */
#ifndef RA_RC_SHIM_NO_LIBC_NAMES
void *malloc(size_t n)                  { return ra_rc_alloc(n); }
void *calloc(size_t count, size_t size) { return ra_rc_calloc(count, size); }
void *realloc(void *ptr, size_t n)      { return ra_rc_realloc(ptr, n); }
void  free(void *ptr)                   { (void)ptr; }
double fmod(double x, double y)         { return ra_rc_fmod(x, y); }
/* The firmware's treats "0b" as a binary prefix and returns 0. See above. */
unsigned long strtoul(const char *s, char **e, int b) { return ra_rc_strtoul(s, e, b); }
#endif
