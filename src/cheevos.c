/*
 * ra_psp - cheevos.c
 *
 * See cheevos.h for the why. This is the glue between rcheevos and the rest of
 * the plugin.
 */

#include <pspiofilemgr.h>

#include "cheevos.h"
#include "config.h"   /* RA_CONFIG_PATH_SIZE */
#include "rc_shim.h"
#include "memory.h"
#include "ra_map.h"
#include "logger.h"
#include "util.h"

#include "rc_runtime_types.h"
#include "rc_error.h"
/*
 * rc_internal.h is rcheevos' INTERNAL API, not its public one.
 *
 * It is used for one specific, measured thing: parsing every trigger against a
 * single shared rc_memrefs_t, instead of each one allocating its own. With the
 * real Mega Man set that drops consumption from 394 KB to 235 KB -- 40% -- and
 * without it the whole set does not fit in the kernel partition by any
 * reasonable means (docs/devlog/10-real-definitions.md).
 *
 * It is exactly what rc_runtime_activate_achievement() does internally
 * (runtime.c:172-189); we are not inventing a use, we are replicating theirs
 * without dragging in md5, pthread and gmtime.
 *
 * The price: if rcheevos changes these functions, this stops compiling. It is a
 * conscious tie, and it is affordable because we vendor the sources and control
 * the version -- we would see it when updating, on a PC, not on the console.
 */
#include "rc_internal.h"

typedef struct {
	u32  id;
	char title[RA_CHEEVO_TITLE_SIZE];
	/* Points into the shared pool, not an array of its own. See cheevos.h. */
	const char *memaddr;
	rc_trigger_t *trigger;
	u8   parsed;
	u8   unlocked;
} ra_cheevo;

static ra_cheevo g_cheevo[RA_CHEEVO_MAX];
static int       g_count;
static int       g_active;
static int       g_unlocked;
static ra_cheevo_unlock_fn g_sink;

static char     g_pool[RA_CHEEVO_POOL_SIZE];
static unsigned g_pool_used;

/*
 * The game's identity, both halves of it, from the set's `game` line.
 *
 * The ID is RetroAchievements' number (0 = the set carried none). The Vita side
 * consumes it for startsession and ping, which identify a game by that number
 * and not by the disc ID.
 *
 * The TITLE ("Mega Man: Powered Up") is what the Vita side puts on screen. It
 * has to travel because that side cannot work it out: the module name the
 * loader reports is "RockmanRockman", which is what the executable is called,
 * not what anybody calls the game.
 *
 * Here they are only read and passed along, in the HELLO.
 */
static u32  g_game_id;
static char g_game_title[RA_CHEEVO_TITLE_SIZE];

/* The rc_memrefs_t every trigger shares. It lives in the arena. */
static rc_memrefs_t *g_memrefs;

/*
 * The peek rcheevos calls to read memory.
 *
 * Three things happen here, and all three matter:
 *
 *  1. The address arrives in RA's space and is translated by ra_map_to_psp().
 *     That mapping is verified on hardware; keeping it here is what lets us
 *     leave rcheevos untouched.
 *
 *  2. The read goes through ra_mem_read_value(), i.e. through ra_mem_valid().
 *     This runs in kernel mode: a bad address does not give a strange value, it
 *     powers the console off. An achievement definition is input data -- from a
 *     file downloaded off the internet -- and input data does not get to choose
 *     what memory the kernel touches.
 *
 *  3. A failed read returns 0. That is what rcheevos expects (its signature has
 *     no way to say "could not"), but it is worth keeping in mind: a 0 meaning
 *     "unreadable" is indistinguishable from a real 0. Hence rejected reads are
 *     counted and reported in the log.
 */
static u32 g_peek_rejects;
static int g_skipped_no_room;

static uint32_t cheevo_peek(uint32_t address, uint32_t num_bytes, void *ud)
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

void ra_cheevos_init(void)
{
	memset(g_cheevo, 0, sizeof(g_cheevo));
	g_count = 0;
	g_active = 0;
	g_unlocked = 0;
	g_peek_rejects = 0;
	g_skipped_no_room = 0;
	g_pool_used = 0;
	g_memrefs = 0;
	/*
	 * The game's identity, both halves. g_game_id was NOT being cleared here --
	 * init reset everything else and left it, so a second load_file over a set
	 * with no `game` line would keep the previous game's number and the HELLO
	 * would name the wrong game to the server. It never bit because there is one
	 * game per session, but "init resets the module" has to be true or it is not
	 * worth calling.
	 */
	g_game_id = 0;
	g_game_title[0] = '\0';
}

