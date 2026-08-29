/*
 * ra_psp - tests/setjson_test.c
 *
 * Host test for the converter from r=patch JSON to the plugin's definitions.
 *
 *
 * THE ORACLE
 * ==========
 * tools/ra_fetch.py already does this conversion in Python and is the format's
 * de facto specification. So the case that really matters does not compare
 * against something written by hand: it compares this C parser's output against
 * the script's, over THE SAME 226 KB JSON. If the two files match line for line,
 * the parser does exactly what the script does.
 *
 * That is what makes a piece like this checkable. A test of "it produces 143
 * achievements" would pass with a parser that skips the title or trims wrongly.
 *
 * The hand-written cases below cover what the real JSON does NOT have: titles
 * with tabs, enormous definitions, unofficial achievements, `Title` at game
 * level and inside Leaderboards, and JSON split in the worst places.
 *
 *     make -C tests setjson-run
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../route-a/vita/ra_notify/src/setjson.c"

static int g_fail;

static void ok(int cond, const char *what)
{
	printf("  %s %s\n", cond ? "ok  " : "FAIL", what);
	if (!cond)
		g_fail++;
}

/* The output, in the plugin's format, so it can be compared. */
#define OUTCAP (1024 * 1024)
static char g_out[OUTCAP];
static int  g_out_len;
static int  g_n;

static void sink(void *user, unsigned id, const char *title, const char *mem)
{
	(void)user;
	g_n++;
	g_out_len += snprintf(g_out + g_out_len, (size_t)(OUTCAP - g_out_len),
			      "cheevo\t%u\t%s\t%s\n", id, title, mem);
}

static void run(struct ra_setjson *s, const char *json, int n, int step)
{
	int i = 0;

	ra_setjson_init(s);
	g_out_len = 0;
	g_out[0] = '\0';
	g_n = 0;

	if (step <= 0) {
		ra_setjson_feed(s, json, n, sink, NULL);
		return;
	}
	while (i < n) {
		int len = n - i < step ? n - i : step;

		if (!ra_setjson_feed(s, json + i, len, sink, NULL))
			return;
		i += len;
	}
}

/* A minimal JSON with the real shape: PatchData with ID/Title and
 * Achievements. */
#define WRAPPER(body) \
	"{\"Success\":true,\"PatchData\":{\"ID\":3582," \
	"\"Title\":\"Mega Man: Powered Up\",\"ConsoleID\":41," \
	"\"Achievements\":[" body "],\"Leaderboards\":[]}}"

#define CHEEVO(id, flags, title, mem) \
	"{\"ID\":" id ",\"MemAddr\":\"" mem "\",\"Title\":\"" title "\"," \
	"\"Description\":\"never mind\",\"Points\":5,\"Flags\":" flags "," \
	"\"Author\":\"nobody\",\"BadgeName\":\"00000\"}"

