/*
 * ra_psp - tests/auth_test.c
 *
 * Host test for the reader of ra_psp_auth.txt, the Vita side's configuration
 * file.
 *
 * WHY IT EXISTS
 * =============
 * This parser is the only thing between the file the user writes and the plugin
 * knowing who they are. When it fails it does not raise an error: it goes quiet
 * and reports nothing, which is indistinguishable from "you have not enabled it
 * yet".
 *
 * And it has already failed that way. The first version read 511 bytes in one
 * go, which was enough for a four-line file and lost ALL the settings of any
 * file with comments in front -- exactly the shape of
 * dist/ra_psp_auth.txt.EXAMPLE. Case 1 here is that file, read from disk exactly
 * as it ships, not a paraphrased copy.
 *
 * HOW
 * ===
 * ra_api.c is compiled with the system compiler against the substitute headers
 * in tests/vitastub/. sceIo* become real files and ra_net_post a canned
 * response, so the whole cycle -- read, log in, rewrite, read again -- can be
 * exercised with no console and without touching the network or any account.
 *
 *     make -C tests auth && tests/auth_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* --------------------------------------------------------------- the stubs */

#include <psp2/io/fcntl.h>      /* from tests/vitastub/, not from VitaSDK */
#include <psp2/kernel/clib.h>

void   *sceClibMemset(void *d, int c, SceSize n) { return memset(d, c, n); }
void   *sceClibMemcpy(void *d, const void *s, SceSize n) { return memcpy(d, s, n); }
SceSize sceClibStrnlen(const char *s, SceSize m) { return (SceSize)strnlen(s, m); }
char   *sceClibStrncpy(char *d, const char *s, SceSize n) { return strncpy(d, s, n); }
int     sceClibStrncmp(const char *a, const char *b, SceSize n) { return strncmp(a, b, n); }
int     sceClibStrncasecmp(const char *a, const char *b, SceSize n) { return strncasecmp(a, b, n); }

#define MAX_FD 8
static FILE *g_fd[MAX_FD];

SceUID sceIoOpen(const char *file, int flags, int mode)
{
	int i;
	(void)mode;
	for (i = 1; i < MAX_FD; i++) {
		if (g_fd[i])
			continue;
		g_fd[i] = fopen(file, (flags & SCE_O_WRONLY) ? "wb" : "rb");
		return g_fd[i] ? i : -1;
	}
	return -1;
}

int sceIoRead(SceUID fd, void *buf, unsigned int n)
{
	if (fd <= 0 || fd >= MAX_FD || !g_fd[fd])
		return -1;
	return (int)fread(buf, 1, n, g_fd[fd]);
}

int sceIoWrite(SceUID fd, const void *buf, unsigned int n)
{
	if (fd <= 0 || fd >= MAX_FD || !g_fd[fd])
		return -1;
	return (int)fwrite(buf, 1, n, g_fd[fd]);
}

int sceIoClose(SceUID fd)
{
	if (fd <= 0 || fd >= MAX_FD || !g_fd[fd])
		return -1;
	fclose(g_fd[fd]);
	g_fd[fd] = NULL;
	return 0;
}

int sceIoRemove(const char *file)
{
	return remove(file) == 0 ? 0 : -1;
}

int sceIoRename(const char *from, const char *to)
{
	return rename(from, to) == 0 ? 0 : -1;
}

long sceIoLseek(SceUID fd, long offset, int whence)
{
	if (fd <= 0 || fd >= MAX_FD || !g_fd[fd])
		return -1;
	if (fseek(g_fd[fd], offset,
		  whence == SCE_SEEK_END ? SEEK_END :
		  whence == SCE_SEEK_CUR ? SEEK_CUR : SEEK_SET) != 0)
		return -1;
	return ftell(g_fd[fd]);
}

/* The log: kept so assertions can be made about it, and also checked to make
 * sure the password and the token never appear in it. */
static char g_log[16384];
static int  g_logn;

void ra_net_log(const char *s)
{
	int n = (int)strlen(s);
	if (g_logn + n < (int)sizeof(g_log) - 1) {
		memcpy(g_log + g_logn, s, n);
		g_logn += n;
		g_log[g_logn] = '\0';
	}
	if (getenv("RA_TEST_VERBOSE"))
		fputs(s, stdout);
}

/* The network: nothing leaves here. The sent body is kept so assertions can be
 * made about the request, and what the server would return is returned. */
static char g_last_body[1024];
static int  g_login_ok = 1;
static int  g_posts;
/* If set, this is what the server answers to an awardachievement. */
static const char *g_award_reply;
/* HTTP code the server returns for an awardachievement. Now that the decision
 * is made ONLY on the code -- the body is not read because that breaks the
 * banners -- this is the only input that determines it, so it has to be
 * variable. */
static int g_award_status = 200;
/* HTTP headers in front of the body. None by default: the cases that are not
 * about this read better without them. Case 15 uses Cloudflare's real ones. */
static const char *g_headers;
/* What the server answers to r=unlocks, and with what code. The default shape
 * is the real one, checked against the server. */
static const char *g_unlocks_reply;
static int g_unlocks_status = 200;
/* What it answers to r=gameid, and with what code. */
static const char *g_gameid_reply;
static int g_gameid_status = 200;
/* The large download (r=patch to a file). The request is recorded and the result
 * simulated, because what is tested here is the request's shape and the gates
 * that protect it; the chunking and the dump have their own test
 * (tests/httpbody_test.c) against the real 226 KB response. */
static char g_dl_body[512];
static char g_dl_path[256];
static int  g_dl_calls;
static int  g_dl_ok = 1;
/* 1 = the stub writes REAL gzip, so the inflate is exercised end to end.
 * 0 = it writes the JSON verbatim. */
static int  g_dl_gzip = 1;

/*
 * A real, small gzip, generated with `python3 gzip.compress(..., 9)`: 170 bytes
 * of JSON in 164. With it the download -> inflate -> JSON path is tested whole,
 * with no network and without the 226 KB.
 */
static const unsigned char k_gz[] = {
	0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x03, 0x45, 0xcc,
	0xc1, 0x0a, 0x82, 0x40, 0x10, 0x80, 0xe1, 0x57, 0x59, 0xe7, 0xec, 0xa1,
	0x5c, 0x5a, 0x6b, 0x21, 0x42, 0x10, 0xa9, 0xc3, 0x82, 0x50, 0x1d, 0x22,
	0x3a, 0x0c, 0xbb, 0x83, 0x0a, 0xab, 0x86, 0xae, 0x15, 0x88, 0xef, 0xde,
	0x40, 0x87, 0xee, 0xff, 0xf7, 0xcf, 0x70, 0x9e, 0xac, 0xa5, 0x71, 0x04,
	0x1d, 0x86, 0x89, 0x62, 0x28, 0x31, 0xd8, 0x3a, 0xc7, 0x80, 0xa0, 0x67,
	0x38, 0xe5, 0xa0, 0xe5, 0x66, 0x9b, 0xc4, 0x70, 0x69, 0x82, 0x27, 0xd0,
	0x60, 0xa8, 0x42, 0x61, 0xb0, 0xd3, 0xa2, 0xec, 0xdf, 0x34, 0x90, 0x13,
	0xd7, 0x27, 0xc4, 0x90, 0xd9, 0xba, 0xa1, 0x17, 0xb5, 0xd4, 0x05, 0x3e,
	0xdd, 0x7f, 0x72, 0x9d, 0x26, 0x6a, 0xc7, 0xd6, 0x50, 0x9b, 0x39, 0x37,
	0xb0, 0x5e, 0x7d, 0x8e, 0x48, 0xa9, 0x4a, 0xd5, 0x5e, 0x2a, 0xf8, 0x4f,
	0x59, 0x47, 0xe2, 0xd6, 0x4f, 0xa2, 0xe8, 0xbd, 0xe7, 0xad, 0x13, 0x86,
	0x0e, 0x11, 0x07, 0x85, 0xc7, 0x8a, 0x7f, 0x72, 0x79, 0x2c, 0xcb, 0x17,
	0x34, 0x27, 0xbd, 0x7e, 0xaa, 0x00, 0x00, 0x00,
};
static const char *const k_gz_json =
	"{\"Success\":true,\"PatchData\":{\"ID\":3582,\"Title\":\"Mega Man: Powered Up\","
	"\"Achievements\":[{\"ID\":172692,\"MemAddr\":\"0xHae7676=36\","
	"\"Title\":\"Ach! You Followed Me?!\",\"Flags\":3}]}}";

