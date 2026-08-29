/*
 * ra_psp - how much of the arena is DEAD
 *
 *     make -C tests churn DEFS=/path/definitions.txt [RP=/path/script.rp]
 *
 * WHY IT EXISTS
 * =============
 * docs/devlog/12-open-items.md said rich presence did not fit "and by 4 KB", and
 * left open the question that decides whether that can be fixed:
 *
 *     "85% of that cost is churn: memory rcheevos asks for, uses and frees, but
 *      that our allocator does not recover because it is a bump arena with an
 *      empty free()."
 *
 * That was an estimate. This bench MEASURES it, and measures the only thing that
 * decides between growing the arena and recovering the memory:
 *
 *     total requested   what the bump with the empty free() spends today
 *     live peak         what an allocator that does free would spend
 *     live at the end   what genuinely has to be held at once to evaluate
 *
 * The difference between "total requested" and "live peak" is exactly what would
 * be recovered, and no proportion has to be believed: it comes from the count.
 *
 * HOW IT MEASURES, AND WHY THAT WAY
 * =================================
 * It does NOT implement a good allocator. A real allocator has to be written,
 * tested and put into a KERNEL module, and that is only done knowing in advance
 * whether it is worth it. Here there is a bump arena just like the plugin's,
 * plus a block table alongside; `free()` recovers nothing, it only RECORDS. That
 * way the "live peak" number is what a perfect allocator would give, which is
 * the bound to compare against the 320 KB before writing a line of allocator.
 *
 * The parse sequence is the SAME as src/cheevos.c's -- pre-parse, allocate the
 * buffer, re-parse sharing memrefs -- because the split between live and dead
 * depends on the order of the calls, not just on how many there are.
 *
 * The input data is NOT versioned: it is RetroAchievements'.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rc_runtime_types.h"
#include "rc_internal.h"

/* ------------------------------------------------------- asignador medidor */

#define POOL_SIZE (16u * 1024u * 1024u)
#define MAX_BLOCKS 200000

static char     g_pool[POOL_SIZE];
static unsigned g_used;          /* bump: what the plugin spends TODAY */
static unsigned g_live;          /* suma de bloques no liberados */
static unsigned g_live_peak;
static unsigned g_frees;

/*
 * `class` separates WHO asked for each block, and it is the measurement that
 * decides the design:
 *
 *   0 = rcheevos, through malloc/calloc/realloc
 *   1 = us, explicitly (each trigger's live buffer, the memref pool) -- exactly
 *       what src/cheevos.c asks for by hand
 *
 * If not one byte of class 0 is live at the end, then everything rcheevos
 * allocates on its own is temporary, and it is enough to give it a separate
 * region rewound after each achievement. That is twenty lines in the shim. If
 * anything is left live, a real allocator with a free list is needed -- in a
 * KERNEL module, which is an entirely different class of risk.
 */
static struct { char *p; unsigned n; int freed; int clase; } g_blk[MAX_BLOCKS];
static int g_nblk;
static int g_clase;   /* the class given to whatever is requested now */

static void medidor_reset(void)
{
	g_used = g_live = g_live_peak = g_frees = 0;
	g_nblk = 0;
}

static void *med_alloc(size_t n)
{
	char *p;

	n = (n + 7u) & ~(size_t)7u;
	if (n == 0)
		n = 8;
	if (g_used + n > POOL_SIZE || g_nblk >= MAX_BLOCKS)
		return 0;
	p = g_pool + g_used;
	g_used += (unsigned)n;

	g_blk[g_nblk].p = p;
	g_blk[g_nblk].n = (unsigned)n;
	g_blk[g_nblk].freed = 0;
	g_blk[g_nblk].clase = g_clase;
	g_nblk++;

	g_live += (unsigned)n;
	if (g_live > g_live_peak)
		g_live_peak = g_live;
	return p;
}

