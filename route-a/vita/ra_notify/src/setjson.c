/*
 * ra_psp - route-a/vita/ra_notify/src/setjson.c
 *
 * See setjson.h for what it filters and why a real scanner is needed instead of
 * searching the file for keys.
 *
 * No libc: the module links with -nostdlib.
 */

#include "setjson.h"

static int key_is(const struct ra_setjson *s, const char *name)
{
	int i;

	for (i = 0; i < s->key_len; i++) {
		if (name[i] == '\0' || s->key[i] != name[i])
			return 0;
	}
	return name[s->key_len] == '\0';
}

static void begin_cheevo(struct ra_setjson *s)
{
	s->cur_id = 0;
	s->cur_flags = 0;
	s->cur_has_id = 0;
	s->cur_has_mem = 0;
	s->cur_has_flags = 0;
	s->cur_title[0] = '\0';
	s->cur_title_len = 0;
	s->cur_title_over = 0;
	s->cur_title_esc = 0;
	s->cur_title_ws = 0;
	s->cur_mem[0] = '\0';
	s->cur_mem_len = 0;
	s->cur_mem_over = 0;
	s->cur_mem_bad = 0;
}

void ra_setjson_init(struct ra_setjson *s)
{
	int i;

	s->game_id = 0;
	for (i = 0; i < RA_SJ_TITLE_MAX; i++)
		s->game_title[i] = '\0';
	s->emitted = 0;
	s->skipped_unofficial = 0;
	s->skipped_nomem = 0;
	s->skipped_long = 0;
	s->skipped_tab = 0;
	s->skipped_cap = 0;
	s->titles_truncated = 0;
	s->titles_escaped = 0;
	s->malformed = 0;

	s->depth = 0;
	s->in_str = 0;
	s->esc = 0;
	s->after_str = 0;
	s->key_len = 0;
	s->key[0] = '\0';
	s->pend_len = 0;
	s->pend_over = 0;
	s->uskip = 0;
	s->saw_escape = 0;
	s->gt_len = 0;
	s->d_patch = -1;
	s->d_array = -1;
	s->d_obj = -1;
	s->num = 0;
	s->num_digits = 0;
	begin_cheevo(s);
}

/* 1 if we are inside an achievement object, at its key level. */
static int in_cheevo(const struct ra_setjson *s)
{
	return s->d_obj >= 0 && s->depth == s->d_obj;
}

static int in_patch(const struct ra_setjson *s)
{
	return s->d_patch >= 0 && s->depth == s->d_patch;
}

/*
 * One character inside a string. It goes to whichever destination the key says.
 *
 * The title is trimmed and its whitespace collapsed, TABS INCLUDED, exactly as
 * escape_title() in tools/ra_fetch.py does: the tab is the output format's
 * separator, so one inside a title would split the line into extra fields.
 */
static void string_char(struct ra_setjson *s, char c)
{
	if (in_cheevo(s)) {
		if (key_is(s, "MemAddr")) {
			if (c == '\t' || c == '\n' || c == '\r') {
				s->cur_mem_bad = 1;
				return;
			}
			if (s->cur_mem_len < RA_SJ_MEMADDR_MAX - 1)
				s->cur_mem[s->cur_mem_len++] = c;
			else
				s->cur_mem_over = 1;
			s->cur_mem[s->cur_mem_len] = '\0';
			s->cur_has_mem = 1;
			return;
		}
		if (key_is(s, "Title")) {
			/* Note that this title carried escapes, even if they decoded
			 * correctly: if they show up, it is worth knowing. */
			if (s->saw_escape)
				s->cur_title_esc = 1;
			/*
			 * Exactly escape_title()'s " ".join(s.split()): one space between
			 * runs, none at the start and NONE AT THE END.
			 *
			 * The last part forces us not to write the space when it is seen,
			 * but to note it as pending and write it only if something follows.
			 * Writing it on sight would leave a trailing space, and then the
			 * output would not be identical to the script's -- which is the
			 * test's oracle, so "nearly identical" is not good enough.
			 */
			if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
				if (s->cur_title_len > 0)
					s->cur_title_ws = 1;
				return;
			}
			if (s->cur_title_ws) {
				s->cur_title_ws = 0;
				if (s->cur_title_len < RA_SJ_TITLE_MAX - 1)
					s->cur_title[s->cur_title_len++] = ' ';
				else
					s->cur_title_over = 1;
			}
			if (s->cur_title_len < RA_SJ_TITLE_MAX - 1)
				s->cur_title[s->cur_title_len++] = c;
			else
				s->cur_title_over = 1;
			s->cur_title[s->cur_title_len] = '\0';
			return;
		}
		return;
	}

	if (in_patch(s) && key_is(s, "Title")) {
		/* Its own counter: the achievement's is no use here, and using it would
		 * mix the game's name with an achievement's title. */
		if (s->gt_len < RA_SJ_TITLE_MAX - 1) {
			s->game_title[s->gt_len++] = c;
			s->game_title[s->gt_len] = '\0';
		}
	}
}

