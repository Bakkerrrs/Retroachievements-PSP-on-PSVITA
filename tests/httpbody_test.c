/*
 * ra_psp - tests/httpbody_test.c
 *
 * Host test for the chunked HTTP body extractor.
 *
 *
 * WHY IT EXISTS
 * =============
 * It is a state machine over bytes split wherever the socket feels like
 * splitting them, and what breaks these things is exactly that: a `\r\n\r\n` or
 * a chunk size straddling two reads. That does not reproduce by hand on a
 * console, and when it fails it gives no error: it gives a file with `807e`
 * embedded in the middle of the JSON.
 *
 * So every case runs TWICE: with the whole response in one go, and byte by byte.
 * The second split is the worst possible one and it is the one that finds the
 * boundary bugs.
 *
 *     make -C tests httpbody-run
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../route-a/vita/ra_notify/src/httpbody.c"

static int g_fail;

static void ok(int cond, const char *what)
{
	printf("  %s %s\n", cond ? "ok  " : "FAIL", what);
	if (!cond)
		g_fail++;
}

/* The sink accumulates, so it can be compared against what was expected. */
#define CAP (2 * 1024 * 1024)
static char  g_out[CAP];
static int   g_out_len;
static int   g_sink_calls;

static void sink(void *user, const char *data, int len)
{
	(void)user;
	g_sink_calls++;
	if (len <= 0) {
		printf("  FAIL the sink was called with len=%d\n", len);
		g_fail++;
		return;
	}
	if (g_out_len + len <= CAP) {
		memcpy(g_out + g_out_len, data, (size_t)len);
		g_out_len += len;
	}
}

/*
 * Runs the whole response with a given split. `step` 0 = all in one go.
 * Returns ra_http_body_feed()'s last value.
 */
static int run(struct ra_http_body *h, const char *resp, int n, int step)
{
	int i = 0, r = 1;

	ra_http_body_init(h);
	g_out_len = 0;
	g_sink_calls = 0;

	if (step <= 0) {
		return ra_http_body_feed(h, resp, n, sink, NULL);
	}
	while (i < n) {
		int len = n - i < step ? n - i : step;

		r = ra_http_body_feed(h, resp + i, len, sink, NULL);
		i += len;
		if (r <= 0)
			break;
	}
	return r;
}

/* The two splits that matter, with the same checks. */
static void both(const char *name, const char *resp, int n,
		 const char *expected, int status, int chunked)
{
	int split[] = {0, 1, 3, 4096};
	unsigned k;

	for (k = 0; k < sizeof(split) / sizeof(split[0]); k++) {
		struct ra_http_body h;
		char label[160];
		int exp_len = (int)strlen(expected);

		run(&h, resp, n, split[k]);
		snprintf(label, sizeof(label), "%s (split %s)", name,
			 split[k] == 0 ? "in one go" :
			 split[k] == 1 ? "byte by byte" : "in chunks");

		if (h.status != status || h.chunked != chunked ||
		    g_out_len != exp_len || memcmp(g_out, expected, (size_t)exp_len) != 0) {
			printf("  FAIL %s: status=%d(%d) chunked=%d(%d) len=%d(%d)\n",
			       label, h.status, status, h.chunked, chunked,
			       g_out_len, exp_len);
			g_fail++;
		} else {
			printf("  ok   %s\n", label);
		}
	}
}

#define HDR "HTTP/1.1 200 OK\r\nServer: cloudflare\r\nTransfer-Encoding: chunked\r\n\r\n"