void ra_cheevos_set_unlock_sink(ra_cheevo_unlock_fn fn)
{
	g_sink = fn;
}

int ra_cheevos_add(u32 id, const char *title, const char *memaddr)
{
	ra_cheevo *c;
	unsigned len;

	if (g_count >= RA_CHEEVO_MAX)
		return 0;
	if (memaddr == 0 || memaddr[0] == '\0')
		return 0;

	len = ra_strlen(memaddr);
	if (len >= RA_CHEEVO_MEMADDR_MAX)
		return 0;
	if (g_pool_used + len + 1 > sizeof(g_pool))
		return 0;

	c = &g_cheevo[g_count];
	memset(c, 0, sizeof(*c));
	c->id = id;
	ra_strlcpy(c->title, (title && title[0]) ? title : "achievement",
		   sizeof(c->title));

	c->memaddr = g_pool + g_pool_used;
	memcpy(g_pool + g_pool_used, memaddr, len + 1);
	g_pool_used += len + 1;

	g_count++;
	return 1;
}

/* ------------------------------------------------------------ file loading */

/*
 * Format: TAB-separated fields, one per line.
 *
 *     cheevo <TAB> id <TAB> title <TAB> definition
 *
 * WHY TAB AND NOT SPACE
 * ---------------------
 * Because RetroAchievements definitions CONTAIN SPACES. The 16-bit read prefix
 * serialises as "0x " with a space in it:
 *
 *     N:0x af680a=17036_N:0x af680e=16800_...
 *
 * The first version of this split on spaces and cut those definitions in half.
 * In the Mega Man set that is 8 of 144, 6%. It was noticed because the parse
 * said "136 active of 144" -- and that was luck: the cut always falls right
 * after a dangling "0x", which is not valid syntax, so all eight were rejected
 * noisily. A cut elsewhere would have produced a valid BUT DIFFERENT definition,
 * i.e. an achievement that fires when it should not.
 *
 * The tab is safe: checked over the whole set, no definition and no title
 * contains one.
 *
 * A line without the three tabs is REJECTED with a warning. No attempt is made
 * to guess using spaces: guessing is exactly what produced the bug.
 */
/*
 * When the file does not open, say WHAT IS in its folder.
 *
 * This is not decoration. Three separate hardware runs have already been lost to
 * "the file was not where the code was looking" -- game.txt first, then the
 * mailbox, now the definitions. And all three times the log said "could not open
 * X", which is true and useless: it does not distinguish "you did not copy it"
 * from "it is named differently" from "it is in another folder".
 *
 * Listing the directory answers all three at once, costs twenty lines, and only
 * runs on the failure path.
 */
static void log_dir_contents(const char *path)
{
	char dir[RA_CONFIG_PATH_SIZE];
	SceIoDirent ent;
	SceUID d;
	int i, cut = -1, shown = 0;

	/* Keep the folder: everything up to the last slash. */
	for (i = 0; path[i] && i < (int)sizeof(dir) - 1; i++) {
		dir[i] = path[i];
		if (path[i] == '/')
			cut = i;
	}
	if (cut <= 0) {
		ra_log_write("[RA-PSP] cheevos: the path has no folder to list\n");
		return;
	}
	dir[cut] = '\0';   /* "ms0:/RA/CHEEVOS.TXT" -> "ms0:/RA" */

	d = sceIoDopen(dir);
	if (d < 0) {
		ra_log_printf("[RA-PSP] cheevos: the folder %s does not exist either "
			      "(sceIoDopen = 0x%08" RA_PRIX32 ")\n", dir, (u32)d);
		return;
	}

	ra_log_printf("[RA-PSP] cheevos: here is what IS in %s:\n", dir);
	memset(&ent, 0, sizeof(ent));
	while (sceIoDread(d, &ent) > 0) {
		if (ent.d_name[0] != '.') {
			ra_log_printf("[RA-PSP]   %s\n", ent.d_name);
			shown++;
		}
		memset(&ent, 0, sizeof(ent));
	}
	sceIoDclose(d);

	if (shown == 0)
		ra_log_write("[RA-PSP]   (empty)\n");
	ra_log_write("[RA-PSP] cheevos: if a name above looks like the one you "
		     "wanted, it is a naming problem; if nothing looks close, the "
		     "file was never copied\n");
}

u32 ra_cheevos_game_id(void)
{
	return g_game_id;
}

const char *ra_cheevos_game_title(void)
{
	return g_game_title;
}

