/*
 * ra_psp - tests/inflate_test.c
 *
 * Host test for the hand-written gzip inflater.
 *
 *
 * THE ORACLE
 * ==========
 * The REAL 20848 bytes the server sends have to produce the exact 225885 bytes
 * of the JSON, byte for byte. That admits no interpretation: an inflate with a
 * bug does not give "nearly" the file, it gives garbage from the first
 * misread symbol on.
 *
 * And there is a second safety net: the cases generated with `python3 -c
 * "import zlib"` cover what the real response does not have -- uncompressed
 * blocks, fixed Huffman, overlapping references, and truncated or corrupt
 * streams, which have to fail rather than return something.
 *
 *     python3 tests/inflate_fixtures.py     # generates the fixtures
 *     make -C tests inflate-run
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../route-a/vita/ra_notify/src/inflate.c"

static int g_fail;

static void ok(int cond, const char *what)
{
	printf("  %s %s\n", cond ? "ok  " : "FAIL", what);
	if (!cond)
		g_fail++;
}

/* --- input: one buffer, delivered in chunks of whatever size is asked --- */
struct src {
	const char *p;
	int len, pos, step;
};

static int leer(void *user, char *buf, int max)
{
	struct src *s = (struct src *)user;
	int n = s->len - s->pos;

	if (n <= 0)
		return 0;
	if (n > max)
		n = max;
	if (s->step > 0 && n > s->step)
		n = s->step;
	memcpy(buf, s->p + s->pos, (size_t)n);
	s->pos += n;
	return n;
}

/* --- output: accumulated so it can be compared --- */
#define OUTCAP (1024 * 1024)
static char g_out[OUTCAP];
static int  g_out_len;
static int  g_writes;
static int  g_write_fail_at = -1;   /* to exercise the error path */

static int escribir(void *user, const char *buf, int len)
{
	(void)user;
	g_writes++;
	if (g_write_fail_at >= 0 && g_writes > g_write_fail_at)
		return 0;
	if (g_out_len + len > OUTCAP)
		return 0;
	memcpy(g_out + g_out_len, buf, (size_t)len);
	g_out_len += len;
	return 1;
}

static int run(const char *in, int len, int step, int gz)
{
	static struct ra_inflate z;   /* 32 KB of window: not on the stack */
	struct src s;

	s.p = in; s.len = len; s.pos = 0; s.step = step;
	g_out_len = 0;
	g_writes = 0;
	return ra_inflate_run(&z, leer, &s, escribir, NULL, gz);
}

static char *slurp(const char *path, int *len)
{
	static char buf[1024 * 1024];
	FILE *f = fopen(path, "rb");
	int n;

	if (!f)
		return NULL;
	n = (int)fread(buf, 1, sizeof(buf), f);
	fclose(f);
	*len = n;
	return buf;
}

/* One case from tests/inflate_fixtures.py: <name>.gz and <name>.raw */
static void one_case(const char *name)
{
	char pgz[128], praw[128];
	int ngz = 0, nraw = 0;
	char *gz, *raw;
	static char expected[1024 * 1024];
	int split[] = {0, 1, 7, 2048};
	unsigned k;

	snprintf(pgz, sizeof(pgz), "fixtures/%s.gz", name);
	snprintf(praw, sizeof(praw), "fixtures/%s.raw", name);

	gz = slurp(pgz, &ngz);
	if (!gz) {
		printf("  -- skipped %s: %s is missing\n", name, pgz);
		return;
	}
	{
		static char tmp[1024 * 1024];
		memcpy(tmp, gz, (size_t)ngz);
		raw = slurp(praw, &nraw);
		if (!raw) {
			printf("  -- skipped %s: %s is missing\n", name, praw);
			return;
		}
		memcpy(expected, raw, (size_t)nraw);
		gz = tmp;
	}

	for (k = 0; k < sizeof(split) / sizeof(split[0]); k++) {
		int r = run(gz, ngz, split[k], 1);

		if (r != RA_INF_OK || g_out_len != nraw ||
		    memcmp(g_out, expected, (size_t)nraw) != 0) {
			int i, d = -1;

			for (i = 0; i < (g_out_len < nraw ? g_out_len : nraw); i++)
				if (g_out[i] != expected[i]) { d = i; break; }
			printf("  FAIL %s (split %d): r=%d, %d bytes of %d, "
			       "first differing byte at %d\n",
			       name, split[k], r, g_out_len, nraw, d);
			g_fail++;
		} else {
			printf("  ok   %-22s split %-5d %7d bytes\n",
			       name, split[k], g_out_len);
		}
	}
}