int main(void)
{
	struct ra_setjson s;

	printf("1. the basics, in four splits\n");
	{
		const char *j = WRAPPER(
			CHEEVO("172692", "3", "Ach! You Followed Me?!", "0xHae7676=36")
			","
			CHEEVO("172693", "3", "Another one", "0xH1234=1_0xH5678=2"));
		int split[] = {0, 1, 7, 4096};
		unsigned k;

		for (k = 0; k < sizeof(split) / sizeof(split[0]); k++) {
			run(&s, j, (int)strlen(j), split[k]);
			if (s.game_id != 3582 || s.emitted != 2 ||
			    strcmp(g_out,
				   "cheevo\t172692\tAch! You Followed Me?!\t0xHae7676=36\n"
				   "cheevo\t172693\tAnother one\t0xH1234=1_0xH5678=2\n") != 0) {
				printf("  FAIL split %d: game=%u emitted=%d\n%s",
				       split[k], s.game_id, s.emitted, g_out);
				g_fail++;
			} else {
				printf("  ok   split %d\n", split[k]);
			}
		}
		ok(strcmp(s.game_title, "Mega Man: Powered Up") == 0,
		   "the GAME title comes from PatchData, not from the first achievement");
	}

	printf("2. a `Title` outside an achievement is not mistaken for one\n");
	{
		/*
		 * This is THE bug a "search for the key" parser would make. In the real
		 * Mega Man set `Title` appears 387 times and only 144 belong to
		 * achievements: the rest are the game's name and the Leaderboards'.
		 */
		const char *j =
			"{\"Success\":true,\"PatchData\":{\"ID\":3582,"
			"\"Title\":\"THE GAME\","
			"\"Achievements\":["
			CHEEVO("1", "3", "THE CHEEVO", "0xH1=1")
			"],"
			/*
			 * This leaderboard is built to sneak through: it carries Flags 3
			 * and a MemAddr, so if the parser did not check that the array is
			 * `Achievements` and swallowed ANY PatchData array, this would come
			 * out as an achievement. Without this bait the test passed with
			 * that check removed -- a mutation said so.
			 */
			"\"Leaderboards\":[{\"ID\":9,\"Title\":\"A LEADERBOARD\","
			"\"MemAddr\":\"0xH9=9\",\"Flags\":3,\"Mem\":\"STA:0xH1=1\"}]}}";

		run(&s, j, (int)strlen(j), 1);
		ok(s.emitted == 1, "exactly one achievement");
		ok(strcmp(g_out, "cheevo\t1\tTHE CHEEVO\t0xH1=1\n") == 0,
		   "and it is the achievements array's, not the game's nor the board's");
		ok(strstr(g_out, "0xH9=9") == NULL,
		   "the achievement-looking leaderboard does NOT get in: the array has to "
		   "be `Achievements`, not any array");
		ok(strcmp(s.game_title, "THE GAME") == 0, "the game's, in its place");
	}

	printf("2b. JSON escapes inside a title\n");
	{
		/*
		 * In the two measured sets there is not one title with escapes, and that
		 * is exactly why it has to be tested here: with no data exercising it,
		 * removing the `\` handling passed every test -- a mutation said so.
		 *
		 * A mishandled `\"` closes the string early and from then on the parser
		 * reads the title's contents as if they were JSON structure. That gives
		 * no error: it gives a set with garbage in it.
		 */
		const char *j = WRAPPER(
			"{\"ID\":1,\"MemAddr\":\"0xH1=1\","
			"\"Title\":\"says \\\"hello\\\" and {braces}\","
			"\"Flags\":3}"
			","
			CHEEVO("2", "3", "the next one is still alive", "0xH2=2"));

		run(&s, j, (int)strlen(j), 1);
		ok(s.emitted == 2, "both achievements come out");
		ok(s.titles_escaped == 1, "and one is counted as carrying escapes");
		/*
		 * The DECODED title, which is what json.loads() produces in the script.
		 * Without this assertion the case passed with the escape handling
		 * removed -- a mutation said so -- because the damage stayed inside the
		 * title and the rest of the parse survived.
		 */
		ok(strstr(g_out, "cheevo\t1\tsays \"hello\" and {braces}\t0xH1=1\n") != NULL,
		   "the title comes out decoded, like json.loads() in the script");
		ok(strstr(g_out, "the next one is still alive\t0xH2=2\n") != NULL,
		   "and the achievement AFTER it was not lost");
		ok(s.malformed == 0, "without declaring itself malformed");
	}

	printf("2c. the other escapes: \\n, \\t and \\uXXXX\n");
	{
		/* Each one closed a different hole the mutations found: without these
		 * cases you could remove the \n-to-space translation, or the skip of
		 * \uXXXX's four digits, and the tests still passed. */
		const char *j = WRAPPER(
			"{\"ID\":1,\"MemAddr\":\"0xH1=1\","
			"\"Title\":\"two\\nlines\",\"Flags\":3},"
			"{\"ID\":2,\"MemAddr\":\"0xH2=2\","
			"\"Title\":\"with\\ttab\",\"Flags\":3},"
			"{\"ID\":3,\"MemAddr\":\"0xH3=3\","
			"\"Title\":\"caf\\u00e9 with milk\",\"Flags\":3}");

		run(&s, j, (int)strlen(j), 1);
		ok(s.emitted == 3, "all three come out");
		ok(strstr(g_out, "cheevo\t1\ttwo lines\t") != NULL,
		   "\\n becomes a space, like \" \".join(split()) in the script");
		ok(strstr(g_out, "cheevo\t2\twith tab\t") != NULL,
		   "\\t too, and no tab may be left in the line");
		ok(strchr(g_out, '\n') != NULL && strstr(g_out, "two\nlines") == NULL,
		   "and NO real newline is left, which would split the file");
		/* \uXXXX is not decoded: a '?' is written and the four digits dropped.
		 * What must not happen is "u00e9" coming out as if it were text. */
		ok(strstr(g_out, "cheevo\t3\tcaf? with milk\t") != NULL,
		   "\\uXXXX becomes '?' and the four digits are dropped");
		ok(strstr(g_out, "00e9") == NULL, "leaving no loose code in the text");
	}

	printf("3. braces and brackets INSIDE a definition\n");
	{
		/*
		 * RetroAchievements definitions contain all sorts. If the brace counter
		 * did not respect strings, a '}' inside a definition would close the
		 * achievement mid-read.
		 */
		const char *j = WRAPPER(
			CHEEVO("7", "3", "With symbols", "0xH1={2}[3]_0xH4=5"));

		run(&s, j, (int)strlen(j), 1);
		ok(s.emitted == 1, "the achievement comes out whole");
		ok(strcmp(g_out, "cheevo\t7\tWith symbols\t0xH1={2}[3]_0xH4=5\n") == 0,
		   "with the braces and brackets inside, uncut");
		ok(s.malformed == 0, "and without declaring itself malformed");
	}

	printf("4. a nested object inside an achievement\n");
	{
		/* It does not happen today, but if RA adds an object field, the inner
		 * '}' must not close the achievement early. */
		const char *j = WRAPPER(
			"{\"ID\":8,\"Extra\":{\"ID\":999,\"Title\":\"NO\"},"
			"\"MemAddr\":\"0xH1=1\",\"Title\":\"YES\",\"Flags\":3}");

		run(&s, j, (int)strlen(j), 1);
		ok(s.emitted == 1, "exactly one achievement");
		ok(strcmp(g_out, "cheevo\t8\tYES\t0xH1=1\n") == 0,
		   "with the outer data, not the nested object's");
	}

	printf("5. the filters\n");
	{
		const char *j = WRAPPER(
			CHEEVO("1", "3", "Official", "0xH1=1") ","
			CHEEVO("2", "5", "Unofficial", "0xH2=2") ","
			"{\"ID\":3,\"MemAddr\":\"\",\"Title\":\"No definition\",\"Flags\":3},"
			CHEEVO("4", "3", "With\ttab in the title", "0xH4=4"));

		run(&s, j, (int)strlen(j), 1);
		ok(s.emitted == 2, "2 of 4 get through");
		ok(s.skipped_unofficial == 1, "the unofficial one (Flags 5) is skipped");
		ok(s.skipped_nomem == 1, "so is the one with no definition");
		/* The title's tab collapses to a space, it does NOT drop the
		 * achievement: the title is text for the user and can be fixed; a
		 * definition with a tab cannot, because it breaks the format. */
		ok(strstr(g_out, "cheevo\t4\tWith tab in the title\t0xH4=4\n") != NULL,
		   "the title's tab becomes a space, and the achievement stays");
		ok(strstr(g_out, "\ttab in the title\t0xH4") == NULL,
		   "and NO loose tab is left that would split the line");
	}

	printf("6. a definition with a tab DOES drop the achievement\n");
	{
		/* One has never been seen, and that is exactly why we want to know if
		 * one appears: with a tab inside, the line would have an extra field and
		 * the plugin would read garbage as a definition. */
		const char *j = WRAPPER(
			CHEEVO("1", "3", "Bad", "0xH1=1\t0xH2=2") ","
			CHEEVO("2", "3", "Good", "0xH2=2"));

		run(&s, j, (int)strlen(j), 1);
		ok(s.skipped_tab == 1, "it is skipped and counted separately");
		ok(s.emitted == 1, "and the good one still comes out");
		ok(strcmp(g_out, "cheevo\t2\tGood\t0xH2=2\n") == 0, "only the good one");
	}

	printf("7. truncation: long title and enormous definition\n");
	{
		static char j[RA_SJ_MEMADDR_MAX * 2];
		static char mem[RA_SJ_MEMADDR_MAX + 200];
		int i, n = 0;

		for (i = 0; i < RA_SJ_MEMADDR_MAX + 100; i++)
			mem[i] = 'a';
		mem[i] = '\0';

		n += sprintf(j + n, "{\"PatchData\":{\"ID\":1,\"Title\":\"J\","
			     "\"Achievements\":[");
		n += sprintf(j + n, "{\"ID\":1,\"MemAddr\":\"%s\",\"Title\":\"x\","
			     "\"Flags\":3},", mem);
		n += sprintf(j + n, "{\"ID\":2,\"MemAddr\":\"0xH1=1\",\"Title\":"
			     "\"%s\",\"Flags\":3}", "0123456789012345678901234567890123456789ABCDE");
		n += sprintf(j + n, "]}}");

		run(&s, j, n, 1);
		ok(s.skipped_long == 1, "the definition over 8191 is skipped");
		ok(s.emitted == 1, "the other one gets through");
		ok(s.titles_truncated == 1, "and its title was truncated");
		ok(strcmp(g_out,
			  "cheevo\t2\t012345678901234567890123456789012345678\t0xH1=1\n") == 0,
		   "to 39 characters, which is RA_CHEEVO_TITLE_SIZE-1");
	}

	printf("8. title whitespace, collapsed the way the script does\n");
	{
		const char *j = WRAPPER(
			CHEEVO("1", "3", "  two   spaces  and  a tail  ", "0xH1=1"));

		run(&s, j, (int)strlen(j), 1);
		ok(strcmp(g_out, "cheevo\t1\ttwo spaces and a tail \t0xH1=1\n") == 0 ||
		   strcmp(g_out, "cheevo\t1\ttwo spaces and a tail\t0xH1=1\n") == 0,
		   "whitespace collapsed and no leading space");
	}

	printf("9. garbage and truncated JSON\n");
	{
		const char *cut = "{\"PatchData\":{\"ID\":1,\"Achievements\":[{\"ID\":5,"
				  "\"MemAddr\":\"0xH1=1\",\"Title\":\"a\",\"Flags\":3";

		run(&s, cut, (int)strlen(cut), 1);
		ok(s.emitted == 0,
		   "an unclosed achievement is NOT delivered: we cannot know it was whole");

		run(&s, "not json ok", 11, 1);
		ok(s.emitted == 0 && s.game_id == 0, "garbage produces nothing");

		run(&s, "}}}", 3, 1);
		ok(s.malformed == 1, "more closes than opens is declared malformed");
	}

	/* ------------------------------------------------------------------
	 * 10. THE REAL JSON, against tools/ra_fetch.py's output.
	 *
	 * Both files are generated by tests/setjson_oracle.py, which is not
	 * versioned. If they are missing, the case is skipped and says so.
	 * ------------------------------------------------------------------ */
	printf("10. the real 226 KB JSON, against ra_fetch.py's output\n");
	{
		FILE *fj = fopen("patch_body.json", "rb");
		FILE *fe = fopen("patch_expected.txt", "rb");
		FILE *fi = fopen("patch_expected.id", "rb");
		unsigned expected_id = 0;

		if (fi) {
			if (fscanf(fi, "%u", &expected_id) != 1)
				expected_id = 0;
			fclose(fi);
		}

		if (!fj || !fe) {
			printf("  -- saltado: falta patch_body.json o patch_expected.txt\n");
			printf("     (generate them with: python3 tests/setjson_oracle.py)\n");
		} else {
			static char json[512 * 1024];
			static char expected[512 * 1024];
			int nj = (int)fread(json, 1, sizeof(json), fj);
			int ne = (int)fread(expected, 1, sizeof(expected), fe);
			int split[] = {0, 1, 2048};
			unsigned k;

			expected[ne] = '\0';
			printf("  (%d bytes of JSON, %d of expected output)\n", nj, ne);

			for (k = 0; k < sizeof(split) / sizeof(split[0]); k++) {
				run(&s, json, nj, split[k]);
				printf("  split %-5d -> game %u '%s', %d achievements "
				       "(skipped: %d unofficial, %d no mem, %d long, "
				       "%d with tab, %d over cap)\n",
				       split[k], s.game_id, s.game_title, s.emitted,
				       s.skipped_unofficial, s.skipped_nomem, s.skipped_long,
				       s.skipped_tab, s.skipped_cap);
				ok(s.malformed == 0, "nothing malformed");
				ok(expected_id != 0 && s.game_id == expected_id,
				   "the game id matches the oracle's");
				if (g_out_len != ne || memcmp(g_out, expected, (size_t)ne) != 0) {
					int i, d = -1;

					for (i = 0; i < (g_out_len < ne ? g_out_len : ne); i++)
						if (g_out[i] != expected[i]) { d = i; break; }
					printf("  FAIL the output DIFFERS from ra_fetch.py: "
					       "%d bytes against %d, first differing byte at %d\n",
					       g_out_len, ne, d);
					if (d >= 0) {
						int a = d > 60 ? d - 60 : 0;
						printf("       ours:     %.90s\n", g_out + a);
						printf("       expected: %.90s\n", expected + a);
					}
					g_fail++;
				} else {
					printf("  ok   IDENTICAL to ra_fetch.py's, byte for byte\n");
				}
			}
			fclose(fj);
			fclose(fe);
		}
		if (fj && !fe) fclose(fj);
		if (fe && !fj) fclose(fe);
	}

	printf("\n%s\n", g_fail ? "THERE ARE FAILURES" : "all good");
	return g_fail ? 1 : 0;
}
