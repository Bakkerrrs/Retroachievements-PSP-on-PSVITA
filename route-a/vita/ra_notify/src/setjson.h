/*
 * ra_psp - route-a/vita/ra_notify/src/setjson.h
 *
 * Turning the `r=patch` JSON into the definitions the plugin reads.
 *
 *
 * WHAT IT DOES, AND WHY IT IS NOT "find the key and be done"
 * ==========================================================
 * Of the JSON's 226 KB, three fields per achievement are needed -- `ID`,
 * `MemAddr` and `Title` -- adding up to 30458. The remaining 87% is
 * `Description`, `BadgeURL`, `Author`, `Rarity`... all discarded.
 *
 * Searching the file for `"Title":"` does NOT work, for a specific reason:
 * `Title` ALSO appears at PatchData level (the game's name) and inside every
 * Leaderboard. That is 387 occurrences in the Mega Man set and only 144 belong
 * to achievements. You have to know which object you are in, i.e. count braces;
 * and counting braces requires knowing when you are inside a string, because the
 * definitions and titles contain braces and brackets.
 *
 * So this is a small but real JSON scanner: it follows the nesting, respects
 * strings and their escapes, and only looks at keys at the level it cares about.
 *
 *
 * WHAT IT FILTERS, AND WHY
 * ========================
 * The same rules as tools/ra_fetch.py, which is the format's de facto
 * specification, so that a set downloaded on the console and one downloaded on a
 * PC come out IDENTICAL. That is what makes the parser checkable: the test
 * compares its output against the script's over the same JSON.
 *
 *   - `Flags == 3` only (official). `5` is unofficial and RA does not count it.
 *   - `MemAddr` empty or longer than RA_SJ_MEMADDR_MAX-1: skipped. The plugin
 *     would reject them anyway, and skipping here leaves the reason in the log.
 *   - `MemAddr` containing a tab or a newline: skipped. The tab is the format's
 *     separator; a definition with one inside would break the file. None has
 *     been seen, and that is exactly why we want to know if one appears.
 *   - The title is trimmed to RA_SJ_TITLE_MAX-1 and its whitespace collapsed --
 *     TABS INCLUDED, for the same reason.
 *   - A cap of RA_SJ_CHEEVO_MAX achievements, which is the plugin's.
 *
 *
 * WHAT IT DOES NOT DO
 * ===================
 * It does not validate the JSON. If the file is cut short or is not what is
 * expected, it says so (`malformed`, or `emitted == 0`) but does not explain
 * where. A full validator would be more code than all of this and would buy
 * nothing: the file was just written by httpbody.c, which already rejects
 * anything that arrives half-done.
 *
 * It DOES decode the ordinary JSON escapes -- `\"`, `\\`, `\/`, `\n`, `\t`... --
 * because Python's json.loads() does too, and otherwise a title with a `\"` in
 * it would come out different on the console and on a PC. The test compares
 * against the script's output, so "nearly identical" is not good enough.
 *
 * It does NOT decode `\uXXXX`: it writes a '?' and carries on. Doing it properly
 * would mean UTF-16 to UTF-8 with surrogate pairs, and the destination is a
 * 39-character banner that already truncates. In the two measured sets there is
 * not a single non-ASCII title; if one ever appears, `titles_escaped` says so.
 * (The rich presence path DOES decode them properly -- see ra_api.c -- because
 * that text is published on the profile.)
 *
 * Like httpbody.c, it includes NO VitaSDK header: it is tested on the host
 * against the real 226 KB JSON.
 */
#ifndef RA_SETJSON_H
#define RA_SETJSON_H

/* The plugin's caps, from src/cheevos.h. If they change there, change them
 * here. */
#define RA_SJ_TITLE_MAX     40    /* RA_CHEEVO_TITLE_SIZE */
#define RA_SJ_MEMADDR_MAX   8192  /* RA_CHEEVO_MEMADDR_MAX */
#define RA_SJ_CHEEVO_MAX    256   /* RA_CHEEVO_MAX */

/* RetroAchievements flags. 3 = official, 5 = unofficial. */
#define RA_SJ_FLAG_CORE     3

/* The longest key of interest is "Achievements" (12). 24 is plenty. */
#define RA_SJ_KEY_MAX       24

struct ra_setjson {
	/* --- result --- */
	unsigned game_id;
	char     game_title[RA_SJ_TITLE_MAX];
	int      emitted;            /* achievements delivered */
	int      skipped_unofficial; /* Flags != 3 */
	int      skipped_nomem;      /* no MemAddr */
	int      skipped_long;       /* MemAddr too long */
	int      skipped_tab;        /* MemAddr with a tab or newline in it */
	int      skipped_cap;        /* past the achievement cap */
	int      titles_truncated;
	int      titles_escaped;     /* titles with a \ in them: not interpreted */
	int      malformed;

	/* --- scanner state --- */
	int  depth;
	int  in_str, esc;
	int  after_str;      /* a string just closed: is it a key or a value? */

	char key[RA_SJ_KEY_MAX];   /* the current level's key */
	int  key_len;

	/*
	 * The string being read, in case it turns out to be a key.
	 *
	 * Whether a string is a key or a value is not known until you see what comes
	 * AFTER it closes: a ':' makes it a key. So it is accumulated here while
	 * being read, and discarded if it was not a key. Only RA_SJ_KEY_MAX bytes
	 * are needed, because a string longer than that is none of the keys of
	 * interest -- `pend_over` disqualifies it without spending memory.
	 */
	char pend[RA_SJ_KEY_MAX];
	int  pend_len;
	int  pend_over;

	int  uskip;        /* characters of a \uXXXX still to be discarded */
	int  saw_escape;   /* a backslash was seen in the string in progress */

	int  gt_len;         /* how much has been written into game_title */

	/* Where we are: depths recorded on entry. -1 = we are not in it. */
	int  d_patch;
	int  d_array;
	int  d_obj;

	/* The achievement being assembled. */
	unsigned cur_id;
	int      cur_flags;
	int      cur_has_id, cur_has_mem, cur_has_flags;
	char     cur_title[RA_SJ_TITLE_MAX];
	int      cur_title_len, cur_title_over, cur_title_esc, cur_title_ws;
	char     cur_mem[RA_SJ_MEMADDR_MAX];
	int      cur_mem_len, cur_mem_over, cur_mem_bad;

	/* Buffer for the value being read when it is neither title nor memaddr. */
	unsigned num;
	int      num_digits;
};

/* Called once per accepted achievement, in file order. */
typedef void (*ra_sj_sink)(void *user, unsigned id, const char *title,
			   const char *memaddr);

void ra_setjson_init(struct ra_setjson *s);

/*
 * Feeds `len` bytes of the JSON. It can be called with any chunking, byte by
 * byte included. Returns 0 if something goes wrong (and `malformed` is left at
 * 1), 1 otherwise.
 */
int ra_setjson_feed(struct ra_setjson *s, const char *data, int len,
		    ra_sj_sink sink, void *user);

#endif /* RA_SETJSON_H */