/* The string in progress, in case it turns out to be a key when it closes. */
static void pend_push(struct ra_setjson *s, char c)
{
	if (s->pend_len < RA_SJ_KEY_MAX - 1)
		s->pend[s->pend_len++] = c;
	else
		s->pend_over = 1;   /* longer than any key of interest */
}

/* An achievement object closes: apply the filters and deliver it, or count it. */
static void end_cheevo(struct ra_setjson *s, ra_sj_sink sink, void *user)
{
	/*
	 * The order of the checks is not incidental: it is counted by the FIRST
	 * reason, so the log's counters add up instead of overlapping.
	 */
	if (!s->cur_has_id) {
		s->malformed = 1;
		return;
	}
	if (!s->cur_has_flags || s->cur_flags != RA_SJ_FLAG_CORE) {
		s->skipped_unofficial++;
		return;
	}
	if (!s->cur_has_mem || s->cur_mem_len == 0) {
		s->skipped_nomem++;
		return;
	}
	if (s->cur_mem_bad) {
		s->skipped_tab++;
		return;
	}
	if (s->cur_mem_over) {
		s->skipped_long++;
		return;
	}
	if (s->emitted >= RA_SJ_CHEEVO_MAX) {
		s->skipped_cap++;
		return;
	}
	if (s->cur_title_over)
		s->titles_truncated++;
	if (s->cur_title_esc)
		s->titles_escaped++;

	s->emitted++;
	sink(user, s->cur_id, s->cur_title, s->cur_mem);
}

