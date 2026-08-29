/*
 * ra_psp - rich presence with the arena UNDER THE CONSOLE'S CONDITIONS
 *
 *     make -C tests rp-run RP=/path/to/script.RP.TXT
 *
 * WHY IT EXISTS
 * =============
 * Because the memory bench said it fitted and the console returned -11
 * (RC_DUPLICATED_VALUE), and none of the tests we had could see that
 * difference:
 *
 *   tests/churn_bench.c   a 16 MB arena. It measures what it COSTS, not whether
 *                         it FITS.
 *   tests/host_test.c     the real arena, but rcheevos' calls go to the system
 *                         malloc (the -Dmalloc=ra_rc_alloc only applies in the
 *                         benches). That is why it said 111528 where the console
 *                         says 214976: on the host the arena only saw the
 *                         buffers cheevos.c asks for by hand.
 *
 * Here both things at once: the real arena (RA_RC_ARENA_SIZE, 320 KB) and
 * rcheevos allocating FROM that arena. And instead of loading a real set --
 * which is not versioned -- the arena is given the exact occupancy it has on the
 * console when this is attempted, which is the only thing that matters for the
 * question.
 *
 * It exercises the real code: src/rp.c and src/rc_shim.c, no copies.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <psptypes.h>
#include <pspiofilemgr.h>

#include "rc_shim.h"
#include "rp.h"

/* ------------------------------------------------------------------ stubs */

/* Descriptor table: SceUID is a 32-bit int and a host FILE* does not fit in
 * one. Forcing it in truncated the pointer and gave a segfault inside the stub,
 * which looks like a bug in the code under test and is not. */
#define MAX_FD 8
static FILE *g_fd[MAX_FD];

SceUID sceIoOpen(const char *file, int flags, SceMode mode)
{
	int i;

	(void)mode;
	for (i = 1; i < MAX_FD; i++) {
		if (g_fd[i])
			continue;
		g_fd[i] = fopen(file, (flags & PSP_O_WRONLY) ? "wb" : "rb");
		return g_fd[i] ? (SceUID)i : (SceUID)0x80010002;
	}
	return (SceUID)0x80010002;
}

int sceIoRead(SceUID fd, void *data, SceSize size)
{
	if (fd <= 0 || fd >= MAX_FD || !g_fd[fd])
		return -1;
	return (int)fread(data, 1, size, g_fd[fd]);
}

int sceIoClose(SceUID fd)
{
	if (fd <= 0 || fd >= MAX_FD || !g_fd[fd])
		return -1;
	fclose(g_fd[fd]);
	g_fd[fd] = NULL;
	return 0;
}

/* The log to stdout, so what it would say on the console can be read. */
void ra_log_printf(const char *fmt, ...);
void ra_log_printf(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

void ra_log_write(const char *s) { fputs(s, stdout); }
void ra_log_flush(void) { fflush(stdout); }

/* rp.c reads memory through here. Parsing needs no read at all; for
 * evaluating, returning 0 is enough -- what is measured is that the script GOES
 * IN. */
u32 ra_map_to_psp(u32 ra_address) { return ra_address + 0x08000000u; }

int ra_mem_read_value(u32 addr, u8 size, u32 *out)
{
	(void)addr; (void)size;
	*out = 0;
	return 1;
}

/* From util.c, which is not linked so as not to drag in half the plugin. */
unsigned int ra_strlcpy(char *dst, const char *src, unsigned int dst_size)
{
	unsigned int i = 0;

	if (dst_size == 0)
		return 0;
	while (src[i] && i + 1 < dst_size) { dst[i] = src[i]; i++; }
	dst[i] = '\0';
	return i;
}

int ra_strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) { a++; b++; }
	return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

/* The free() rcheevos sees. In the real plugin it is a no-op in rc_shim.c;
 * here it has to be supplied because the module is compiled with
 * RA_RC_SHIM_NO_LIBC_NAMES (so as not to clobber the host's malloc) and then
 * rc_shim.c does not define it. */
void ra_rc_free_noop(void *p) { (void)p; }

/* -------------------------------------------------------------- the test */

/*
 * What the console had occupied when it failed, from its own log:
 *
 *     [RA-PSP] cheevos: 143 active of 143, arena 214976/327680 bytes
 *
 * That much is allocated in one go. It is not the same as parsing the set -- the
 * internal layout would differ -- but for "how much is left free" it is exactly
 * equivalent, and that is what is being asked.
 */
#define ARENA_CONSOLA 214976u

int main(int argc, char **argv)
{
	const char *rp = argc > 1 ? argv[1] : 0;
	unsigned libre;
	int ok;

	if (!rp) {
		fprintf(stderr, "uso: rp_test <script.RP.TXT>\n");
		return 2;
	}

	ra_rc_shim_init();
	ra_rp_init();

	printf("arena total          %u\n", ra_rc_arena_size());
	if (!ra_rc_alloc(ARENA_CONSOLA)) {
		fprintf(stderr, "the arena does not take the console's %u\n", ARENA_CONSOLA);
		return 1;
	}
	libre = ra_rc_arena_size() - ra_rc_arena_used();
	printf("occupied as on the console %u, %u left\n\n",
	       ra_rc_arena_used(), libre);

	ok = ra_rp_load_file(rp);
	printf("\nra_rp_load_file = %d  (%s)\n", ok, ok ? "PARSEA" : "FALLA");
	printf("arena al final       %u/%u\n",
	       ra_rc_arena_used(), ra_rc_arena_size());
	printf("reservas rechazadas  %u\n", ra_rc_arena_failed());

	if (ok) {
		char texto[RA_RP_TEXT_MAX];

		printf("evaluado: %s\n",
		       ra_rp_eval(texto, sizeof(texto)) ? texto : "(vacio)");
	}
	return ok ? 0 : 1;
}