int main(void)
{
	printf("1. the essentials: one chunk, several chunks, the close\n");
	{
		const char *r1 = HDR "6\r\nhello\n\r\n0\r\n\r\n";
		both("a single chunk", r1, (int)strlen(r1), "hello\n", 200, 1);

		const char *r2 = HDR "3\r\nabc\r\n3\r\ndef\r\n0\r\n\r\n";
		both("two chunks join up", r2, (int)strlen(r2), "abcdef", 200, 1);

		const char *r3 = HDR "0\r\n\r\n";
		both("empty body", r3, (int)strlen(r3), "", 200, 1);

		/* A real hex size: 0x10 = 16 bytes. If someone read it as decimal it
		 * would be 10 and the JSON would come out cut short. */
		const char *r4 = HDR "10\r\n0123456789abcdef\r\n0\r\n\r\n";
		both("the size is HEX, not decimal", r4,
		      (int)strlen(r4), "0123456789abcdef", 200, 1);

		/* Chunk extensions: `807e;foo=x`. They are ignored. */
		const char *r5 = HDR "3;name=value\r\nabc\r\n0\r\n\r\n";
		both("the chunk extension is ignored", r5, (int)strlen(r5), "abc", 200, 1);

		/* Upper and lower case in the header. */
		const char *r6 = "HTTP/1.1 200 OK\r\ntransfer-encoding: CHUNKED\r\n\r\n"
				 "3\r\nabc\r\n0\r\n\r\n";
		both("transfer-encoding, case-insensitively", r6,
		      (int)strlen(r6), "abc", 200, 1);

		/* Unchunked: the body comes through verbatim. RA does not answer
		 * r=patch this way, but if it ever does this works instead of
		 * failing. */
		const char *r7 = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nhello!";
		both("unchunked passes through as-is", r7, (int)strlen(r7), "hello!", 200, 0);

		/* A code other than 200 is read all the same: that is how a 401 is spotted. */
		const char *r8 = "HTTP/1.1 401 Unauthorized\r\ntransfer-encoding: chunked"
				 "\r\n\r\n2\r\nno\r\n0\r\n\r\n";
		both("the status code is read, not just the 200", r8,
		      (int)strlen(r8), "no", 401, 1);
	}

	printf("2. the Nel header's `{` is not mistaken for the body\n");
	{
		/*
		 * This is the bug that really did bite once: `Nel:` is itself a JSON
		 * object, so looking for the first '{' finds a header. Here the body is
		 * delimited by the `\r\n\r\n`, so it cannot happen -- and it is
		 * checked, because that is exactly the mistake that was made.
		 */
		const char *r = "HTTP/1.1 200 OK\r\n"
				"Nel: {\"report_to\":\"cf-nel\",\"max_age\":604800}\r\n"
				"Transfer-Encoding: chunked\r\n\r\n"
				"9\r\n{\"ok\":1}\n\r\n0\r\n\r\n";
		both("the body starts after \\r\\n\\r\\n", r, (int)strlen(r),
		      "{\"ok\":1}\n", 200, 1);
	}

	printf("3. malformed responses: they are reported, not delivered half-done\n");
	{
		struct ra_http_body h;
		const char *malo = HDR "zz\r\nabc\r\n0\r\n\r\n";

		ok(run(&h, malo, (int)strlen(malo), 0) == -1,
		   "a size that is not hex -> -1");
		ok(h.malformed == 1, "y queda marcado");
		ok(h.complete == 0, "and it does NOT say it is complete");

		/* And once flagged, it delivers nothing more however much is fed in. */
		{
			int antes = g_out_len;
			ra_http_body_feed(&h, "3\r\nxyz\r\n", 8, sink, NULL);
			ok(g_out_len == antes, "after the failure it delivers no more");
		}

		/* Garbage where the chunk's closing CRLF should be. */
		{
			const char *m2 = HDR "3\r\nabcXX\r\n0\r\n\r\n";
			ok(run(&h, m2, (int)strlen(m2), 0) == -1,
			   "garbage after the chunk data -> -1");
		}
		/* A size of more than 8 hex digits would overflow 32 bits. */
		{
			const char *m3 = HDR "111111111\r\n";
			ok(run(&h, m3, (int)strlen(m3), 0) == -1,
			   "a size that does not fit in 32 bits -> -1, instead of overflowing");
		}
	}

	printf("4. an INCOMPLETE response is not declared complete\n");
	{
		struct ra_http_body h;
		/* The socket cuts off in the middle of the second chunk. That is what
		 * would happen with the WiFi dropping, and the worst outcome would be
		 * writing half a set and calling it good. */
		const char *corta = HDR "3\r\nabc\r\n5\r\nde";

		ok(run(&h, corta, (int)strlen(corta), 0) == 1,
		   "it asks for more data, it does not say it finished");
		ok(h.complete == 0, "complete stays 0: the final chunk never arrived");
		ok(g_out_len == 5, "and what did arrive was delivered (abc + de)");
		ok(memcmp(g_out, "abcde", 5) == 0, "in order and without the chunking inside");
	}

	printf("5. headers that do not fit: the response is rejected\n");
	{
		/*
		 * THIS CASE STARTED WITH AN ASSERTION OF MINE THAT WAS WRONG, and that is
		 * worth saying.
		 *
		 * I assumed that if the headers did not fit, at most `Transfer-Encoding`
		 * was lost and the body was found anyway. It is worse: without that
		 * header the body is treated as NOT chunked, i.e. the `807e\r\n` markers
		 * are written INSIDE the JSON and out comes a corrupt file that looks
		 * correct. A set that loads halfway is worse than no set.
		 *
		 * So now the whole response is rejected: one line in the log and a retry
		 * on the next boot. And it should never happen -- Cloudflare's measured
		 * headers are 887 bytes against a 2048-byte buffer.
		 */
		struct ra_http_body h;
		static char grande[RA_HTTP_HDR_MAX * 3];
		int n = 0, i;

		n += sprintf(grande + n, "HTTP/1.1 200 OK\r\n");
		for (i = 0; i < 60; i++)
			n += sprintf(grande + n, "X-Relleno-%02d: %s\r\n", i,
				     "0123456789012345678901234567890123456789012345678");
		n += sprintf(grande + n, "Transfer-Encoding: chunked\r\n\r\n");
		n += sprintf(grande + n, "3\r\nabc\r\n0\r\n\r\n");

		ok(n > RA_HTTP_HDR_MAX, "the headers exceed the buffer");
		ok(run(&h, grande, n, 1) == -1, "the response is rejected");
		ok(h.hdr_overflow == 1, "saying why");
		ok(h.malformed == 1, "and it is marked unusable");
		ok(h.complete == 0, "without declaring itself complete");
		ok(g_out_len == 0,
		   "and NOTHING is delivered: better no file than a corrupt one");
	}

	/* ------------------------------------------------------------------
	 * 6. THE REAL r=patch RESPONSE, 226 KB captured from the server.
	 *
	 * It is the case this module exists to solve. The file is generated with
	 * tools/capture_patch.py and is not versioned (it is 226 KB of RA data);
	 * if it is missing, the case is skipped and says so, instead of pretending
	 * it passed.
	 * ------------------------------------------------------------------ */
	printf("6. the real r=patch response (226 KB)\n");
	{
		FILE *f = fopen("patch_wire.bin", "rb");

		if (!f) {
			printf("  -- skipped: there is no tests/patch_wire.bin\n");
			printf("     (generate it with: python3 tools/capture_patch.py "
			       "--user U --token T --game 3582 --out tests/patch_wire.bin)\n");
		} else {
			static char wire[512 * 1024];
			int n = (int)fread(wire, 1, sizeof(wire), f);
			int split[] = {0, 1, 1460, 4096};
			unsigned k;

			fclose(f);
			printf("  (%d bytes on the wire)\n", n);

			for (k = 0; k < sizeof(split) / sizeof(split[0]); k++) {
				struct ra_http_body h;
				int r = run(&h, wire, n, split[k]);

				printf("  split %-5d -> status=%d chunked=%d cuerpo=%d "
				       "completo=%d llamadas al sink=%d\n",
				       split[k], h.status, h.chunked, g_out_len,
				       h.complete, g_sink_calls);
				ok(r == 0, "it ends on the final chunk");
				ok(h.complete == 1, "and says so");
				ok(h.status == 200, "HTTP 200");
				ok(h.chunked == 1, "venia troceada");
				ok(h.malformed == 0, "nothing malformed");
				/* What really matters: that the JSON comes out clean. */
				ok(g_out_len > 200000, "the body has the expected size");
				ok(g_out[0] == '{', "empieza en '{'");
				ok(g_out_len > 0 && g_out[g_out_len - 1] == '}',
				   "y acaba en '}': no quedo cortado");
				/* The first chunk's size must NOT appear in the JSON. */
				ok(memcmp(g_out, "807e", 4) != 0,
				   "the chunk size was not embedded at the start");
				/* And one data run per chunk, not one per byte. */
				if (split[k] == 0)
					ok(g_sink_calls < 50,
					   "it is delivered in runs, not byte by byte");
			}
		}
	}

	printf("\n%s\n", g_fail ? "THERE ARE FAILURES" : "all good");
	return g_fail ? 1 : 0;
}