int ra_setjson_feed(struct ra_setjson *s, const char *data, int len,
		    ra_sj_sink sink, void *user)
{
	int i;

	if (s->malformed)
		return 0;

	for (i = 0; i < len; i++) {
		char c = data[i];

		/* --- inside a string: nothing is structure, everything is content --- */
		if (s->in_str) {
			/*
			 * `\uXXXX`: the code is discarded and a '?' written.
			 *
			 * Decoding it properly would mean UTF-16 to UTF-8 with surrogate
			 * pairs, and the destination is a 39-character banner that already
			 * truncates. A '?' says "there was something here we could not
			 * render", which is more honest than spitting out `u00e9` as if it
			 * were text. (The rich presence path DOES decode them properly, and
			 * for a reason: that text is published on the profile.)
			 *
			 * In the two measured sets there is not one non-ASCII title, so this
			 * has never been seen to happen; the `titles_escaped` counter would
			 * say so.
			 */
			if (s->uskip > 0) {
				s->uskip--;
				continue;
			}
			if (s->esc) {
				s->esc = 0;
				/*
				 * The escapes ARE DECODED, and that is not decoration: Python's
				 * json.loads() decodes them, so passing them through as-is would
				 * make a title with a `\"` come out different on the console and
				 * on a PC. The test compares against the script's output, and
				 * "nearly the same" is not good enough.
				 */
				switch (c) {
				case 'n': case 't': case 'r': case 'b': case 'f':
					c = ' ';   /* whitespace: the title does the collapsing */
					break;
				case 'u':
					s->uskip = 4;
					c = '?';
					break;
				default:
					break;     /* `"` `\` `/` and any other: as-is */
				}
				string_char(s, c);
				pend_push(s, c);
				continue;
			}
			if (c == '\\') {
				/* The backslash is a marker, not content: it does not enter
				 * the text. */
				s->esc = 1;
				s->saw_escape = 1;
				continue;
			}
			if (c == '"') {
				s->in_str = 0;
				s->after_str = 1;
				continue;
			}
			string_char(s, c);
			pend_push(s, c);
			continue;
		}

		/*
		 * ANY non-digit character closes the number in progress, and it has to do
		 * so HERE and not inside a branch.
		 *
		 * It used to be in the `default` branch, meaning that commas and -- above
		 * all -- the ':' consumed by key detection never got to reset it. With
		 * that, `"Points":5,"Flags":3` read Flags = 53, and all 144 achievements
		 * of the real set were discarded as "unofficial". The tests said so
		 * before the console did.
		 */
		if (!(c >= '0' && c <= '9'))
			s->num_digits = 0;

		/*
		 * What follows a closed string decides whether it was a key, and that has
		 * to be resolved BEFORE checking whether this character opens another
		 * string: otherwise `after_str` would hang around in `["a","b"]` and the
		 * next string would inherit the previous one's decision.
		 */
		if (s->after_str) {
			if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
				continue;
			s->after_str = 0;
			if (c == ':') {
				/* It was a key: it becomes this level's key. */
				int k;

				s->key_len = s->pend_over ? 0 : s->pend_len;
				for (k = 0; k < s->key_len; k++)
					s->key[k] = s->pend[k];
				s->key[s->key_len] = '\0';
				continue;
			}
			/* It was a value, and its key has been used: forget it, so the
			 * next string at this level does not inherit the old key. */
			s->key_len = 0;
			s->key[0] = '\0';
			/* and this same character keeps being processed below */
		}

		if (c == '"') {
			s->in_str = 1;
			s->esc = 0;
			s->pend_len = 0;
			s->pend_over = 0;
			s->saw_escape = 0;
			continue;
		}

		switch (c) {
		case '{':
			if (s->d_array >= 0 && s->depth == s->d_array && s->d_obj < 0) {
				s->d_obj = s->depth + 1;
				begin_cheevo(s);
			} else if (s->d_patch < 0 && key_is(s, "PatchData")) {
				s->d_patch = s->depth + 1;
			}
			s->depth++;
			s->key_len = 0;
			s->key[0] = '\0';
			break;

		case '[':
			if (s->d_patch >= 0 && s->depth == s->d_patch &&
			    s->d_array < 0 && key_is(s, "Achievements"))
				s->d_array = s->depth + 1;
			s->depth++;
			s->key_len = 0;
			s->key[0] = '\0';
			break;

		case '}':
			if (s->d_obj >= 0 && s->depth == s->d_obj) {
				end_cheevo(s, sink, user);
				s->d_obj = -1;
			} else if (s->d_patch >= 0 && s->depth == s->d_patch) {
				s->d_patch = -1;
			}
			s->depth--;
			s->key_len = 0;
			s->key[0] = '\0';
			if (s->depth < 0) {
				s->malformed = 1;
				return 0;
			}
			break;

		case ']':
			if (s->d_array >= 0 && s->depth == s->d_array)
				s->d_array = -1;
			s->depth--;
			s->key_len = 0;
			s->key[0] = '\0';
			if (s->depth < 0) {
				s->malformed = 1;
				return 0;
			}
			break;

		case ',':
			s->key_len = 0;
			s->key[0] = '\0';
			break;

		default:
			if (c >= '0' && c <= '9') {
				if (s->num_digits == 0)
					s->num = 0;
				s->num = s->num * 10 + (unsigned)(c - '0');
				s->num_digits++;
			}
			/*
			 * The number is stored as soon as the last digit is seen, not on
			 * reaching the separator: that way `"ID":172692}` and
			 * `"ID":172692,` are treated alike without looking at what follows.
			 */
			if (s->num_digits > 0) {
				if (in_cheevo(s)) {
					if (key_is(s, "ID")) {
						s->cur_id = s->num;
						s->cur_has_id = 1;
					} else if (key_is(s, "Flags")) {
						s->cur_flags = (int)s->num;
						s->cur_has_flags = 1;
					}
				} else if (in_patch(s) && key_is(s, "ID")) {
					s->game_id = s->num;
				}
			}
			break;
		}
	}
	return 1;
}
