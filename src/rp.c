/*
 * ra_psp - rich presence. See src/rp.h for the why.
 */

#include <pspkernel.h>
#include <pspiofilemgr.h>

#include "rc_runtime_types.h"
#include "rc_internal.h"

#include "rp.h"
#include "rc_shim.h"
#include "memory.h"
#include "ra_map.h"
#include "logger.h"
#include "util.h"

/*
 * The script lives in bss and NOT in the arena.
 *
 * rcheevos keeps pointers INTO THE INPUT TEXT inside the parsed structure -- the
 * Lookup names, for instance -- so the script has to stay alive for as long as
 * it is evaluated. Putting it in the arena would mix it with what gets rewound,
 * which is exactly the mistake this module exists not to make.
 */
static char g_script[RA_RP_SCRIPT_MAX];

static rc_richpresence_t *g_rp;
static unsigned int g_arena_used;
static char g_last[RA_RP_TEXT_MAX];
static u32 g_evals;
static u32 g_peek_rejects;

/*
 * The same peek the achievements use, and for the same three reasons (see the
 * cheevo_peek comment in src/cheevos.c): it translates from RA's address space
 * to the PSP's, it goes through ra_mem_valid() because this runs in kernel mode,
 * and it counts rejections because a 0 meaning "unreadable" is indistinguishable
 * from a real 0.
 *
 * It is duplicated on purpose rather than exported from cheevos.c: it is twelve
 * lines, and the alternative was opening up a function in cheevos.h that grants
 * arbitrary read access to system memory so another module could use it. The
 * separate counter also says whether it is the script or the set reading
 * wrongly.
 */
static uint32_t rp_peek(uint32_t address, uint32_t num_bytes, void *ud)
{
	u32 value;

	(void)ud;

	if (num_bytes != 1 && num_bytes != 2 && num_bytes != 4) {
		g_peek_rejects++;
		return 0;
	}
	if (!ra_mem_read_value(ra_map_to_psp(address), (u8)num_bytes, &value)) {
		g_peek_rejects++;
		return 0;
	}
	return (uint32_t)value;
}

void ra_rp_init(void)
{
	g_script[0] = '\0';
	g_rp = 0;
	g_arena_used = 0;
	g_last[0] = '\0';
	g_evals = 0;
	g_peek_rejects = 0;
}

int ra_rp_active(void)
{
	return g_rp != 0;
}

unsigned int ra_rp_arena_used(void)
{
	return g_arena_used;
}

/* Reads the whole script. 0 if it could not, and the log says why. */
static int read_script(const char *path)
{
	SceUID fd;
	int n, total = 0;

	fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
	if (fd < 0) {
		/*
		 * Not existing is NORMAL: sets downloaded before this existed do not
		 * carry one, and a game may have no script at all. Said in one line and
		 * without alarm.
		 */
		ra_log_printf("[RA-PSP] rp: no %s (0x%08" RA_PRIX32 "). No rich "
			      "presence; achievements are unaffected\n", path, (u32)fd);
		return 0;
	}

	for (;;) {
		n = sceIoRead(fd, g_script + total,
			      (unsigned)(sizeof(g_script) - 1 - (unsigned)total));
		if (n <= 0)
			break;
		total += n;
		if (total >= (int)sizeof(g_script) - 1)
			break;
	}
	sceIoClose(fd);

	if (total <= 0) {
		ra_log_printf("[RA-PSP] rp: %s is empty\n", path);
		return 0;
	}
	if (total >= (int)sizeof(g_script) - 1) {
		/*
		 * It is NOT truncated and carried on with. Half a script parses without
		 * error and produces silently wrong text, which is worse than having no
		 * rich presence: nobody checks the log if something shows on screen.
		 */
		ra_log_printf("[RA-PSP] rp: %s does not fit in %u bytes. NOT truncated: "
			      "the whole thing is discarded, because half a script parses "
			      "without error and would say something false\n", path,
			      (unsigned)sizeof(g_script) - 1);
		g_script[0] = '\0';
		return 0;
	}
	g_script[total] = '\0';
	return total;
}

/*
 * Dumps line `n` of the script (1 = the first) and the two before it.
 *
 * It exists because `rc_richpresence_size` returned -11 on the console with a
 * script that parses fine on the host, and with only the error code there was no
 * way forward: -11 is RC_DUPLICATED_VALUE, i.e. two Lookup entries with the same
 * key, and the script has over four hundred. rcheevos keeps a count of lines
 * read, so it is asked for it and the real line is shown -- which is the fact
 * that turns "does not parse" into "this line".
 */