int ra_cheevos_path_for_game(char *out, unsigned int out_size,
			     const char *dir, const char *disc_id)
{
	unsigned int n;

	if (!out || out_size == 0)
		return 0;
	out[0] = '\0';
	if (!dir || !dir[0] || !disc_id || !disc_id[0])
		return 0;

	ra_append_str(out, out_size, dir);
	n = 0;
	while (out[n])
		n++;
	if (n > 0 && out[n - 1] != '/' && out[n - 1] != ':')
		ra_append_str(out, out_size, "/");
	ra_append_str(out, out_size, disc_id);
	ra_append_str(out, out_size, ".TXT");

	/*
	 * ra_append_str truncates at the cap and says nothing, so the check is to
	 * look at whether what came out ENDS as it should. If not, the path is cut
	 * short, and returning nothing is better than returning something that will
	 * open the wrong file or none at all.
	 */
	n = 0;
	while (out[n])
		n++;
	if (n < 4 || out[n - 4] != '.' || out[n - 3] != 'T' ||
	    out[n - 2] != 'X' || out[n - 1] != 'T') {
		out[0] = '\0';
		return 0;
	}
	return 1;
}

int ra_cheevos_load_file(const char *path)
{
	/* Static buffers: a line can be 5 KB and the monitor thread has a 16 KB
	 * stack. The function is called once, so there is no reentrancy. */
	static char line[RA_CHEEVO_MEMADDR_MAX + 128];
	static char chunk[512];

	SceUID fd;
	int n, i, len = 0, added = 0, rejected = 0, overlong = 0, warnings = 0;

	fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
	if (fd < 0) {
		ra_log_printf("[RA-PSP] cheevos: could not open %s "
			      "(sceIoOpen = 0x%08" RA_PRIX32 ")\n", path, (u32)fd);
		log_dir_contents(path);
		return -1;
	}

	/* Read in chunks and assemble lines, the same as config.c: reading the whole
	 * file at once would need a buffer the size of the set. */
	for (;;) {
		n = sceIoRead(fd, chunk, sizeof(chunk));
		if (n <= 0)
			break;
		for (i = 0; i < n; i++) {
			char ch = chunk[i];

			if (ch != '\n' && ch != '\r') {
				if (len < (int)sizeof(line) - 1)
					line[len++] = ch;
				else
					len = (int)sizeof(line); /* overflow marker */
				continue;
			}

			if (len >= (int)sizeof(line)) {
				/* Rejected, not truncated: a cut definition would be an
				 * achievement silently different from the one you asked
				 * for. */
				overlong++;
				len = 0;
				continue;
			}
			line[len] = '\0';

			if (len > 0 && line[0] != '#' && line[0] != ';') {
				char *t1 = 0, *t2 = 0, *t3 = 0;
				int k;

				for (k = 0; k < len; k++) {
					if (line[k] != '\t')
						continue;
					if (!t1)      t1 = line + k;
					else if (!t2) t2 = line + k;
					else if (!t3) t3 = line + k;
				}

				/*
				 * `game <TAB> id <TAB> title`: RetroAchievements' NUMERIC
				 * id, which is not the disc ID.
				 *
				 * It is needed because startsession and ping identify the
				 * game by that number (rc_api_user.c:120,
				 * rc_api_runtime.c:567), and the Vita side -- the one that
				 * talks to the server -- has no other source: all it gets
				 * through the mailbox is what this side sends it.
				 *
				 * It carries TWO tabs and the achievement lines carry three,
				 * so it goes before the t3 check; otherwise it would fall
				 * into "rejected" and the id would be lost unnoticed.
				 */
				if (t1 && t2 && !t3) {
					u32 gid;

					*t1 = *t2 = '\0';
					if (ra_strcmp(line, "game") == 0 &&
					    ra_parse_u32(t1 + 1, &gid) && gid > 0) {
						g_game_id = gid;
						ra_strlcpy(g_game_title, t2 + 1,
							   sizeof(g_game_title));
						ra_log_printf("[RA-PSP] cheevos: game %" RA_PRIu32
							      " on RetroAchievements ('%s')\n",
							      gid, t2 + 1);
					} else {
						rejected++;
					}
				} else if (t1 && t2 && t3) {
					u32 id;

					*t1 = *t2 = *t3 = '\0';
					if (ra_strcmp(line, "cheevo") == 0 &&
					    ra_parse_u32(t1 + 1, &id)) {
						/* t2+1 = title, t3+1 = definition to end of
						 * line, spaces included. */
						if (id >= RA_CHEEVO_WARNING_ID) {
							/* A server warning, not a game achievement. */
							ra_log_printf("[RA-PSP] cheevos: SERVER WARNING "
								      "%" RA_PRIu32 " '%s' -- not loaded\n",
								      id, t2 + 1);
							warnings++;
						} else if (ra_cheevos_add(id, t2 + 1, t3 + 1)) {
							added++;
						} else {
							rejected++;
						}
					} else {
						rejected++;
					}
				} else {
					rejected++;
				}
			}
			len = 0;
		}
	}
	sceIoClose(fd);

	ra_log_printf("[RA-PSP] cheevos: %s -> %d registered, %d rejected, "
		      "%d server warnings, %d over-long lines, "
		      "pool %u/%u bytes\n",
		      path, added, rejected, warnings, overlong, g_pool_used,
		      (unsigned)sizeof(g_pool));
	if (warnings != 0)
		ra_log_write("[RA-PSP] cheevos: RetroAchievements does not recognise "
			     "this client (we identify ourselves by User-Agent). It does "
			     "not affect local evaluation, but it does affect hardcore "
			     "unlocks -- see docs/devlog/14-client-recognition.md\n");
	if (rejected != 0)
		ra_log_write("[RA-PSP] cheevos: the rejected lines do not carry the "
			     "format's three tabs, or their id is not a number\n");
	return added;
}