/*
 * Cloudflare headers like the ones from the first real unlock request.
 *
 * PARTIALLY RECONSTRUCTED, and that has to be said: the console log trimmed the
 * line to 400 characters, so the ones further down (Cf-Ray, Report-To, Alt-Svc)
 * are Cloudflare's typical ones, not the ones measured. The real SIZE of that
 * response's headers is NOT known.
 *
 * What is literal, and is what matters: `Nel:` is itself a JSON object, which is
 * why "look for the first '{'" found a header instead of the body. That was seen
 * exactly like this in the ra_notify log.
 */
#define CF_HEADERS \
	"HTTP/1.1 200 OK\r\n" \
	"Date: Sun, 23 Aug 2026 02:51:12 GMT\r\n" \
	"Content-Type: application/json\r\n" \
	"Transfer-Encoding: chunked\r\n" \
	"Connection: close\r\n" \
	"Server: cloudflare\r\n" \
	"Nel: {\"report_to\":\"cf-nel\",\"success_fraction\":0.0,\"max_age\":604800}\r\n" \
	"Cache-Control: must-revalidate, no-transform, private\r\n" \
	"X-Powered-By: PHP/8.4.15\r\n" \
	"X-Ratelimit-Limit: 180\r\n" \
	"X-Ratelimit-Remaining: 179\r\n" \
	"X-Robots-Tag: all\r\n" \
	"X-Served-By: octane\r\n" \
	"Cf-Cache-Status: DYNAMIC\r\n" \
	"Report-To: {\"group\":\"cf-nel\",\"max_age\":604800,\"endpoints\":" \
	"[{\"url\":\"https://a.nel.cloudflare.com/report/v4?s=xxxxxxxx\"}]}\r\n" \
	"Cf-Ray: 9c1f0e3b8a7d1234-SCL\r\n" \
	"Alt-Svc: h3=\":443\"; ma=86400\r\n" \
	"\r\n"

int ra_net_init(void) { return 0; }

/* The last read cap requested. Case 12 checks it: asking for the whole response
 * on an unlock's path would cost the session's notifications, and that must not
 * slip in by accident. */
static int g_last_max_read = -999;

int ra_net_post(const char *host, const char *path, const char *body,
		char *out, int out_size, int max_read)
{
	(void)host; (void)path;
	g_posts++;
	g_last_max_read = max_read;
	snprintf(g_last_body, sizeof(g_last_body), "%s", body);

	/* As on the console: if a cap is requested, no more than that is given. */
	if (max_read > 0 && max_read < out_size)
		out_size = max_read + 1;

	if (strstr(body, "r=gameid")) {
		snprintf(out, out_size, "%s%s", g_headers ? g_headers : "",
			 g_gameid_reply ? g_gameid_reply :
			 "{\"Success\":true,\"GameID\":3582}");
		return g_gameid_status;
	}

	if (strstr(body, "r=unlocks")) {
		snprintf(out, out_size, "%s%s", g_headers ? g_headers : "",
			 g_unlocks_reply ? g_unlocks_reply :
			 "{\"Success\":true,\"GameID\":3582,\"HardcoreMode\":false,"
			 "\"UserUnlocks\":[172692,172693,101000001]}");
		return g_unlocks_status;
	}

	if (strstr(body, "r=startsession") || strstr(body, "r=ping")) {
		snprintf(out, out_size, "{\"Success\":true}");
		return g_award_status;
	}

	if (strstr(body, "r=awardachievement")) {
		snprintf(out, out_size, "%s%s", g_headers ? g_headers : "",
			 g_award_reply ? g_award_reply :
			 "{\"Success\":true,\"AchievementID\":172692,\"Score\":1185,"
			 "\"SoftcoreScore\":470,\"AchievementsRemaining\":142}");
		return g_award_status;
	}

	if (!g_login_ok) {
		snprintf(out, out_size, "{\"Success\":false,\"Error\":\"Invalid user/password combination.\"}");
		return 401;
	}
	/* The real shape, checked against the server: the token is 16 alphanumeric
	 * characters. */
	snprintf(out, out_size, "%s%s", g_headers ? g_headers : "",
		 "{\"Success\":true,\"User\":\"Bakke\",\"AvatarUrl\":\"/x.png\","
		 "\"Token\":\"AbCd1234EfGh5678\",\"Score\":1180,\"SoftcoreScore\":465}");
	return 200;
}

/* Before the stub, so struct ra_net_download exists. net.h includes no VitaSDK
 * header, so it can be read here as-is -- and that way the stub cannot drift out
 * of sync with the real signature. */
#include "../route-a/vita/ra_notify/src/net.h"

int ra_net_post_to_file(const char *host, const char *path, const char *body,
			const char *out_path, struct ra_net_download *info)
{
	(void)host; (void)path;
	g_dl_calls++;
	snprintf(g_dl_body, sizeof(g_dl_body), "%s", body);
	snprintf(g_dl_path, sizeof(g_dl_path), "%s", out_path);

	info->status = g_dl_ok ? 200 : 401;
	info->complete = g_dl_ok;
	info->error = 0;
	info->gzipped = g_dl_gzip;

	/* It really writes, so what comes after -- inflate or copy -- has something
	 * to read. It used to only fill in `info`, leaving both new paths
	 * untested. */
	if (g_dl_ok) {
		FILE *f = fopen(out_path, "wb");

		if (f) {
			if (g_dl_gzip)
				fwrite(k_gz, 1, sizeof(k_gz), f);
			else
				fwrite(k_gz_json, 1, strlen(k_gz_json), f);
			fclose(f);
		}
	}
	info->bytes = g_dl_ok ? (g_dl_gzip ? (unsigned)sizeof(k_gz)
					   : (unsigned)strlen(k_gz_json)) : 0;
	return g_dl_ok;
}

/* ----------------------------------------------------- the code under test */

#define AUTH_PATH "auth_test_tmp.txt"
#include "../route-a/vita/ra_notify/src/ra_api.c"

/* ---------------------------------------------------------- the harness */

static int g_fail;

static void ok(int cond, const char *what)
{
	printf("  %s %s\n", cond ? "ok  " : "FAIL", what);
	if (!cond)
		g_fail++;
}

static void reset(void)
{
	memset(g_user, 0, sizeof(g_user));
	memset(g_token, 0, sizeof(g_token));
	memset(g_pass, 0, sizeof(g_pass));
	g_submit = 0;
	g_hardcore = 0;
	g_loaded = 0;
	g_logn = 0;
	g_log[0] = '\0';
	g_last_body[0] = '\0';
	g_posts = 0;
	g_login_ok = 1;
	g_award_reply = NULL;
	g_headers = NULL;
	g_last_max_read = -999;
	g_award_status = 200;
	g_unlocks_reply = NULL;
	g_unlocks_status = 200;
	g_gameid_reply = NULL;
	g_gameid_status = 200;
	g_dl_body[0] = '\0';
	g_dl_path[0] = '\0';
	g_dl_calls = 0;
	g_dl_ok = 1;
	g_dl_gzip = 1;
	/* The unlock list is module state and survives load_auth(), so it has to be
	 * cleared here or one case would drag in the previous one's list. */
	g_unlocks = 1;
	g_unl_games = 0;
	memset(g_unl_game, 0, sizeof(g_unl_game));
	memset(g_unl_count, 0, sizeof(g_unl_count));
	remove(AUTH_PATH);
}

static void put(const char *text)
{
	FILE *f = fopen(AUTH_PATH, "wb");
	fwrite(text, 1, strlen(text), f);
	fclose(f);
}

static char *slurp(const char *path, int *len)
{
	static char buf[8192];
	FILE *f = fopen(path, "rb");
	int n;
	if (!f)
		return NULL;
	n = (int)fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = '\0';
	if (len)
		*len = n;
	return buf;
}