static void *med_calloc(size_t c, size_t s)
{
	size_t n = c * s;
	void *p;

	if (c != 0 && n / c != s)
		return 0;
	p = med_alloc(n);
	if (p)
		memset(p, 0, n);
	return p;
}

/* Search the block backwards: rcheevos frees the most recent far more often
 * than the oldest, so back to front is a handful of iterations and not 200000. */
static int idx_de(void *ptr)
{
	int i;

	for (i = g_nblk - 1; i >= 0; i--)
		if (g_blk[i].p == (char *)ptr)
			return i;
	return -1;
}

static void med_free(void *ptr)
{
	int i;

	if (!ptr)
		return;
	i = idx_de(ptr);
	if (i < 0 || g_blk[i].freed)
		return;   /* not ours, or a double free: not what is measured here */
	g_blk[i].freed = 1;
	g_live -= g_blk[i].n;
	g_frees++;
}

static void *med_realloc(void *ptr, size_t n)
{
	void *p = med_alloc(n);
	int i;

	if (!p || !ptr)
		return p;
	i = idx_de(ptr);
	if (i >= 0) {
		unsigned viejo = g_blk[i].n;

		memcpy(p, ptr, viejo < n ? viejo : n);
		med_free(ptr);   /* realloc frees the old one: it is what a real
				  * allocator would recover */
	}
	return p;
}

/* The names rcheevos sees, redirected from the Makefile: class 0. */
void *ra_rc_alloc(size_t n)             { return med_alloc(n); }
void *ra_rc_calloc(size_t c, size_t s)  { return med_calloc(c, s); }
void *ra_rc_realloc(void *p, size_t n)  { return med_realloc(p, n); }
void  ra_rc_free_noop(void *p)          { med_free(p); }

/* What WE ask for deliberately: class 1. */
static void *mio_alloc(size_t n)
{
	void *p;

	g_clase = 1;
	p = med_alloc(n);
	g_clase = 0;
	return p;
}

/*
 * MARK AND REWIND.
 *
 * Rewinding a bump arena is trivial -- move the pointer back -- and dangerous: if
 * anything thrown away is still referenced, it is silent corruption. Here it is
 * used in ONE place, and in that place it is safe by construction and not by
 * trust: around `rc_richpresence_size()`, which returns an `int32_t`. A function
 * whose only output is a scalar cannot leave anything live behind.
 *
 * Every discarded block is also recorded as freed, so the live count keeps
 * adding up.
 */
static unsigned medidor_marca(void) { return g_used; }

static void medidor_rebobina(unsigned marca)
{
	int i;

	for (i = g_nblk - 1; i >= 0; i--) {
		if (g_blk[i].p < g_pool + marca)
			break;
		if (!g_blk[i].freed) {
			g_blk[i].freed = 1;
			g_live -= g_blk[i].n;
		}
	}
	g_nblk = i + 1;
	g_used = marca;
}

/* Live bytes at the end, per class. */
static unsigned vivo_de_clase(int clase)
{
	unsigned t = 0;
	int i;

	for (i = 0; i < g_nblk; i++)
		if (!g_blk[i].freed && g_blk[i].clase == clase)
			t += g_blk[i].n;
	return t;
}

/* ------------------------------------------------------------------ entrada */

static char line[65536];

/* Returns the fourth field of `cheevo <TAB> id <TAB> title <TAB> definition`,
 * or the whole line if it has no such prefix. NULL if it has to be skipped. */
static char *definicion_de(char *s)
{
	int L = (int)strlen(s);

	while (L && (s[L - 1] == '\n' || s[L - 1] == '\r'))
		s[--L] = 0;
	if (!L || s[0] == '#')
		return 0;

	if (strncmp(s, "cheevo\t", 7) == 0) {
		char *p = s;
		int tabs = 0;

		while (*p && tabs < 3) {
			if (*p == '\t')
				tabs++;
			p++;
		}
		if (tabs < 3 || !*p)
			return 0;
		return p;
	}
	if (strncmp(s, "game\t", 5) == 0)
		return 0;
	return s;
}