/* ------------------------------------------------------------------ parsing */

int ra_cheevos_parse_all(void)
{
	int i;

	g_active = 0;

	if (g_count == 0)
		return 0;

	/*
	 * A single rc_memrefs_t for every trigger. Without this each trigger
	 * allocates its own and the 144-achievement set goes from 235 KB to 394 KB
	 * (docs/devlog/10-real-definitions.md).
	 */
	g_memrefs = (rc_memrefs_t *)ra_rc_alloc(sizeof(*g_memrefs));
	if (g_memrefs == 0) {
		ra_log_write("[RA-PSP] cheevos: not even enough arena for the memrefs; "
			     "nothing is parsed\n");
		return 0;
	}
	rc_memrefs_init(g_memrefs);

	for (i = 0; i < g_count; i++) {
		ra_cheevo *c = &g_cheevo[i];
		rc_preparse_state_t pre;   /* 648 bytes; the thread stack is 16 KB */
		rc_trigger_t *t;
		const char *m;
		int size;
		void *buf;

		/* Step 1: pre-parse to learn how much it takes, writing nothing. */
		rc_init_preparse_state(&pre);
		pre.parse.existing_memrefs = g_memrefs;
		t = RC_ALLOC(rc_trigger_t, &pre.parse);
		m = c->memaddr;
		rc_parse_trigger_internal(t, &m, &pre.parse);
		size = pre.parse.offset;

		if (size < 0) {
			/* An achievement failing to parse has to be visible: if it
			 * vanished silently, "it did not fire" would be
			 * indistinguishable from "it never existed". */
			ra_log_printf("[RA-PSP] cheevo %" RA_PRIu32 " '%s': the definition "
				      "does NOT parse (rc error %d)\n", c->id, c->title,
				      size);
			rc_destroy_preparse_state(&pre);
			continue;
		}

		/*
		 * Do NOT parse without headroom. This is not decorative caution:
		 * MEASURED, rcheevos does not check the return of its own mallocs. If
		 * the arena runs out MID-parse, it dereferences NULL. On the host that
		 * is a segfault; here we run in kernel mode, and there is no segfault
		 * there: the console powers off.
		 *
		 * Reproduced twice: with synthetic definitions and then with the real
		 * 144-achievement set against the 192 KB arena.
		 */
		{
			unsigned need = (unsigned)size * RA_CHEEVO_ARENA_FACTOR;
			unsigned free_now = ra_rc_arena_size() - ra_rc_arena_used();

			if (need < RA_CHEEVO_ARENA_FLOOR)
				need = RA_CHEEVO_ARENA_FLOOR;
			if (free_now < need) {
				ra_log_printf("[RA-PSP] cheevo %" RA_PRIu32 " '%s': not parsed, "
					      "the arena has no headroom (%u free, %u needed "
					      "for %d bytes)\n",
					      c->id, c->title, free_now, need, size);
				g_skipped_no_room++;
				rc_destroy_preparse_state(&pre);
				continue;
			}
		}

		buf = ra_rc_alloc((size_t)size);
		if (buf == 0) {
			/* Unreachable if the check above is right. It stays as a second
			 * line of defence: the cost of being wrong is not an ugly log. */
			ra_log_printf("[RA-PSP] cheevo %" RA_PRIu32 " '%s': the arena refused "
				      "%d bytes despite the headroom\n", c->id, c->title,
				      size);
			g_skipped_no_room++;
			rc_destroy_preparse_state(&pre);
			continue;
		}

		/* Step 2: parse for real into the buffer, allocating any missing
		 * memrefs in the shared pool. */
		rc_reset_parse_state(&pre.parse, buf);
		rc_preparse_reserve_memrefs(&pre, g_memrefs);
		t = RC_ALLOC(rc_trigger_t, &pre.parse);
		m = c->memaddr;
		rc_parse_trigger_internal(t, &m, &pre.parse);
		rc_destroy_preparse_state(&pre);

		if (pre.parse.offset < 0) {
			ra_log_printf("[RA-PSP] cheevo %" RA_PRIu32 " '%s': the second parse "
				      "failed (rc error %d)\n", c->id, c->title,
				      (int)pre.parse.offset);
			continue;
		}

		c->trigger = t;
		c->parsed = 1;
		g_active++;
	}

	ra_log_printf("[RA-PSP] cheevos: %d active of %d, arena %u/%u bytes, "
		      "pool %u/%u\n",
		      g_active, g_count, ra_rc_arena_used(), ra_rc_arena_size(),
		      g_pool_used, (unsigned)sizeof(g_pool));
	if (g_skipped_no_room != 0)
		ra_log_printf("[RA-PSP] cheevos: %d unparsed for lack of arena; raise "
			      "RA_RC_ARENA_SIZE\n", g_skipped_no_room);
	if (ra_rc_arena_failed() != 0)
		ra_log_printf("[RA-PSP] cheevos: %u allocations refused\n",
			      ra_rc_arena_failed());
	return g_active;
}