static void dump_line(int n)
{
	int line = 1, i = 0, start = 0;
	int from = n - 2 > 1 ? n - 2 : 1;

	if (n <= 0)
		return;

	for (;;) {
		if (g_script[i] == '\n' || g_script[i] == '\0') {
			if (line >= from && line <= n) {
				char buf[128];
				int k = 0, j;

				for (j = start; j < i && k < (int)sizeof(buf) - 1; j++)
					buf[k++] = g_script[j] == '\r' ? ' ' : g_script[j];
				buf[k] = '\0';
				ra_log_printf("[RA-PSP] rp:   line %d: %s\n", line, buf);
			}
			if (line >= n || g_script[i] == '\0')
				return;
			line++;
			start = i + 1;
		}
		if (g_script[i] == '\0')
			return;
		i++;
	}
}

int ra_rp_load_file(const char *path)
{
	unsigned mark_all, mark_pre, after_pre, buffer_top;
	int len, size, lines = 0;
	void *buf;

	g_rp = 0;
	g_arena_used = 0;

	len = read_script(path);
	if (len <= 0)
		return 0;

	mark_all = ra_rc_arena_mark();

	/*
	 * FIRST REWIND: around rc_richpresence_size().
	 *
	 * Safe BY CONSTRUCTION. The function returns an int32_t; something whose
	 * only output is a scalar cannot leave anything live behind. That is 38400
	 * measured bytes, a third of the total cost.
	 */
	mark_pre = ra_rc_arena_mark();
	/* The `_lines` variant rather than plain rc_richpresence_size(): it costs
	 * the same and returns WHERE it stopped, which is the difference between
	 * "does not parse" and "this line". */
	size = rc_richpresence_size_lines(g_script, &lines);
	after_pre = ra_rc_arena_mark();
	ra_rc_arena_rewind(mark_pre);

	if (size < 0) {
		ra_log_printf("[RA-PSP] rp: the script does not parse: error %d on line "
			      "%d (%d bytes read from %s)\n", size, lines, len, path);
		if (size == -11)
			ra_log_printf("[RA-PSP] rp: -11 is RC_DUPLICATED_VALUE: two Lookup "
				      "entries with the same key\n");
		dump_line(lines);
		ra_log_flush();
		return 0;
	}

	/*
	 * The guard: if it does not fit, there is no `m=` and that is that. It is
	 * the safety net for all of this -- the measurements say it fits with ~94 KB
	 * to spare, but they are from the host and with one script. An `if` turns a
	 * surprise into a missing feature rather than a console that powers off.
	 */
	if ((unsigned)size + ra_rc_arena_mark() > ra_rc_arena_size()) {
		ra_log_printf("[RA-PSP] rp: does not fit: %d bytes needed and %u "
			      "left. Carrying on without rich presence; achievements "
			      "are unaffected\n", size,
			      ra_rc_arena_size() - ra_rc_arena_mark());
		return 0;
	}

	buf = ra_rc_alloc((size_t)size);
	if (!buf) {
		ra_log_printf("[RA-PSP] rp: the arena refused %d bytes. No rich "
			      "presence\n", size);
		return 0;
	}
	buffer_top = ra_rc_arena_mark();   /* right past the buffer */

	g_rp = rc_parse_richpresence(buf, g_script, 0, 0);
	if (!g_rp) {
		ra_log_printf("[RA-PSP] rp: rc_parse_richpresence failed even though "
			      "the size came out fine. No rich presence\n");
		ra_rc_arena_rewind(mark_all);
		return 0;
	}

	/*
	 * SECOND REWIND: everything the parse asked for ABOVE the buffer.
	 *
	 * This one is NOT safe by construction, so it is not asserted: it is
	 * MEASURED. tests/churn_bench.c tags every block with who asked for it and
	 * counts the ones still live above the buffer at the end. It comes to 0
	 * bytes. That is another 59904 bytes, half the cost.
	 *
	 * If the rcheevos pin is ever changed, THIS is the line that has to be
	 * justified again:  make -C tests churn
	 */
	ra_rc_arena_rewind(buffer_top);

	g_arena_used = ra_rc_arena_mark() - mark_all;

	ra_log_printf("[RA-PSP] rp: %d-byte script parsed. Arena: %u used "
		      "(pre-parse %u recovered, parse churn recovered), "
		      "%u/%u overall\n",
		      len, g_arena_used, after_pre - mark_pre,
		      ra_rc_arena_used(), ra_rc_arena_size());
	return 1;
}

int ra_rp_eval(char *out, unsigned int out_size)
{
	char text[RA_RP_TEXT_MAX];
	int n;

	if (!g_rp || out_size == 0)
		return 0;

	text[0] = '\0';
	n = rc_evaluate_richpresence(g_rp, text, sizeof(text), rp_peek, 0, 0);
	g_evals++;

	if (n <= 0 || text[0] == '\0')
		return 0;

	/* Only if it CHANGED. The ping goes every 120 s and the text is almost
	 * always the same; sending the same thing through the mailbox would be a
	 * line per round and a banner if the Vita side ever decided to show it. */
	if (ra_strcmp(text, g_last) == 0)
		return 0;

	ra_strlcpy(g_last, text, sizeof(g_last));
	ra_strlcpy(out, text, out_size);
	return 1;
}