int main(void)
{
	printf("1. cases generated with zlib\n");
	one_case("empty");
	one_case("hello");
	one_case("stored");        /* uncompressed block */
	one_case("fixed");     /* fixed Huffman */
	one_case("repeated");      /* overlapping references (dist < len) */
	one_case("random");    /* incompressible: forces stored blocks */
	one_case("big");        /* > 32 KB: crosses the window several times */
	one_case("json");          /* similar to the real thing */
	one_case("multiblock");   /* several blocks: the BFINAL bit really matters */
	one_case("named");    /* FNAME flag in the gzip header */

	printf("2. streams that have to FAIL\n");
	{
		const char *no_gzip = "not gzip in the slightest";

		/*
		 * The three tests/fixtures/*.bad are hand-built in inflate_fixtures.py,
		 * because zlib produces nothing like them.
		 *
		 * About `oversubscribed`, and this has to be said: removing the
		 * `left < 0` check inside build() does NOT change the result, and a
		 * mutation proves it. All three call sites already reject any negative
		 * return, and no overflow is possible because the symbol arrays are
		 * sized to the alphabet's maximum (288, 30, 19) and build writes at most
		 * n entries at indices < n. The check is defensive, not essential. I
		 * wrote the opposite and it was false.
		 */
		{
			static const char *k_bad[] = { "magic", "nlen", "oversubscribed" };
			/* The SPECIFIC error, not just "something failed": without the magic
			 * check, `magic.bad` still failed -- because of LEN's complement --
			 * and the test passed for the wrong reason. */
			static const int k_expect[] = { RA_INF_ERR_HEADER, RA_INF_ERR_STREAM,
							RA_INF_ERR_STREAM };
			unsigned i;

			for (i = 0; i < sizeof(k_bad) / sizeof(k_bad[0]); i++) {
				char path[128];
				int n = 0;
				char *d;

				snprintf(path, sizeof(path), "fixtures/%s.bad", k_bad[i]);
				d = slurp(path, &n);
				if (!d) {
					printf("  -- skipped %s: %s is missing\n", k_bad[i], path);
					continue;
				}
				{
					static char tmp[65536];
					int r;

					if (n > (int)sizeof(tmp))
						n = (int)sizeof(tmp);
					memcpy(tmp, d, (size_t)n);
					r = run(tmp, n, 0, 1);
					if (r != k_expect[i]) {
						printf("  FAIL %s: err %d, expected %d\n",
						       k_bad[i], r, k_expect[i]);
						g_fail++;
					} else {
						printf("  ok   %-14s rejected with err %d\n",
						       k_bad[i], r);
					}
				}
			}
		}

		ok(run(no_gzip, 21, 0, 1) == RA_INF_ERR_HEADER,
		   "without the 1f8b magic -> header error");

		/* Good magic, a compression method that is not DEFLATE. */
		{
			char m[16];
			memcpy(m, "\x1f\x8b\x09\x00\x00\x00\x00\x00\x00\x03", 10);
			ok(run(m, 10, 0, 1) == RA_INF_ERR_HEADER,
			   "method != 8 -> header error");
		}
		/* A complete header and nothing after it. */
		{
			char m[16];
			memcpy(m, "\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10);
			ok(run(m, 10, 0, 1) == RA_INF_ERR_INPUT,
			   "header alone, no data -> the input ran out");
		}
		/* A real gzip cut in half cannot succeed. */
		{
			int n = 0;
			char *gz = slurp("fixtures/big.gz", &n);

			if (gz && n > 100) {
				static char half[1024 * 1024];
				memcpy(half, gz, (size_t)(n / 2));
				ok(run(half, n / 2, 0, 1) != RA_INF_OK,
				   "a gzip cut in half is NOT accepted");
			}
		}
		/* Block type 3, which does not exist: 1 final bit + 11. */
		{
			char m[16];
			memcpy(m, "\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10);
			m[10] = 0x07;   /* final=1, type=11 */
			ok(run(m, 11, 0, 1) == RA_INF_ERR_STREAM,
			   "block type 3 -> invalid stream");
		}
	}

	printf("3. if the sink cannot write, it is reported\n");
	{
		int n = 0;
		char *gz = slurp("fixtures/big.gz", &n);

		if (gz && n > 0) {
			static char tmp[1024 * 1024];
			int r;

			memcpy(tmp, gz, (size_t)n);
			g_write_fail_at = 0;   /* fails on the first write */
			r = run(tmp, n, 0, 1);
			g_write_fail_at = -1;
			ok(r == RA_INF_ERR_OUTPUT,
			   "a write failure propagates instead of being swallowed");
		}
	}

	/* ------------------------------------------------------------------
	 * 4. THE SERVER'S REAL RESPONSE.
	 *
	 * 20848 bytes that have to produce the JSON's 225885, byte for byte. It is
	 * the case this module exists for.
	 * ------------------------------------------------------------------ */
	printf("4. the real 20848 bytes of r=patch\n");
	{
		int ngz = 0, njson = 0;
		char *gz = slurp("fixtures/patch_real.gz", &ngz);

		if (!gz) {
			printf("  -- saltado: falta tests/fixtures/patch_real.gz\n");
			printf("     (generate it with: python3 tests/inflate_fixtures.py)\n");
		} else {
			static char comp[512 * 1024];
			static char expected[512 * 1024];
			char *json;
			int split[] = {0, 1, 1460, 2048};
			unsigned k;

			memcpy(comp, gz, (size_t)ngz);
			json = slurp("fixtures/patch_real.raw", &njson);
			if (!json) {
				printf("  -- saltado: falta patch_real.raw\n");
			} else {
				memcpy(expected, json, (size_t)njson);
				printf("  (%d bytes comprimidos -> %d esperados, %.1fx)\n",
				       ngz, njson, (double)njson / ngz);

				for (k = 0; k < sizeof(split) / sizeof(split[0]); k++) {
					int r = run(comp, ngz, split[k], 1);

					ok(r == RA_INF_OK, "inflates without error");
					if (g_out_len != njson ||
					    memcmp(g_out, expected, (size_t)njson) != 0) {
						int i, d = -1;
						for (i = 0; i < (g_out_len < njson ? g_out_len : njson); i++)
							if (g_out[i] != expected[i]) { d = i; break; }
						printf("  FAIL split %d: %d bytes de %d, primer byte "
						       "distinto en %d\n", split[k], g_out_len, njson, d);
						g_fail++;
					} else {
						printf("  ok   split %-5d IDENTICO byte a byte "
						       "(%d bytes, %d escrituras)\n",
						       split[k], g_out_len, g_writes);
					}
				}
			}
		}
	}

	printf("\n%s\n", g_fail ? "THERE ARE FAILURES" : "all good");
	return g_fail ? 1 : 0;
}