void ra_cheevos_poll(void)
{
	int i;

	if (g_memrefs == 0)
		return;

	/*
	 * THIS CALL IS MANDATORY AND ITS ABSENCE IS INVISIBLE.
	 *
	 * rc_evaluate_trigger only refreshes the memrefs if the trigger OWNS them
	 * (trigger.c:137, `if (self->has_memrefs)`). Since they are shared,
	 * has_memrefs is 0 and nobody updates them: without this line every operand
	 * would read 0 forever and no achievement would ever fire -- without a
	 * single error in the log.
	 *
	 * It is the same thing rc_runtime_do_frame() does (runtime.c:517), and it
	 * goes ONCE per poll, before evaluating. Once, not once per trigger: `delta`
	 * operands compare against the previous poll's value, so refreshing twice in
	 * the same round would make delta always equal the current value and
	 * conditions of the form "health went down" would never fire.
	 */
	rc_update_memref_values(g_memrefs, cheevo_peek, 0);

	for (i = 0; i < g_count; i++) {
		ra_cheevo *c = &g_cheevo[i];
		int state;

		/* The `unlocked` flag is deliberate redundancy, and should not be read
		 * as anything else: MEASURED, rc_evaluate_trigger returns TRIGGERED (5)
		 * once and INACTIVE (0) forever after, i.e. rcheevos already prevents
		 * re-firing. The flag exists so we do not depend on an internal detail
		 * of theirs for something the player would notice immediately -- a
		 * banner every 250 ms -- and to stop evaluating what is already done. A
		 * mutation test does not kill it, and that is correct: it is not what
		 * holds the property up. */
		if (!c->parsed || c->unlocked)
			continue;

		/* rc_evaluate_trigger carries the state machine internally, the WAITING
		 * state included: an achievement has to be FALSE for at least one poll
		 * before it can fire. That keeps it from unlocking by itself at startup
		 * if the condition already held, and it is the reason for using this
		 * function and not rc_test_trigger, which only says whether it is true
		 * right now. */
		state = rc_evaluate_trigger(c->trigger, cheevo_peek, 0, 0);
		if (state != RC_TRIGGER_STATE_TRIGGERED)
			continue;

		c->unlocked = 1;
		g_unlocked++;
		g_active--;
		ra_log_printf("[RA-PSP] ACHIEVEMENT %" RA_PRIu32 " unlocked: %s\n",
			      c->id, c->title);
		if (g_sink != 0)
			g_sink(c->id, c->title);
	}
}

int ra_cheevos_count(void)    { return g_count; }
int ra_cheevos_active(void)   { return g_active; }
int ra_cheevos_unlocked(void) { return g_unlocked; }
unsigned ra_cheevos_pool_used(void) { return g_pool_used; }