int main(int argc, char **argv)
{
	/*
	 * Standalone mode:  ./auth_test <patch.json> <out.rp>
	 *
	 * Extracts the rich presence script from a real JSON and exits. It exists so
	 * the extraction can be checked against the real 226 KB of r=patch, which is
	 * not versioned (it is RetroAchievements' data), by comparing the result
	 * against Python's json.loads(). The cases below cover the logic; this covers
	 * "and with the real file too".
	 */
	if (argc == 3) {
		int r = ra_api_json_to_rp(argv[1], argv[2]);

		printf("%s\n", r ? "extracted" : "no script");
		return r ? 0 : 1;
	}
	(void)argv;

	int rc;

	/* ------------------------------------------------------------------
	 * 1. THE FILE THAT ACTUALLY SHIPS.
	 *
	 * Not a copy: dist/ra_psp_auth.txt.EXAMPLE read from disk. If someone
	 * rewrites the example and breaks the format, this says so. It is the case
	 * that failed with the 511-byte reader.
	 * ------------------------------------------------------------------ */
	printf("1. dist/ra_psp_auth.txt.EXAMPLE exactly as it ships\n");
	{
		int n = 0;
		char *ej = slurp("../dist/ra_psp_auth.txt.EXAMPLE", &n);

		if (!ej) {
			printf("  FAIL could not read the example\n");
			g_fail++;
		} else {
			reset();
			put(ej);
			printf("  (the example is %d bytes; the old reader read 511)\n", n);
			ok(n > 600, "the example is longer than a single sceIoRead");

			/* No token, with a password: the example triggers the login. */
			rc = ra_api_load_auth();
			ok(strcmp(g_user, "YOUR_USERNAME") == 0, "user= comes from the end of the file");
			ok(g_posts == 1, "a token was requested with the example's password");
			ok(strstr(g_last_body, "r=login2") != NULL, "the request is login2");
			ok(strstr(g_last_body, "u=YOUR_USERNAME") != NULL, "it carries the user");
			ok(strstr(g_last_body, "p=YOUR_PASSWORD") != NULL, "it carries the password");
			ok(g_submit == 1, "the example ships with submit=1: it DOES report");
			ok(g_hardcore == 0, "hardcore=0");
			/* Against the file's text and not against g_unlocks: reset() already
			 * leaves the default at 1, so looking at the variable would not tell
			 * an example that documents the setting from one that lost it. */
			ok(strstr(ej, "\nunlocks=1") != NULL,
			   "the example carries the unlocks= setting, set and documented");
			ok(rc == 1, "usable credentials after the login");
		}
	}

	/* ------------------------------------------------------------------
	 * 2. The whole cycle: password -> token -> the file is rewritten.
	 * ------------------------------------------------------------------ */
	printf("2. the password is swapped for the token on disk\n");
	reset();
	put("user=Bakke\npassword=secreto-en-claro\nsubmit=1\nhardcore=0\n");
	rc = ra_api_load_auth();
	ok(rc == 1, "loads correctly");
	ok(strcmp(g_token, "AbCd1234EfGh5678") == 0, "token extracted from the JSON");
	ok(g_pass[0] == '\0', "the password was wiped from memory");
	ok(ra_api_submit_enabled(), "submit=1 enables reporting");
	{
		char *f = slurp(AUTH_PATH, NULL);
		ok(f != NULL, "the file was rewritten");
		/* "\npassword=" and not plain "password": the generated header EXPLAINS
		 * how to put a password back, so the word appears inside comments. What
		 * must not remain is an active setting. */
		ok(f && strstr(f, "\npassword=") == NULL, "there is no active password line left");
		ok(f && strncmp(f, "password=", 9) != 0, "nor on the first line");
		ok(f && strstr(f, "secreto-en-claro") == NULL, "the password is not on disk");
		ok(f && strstr(f, "token=AbCd1234EfGh5678\n") != NULL,
		   "the token is WHOLE and has its newline (not truncated)");
		ok(f && strstr(f, "user=Bakke\n") != NULL, "the user was preserved");
		ok(f && strstr(f, "submit=1\n") != NULL, "submit was preserved");
		ok(f && strstr(f, "hardcore=0\n") != NULL, "hardcore was preserved");
	}
	ok(strstr(g_log, "secreto-en-claro") == NULL, "the password does not appear in the log");
	ok(strstr(g_log, "AbCd1234EfGh5678") == NULL, "the token does not appear in the log");

	/* And the rewritten file has to be readable again. A broken round trip here
	 * leaves the account without credentials on the next boot, which is the
	 * failure rewrite_auth()'s size check avoids. */
	printf("3. the generated file is re-read without logging in again\n");
	{
		char *generated = slurp(AUTH_PATH, NULL);
		char keep[2048];
		snprintf(keep, sizeof(keep), "%s", generated ? generated : "");
		reset();
		put(keep);
		rc = ra_api_load_auth();
		ok(rc == 1, "loads correctly from the generated file");
		ok(strcmp(g_user, "Bakke") == 0, "user");
		ok(strcmp(g_token, "AbCd1234EfGh5678") == 0, "token");
		ok(g_submit == 1 && g_hardcore == 0, "settings");
		ok(g_posts == 0, "NO second login: there is a token already");
		/* The check from case 2 that really matters: the generated file supplies
		 * no password at all, not even from its comments. */
		ok(g_pass[0] == '\0', "the generated file carries no password whatsoever");
	}

	/* ------------------------------------------------------------------
	 * 4. Failed login: the file is NOT touched.
	 *
	 * If it were rewritten before knowing the login works, a user who mistypes
	 * their password is left with neither password nor token.
	 * ------------------------------------------------------------------ */
	printf("4. login rejected: the file is left as it was\n");
	reset();
	g_login_ok = 0;
	put("user=Bakke\npassword=mal\n");
	rc = ra_api_load_auth();
	ok(rc == 0, "no usable credentials");
	ok(!ra_api_submit_enabled(), "nothing is reported");
	{
		char *f = slurp(AUTH_PATH, NULL);
		ok(f && strstr(f, "password=mal") != NULL,
		   "the password is still in the file so it can be corrected");
	}
	ok(strstr(g_log, "login2 failed") != NULL, "the failure is logged");

	/* ------------------------------------------------------------------
	 * 5. The token wins if both are present. There is no reason to send the
	 *    password over the network when a token already exists.
	 * ------------------------------------------------------------------ */
	printf("5. token and password at once: the token wins\n");
	reset();
	put("user=Bakke\ntoken=YaTengoUnToken1\npassword=no-hace-falta\n");
	rc = ra_api_load_auth();
	ok(rc == 1, "loads correctly");
	ok(g_posts == 0, "the password was not sent over the network");
	ok(strcmp(g_token, "YaTengoUnToken1") == 0, "the file's token was used");
	ok(g_pass[0] == '\0', "the password was wiped from memory all the same");

	/* ------------------------------------------------------------------
	 * 6. Spaces around the `=`. An invisible space after the password gives a
	 *    failed login that looks like a typo.
	 * ------------------------------------------------------------------ */
	printf("6. spaces around the =\n");
	reset();
	put("  user  =  Bakke  \n\ttoken\t=\tConEspacios123\t\nsubmit = 1\n");
	rc = ra_api_load_auth();
	ok(strcmp(g_user, "Bakke") == 0, "user with the spaces trimmed");
	ok(strcmp(g_token, "ConEspacios123") == 0, "token with the spaces trimmed");
	ok(g_submit == 1, "submit with spaces");

	/* ------------------------------------------------------------------
	 * 7. A line that crosses an sceIoRead boundary.
	 *
	 * The reader works in 256-byte chunks and assembles lines by hand. If the
	 * cut split a line, this would see it: the padding is sized so `token=`
	 * starts just before byte 256.
	 * ------------------------------------------------------------------ */
	printf("7. a line split by a read chunk boundary\n");
	{
		char big[1024];
		int n = 0, i;

		reset();
		n += snprintf(big + n, sizeof(big) - n, "user=Bakke\n");
		for (i = 0; i < 4; i++)   /* 4 comments of ~60 = ~240 bytes */
			n += snprintf(big + n, sizeof(big) - n,
				      "# comment padding to push this line further %d..\n", i);
		printf("  (token= starts at byte %d; the chunks are 256)\n", n);
		ok(n < 256 && n > 200, "token= straddles the first cut");
		snprintf(big + n, sizeof(big) - n, "token=PartidoPorLaMitad\nsubmit=1\n");
		put(big);

		rc = ra_api_load_auth();
		ok(strcmp(g_token, "PartidoPorLaMitad") == 0, "the token was read whole");
		ok(strcmp(g_user, "Bakke") == 0, "so was the user");
		ok(g_submit == 1, "and what came after it");
	}

	/* ------------------------------------------------------------------
	 * 8. Last line with no trailing newline, and a file with no credentials.
	 * ------------------------------------------------------------------ */
	printf("8. format edges\n");
	reset();
	put("user=Bakke\ntoken=SinSaltoFinal01");   /* no trailing '\n' */
	rc = ra_api_load_auth();
	ok(strcmp(g_token, "SinSaltoFinal01") == 0, "the last line with no newline parses");

	reset();
	put("# comments only\n\n   \n");
	rc = ra_api_load_auth();
	ok(rc == 0, "a file of nothing but comments gives no credentials");
	ok(g_posts == 0, "and sends nothing over the network");
	ok(strstr(g_log, "line ignored") == NULL,
	   "comments and blank lines generate no noise");

	reset();
	put("this is not key=value\n");
	/* Note: 'this is not key' DOES have an '=', so it parses as an unknown key
	 * and is ignored silently. The complaint is for lines with no '='. */
	put("a stray line with no equals\n");
	rc = ra_api_load_auth();
	ok(strstr(g_log, "line ignored") != NULL,
	   "a line that is not key=value is reported rather than swallowed");

	/* ------------------------------------------------------------------
	 * 9. No file: the default state, and it is the right one.
	 * ------------------------------------------------------------------ */
	printf("9. no credentials file\n");
	reset();
	rc = ra_api_load_auth();
	ok(rc == 0, "no credentials");
	ok(!ra_api_submit_enabled(), "nothing is reported");
	ok(ra_api_award(1234) == 0, "award() does nothing without credentials");
	ok(g_posts == 0, "and does not touch the network");

	/* ------------------------------------------------------------------
	 * 10. THE UNLOCK REQUEST.
	 *
	 * This is the only one in the project that WRITES to the real account, and
	 * it cannot be rehearsed against the server without really writing. So it is
	 * checked here, against what rcheevos sends -- read from
	 * rc_api_runtime.c:628 and rc_api_common.c:1352 of the vendored commit, not
	 * remembered:
	 *
	 *     r=awardachievement  u=<user>  t=<token>  a=<id>  h=<0|1>  v=<sig>
	 *     sig = MD5("<id>" + "<user>" + "<0|1>")
	 *
	 * `m` (game hash) and `o` (seconds since the unlock) are optional and are
	 * NOT sent; the signature rcheevos computes without `o` is the one above.
	 * ------------------------------------------------------------------ */
	printf("10. the unlock request\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\nhardcore=0\n");
	ra_api_load_auth();
	g_posts = 0;
	ok(ra_api_award(172692) == 1, "HTTP 200 -> 1");
	ok(g_posts == 1, "a single request");
	ok(strstr(g_last_body, "r=awardachievement") != NULL, "r=awardachievement");
	ok(strstr(g_last_body, "u=Bakke") != NULL, "u=<user>");
	ok(strstr(g_last_body, "t=TokenDePrueba01") != NULL, "t=<token>");
	ok(strstr(g_last_body, "a=172692") != NULL, "a=<id>");
	ok(strstr(g_last_body, "h=0") != NULL, "h=0 (softcore)");
	ok(strstr(g_last_body, "&m=") == NULL, "no m= (game hash), like rcheevos with no hash");
	ok(strstr(g_last_body, "&o=") == NULL, "no o= (seconds), which would change the signature");
	/* MD5("172692" "Bakke" "0") computed with python hashlib, not with the same
	 * md5.c the code uses: if both were wrong, they would agree. */
	ok(strstr(g_last_body, "v=9d1cbe95214c39986262a614b3c85948") != NULL,
	   "v=<sig> matches an MD5 computed elsewhere");

	printf("11. the same request in hardcore\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\nhardcore=1\n");
	ra_api_load_auth();
	ra_api_award(172692);
	ok(strstr(g_last_body, "h=1") != NULL, "h=1");
	ok(strstr(g_last_body, "v=c6e8a486d93826f3e5cc6a34a1e64bd0") != NULL,
	   "the signature changes with hardcore, and matches the outside one");

	/* ------------------------------------------------------------------
	 * 12. THE READ CAP, which is the fix for the banner failure.
	 *
	 * Measured on hardware: receiving more than ~256 bytes in one transaction
	 * breaks SceNotificationUtil for the whole process and does not recover until
	 * reboot. 16 bytes is safe, and eight 16-byte transactions in a row are too.
	 *
	 * That is why the unlock path must NOT ask for the whole response. It is a
	 * requirement invisible when reading the code -- asking for more gives no
	 * error, it gives a console with no notifications -- so it is checked.
	 *
	 * ("User already has..." is SUCCESS, not failure -- rcheevos says so at
	 * rc_api_runtime.c:706 -- but with the status line only we cannot tell it
	 * from an accepted unlock, and both are success.)
	 * ------------------------------------------------------------------ */
	printf("12. the unlock reads ONLY the status line\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	ra_api_award(172692);
	ok(g_last_max_read == 16, "award asks for a 16-byte cap");
	ok(g_last_max_read != 0, "and does NOT ask for the whole response (0 would break the banners)");
	ok(g_last_max_read > 12, "the cap covers \"HTTP/1.1 200\", which is 12 bytes");

	printf("13. the login DOES read it all, and says so\n");
	reset();
	put("user=Bakke\npassword=secreto\nsubmit=1\n");
	ra_api_load_auth();
	ok(g_last_max_read == 0, "login2 asks for the whole response: the token is in the body");
	ok(strstr(g_log, "banners will be lost") != NULL,
	   "and the log warns what it costs instead of staying quiet");
	ok(strcmp(g_token, "AbCd1234EfGh5678") == 0, "the token is extracted all the same");

	/* ------------------------------------------------------------------
	 * 14. With no body, the decision is made on the HTTP code.
	 * ------------------------------------------------------------------ */
	printf("14. success and failure are decided by the HTTP code\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	g_headers = CF_HEADERS;
	ok(ra_api_award(172692) == 1, "200 -> success");
	ok(strstr(g_log, "HTTP 200") != NULL, "and the log says so");
	ok(strstr(g_log, "cannot be told") != NULL,
	   "and admits what it does NOT know: accepted or already-had-it");

	/* What the HTTP code DOES distinguish. RA returns 401 when the credentials
	 * are no good: an early connectivity test got exactly that with no token. */
	g_logn = 0; g_log[0] = '\0';
	g_award_status = 401;
	ok(ra_api_award(172692) == 0, "401 -> failure, not success");
	ok(strstr(g_log, "REJECTED") != NULL, "and the log says so plainly");

	g_logn = 0; g_log[0] = '\0';
	g_award_status = 500;
	ok(ra_api_award(172692) == 0, "500 -> failure");

	/* Transport failure: there is not even a code. It is distinguished from a
	 * server rejection, because the place to look is a different one. */
	g_logn = 0; g_log[0] = '\0';
	g_award_status = -3;
	ok(ra_api_award(172692) == 0, "no response -> failure");
	/*
	 * The assertion has to look at what the rejection line CLAIMS, not merely
	 * that the word "transport" appears somewhere: it already appears on the
	 * previous line ("HTTP 0 (transport failure)"), so searching for it proved
	 * nothing. What must not happen is saying the server answered when it did
	 * not: that sends you to inspect the response of a server that never spoke.
	 */
	ok(strstr(g_log, "the server answered") == NULL,
	   "with no response it does NOT say the server answered");
	ok(strstr(g_log, "transport") != NULL, "and the transport is named");

	/* ------------------------------------------------------------------
	 * 15. CLOUDFLARE'S HEADERS IN FRONT, IN THE LOGIN.
	 *
	 * This is the first real unlock's case: the server returned 200 and the
	 * achievement DID go in -- verified with r=unlocks -- but the log spat out
	 * the `Nel:` header instead of the body, because the code looked for the
	 * response's first '{' and that header IS a JSON object.
	 *
	 * The unlock no longer reads the body, so the place where that bug can still
	 * bite is the LOGIN, which does read it to extract the token. This tests it
	 * there, which is where the risk lives today.
	 * ------------------------------------------------------------------ */
	printf("15. Cloudflare headers in front of the body, in the login\n");
	reset();
	g_headers = CF_HEADERS;
	printf("  (these headers are %d bytes, and `Nel:` has a '{' inside)\n",
	       (int)strlen(CF_HEADERS));
	put("user=Bakke\npassword=secreto\nsubmit=1\n");
	ok(ra_api_load_auth() == 1, "the login works with the headers in front");
	ok(strcmp(g_token, "AbCd1234EfGh5678") == 0,
	   "the token comes from the BODY, not from a header");
	ok(strstr(g_log, "AbCd1234EfGh5678") == NULL, "and does not appear in the log");

	printf("16. ra_net_body on odd cases\n");
	ok(strcmp(ra_net_body("HTTP/1.1 200 OK\r\nA: b\r\n\r\nbody"), "body") == 0,
	   "ordinary headers");
	ok(strcmp(ra_net_body("no headers"), "no headers") == 0,
	   "no separator: returns everything, not NULL");
	ok(strcmp(ra_net_body("A: b\r\n\r\n"), "") == 0, "empty body");
	ok(strcmp(ra_net_body("A: b\r\n\r"), "A: b\r\n\r") == 0,
	   "separator cut right at the end: nothing is read past the buffer");

	/* ------------------------------------------------------------------
	 * 17. SESSION: startsession and ping.
	 *
	 * The shape comes from the vendored rcheevos commit, read there:
	 *   r=startsession  u  t  g  l    (rc_api_user.c:120)
	 *   r=ping          u  t  g       (rc_api_runtime.c:567)
	 *
	 * `h` and `m` only go when there is a game hash. Here identification is by
	 * disc ID and there is no hash, so they are omitted -- exactly as rcheevos
	 * does when game_hash is empty. Sending them with invented values would be
	 * telling the server something we do not know.
	 * ------------------------------------------------------------------ */
	printf("17. startsession and ping\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();

	g_posts = 0;
	ok(ra_api_start_session(3582) == 1, "startsession with 200 -> success");
	ok(strstr(g_last_body, "r=startsession") != NULL, "r=startsession");
	ok(strstr(g_last_body, "u=Bakke") != NULL, "it carries the user");
	ok(strstr(g_last_body, "t=TokenDePrueba01") != NULL, "it carries the token");
	ok(strstr(g_last_body, "g=3582") != NULL, "g=<RA id>, not the disc ID");
	ok(strstr(g_last_body, "l=") != NULL, "l=<client version>");
	ok(strstr(g_last_body, "rcheevos") == NULL,
	   "and it does NOT pass itself off as rcheevos");
	ok(strstr(g_last_body, "&h=") == NULL, "no h= (only sent with a hash)");
	ok(strstr(g_last_body, "&m=") == NULL, "no m= (only sent with a hash)");
	ok(g_last_max_read == 16, "reads only the status line");

	ok(ra_api_ping(3582) == 1, "ping with 200 -> success");
	ok(strstr(g_last_body, "r=ping") != NULL, "r=ping");
	ok(strstr(g_last_body, "g=3582") != NULL, "with the same id");
	ok(strstr(g_last_body, "l=") == NULL, "the ping does NOT carry l=, like rcheevos");

	/* With no id there is no session to open, and it says why. */
	g_posts = 0;
	g_logn = 0; g_log[0] = '\0';
	ok(ra_api_start_session(0) == 0, "id 0 -> no session opened");
	ok(g_posts == 0, "and nothing is sent over the network");
	ok(strstr(g_log, "`game` line") != NULL,
	   "the log says how to fix it: regenerate the set");

	/* With submission off, presence is not announced either. It is the same gate
	 * as the unlocks: if the user does not want to talk to the server, we do not
	 * talk to the server at all. */
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=0\n");
	ra_api_load_auth();
	ok(ra_api_start_session(3582) == 0, "submit=0 -> no session opened");
	ok(ra_api_ping(3582) == 0, "submit=0 -> no ping");
	ok(g_posts == 0, "and nothing is sent");

	printf("18. the ping cadence is rcheevos'\n");
	/* Not picked by eye: rc_client.c:1899 schedules the first at 30 s and
	 * rc_client.c:5771 reschedules it every 120 s. If someone changes them
	 * without looking, this says so. */
	ok(RA_API_PING_FIRST_S == 30, "first ping at 30 s");
	ok(RA_API_PING_EVERY_S == 120, "and every 120 s after that");

	/* ------------------------------------------------------------------
	 * 19. THE UNLOCKS YOU ALREADY HAVE.
	 *
	 * This is what keeps an achievement you already earned from raising another
	 * banner on a replay. The shape comes from rcheevos:
	 *
	 *     r=unlocks  u  t  g=<RA id>  h=<0|1>
	 *     -> {"Success":true,"GameID":...,"UserUnlocks":[...]}
	 *
	 * And unlike the unlock, this one DOES read the whole response: the body is
	 * ~77 bytes but sits behind ~830 of Cloudflare headers, so there is no way to
	 * reach it with a small cap. That is why it is requested at startup and not
	 * with the game running (see ra_api.h).
	 * ------------------------------------------------------------------ */
	printf("19. r=unlocks: the request and what is remembered\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	g_posts = 0;
	ok(ra_api_unlocks_enabled() == 1, "on by default, with nothing set");
	ok(ra_api_fetch_unlocks(3582) == 1, "the request was accepted");
	ok(g_posts == 1, "a single request");
	ok(strstr(g_last_body, "r=unlocks") != NULL, "r=unlocks");
	ok(strstr(g_last_body, "u=Bakke") != NULL, "u=<user>");
	ok(strstr(g_last_body, "t=TokenDePrueba01") != NULL, "t=<token>");
	ok(strstr(g_last_body, "g=3582") != NULL, "g=<RA id>, not the disc ID");
	ok(strstr(g_last_body, "h=0") != NULL, "h=<0|1>, the mode");
	ok(g_last_max_read == 0, "reads the WHOLE response: the body is behind the headers");

	ok(ra_api_already_unlocked(3582, 172692) == 1, "the first in the list");
	ok(ra_api_already_unlocked(3582, 101000001) == 1,
	   "and the last: it read up to the ']', not just the first");
	ok(ra_api_already_unlocked(3582, 999999) == 0, "one that is not in the list");
	ok(ra_api_already_unlocked(18080, 172692) == 0,
	   "the same achievement in ANOTHER game is not filtered: the list is per game");
	ok(strstr(g_log, "you already had 3 achievements") != NULL, "the log says how many");

	/* ------------------------------------------------------------------
	 * 20. With Cloudflare's headers in front.
	 *
	 * This is the real situation: the body is ~77 bytes at the end of ~830 of
	 * headers.
	 *
	 * HONESTY ABOUT WHAT THIS CASE PROVES. The `ra_net_body()` in
	 * ra_api_fetch_unlocks() is DEFENSIVE, not essential: removing it and
	 * searching the raw response passes this case too, checked by mutating it.
	 * The reason is that the key searched for is `"UserUnlocks":[`, which no
	 * header contains -- unlike the login, where the first '{' was searched for
	 * and `Nel:` IS a JSON object, which is the bug that did bite (case 15).
	 *
	 * It stays because parsing the body and not the response is the right thing
	 * and costs one call, but what this case demonstrates is the other thing:
	 * that 830 bytes of headers in front do not get in the way.
	 * ------------------------------------------------------------------ */
	printf("20. unlocks with Cloudflare's headers in front\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	g_headers = CF_HEADERS;
	ok(ra_api_fetch_unlocks(3582) == 1, "the body is found behind the headers");
	ok(ra_api_already_unlocked(3582, 172692) == 1, "and parses the same");

	/* ------------------------------------------------------------------
	 * 21. `unlocks=0`: the escape hatch.
	 *
	 * It exists because "reading large at startup is safe" is a hypothesis
	 * supported by two observations of the login, not a purpose-built experiment
	 * (docs/devlog/12-open-items.md). If on some console it turns out to break
	 * the banners, this switches it off and all that is lost is the filter.
	 * ------------------------------------------------------------------ */
	printf("21. unlocks=0 does not touch the network\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\nunlocks=0\n");
	ra_api_load_auth();
	g_posts = 0;
	ok(ra_api_unlocks_enabled() == 0, "the setting was read");
	ok(ra_api_fetch_unlocks(3582) == 0, "nothing is requested");
	ok(g_posts == 0, "and the network is NOT touched: that is the point of the setting");
	ok(ra_api_already_unlocked(3582, 172692) == 0, "with no list, nothing is filtered");
	/* And switching off the filter must not switch off the unlocks. */
	ok(ra_api_submit_enabled() == 1, "submit stays on: they are independent settings");

	/* The file is rewritten on the password path, and if that rewrite ate
	 * `unlocks=0` the next boot would read large again against the user's
	 * wishes. */
	printf("22. the rewrite preserves unlocks=0\n");
	reset();
	put("user=Bakke\npassword=secreto\nsubmit=1\nunlocks=0\n");
	ra_api_load_auth();
	{
		char *f = slurp(AUTH_PATH, NULL);
		ok(f && strstr(f, "unlocks=0\n") != NULL, "still in the generated file");
		ok(f && strstr(f, "unlocks=1\n") == NULL, "and was not swapped for the default");
	}
	/* And re-reading it has to give the same, not the default. */
	{
		char *generated = slurp(AUTH_PATH, NULL);
		char keep[2048];
		snprintf(keep, sizeof(keep), "%s", generated ? generated : "");
		reset();
		put(keep);
		ra_api_load_auth();
		ok(ra_api_unlocks_enabled() == 0, "and on re-read it is still off");
	}

	/* ------------------------------------------------------------------
	 * 23. When the request goes wrong: you play without a filter, nothing breaks.
	 *
	 * The filter is a convenience. If it fails, the worst that happens is one
	 * banner too many; what must NOT happen is achievements going unreported.
	 * ------------------------------------------------------------------ */
	printf("23. unlocks failures: no filter, but no harm\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	g_unlocks_status = 401;
	ok(ra_api_fetch_unlocks(3582) == 0, "401 -> no list");
	ok(strstr(g_log, "Playing without a filter") != NULL, "and the log says so");
	ok(ra_api_already_unlocked(3582, 172692) == 0,
	   "an achievement you DID have is not filtered: better one banner too many than one report too few");

	g_logn = 0; g_log[0] = '\0';
	g_unlocks_status = 200;
	g_unlocks_reply = "{\"Success\":true,\"GameID\":3582}";
	ok(ra_api_fetch_unlocks(3583) == 0, "body with no UserUnlocks -> no list");
	ok(strstr(g_log, "no UserUnlocks") != NULL, "and it is recorded as-is");

	g_logn = 0; g_log[0] = '\0';
	g_posts = 0;
	ok(ra_api_fetch_unlocks(0) == 0, "id 0 -> nothing is requested");
	ok(g_posts == 0, "and the network is not touched");

	/* Empty list: it is what a freshly installed game answers. It is not a
	 * failure and has to be recorded as a list, not as an absence. */
	g_logn = 0; g_log[0] = '\0';
	g_unlocks_reply = "{\"Success\":true,\"GameID\":9,\"UserUnlocks\":[]}";
	ok(ra_api_fetch_unlocks(9) == 1, "an empty list is a valid response");
	ok(ra_api_already_unlocked(9, 1) == 0, "and filters nothing");

	/* ------------------------------------------------------------------
	 * 24. Requesting the same game twice does not duplicate.
	 *
	 * It genuinely happens: two set files from different regions (ULUS and ULES)
	 * can carry the same RA id, and the folder walk requests both.
	 * ------------------------------------------------------------------ */
	printf("24. requesting the same game twice\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	ra_api_fetch_unlocks(3582);
	ra_api_fetch_unlocks(3582);
	ok(g_unl_games == 1, "one slot, not two");
	ok(g_unl_count[0] == 3, "and three achievements, not six");
	ok(ra_api_already_unlocked(3582, 172692) == 1, "still filtering");

	/* ------------------------------------------------------------------
	 * 25. The caps: they are reported instead of overflowing silently.
	 * ------------------------------------------------------------------ */
	printf("25. more games and more achievements than fit\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	{
		int i;
		for (i = 0; i < RA_API_UNLOCK_GAMES; i++)
			ok(ra_api_fetch_unlocks(1000 + i) == 1, "fits");
		g_logn = 0; g_log[0] = '\0';
		ok(ra_api_fetch_unlocks(2000) == 0, "the next one no longer fits");
		ok(strstr(g_log, "no more fit") != NULL, "and it is said, not swallowed");
		/* And the ones that did fit still work: the cap does not corrupt them. */
		ok(ra_api_already_unlocked(1000, 172692) == 1, "the first is still whole");
		ok(ra_api_already_unlocked(2000, 172692) == 0, "the one that did not fit does not filter");
	}

	{
		/* A set with more unlocks than the per-game cap. */
		static char muchos[8192];
		int n = 0, i;

		reset();
		put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
		ra_api_load_auth();
		n += snprintf(muchos + n, sizeof(muchos) - n,
			      "{\"Success\":true,\"GameID\":7,\"UserUnlocks\":[");
		for (i = 0; i < RA_API_UNLOCK_PER_GAME + 20; i++)
			n += snprintf(muchos + n, sizeof(muchos) - n, "%s%d",
				      i ? "," : "", 500000 + i);
		snprintf(muchos + n, sizeof(muchos) - n, "]}");
		g_unlocks_reply = muchos;

		ok(ra_api_fetch_unlocks(7) == 1, "what fits is stored");
		ok(g_unl_count[0] == RA_API_UNLOCK_PER_GAME, "exactly the cap, not one more");
		ok(strstr(g_log, "more unlocks than fit") != NULL, "and it is reported");
		ok(ra_api_already_unlocked(7, 500000) == 1, "the first ones are filtered");
		ok(ra_api_already_unlocked(7, 500000 + RA_API_UNLOCK_PER_GAME + 10) == 0,
		   "the ones that did not fit are not, and that only costs one banner too many");
	}

	/* ------------------------------------------------------------------
	 * 26. WHAT YOU UNLOCK YOURSELF, IN THE SAME SESSION.
	 *
	 * The startup list is a SNAPSHOT. This is what happened in the first console
	 * test, exactly:
	 *
	 *   the Vita boots -> the list is requested (still without the achievement)
	 *   you play, the achievement fires, banner and report. Correct.
	 *   you quit to the XMB and come back in
	 *   the game fires it again -> the snapshot is stale -> REPEATED BANNER
	 *
	 * Fixed with no network: record the unlock when the server accepts it.
	 * ------------------------------------------------------------------ */
	printf("26. an achievement unlocked this session does not repeat\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	/* The startup snapshot, like the real one: only the server's warning, which
	 * the PSP side does not even load. I.e. an empty filter in practice. */
	g_unlocks_reply = "{\"Success\":true,\"GameID\":3582,\"UserUnlocks\":[101000001]}";
	ra_api_fetch_unlocks(3582);
	ok(ra_api_already_unlocked(3582, 172692) == 0,
	   "before earning it, it is not in the snapshot and the banner shows: that is correct");

	ok(ra_api_award(172692) == 1, "it is earned and the server accepts it");
	ra_api_remember_unlock(3582, 172692);
	ok(ra_api_already_unlocked(3582, 172692) == 1,
	   "and NOW it is: restarting the game no longer repeats it");
	ok(ra_api_already_unlocked(3582, 172693) == 0, "without touching the others");
	ok(ra_api_already_unlocked(18080, 172692) == 0, "nor another game's");

	/* Repeating it does not duplicate: the mailbox can deliver the same line
	 * twice. */
	ra_api_remember_unlock(3582, 172692);
	ra_api_remember_unlock(3582, 172692);
	ok(g_unl_count[0] == 2, "recording the same thing twice does not grow the list");

	/* A game with no snapshot: a slot has to be opened for it anyway. */
	ok(g_unl_games == 1, "to start with, only the snapshot's game");
	ra_api_remember_unlock(18080, 55555);
	ok(ra_api_already_unlocked(18080, 55555) == 1,
	   "it is recorded even though that game's list was never requested");

	printf("27. remember_unlock: edges and settings\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	g_posts = 0;
	ra_api_remember_unlock(0, 172692);
	ok(g_unl_games == 0, "with no game id nothing is recorded");
	ra_api_remember_unlock(3582, 0);
	ok(g_unl_games == 0, "nor with no achievement id");
	ok(g_posts == 0, "and it never touches the network: it is memory and nothing else");

	/* `unlocks=0` switches off REQUESTING the list, which is the risky part.
	 * Remembering what has already been celebrated costs no network, so it keeps
	 * working -- and with the setting off that is the only thing preventing the
	 * repeated banner. */
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\nunlocks=0\n");
	ra_api_load_auth();
	g_posts = 0;
	ok(ra_api_fetch_unlocks(3582) == 0, "with unlocks=0 the list is not requested");
	ra_api_remember_unlock(3582, 172692);
	ok(g_posts == 0, "and recording still does not touch the network");
	ok(ra_api_already_unlocked(3582, 172692) == 1,
	   "but it IS remembered: unlocks=0 switches off the request, not the memory");

	/* And the per-game cap: when full, it warns instead of writing past it. */
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	{
		int i;
		for (i = 0; i < RA_API_UNLOCK_PER_GAME; i++)
			ra_api_remember_unlock(3582, 900000 + i);
		ok(g_unl_count[0] == RA_API_UNLOCK_PER_GAME, "it filled up exactly");
		g_logn = 0; g_log[0] = '\0';
		ra_api_remember_unlock(3582, 1);
		ok(g_unl_count[0] == RA_API_UNLOCK_PER_GAME, "and does not exceed the cap");
		ok(strstr(g_log, "no room to remember") != NULL, "warning, not silently");
		ok(ra_api_already_unlocked(3582, 900000) == 1, "what came before is still whole");
	}

	/* ------------------------------------------------------------------
	 * 28. DOWNLOADING THE SET WITH NO PC: r=gameid and r=patch.
	 *
	 * The hash is computed by the PSP side -- md5(PARAM.SFO ++ EBOOT.BIN), see
	 * src/rahash.h -- and is verified on hardware with two games. What is tested
	 * here is the Vita's part: the shape of both requests and the gates that
	 * protect them.
	 * ------------------------------------------------------------------ */
	printf("28. r=gameid: from the hash to the game\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	g_posts = 0;
	ok(ra_api_resolve_game("4e7ff49beb64ecb8d59f8b4e881af6e8") == 3582,
	   "Mega Man's real hash -> 3582");
	ok(g_posts == 1, "a single request");
	ok(strstr(g_last_body, "r=gameid") != NULL, "r=gameid");
	ok(strstr(g_last_body, "m=4e7ff49beb64ecb8d59f8b4e881af6e8") != NULL,
	   "m=<hash>");
	/*
	 * WITHOUT credentials, and not by oversight: rcheevos sends r=gameid with no
	 * user and no token (rc_api_init_resolve_hash_request). It is a public
	 * hash-to-game lookup, and sending the token would be handing it to
	 * something that does not need it.
	 */
	ok(strstr(g_last_body, "u=") == NULL, "no user: it is a public lookup");
	ok(strstr(g_last_body, "t=") == NULL, "and no token, as rcheevos does");
	ok(g_last_max_read == 0, "reads it all: the id is in the body, behind the headers");

	/* A hash RA does not know: it answers GameID 0. That is not a network error,
	 * it is "this dump is not on RetroAchievements". */
	g_gameid_reply = "{\"Success\":true,\"GameID\":0}";
	ok(ra_api_resolve_game("00000000000000000000000000000000") == 0,
	   "an unknown hash -> 0, not an invented id");

	g_gameid_reply = NULL;
	g_gameid_status = 401;
	ok(ra_api_resolve_game("4e7ff49beb64ecb8d59f8b4e881af6e8") == 0,
	   "an HTTP failure -> 0");

	g_gameid_status = 200;
	g_posts = 0;
	ok(ra_api_resolve_game("") == 0, "with no hash nothing is requested");
	ok(g_posts == 0, "and the network is not touched");

	printf("29. r=patch: the large download\n");
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	ok(ra_api_download_patch(3582, "dl_test.JSON") == 1,
	   "a complete download -> 1");
	ok(g_dl_calls == 1, "a single download");
	ok(strstr(g_dl_body, "r=patch") != NULL, "r=patch");
	ok(strstr(g_dl_body, "g=3582") != NULL, "g=<RA id>");
	/* Unlike gameid, THIS one does carry credentials: without a token RA
	 * answers 401. */
	ok(strstr(g_dl_body, "u=Bakke") != NULL, "u=<user>: r=patch does require it");
	ok(strstr(g_dl_body, "t=TokenDePrueba01") != NULL, "t=<token>");
	/*
	 * The download goes to a `.DL` intermediate and is converted from there,
	 * compressed or not. One path: knowing in advance whether the server will
	 * compress is impossible, and two paths depending on the response would be
	 * two paths to test.
	 */
	ok(strcmp(g_dl_path, "dl_test.JSON.DL") == 0,
	   "it downloads to a .DL intermediate");
	{
		char *j = slurp("dl_test.JSON", NULL);

		ok(j != NULL, "and the final .JSON exists");
		ok(j && strcmp(j, k_gz_json) == 0,
		   "with the gzip INFLATED, byte for byte");
		ok(slurp("dl_test.JSON.DL", NULL) == NULL,
		   "and the intermediate was deleted");
	}

	/* And the uncompressed path, which should not happen but has to work. */
	{
		remove("dl_test.JSON");
		g_dl_gzip = 0;
		g_logn = 0; g_log[0] = '\0';
		ok(ra_api_download_patch(3582, "dl_test.JSON") == 1,
		   "uncompressed works too");
		{
			char *j = slurp("dl_test.JSON", NULL);

			ok(j && strcmp(j, k_gz_json) == 0, "and the JSON comes out the same");
		}
		ok(strstr(g_log, "did NOT compress") != NULL,
		   "and it warns, because it means 226 KB were read");
		g_dl_gzip = 1;
		remove("dl_test.JSON");
	}

	/* A partial download does NOT count as good: an incomplete set loads halfway
	 * and there is no way to see that from the inside. */
	g_dl_ok = 0;
	ok(ra_api_download_patch(3582, "ms0:/RA/X.JSON") == 0,
	   "an incomplete download -> 0, not a half-file accepted as good");

	g_dl_ok = 1;
	g_dl_calls = 0;
	ok(ra_api_download_patch(0, "ms0:/RA/X.JSON") == 0, "with no game id -> 0");
	ok(g_dl_calls == 0, "and nothing is downloaded");

	/* With no credentials there is nothing to attempt, and it is said instead of
	 * letting the server answer an unexplained 401. */
	reset();
	g_dl_calls = 0;
	ok(ra_api_download_patch(3582, "ms0:/RA/X.JSON") == 0,
	   "with no credentials -> 0");
	ok(g_dl_calls == 0, "without touching the network");
	ok(strstr(g_log, "401") != NULL,
	   "and the log explains why, naming the 401 the server would give");

	/* ------------------------------------------------------------------
	 * 30. FROM THE JSON TO THE DEFINITIONS FILE.
	 *
	 * The JSON scanner has its own test, which compares its output against
	 * tools/ra_fetch.py's over the real 226 KB JSON (tests/setjson_test.c). What
	 * is tested here is the FILE layer around it: the two passes, the header, and
	 * that the `game` line ends up where the plugin looks for it.
	 * ------------------------------------------------------------------ */
	printf("30. the JSON becomes the file the plugin reads\n");
	{
		const char *json =
			"{\"Success\":true,\"PatchData\":{\"ID\":3582,"
			"\"Title\":\"Mega Man: Powered Up\","
			"\"Achievements\":["
			"{\"ID\":172692,\"MemAddr\":\"0xHae7676=36\","
			"\"Title\":\"Ach! You Followed Me?!\",\"Flags\":3},"
			"{\"ID\":9,\"MemAddr\":\"0xH1=1\",\"Title\":\"Unofficial\",\"Flags\":5}"
			"],\"Leaderboards\":[]}}";
		FILE *f = fopen("setjson_tmp.json", "wb");
		char *written;
		char before[8192];

		fwrite(json, 1, strlen(json), f);
		fclose(f);
		reset();

		ok(ra_api_json_to_set("setjson_tmp.json", "setjson_tmp.txt",
				     "ULUS10091") == 1, "the conversion succeeds");
		written = slurp("setjson_tmp.txt", NULL);
		ok(written != NULL, "and the file exists");
		if (written) {
			/*
			 * The `game` line has to go in the HEADER, and that is what forces
			 * the two passes: the plugin's reader looks for it in the file's
			 * first 2 KB. Writing it at the end would have saved a read and
			 * broken game detection.
			 */
			ok(strstr(written, "game\t3582\tMega Man: Powered Up\n") != NULL,
			   "the `game` line with the game's id and title");
			ok((size_t)(strstr(written, "game\t3582") - written) < 2048,
			   "and it is in the first 2 KB, which is where the plugin looks");
			ok(strstr(written, "game\t3582") <
			   strstr(written, "cheevo\t172692"),
			   "before the definitions, not after");
			ok(strstr(written,
				  "cheevo\t172692\tAch! You Followed Me?!\t0xHae7676=36\n")
			   != NULL, "the definition, with tabs");
			ok(strstr(written, "cheevo\t9\t") == NULL,
			   "and the unofficial one is absent");
			ok(strstr(written, "ULUS10091") != NULL,
			   "the disc ID is recorded in the header comment");
		}
		ok(strstr(g_log, "1 achievements") != NULL, "the log says how many went in");
		before[0] = '\0';
		if (written) {
			strncpy(before, written, sizeof(before) - 1);
			before[sizeof(before) - 1] = '\0';
		}

		/*
		 * A JSON that is not one: an empty set cannot be accepted as good.
		 *
		 * And this also checks what makes the PSP side's wait SAFE. The PSP side
		 * now waits for this file to appear and loads it as soon as it exists, so
		 * a half-done conversion must leave nothing under the final name. It is
		 * written to `<set>.PART` and renamed at the end; if it fails, the
		 * partial is deleted and whatever was there before is left alone --
		 * destroying a working set over a bad JSON would be trading one problem
		 * for a worse one.
		 */
		f = fopen("setjson_tmp.json", "wb");
		fwrite("not json ok", 1, 11, f);
		fclose(f);
		g_logn = 0; g_log[0] = '\0';
		ok(ra_api_json_to_set("setjson_tmp.json", "setjson_tmp.txt", "X") == 0,
		   "garbage instead of JSON -> 0");
		ok(strstr(g_log, "NOT usable") != NULL, "and it says the file is not usable");
		ok(slurp("setjson_tmp.txt.PART", NULL) == NULL,
		   "the partial is not left lying around");
		{
			/* slurp() returns a static buffer, so the "before" copy has to be
			 * taken before calling it again. */
			char *still = slurp("setjson_tmp.txt", NULL);

			ok(still != NULL && strcmp(still, before) == 0,
			   "and the set that already worked is untouched");
		}

		/* And if the JSON is missing, nothing is invented either. */
		remove("setjson_tmp.json");
		remove("setjson_tmp.txt");
		ok(ra_api_json_to_set("setjson_tmp.json", "setjson_tmp.txt", "X") == 0,
		   "with no JSON -> 0");
		ok(slurp("setjson_tmp.txt", NULL) == NULL,
		   "and no empty file appears under the final name: the PSP side would "
		   "be waiting for it and would load it");

		remove("setjson_tmp.txt");
	}

	/* ------------------------------------------------------------------
	 * 31. The rich presence script comes out of the same JSON.
	 *
	 * What is checked is what can really go wrong: that the key is found where it
	 * belongs and not inside a title, that the escapes are undone (the script
	 * arrives with real \n, and without undoing them the PSP side would receive
	 * the backslash and the n), and that a game WITHOUT a script does not leave a
	 * half-file that is then parsed.
	 * ------------------------------------------------------------------ */
	printf("31. the rich presence script is extracted from the JSON\n");
	{
		const char *json =
			"{\"Success\":true,\"PatchData\":{\"ID\":3582,"
			/* Bait: the key's name INSIDE a title. Without the check that the
			 * key starts after a '{' or a ',', this would trigger the
			 * extraction and the script would come from the wrong place. */
			"\"Achievements\":[{\"ID\":1,\"Title\":\"say \\\"RichPresencePatch\\\" again\","
			"\"MemAddr\":\"0xH1=1\",\"Flags\":3}],"
			"\"RichPresencePatch\":\"Lookup:Character\\n0x00=Mega Man\\n"
			"\\nDisplay:\\n@Character(0xhae8955) is \\\"rushing\\\"\\n\"}}";
		FILE *f = fopen("setjson_tmp.json", "wb");
		char *got;

		fwrite(json, 1, strlen(json), f);
		fclose(f);
		reset();

		ok(ra_api_json_to_rp("setjson_tmp.json", "setjson_tmp.rp") == 1,
		   "it finds it and writes it");
		got = slurp("setjson_tmp.rp", NULL);
		ok(got != NULL, "and the file exists");
		if (got) {
			ok(strcmp(got,
				  "Lookup:Character\n0x00=Mega Man\n"
				  "\nDisplay:\n@Character(0xhae8955) is \"rushing\"\n") == 0,
			   "with the escapes undone, byte for byte");
			ok(strstr(got, "again") == NULL,
			   "and it did NOT come from the title carrying the key's name");
		}

		/*
		 * \uXXXX -> real UTF-8, not '?'.
		 *
		 * The real Mega Man set uses a heart for lives, and this text ends up
		 * PUBLISHED on the profile. Here are the two cases that matter: one from
		 * the basic plane (U+2764) and a surrogate pair (U+1F600), which is where
		 * a half-done implementation breaks.
		 */
		f = fopen("setjson_tmp.json", "wb");
		{
			const char *j2 = "{\"RichPresencePatch\":\"lives \\u2764 and \\ud83d\\ude00\"}";
			fwrite(j2, 1, strlen(j2), f);
		}
		fclose(f);
		ok(ra_api_json_to_rp("setjson_tmp.json", "setjson_tmp.rp") == 1,
		   "with unicode escapes too");
		got = slurp("setjson_tmp.rp", NULL);
		ok(got != NULL && strcmp(got,
			"lives \xe2\x9d\xa4 and \xf0\x9f\x98\x80") == 0,
		   "and they come out as UTF-8, surrogate pair included, not as '?'");

		/* A game with no script: no file, and no error. */
		f = fopen("setjson_tmp.json", "wb");
		fwrite("{\"PatchData\":{\"ID\":1,\"RichPresencePatch\":\"\"}}", 1, 44, f);
		fclose(f);
		remove("setjson_tmp.rp");
		ok(ra_api_json_to_rp("setjson_tmp.json", "setjson_tmp.rp") == 0,
		   "empty script -> 0");
		ok(slurp("setjson_tmp.rp", NULL) == NULL,
		   "and it leaves no empty file that the PSP side would try to parse");

		f = fopen("setjson_tmp.json", "wb");
		fwrite("{\"PatchData\":{\"ID\":1}}", 1, 22, f);
		fclose(f);
		ok(ra_api_json_to_rp("setjson_tmp.json", "setjson_tmp.rp") == 0,
		   "with no key -> 0");
		ok(slurp("setjson_tmp.rp", NULL) == NULL, "and creates nothing either");

		remove("setjson_tmp.json");
	}


	/* ------------------------------------------------------------------
	 * 32. A TOKEN THAT ARRIVES AFTER THE FIRST READ.
	 *
	 * The hardware case this exists for: ra_notify reads the file at SceShell's
	 * startup, before the WiFi is up, so the login gets a transport failure and
	 * the process holds no token. ra_fetch -- another process, started with the
	 * game -- logs in fine minutes later and rewrites the same file with
	 * `token=`. Without a retry, this process spends the whole boot unable to
	 * report, with a valid token sitting on the card.
	 *
	 * The retry must NOT log in: a whole-response read in SceShell is what
	 * leaves the banners at 0x80106301 for the rest of the boot.
	 * ------------------------------------------------------------------ */
	printf("32. a token that arrives after the first read\n");
	reset();
	g_login_ok = 0;                       /* the network is not up yet */
	put("user=Bakke\npassword=secret\nsubmit=1\n");
	ok(ra_api_load_auth() == 0, "boot: the login fails, no token");
	ok(!ra_api_submit_enabled(), "so nothing would be reported");

	/* Another process obtains the token and rewrites the file. */
	put("user=Bakke\ntoken=TokenLlegadoTarde\nsubmit=1\n");
	g_posts = 0;
	ok(ra_api_reload_auth() == 1, "the retry picks the token up");
	ok(ra_api_submit_enabled(), "and reporting is on again");
	ok(g_posts == 0, "WITHOUT touching the network: no login, no lost banners");

	/* And it really reports now. */
	g_posts = 0;
	ok(ra_api_award(4242) == 1, "the unlock is reported");
	ok(g_posts == 1, "one request");
	ok(strstr(g_last_body, "t=TokenLlegadoTarde") != NULL,
	   "with the token that arrived late");

	/* A retry with nothing new must be cheap and quiet. */
	reset();
	g_login_ok = 0;
	put("user=Bakke\npassword=secret\nsubmit=1\n");
	ra_api_load_auth();
	g_logn = 0;
	g_log[0] = '\0';
	g_posts = 0;                          /* the failed login already counted */
	ok(ra_api_reload_auth() == 0, "still no token -> 0");
	ok(g_posts == 0, "and still no network");
	ok(strstr(g_log, "no credentials file") == NULL,
	   "and it does not repeat the not-found complaint");

	/* Once a token is held, the retry is a no-op. */
	reset();
	put("user=Bakke\ntoken=TokenDePrueba01\nsubmit=1\n");
	ra_api_load_auth();
	remove(AUTH_PATH);                    /* it must not even open the file */
	ok(ra_api_reload_auth() == 1, "with a token already held it returns 1");
	ok(ra_api_submit_enabled(), "and nothing is lost");

	remove(AUTH_PATH);
	printf("\n%s\n", g_fail ? "THERE ARE FAILURES" : "all good");
	return g_fail ? 1 : 0;
}