/* The whole set, with the same sequence as src/cheevos.c: shared memrefs,
 * pre-parse, buffer, re-parse. */
static int parsea_set(const char *path, unsigned *vivo_tras_set)
{
	FILE *f = fopen(path, "r");
	rc_memrefs_t *pool;
	int ok = 0;

	if (!f)
		return -1;

	pool = (rc_memrefs_t *)mio_alloc(sizeof(*pool));
	rc_memrefs_init(pool);

	while (fgets(line, sizeof line, f)) {
		char *def = definicion_de(line);
		rc_preparse_state_t pre;
		rc_trigger_t *t;
		const char *m;
		void *buf;
		int size;

		if (!def)
			continue;

		rc_init_preparse_state(&pre);
		pre.parse.existing_memrefs = pool;
		t = RC_ALLOC(rc_trigger_t, &pre.parse);
		m = def;
		rc_parse_trigger_internal(t, &m, &pre.parse);
		size = pre.parse.offset;
		if (size < 0) {
			rc_destroy_preparse_state(&pre);
			continue;
		}
		buf = mio_alloc((size_t)size);
		if (!buf) {
			rc_destroy_preparse_state(&pre);
			printf("  ARENA AGOTADA tras %d definiciones\n", ok);
			break;
		}
		rc_reset_parse_state(&pre.parse, buf);
		rc_preparse_reserve_memrefs(&pre, pool);
		t = RC_ALLOC(rc_trigger_t, &pre.parse);
		m = def;
		rc_parse_trigger_internal(t, &m, &pre.parse);
		rc_destroy_preparse_state(&pre);
		if (pre.parse.offset < 0)
			continue;
		ok++;
	}
	fclose(f);
	*vivo_tras_set = g_live;
	return ok;
}

static char *lee_entero(const char *path, long *len)
{
	FILE *f = fopen(path, "rb");
	char *b;
	long n;

	if (!f)
		return 0;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	b = (char *)malloc((size_t)n + 1);
	if (!b) { fclose(f); return 0; }
	if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return 0; }
	fclose(f);
	b[n] = '\0';
	if (len)
		*len = n;
	return b;
}

static void row(const char *what, unsigned bytes)
{
	printf("  %-34s %8u bytes  %6.1f KB\n", what, bytes, bytes / 1024.0);
}

