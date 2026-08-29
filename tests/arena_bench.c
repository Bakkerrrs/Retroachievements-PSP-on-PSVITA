/*
 * ra_psp - rcheevos memory bench
 *
 *     make -C tests bench DEFS=/path/to/definitions.txt
 *
 * WHY IT EXISTS
 * =============
 * RA_RC_ARENA_SIZE (320 KB) comes from a specific measurement: the real
 * Mega Man: Powered Up set consumes 235 KB sharing memrefs and 394 KB without
 * sharing. That number justifies a design decision, so it has to be reproducible
 * instead of living only in a document.
 *
 * And there is one more reason: the host tests do NOT catch memref sharing being
 * dropped. And it is right that they do not -- without sharing, each trigger
 * owns its own, rc_evaluate_trigger refreshes them itself, and the observable
 * behaviour is identical. Sharing is a memory saving, not a behavioural
 * property, and a behavioural test cannot see it. This bench can.
 *
 * It uses the plugin's REAL allocator, with rcheevos' calls redirected into it
 * (-Dmalloc=ra_rc_alloc and friends in the Makefile), so the number is the same
 * one the console would produce.
 *
 * The input file accepts BOTH forms:
 *
 *   - one raw MemAddr definition per line, or
 *   - the file exactly as tools/ra_fetch.py writes it:
 *         cheevo <TAB> id <TAB> title <TAB> definition
 *
 * The second was added because passing it the plugin's file untrimmed is what
 * one does by instinct, and the result was "definitions parsed 0" -- true,
 * silent and easy to confuse with "this set is no good". Now you just hand it
 * the file. It is NOT versioned: it is RetroAchievements data.
 */
#include <stdio.h>
#include <string.h>
#include "rc_runtime_types.h"
#include "rc_internal.h"
#include "rc_shim.h"

void ra_rc_free_noop(void *p) { (void)p; }

static char line[65536];

static int run(const char *path, int shared, unsigned *used, int *maxlen,
	       unsigned *worst)
{
	FILE *f = fopen(path, "r");
	rc_memrefs_t *pool = 0;
	unsigned prev = 0;
	int ok = 0;

	if (!f)
		return -1;

	ra_rc_shim_init();
	*maxlen = 0;
	*worst = 0;

	if (shared) {
		pool = (rc_memrefs_t *)ra_rc_alloc(sizeof(*pool));
		rc_memrefs_init(pool);
	}

	while (fgets(line, sizeof line, f)) {
		int L = (int)strlen(line), size;
		void *buf;

		while (L && (line[L - 1] == '\n' || line[L - 1] == '\r'))
			line[--L] = 0;
		if (!L || line[0] == '#')
			continue;

		/* The plugin's format: cheevo <TAB> id <TAB> title <TAB> definition.
		 * It skips to the FOURTH field; anything without one is taken as a raw
		 * definition, which is the other accepted form. */
		if (strncmp(line, "cheevo\t", 7) == 0) {
			char *p = line;
			int tabs = 0;

			while (*p && tabs < 3) {
				if (*p == '\t')
					tabs++;
				p++;
			}
			if (tabs < 3)
				continue;              /* incomplete line: ignored */
			memmove(line, p, strlen(p) + 1);
			L = (int)strlen(line);
			if (!L)
				continue;
		}

		if (L > *maxlen)
			*maxlen = L;

		if (shared) {
			rc_preparse_state_t pre;
			rc_trigger_t *t;
			const char *m;

			rc_init_preparse_state(&pre);
			pre.parse.existing_memrefs = pool;
			t = RC_ALLOC(rc_trigger_t, &pre.parse);
			m = line;
			rc_parse_trigger_internal(t, &m, &pre.parse);
			size = pre.parse.offset;
			if (size < 0) { rc_destroy_preparse_state(&pre); continue; }
			buf = ra_rc_alloc((size_t)size);
			if (!buf) { printf("  arena agotada\n"); break; }
			rc_reset_parse_state(&pre.parse, buf);
			rc_preparse_reserve_memrefs(&pre, pool);
			t = RC_ALLOC(rc_trigger_t, &pre.parse);
			m = line;
			rc_parse_trigger_internal(t, &m, &pre.parse);
			rc_destroy_preparse_state(&pre);
			if (pre.parse.offset < 0) continue;
		} else {
			size = rc_trigger_size(line);
			if (size < 0) continue;
			buf = ra_rc_alloc((size_t)size);
			if (!buf) { printf("  arena agotada\n"); break; }
			if (!rc_parse_trigger(buf, line, 0, 0)) continue;
		}
		ok++;
		if (ra_rc_arena_used() - prev > *worst)
			*worst = ra_rc_arena_used() - prev;
		prev = ra_rc_arena_used();
	}
	fclose(f);
	*used = ra_rc_arena_used();
	return ok;
}

int main(int argc, char **argv)
{
	unsigned u_ind = 0, u_sh = 0, w_ind = 0, w_sh = 0;
	int maxlen = 0, n_ind, n_sh;

	if (argc < 2) {
		fprintf(stderr, "usage: arena_bench <definitions file>\n");
		return 2;
	}

	n_ind = run(argv[1], 0, &u_ind, &maxlen, &w_ind);
	if (n_ind < 0) { fprintf(stderr, "could not open %s\n", argv[1]); return 1; }
	n_sh = run(argv[1], 1, &u_sh, &maxlen, &w_sh);

	printf("\n  definiciones parseadas   %d\n", n_sh);
	printf("  the longest              %d characters\n", maxlen);
	printf("\n  %-28s %10s %12s %12s\n", "estrategia", "arena", "per achievement", "the worst");
	printf("  %-28s %10u %12u %12u\n", "memrefs per trigger", u_ind,
	       n_ind ? u_ind / n_ind : 0, w_ind);
	printf("  %-28s %10u %12u %12u\n", "rc_memrefs_t compartido", u_sh,
	       n_sh ? u_sh / n_sh : 0, w_sh);
	if (u_ind && u_sh)
		printf("\n  ahorro de compartir: %u bytes (%.0f%%)\n",
		       u_ind - u_sh, 100.0 * (u_ind - u_sh) / u_ind);
	printf("  arena configurada:   %u bytes\n", ra_rc_arena_size());
	printf("  %s\n", u_sh <= ra_rc_arena_size()
	       ? "  -> cabe" : "  -> NO CABE, sube RA_RC_ARENA_SIZE");
	return 0;
}