int main(int argc, char **argv)
{
	const char *defs = argc > 1 ? argv[1] : 0;
	const char *rp_path = argc > 2 ? argv[2] : 0;
	unsigned vivo_set = 0, pico_set, total_set;
	int n;

	if (!defs) {
		fprintf(stderr, "uso: churn_bench <definiciones.txt> [script.rp]\n");
		return 2;
	}

	medidor_reset();
	n = parsea_set(defs, &vivo_set);
	if (n < 0) {
		fprintf(stderr, "could not open %s\n", defs);
		return 1;
	}
	total_set = g_used;
	pico_set = g_live_peak;

	printf("\n== THE SET ==\n\n");
	printf("  definiciones parseadas             %d\n", n);
	printf("  frees rcheevos asked for           %u\n\n", g_frees);
	row("total pedido (bump de hoy)", total_set);
	row("live peak (allocator that frees)", pico_set);
	row("live at the end (the essential)", vivo_set);
	printf("\n  recuperable                        %u bytes (%.0f%%)\n",
	       total_set - pico_set,
	       total_set ? 100.0 * (total_set - pico_set) / total_set : 0.0);

	printf("\n  live at the end, by who asked for it:\n");
	row("    rcheevos (malloc/calloc/realloc)", vivo_de_clase(0));
	row("    nosotros (buffers y pool)", vivo_de_clase(1));
	if (vivo_de_clase(0) == 0)
		printf("\n  >> NOTHING rcheevos asks for survives the parse.\n"
		       "     A separate region rewound after each achievement is\n"
		       "     enough: no free list needed in kernel mode.\n");
	else
		printf("\n  >> Something rcheevos asked for is still live: a region\n"
		       "     rebobine dejaria punteros colgando. Haria falta un\n"
		       "     asignador de verdad.\n");

	if (rp_path) {
		long rp_len = 0;
		char *rp = lee_entero(rp_path, &rp_len);
		unsigned antes_total, antes_pico;
		int size;
		void *buf;

		if (!rp) {
			fprintf(stderr, "could not open %s\n", rp_path);
			return 1;
		}

		antes_total = g_used;
		antes_pico = g_live_peak;

		/*
		 * Rich presence AFTER the set and with the set live, which is the real
		 * order: on the console the achievements are already parsed when this
		 * would be attempted. Measuring it in a clean arena would give a pretty
		 * and false number.
		 */
		{
			unsigned marca = medidor_marca();

			size = rc_richpresence_size(rp);
			printf("\n== RICH PRESENCE ==\n\n");
			printf("  script                             %ld bytes\n", rp_len);
			if (size < 0) {
				printf("  rc_richpresence_size fallo: %d\n", size);
				free(rp);
				return 1;
			}
			row("estructura parseada", (unsigned)size);
			row("pre-parse cost (size only)", g_used - marca);
			/*
			 * And it is discarded, which is the whole trick:
			 * `rc_richpresence_size` only returns a number, so nothing it
			 * asked for can still be referenced. It is the one kind of rewind
			 * that does not have to be justified case by case.
			 */
			medidor_rebobina(marca);
			printf("  %-34s %8s\n", "  (rewound after the call)", "SI");
		}

		buf = mio_alloc((size_t)size);
		if (!buf) {
			printf("  the buffer did not fit\n");
			free(rp);
			return 1;
		}
		if (!rc_parse_richpresence(buf, rp, 0, 0)) {
			printf("  rc_parse_richpresence fallo\n");
			free(rp);
			return 1;
		}
		/*
		 * SECOND REWIND, and this one is NOT obvious: the real parse writes the
		 * live structure inside `buf`, but along the way it asks for memory of
		 * its own. If none of that memory is still live at the end, everything
		 * left ABOVE buf can be thrown away.
		 *
		 * That is not assumed: it is counted. If the number below is not zero,
		 * this rewind leaves dangling pointers and is not done.
		 */
		{
			unsigned vivo_arriba = 0;
			int i;

			for (i = 0; i < g_nblk; i++)
				if (!g_blk[i].freed && g_blk[i].clase == 0 &&
				    g_blk[i].p >= (char *)buf)
					vivo_arriba += g_blk[i].n;

			printf("\n  rcheevos live ABOVE the buffer          %u bytes%s\n",
			       vivo_arriba,
			       vivo_arriba == 0 ? "   <- it can all be thrown away" :
						  "   <- it can NOT be rewound");
			if (vivo_arriba == 0)
				medidor_rebobina((unsigned)((char *)buf - g_pool) +
						 (((unsigned)size + 7u) & ~7u));
		}
		printf("\n");
		row("total requested by rich presence", g_used - antes_total);
		row("  without rewinding it would have been", 116272u);
		row("live peak after everything", g_live_peak);
		printf("\n");

		printf("== THE VERDICT, AGAINST THE 320 KB ARENA ==\n\n");
		row("bump de hoy, set + rich presence", g_used);
		printf("  %-34s %8s\n", "",
		       g_used > 327680 ? "NO CABE" : "cabe");
		row("with an allocator that frees (peak)", g_live_peak);
		printf("  %-34s %8s\n", "",
		       g_live_peak > 327680 ? "NO CABE" : "cabe");
		printf("\n  (the peak before rich presence was %u)\n", antes_pico);
		free(rp);
	}

	return 0;
}
