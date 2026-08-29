/*
 * ra_psp - route-a/vita/ra_notify/src/ra_api.c
 *
 * See ra_api.h for the line this crosses and why submission is off by default.
 *
 * The request's shape comes from rcheevos/src/rapi/rc_api_runtime.c, function
 * rc_api_init_award_achievement_request(), read there, not remembered:
 *
 *     r=awardachievement  u=<user>  t=<token>  a=<id>  h=<0|1>  v=<signature>
 *
 *     signature = MD5( "<id>" + "<user>" + "<0|1>" )   concatenated as text
 *
 * The signature carries no secret: it is an integrity check, not authentication.
 * What authenticates is the token.
 */

#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>

#include "ra_api.h"
#include "net.h"
#include "setjson.h"
#include "inflate.h"
#include "md5.h"

void ra_net_log(const char *s);

/*
 * WHERE THE CREDENTIALS LIVE
 *
 * In `<memory stick>/RA/`, with the rest of the project: definitions, mailbox,
 * rich presence script and logs. They used to be in `ux0:data/`, which was the
 * only file in the project outside its own folder.
 *
 * `ux0:data/` is still READ, and on purpose: moving a credentials file by hand
 * and having the console silently stop reporting would be the worst possible
 * outcome of a reorganisation. When one is found in the old place the log says
 * so.
 *
 * ONE location, not mspath.h's five. Searching five roots makes sense for the
 * MAILBOX and the SETS, which have to be found wherever the user put the memory
 * stick; a file the user is asked to create has to go in one place and only one,
 * or half the time it ends up in the wrong one.
 *
 * AUTH_PATH is redefinable only so tests/auth_test.c can point at a host
 * temporary; with it defined there is no search at all.
 */
#ifndef AUTH_PATH
#define AUTH_FILE "ra_psp_auth.txt"
static const char *const k_auth_paths[] = {
	"ux0:pspemu/RA/" AUTH_FILE,
	/* Old location. Read, not recommended. */
	"ux0:data/" AUTH_FILE,
};
/* How many of the above are the current location. The rest are legacy. */
#define AUTH_CURRENT 1
#else
static const char *const k_auth_paths[] = { AUTH_PATH };
#define AUTH_CURRENT 1
#endif
#define AUTH_PATHS (int)(sizeof(k_auth_paths) / sizeof(k_auth_paths[0]))

/* The one actually used. Before resolving, the preferred one: it is what gets
 * named when there is NO file, so whoever creates it puts it in the right
 * place. */
static const char *g_auth_path = k_auth_paths[0];

#define USER_MAX  64
#define TOKEN_MAX 128

#define PASS_MAX  128

static char g_user[USER_MAX];
static char g_token[TOKEN_MAX];
static char g_pass[PASS_MAX];
static int  g_submit;
static int  g_hardcore;
static int  g_loaded;
/* `unlocks=` from the file. 1 by default: it is the behaviour users want. */
static int  g_unlocks = 1;

/*
 * The unlocks you already had, per game. See ra_api.h for why they are requested
 * at startup and for ALL installed sets.
 *
 * A fixed array and not a dynamic list because this module has no allocator: it
 * links with -nostdlib. 6 games x 200 achievements x 4 bytes = 4800 bytes of
 * bss, which is nothing in a SceShell plugin, and the cap is reported in the log
 * if it is reached.
 */
static unsigned int g_unl_game[RA_API_UNLOCK_GAMES];
static unsigned int g_unl_id[RA_API_UNLOCK_GAMES][RA_API_UNLOCK_PER_GAME];
static int          g_unl_count[RA_API_UNLOCK_GAMES];
static int          g_unl_games;

/* --------------------------------------------------------------- helpers */

static unsigned slen(const char *s)
{
	return s ? (unsigned)sceClibStrnlen(s, 0x10000) : 0;
}

static int app(char *dst, int used, int cap, const char *s)
{
	while (s && *s && used < cap - 1)
		dst[used++] = *s++;
	dst[used] = '\0';
	return used;
}

static int app_num(char *dst, int used, int cap, unsigned v)
{
	char tmp[12];
	int n = 0;

	if (v == 0)
		tmp[n++] = '0';
	while (v > 0) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
	while (n > 0 && used < cap - 1)
		dst[used++] = tmp[--n];
	dst[used] = '\0';
	return used;
}

/* Eight hex digits, for Sony error codes: 0x80010002 is unreadable in
 * decimal. */
static int app_hex(char *dst, int used, int cap, unsigned v)
{
	static const char *hex = "0123456789ABCDEF";
	int i;

	for (i = 28; i >= 0 && used < cap - 1; i -= 4)
		dst[used++] = hex[(v >> i) & 0xF];
	dst[used] = '\0';
	return used;
}

/*
 * Form escaping. RA tokens are usually alphanumeric, but "usually" is not a
 * guarantee and an unescaped '+' or '&' would break the request in a way that is
 * hard to see: the server would receive a different token and say "invalid
 * credentials".
 */
static int app_enc(char *dst, int used, int cap, const char *s)
{
	static const char *hex = "0123456789ABCDEF";

	while (s && *s && used < cap - 4) {
		unsigned char c = (unsigned char)*s++;

		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		    (c >= '0' && c <= '9') || c == '-' || c == '_' ||
		    c == '.' || c == '~') {
			dst[used++] = (char)c;
		} else {
			dst[used++] = '%';
			dst[used++] = hex[(c >> 4) & 0xF];
			dst[used++] = hex[c & 0xF];
		}
	}
	dst[used] = '\0';
	return used;
}

/* ----------------------------------------------------------- credentials */

static void take(char *key, char *val)
{
	/*
	 * Spaces around the `=` and at the end of the value are trimmed. This is not
	 * cosmetic: an invisible space after the password gives a failed login that
	 * looks like "password typed wrong", and there is no way to see it by
	 * looking at the file.
	 */
	while (*key == ' ' || *key == '\t')
		key++;
	{
		char *e = key;
		while (*e)
			e++;
		while (e > key && (e[-1] == ' ' || e[-1] == '\t'))
			*--e = '\0';
	}
	while (*val == ' ' || *val == '\t')
		val++;
	{
		char *e = val;
		while (*e)
			e++;
		while (e > val && (e[-1] == ' ' || e[-1] == '\t'))
			*--e = '\0';
	}

	if (sceClibStrncasecmp(key, "user", 5) == 0)
		sceClibStrncpy(g_user, val, USER_MAX - 1);
	else if (sceClibStrncasecmp(key, "token", 6) == 0)
		sceClibStrncpy(g_token, val, TOKEN_MAX - 1);
	else if (sceClibStrncasecmp(key, "password", 9) == 0)
		sceClibStrncpy(g_pass, val, PASS_MAX - 1);
	else if (sceClibStrncasecmp(key, "submit", 7) == 0)
		g_submit = (val[0] == '1');
	else if (sceClibStrncasecmp(key, "hardcore", 9) == 0)
		g_hardcore = (val[0] == '1');
	else if (sceClibStrncasecmp(key, "unlocks", 8) == 0)
		g_unlocks = (val[0] == '1');
}

/*
 * Rewrites the credentials file leaving the TOKEN and dropping the password.
 *
 * This is what makes asking for a username and password acceptable. Without the
 * rewrite the password would stay in plain text on the memory card forever, and
 * that is worse than demanding a token up front. With it, the password exists on
 * disk exactly until the first run.
 *
 * It happens AFTER a successful login, never before: if it were rewritten first
 * and the login failed, the user would be left with neither password nor token.
 *
 * If the write fails, the token is still in memory and the session works; what
 * cannot happen is staying quiet about it, because the password would still be
 * there.
 */
static void rewrite_auth(void)
{
	/*
	 * 1 KB, not 512. The header below alone takes ~485 bytes and with the
	 * username (up to 64) and the token it did not fit: `app` respects the cap,
	 * so the file would have come out cut off right at the token= line -- and
	 * the next boot would have had neither password NOR token. It truncates
	 * silently, which is the worst way to fail. Hence also the check at the end.
	 */
	char out[1024];
	SceUID fd;
	int n = 0;

	n = app(out, n, (int)sizeof(out),
		"# ra_psp - RetroAchievements credentials\n"
		"#\n"
		"# THIS FILE WAS REWRITTEN BY THE PLUGIN after the first successful\n"
		"# login. The password= line is gone: the token took its place, and it\n"
		"# is all that is needed from now on. The token only works against the\n"
		"# RetroAchievements API and can be invalidated without touching the\n"
		"# account.\n"
		"#\n"
		"# If it ever stops working, delete the token= line and put\n"
		"# password=YOUR_PASSWORD back: the plugin will log in again and rewrite\n"
		"# this file.\n"
		"\n");
	n = app(out, n, (int)sizeof(out), "user=");
	n = app(out, n, (int)sizeof(out), g_user);
	n = app(out, n, (int)sizeof(out), "\ntoken=");
	n = app(out, n, (int)sizeof(out), g_token);
	n = app(out, n, (int)sizeof(out), "\nsubmit=");
	n = app(out, n, (int)sizeof(out), g_submit ? "1" : "0");
	n = app(out, n, (int)sizeof(out), "\nhardcore=");
	n = app(out, n, (int)sizeof(out), g_hardcore ? "1" : "0");
	/* Preserved because otherwise rewriting the file would silently erase a
	 * choice the user made. Losing a setting on save is one of the hardest
	 * things to attribute afterwards. */
	n = app(out, n, (int)sizeof(out), "\nunlocks=");
	n = app(out, n, (int)sizeof(out), g_unlocks ? "1" : "0");
	n = app(out, n, (int)sizeof(out), "\n");

	/* If the buffer filled up, what was written would be cut short and the token
	 * could be missing. Better not to touch the file: with the password still
	 * inside, the next boot at least works again. */
	if (n >= (int)sizeof(out) - 1) {
		ra_net_log("[api] WARNING: the generated credentials file does not fit, "
			   "not rewriting. The session works, but YOUR PASSWORD IS STILL "
			   "IN THE FILE\n");
		return;
	}

	fd = sceIoOpen(g_auth_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (fd < 0) {
		ra_net_log("[api] WARNING: could not rewrite the credentials file. The "
			   "session works, but YOUR PASSWORD IS STILL IN THE FILE: delete "
			   "it by hand and leave only the token\n");
		return;
	}
	sceIoWrite(fd, out, (unsigned)n);
	sceIoClose(fd);
	ra_net_log("[api] credentials file rewritten: the password was replaced by the "
		   "token\n");
}

/*
 * login2 with username and password. Returns 1 and leaves the token in g_token.
 *
 * The response is flat, short JSON -- checked against the server:
 *
 *   {"Success":true,"User":"...","AvatarUrl":"...","Token":"XXXXXXXXXXXXXXXX",
 *    "Score":1180,"SoftcoreScore":465,...}
 *
 * so the substring "Token":" is searched for and read up to the next quote. A
 * full JSON parser here would be more code than the whole network module put
 * together, to read one field of a response we control.
 */
static int do_login(void)
{
	/* See the buffer comment in ra_api_award(): Cloudflare's headers run past a
	 * kilobyte and the body comes after them. This worked with 1024, but by a
	 * margin that cannot be defended. */
	static char resp[2560];
	char body[512];
	int n = 0, status, i;

	n = app(body, n, (int)sizeof(body), "r=login2&u=");
	n = app_enc(body, n, (int)sizeof(body), g_user);
	n = app(body, n, (int)sizeof(body), "&p=");
	app_enc(body, n, (int)sizeof(body), g_pass);

	/*
	 * RA_NET_READ_ALL, and knowingly so: the token comes in the JSON BODY,
	 * behind ~600 bytes of Cloudflare headers, and reading that breaks this
	 * session's notifications (see RA_NET_READ_STATUS in net.h).
	 *
	 * It is acceptable because it happens ONCE: as soon as the login works the
	 * token is in the file and later boots do not come through here. And anyone
	 * who does not want to lose even that session has the token route, obtained
	 * from a PC. It is announced in the log so nobody discovers it by surprise.
	 */
	ra_net_log("[api] login2: requesting a token with username and password\n");
	ra_net_log("[api] this login reads the whole response, so THIS session's "
		   "banners will be lost. It only happens the first time: after that "
		   "the token is in the file\n");
	status = ra_net_post("retroachievements.org", "/dorequest.php", body,
			     resp, (int)sizeof(resp), RA_NET_READ_ALL);

	/* The password is wiped from memory as soon as it has been used, whether it
	 * worked or not. There is no reason for it to stay there. */
	sceClibMemset(g_pass, 0, sizeof(g_pass));
	sceClibMemset(body, 0, sizeof(body));

	if (status != 200) {
		char line[128];
		int m = 0;
		m = app(line, m, (int)sizeof(line), "[api] login2 failed, HTTP ");
		m = app_num(line, m, (int)sizeof(line), (unsigned)(status < 0 ? 0 : status));
		app(line, m, (int)sizeof(line),
		    ". Check the username and password; the rest of the plugin is "
		    "unaffected\n");
		ra_net_log(line);
		return 0;
	}

	/* In the BODY, not in the whole response: the headers are not ours and must
	 * not be logged as if they were. Same reason as in award(). */
	{
		const char *b = ra_net_body(resp);

		for (i = 0; b[i]; i++) {
			if (b[i] != '"' || sceClibStrncmp(&b[i], "\"Token\":\"", 9) != 0)
				continue;
			{
				int k = i + 9, j = 0;
				while (b[k] && b[k] != '"' && j < TOKEN_MAX - 1)
					g_token[j++] = b[k++];
				g_token[j] = '\0';
				break;
			}
		}
	}
	/* The response carries the token: it is NOT logged, not even truncated. */
	sceClibMemset(resp, 0, sizeof(resp));

	if (!g_token[0]) {
		ra_net_log("[api] login2 returned 200 but with no Token field. That "
			   "should not happen; recorded as-is\n");
		return 0;
	}
	ra_net_log("[api] login2 succeeded, token obtained\n");
	return 1;
}

/* One already NUL-terminated line. Comments and blanks are dropped here. */
static void parse_line(char *line)
{
	int k;

	while (*line == ' ' || *line == '\t')
		line++;
	if (*line == '#' || *line == ';' || *line == '\0')
		return;

	for (k = 0; line[k]; k++) {
		if (line[k] != '=')
			continue;
		line[k] = '\0';
		take(line, &line[k + 1]);
		return;
	}
	/* No '=' and not a comment: nothing can be done with it, but staying quiet
	 * would be worse -- it is exactly the symptom of a badly written file. */
	{
		char msg[160];
		int m = 0;
		m = app(msg, m, (int)sizeof(msg), "[api] line ignored in credentials, "
			"not key=value: ");
		m = app(msg, m, (int)sizeof(msg), line);
		app(msg, m, (int)sizeof(msg), "\n");
		ra_net_log(msg);
	}
}

/*
 * Reads the credentials file. `may_login` decides whether a file with a
 * password but no token is allowed to go to the network for one; `quiet`
 * suppresses the not-found complaints, for the retry path that expects to find
 * nothing most of the time.
 *
 * Split out of ra_api_load_auth so the retry can re-read the file WITHOUT
 * logging in. See ra_api_reload_auth.
 */
static int auth_read_file(int may_login, int quiet)
{
	char chunk[256];
	char line[256];
	SceUID fd;
	int li = 0;

	{
		int i;

		fd = -1;
		for (i = 0; i < AUTH_PATHS; i++) {
			fd = sceIoOpen(k_auth_paths[i], SCE_O_RDONLY, 0);
			if (fd >= 0) {
				g_auth_path = k_auth_paths[i];
				if (i >= AUTH_CURRENT) {
					char l[192];
					int k = 0;

					k = app(l, k, (int)sizeof(l), "[api] credentials in ");
					k = app(l, k, (int)sizeof(l), g_auth_path);
					k = app(l, k, (int)sizeof(l), ", which is the old "
						"location. Move it to ");
					k = app(l, k, (int)sizeof(l), k_auth_paths[0]);
					app(l, k, (int)sizeof(l), " and the whole project sits "
					    "in one folder\n");
					ra_net_log(l);
				}
				break;
			}
		}
	}
	if (fd < 0) {
		char l[192];
		int k = 0;

		if (quiet)
			return 0;
		k = app(l, k, (int)sizeof(l), "[api] no credentials file (looked in ");
		k = app_num(l, k, (int)sizeof(l), (unsigned)AUTH_PATHS);
		k = app(l, k, (int)sizeof(l), " places; put it in ");
		k = app(l, k, (int)sizeof(l), k_auth_paths[0]);
		app(l, k, (int)sizeof(l), "): nothing will be reported. That is the "
		    "default state and it is correct\n");
		ra_net_log(l);
		return 0;
	}

	/*
	 * Read IN CHUNKS and assembled line by line.
	 *
	 * The previous version did a single 511-byte sceIoRead and parsed that. It
	 * worked with a four-line file and broke silently with any file that had
	 * comments in front: the settings fell outside the first 511 bytes and none
	 * were read. Found while writing dist/ra_psp_auth.txt.EXAMPLE, which has the
	 * explanation at the top and the settings at the bottom -- exactly the case
	 * that failed.
	 *
	 * A line longer than `line` is truncated at the tail. With a 16-character
	 * token and a password of up to 128 that should not happen; if it did, a
	 * comment's leading '#' is still there and it is discarded anyway.
	 */
	for (;;) {
		int n = sceIoRead(fd, chunk, sizeof(chunk));
		int i;

		if (n <= 0)
			break;
		for (i = 0; i < n; i++) {
			char c = chunk[i];

			if (c == '\n' || c == '\r') {
				line[li] = '\0';
				parse_line(line);
				li = 0;
			} else if (li < (int)sizeof(line) - 1) {
				line[li++] = c;
			}
		}
	}
	sceIoClose(fd);
	/* The last line may have no trailing newline. */
	line[li] = '\0';
	parse_line(line);

	/*
	 * With a username and password but no token: one is requested. This is the
	 * path that lets the file be filled in with what the user already knows by
	 * heart, instead of forcing them to extract a token with a separate tool.
	 *
	 * The token wins if both are present: if there is already one that works,
	 * there is no reason to send the password over the network again.
	 */
	if (may_login && g_user[0] && !g_token[0] && g_pass[0]) {
		if (do_login())
			rewrite_auth();
	}
	sceClibMemset(g_pass, 0, sizeof(g_pass));

	/* The token is NOT printed, not even truncated. Logs get shared. */
	if (g_user[0] && g_token[0]) {
		char line[160];
		int m = 0;

		m = app(line, m, (int)sizeof(line), "[api] credentials for ");
		m = app(line, m, (int)sizeof(line), g_user);
		m = app(line, m, (int)sizeof(line), ", ");
		m = app_num(line, m, (int)sizeof(line), slen(g_token));
		m = app(line, m, (int)sizeof(line), "-character token (not printed), "
			"submit=");
		m = app(line, m, (int)sizeof(line), g_submit ? "YES" : "no");
		m = app(line, m, (int)sizeof(line), ", hardcore=");
		m = app(line, m, (int)sizeof(line), g_hardcore ? "yes" : "no");
		app(line, m, (int)sizeof(line), "\n");
		ra_net_log(line);

		if (!g_submit)
			ra_net_log("[api] `submit=1` is missing from the file. Unlocks will "
				   "show on screen but will NOT be reported\n");
		return 1;
	}

	if (!quiet)
		ra_net_log("[api] the file exists but is missing user= or token=\n");
	return 0;
}

int ra_api_load_auth(void)
{
	if (g_loaded)
		return g_user[0] && g_token[0];
	g_loaded = 1;
	return auth_read_file(1, 0);
}

/*
 * Re-read the file, WITHOUT logging in. Returns 1 if we now hold a token.
 *
 * WHY THIS EXISTS, from a hardware run.
 *
 * ra_notify starts with SceShell, at console boot. On that run the file held a
 * username and a password, so it tried login2 -- before the WiFi had
 * associated. The result was `HTTP 0`, a transport failure, and load_auth
 * returned 0 with g_loaded already set. One shot, and the whole session ran
 * with no credentials: no session, no ping, no report. The unlock showed on
 * screen and never reached the account, and rich presence never left the
 * console.
 *
 * Meanwhile ra_fetch, which runs in the Adrenaline process and starts when the
 * game does, logged in fine minutes later and rewrote the file with `token=`.
 * A valid token was sitting on the card for the rest of the session and this
 * process never looked again.
 *
 * WHY IT DOES NOT LOG IN.
 *
 * do_login reads the WHOLE response, and a read that size in SceShell is what
 * leaves sceNotificationUtilSendNotification returning 0x80106301 for the rest
 * of the boot (docs/devlog/11-networking.md). Retrying the login here would
 * silently trade every remaining banner for the report -- the wrong trade, and
 * not one to make on the user's behalf. Big reads belong in the Adrenaline
 * process, which is the whole reason ra_fetch exists.
 *
 * So the retry only picks up a token somebody else already obtained. That
 * covers the case above, which is the one that happens: the token arrives
 * within a minute or two of the game starting, and the unlocks come later.
 */
int ra_api_reload_auth(void)
{
	if (g_user[0] && g_token[0])
		return 1;                    /* nothing to look for */
	if (!g_loaded)
		return ra_api_load_auth();   /* never read it at all: normal path */

	/*
	 * Clear what the file supplies before re-parsing, so a field deleted from
	 * the file does not survive as a stale value from the first read.
	 */
	sceClibMemset(g_user, 0, sizeof(g_user));
	sceClibMemset(g_token, 0, sizeof(g_token));
	sceClibMemset(g_pass, 0, sizeof(g_pass));

	if (!auth_read_file(0, 1))
		return 0;

	ra_net_log("[api] credentials re-read from the file and a token is there "
		   "now; reporting is on for the rest of the session\n");
	return 1;
}

int ra_api_submit_enabled(void)
{
	return g_loaded && g_submit && g_user[0] && g_token[0];
}

/* ------------------------------------------- unlocks you already have */

int ra_api_unlocks_enabled(void)
{
	return g_loaded && g_unlocks && g_user[0] && g_token[0];
}

static int unl_slot(unsigned int ra_game_id)
{
	int i;

	for (i = 0; i < g_unl_games; i++)
		if (g_unl_game[i] == ra_game_id)
			return i;
	if (g_unl_games >= RA_API_UNLOCK_GAMES)
		return -1;
	g_unl_game[g_unl_games] = ra_game_id;
	g_unl_count[g_unl_games] = 0;
	return g_unl_games++;
}

int ra_api_fetch_unlocks(unsigned int ra_game_id)
{
	/*
	 * 2560 as in the login: ~830 bytes of Cloudflare headers have to be crossed
	 * to reach a body of ~77. See ra_api.h.
	 */
	static char resp[2560];
	char body[256];
	int n = 0, status, slot, i;

	if (!ra_api_unlocks_enabled() || ra_game_id == 0)
		return 0;

	slot = unl_slot(ra_game_id);
	if (slot < 0) {
		ra_net_log("[api] other games' unlocks are already remembered and no "
			   "more fit; this one goes without a filter\n");
		return 0;
	}

	n = app(body, n, (int)sizeof(body), "r=unlocks&u=");
	n = app_enc(body, n, (int)sizeof(body), g_user);
	n = app(body, n, (int)sizeof(body), "&t=");
	n = app_enc(body, n, (int)sizeof(body), g_token);
	n = app(body, n, (int)sizeof(body), "&g=");
	n = app_num(body, n, (int)sizeof(body), ra_game_id);
	n = app(body, n, (int)sizeof(body), "&h=");
	app(body, n, (int)sizeof(body), g_hardcore ? "1" : "0");

	status = ra_net_post("retroachievements.org", "/dorequest.php", body,
			     resp, (int)sizeof(resp), RA_NET_READ_ALL);
	if (status != 200) {
		char l[96];
		int m = 0;

		m = app(l, m, (int)sizeof(l), "[api] unlocks for game ");
		m = app_num(l, m, (int)sizeof(l), ra_game_id);
		m = app(l, m, (int)sizeof(l), " failed, HTTP ");
		m = app_num(l, m, (int)sizeof(l), (unsigned)(status < 0 ? 0 : status));
		app(l, m, (int)sizeof(l), ". Playing without a filter\n");
		ra_net_log(l);
		return 0;
	}

	/*
	 * "UserUnlocks":[101000001,172692]  ->  the numbers inside.
	 *
	 * The key is searched for and numbers are read until the ']'. No JSON parser,
	 * for the same reason as in the login: it is a response we know and a full
	 * parser would be more code than the whole network module.
	 */
	{
		const char *b = ra_net_body(resp);
		const char *p = 0;

		/*
		 * The slot is emptied before being filled, so requesting the same game
		 * twice does not accumulate. It genuinely happens: two set files from
		 * different regions (ULUS and ULES) can point at the same RA id, and
		 * without this the second would duplicate the list up to the cap.
		 */
		g_unl_count[slot] = 0;

		for (i = 0; b[i]; i++) {
			if (b[i] == '"' &&
			    sceClibStrncmp(&b[i], "\"UserUnlocks\":[", 15) == 0) {
				p = &b[i + 15];
				break;
			}
		}
		if (!p) {
			ra_net_log("[api] the unlocks response has no UserUnlocks. That "
				   "should not happen; recorded as-is\n");
			return 0;
		}
		while (*p && *p != ']') {
			if (*p >= '0' && *p <= '9') {
				unsigned int v = 0;

				while (*p >= '0' && *p <= '9')
					v = v * 10 + (unsigned int)(*p++ - '0');
				if (g_unl_count[slot] < RA_API_UNLOCK_PER_GAME) {
					g_unl_id[slot][g_unl_count[slot]++] = v;
				} else {
					ra_net_log("[api] more unlocks than fit; the rest are "
						   "not filtered\n");
					break;
				}
			} else {
				p++;
			}
		}
	}

	{
		char l[128];
		int m = 0;

		m = app(l, m, (int)sizeof(l), "[api] game ");
		m = app_num(l, m, (int)sizeof(l), ra_game_id);
		m = app(l, m, (int)sizeof(l), ": you already had ");
		m = app_num(l, m, (int)sizeof(l), (unsigned)g_unl_count[slot]);
		app(l, m, (int)sizeof(l), " achievements; those will raise no banner\n");
		ra_net_log(l);
	}
	return 1;
}

/* --------------------------------------------------- downloading the set */

unsigned int ra_api_resolve_game(const char *hash)
{
	static char resp[2560];
	char body[128];
	int n = 0, status;

	if (!hash || !hash[0])
		return 0;

	/*
	 * `r=gameid` carries NO credentials. That is how rcheevos does it
	 * (rc_api_init_resolve_hash_request, rc_api_info.c): it is a public hash-to-
	 * game lookup. Sending the token would be handing it to a request that does
	 * not need it.
	 */
	n = app(body, n, (int)sizeof(body), "r=gameid&m=");
	app_enc(body, n, (int)sizeof(body), hash);

	/* 30 bytes of body behind ~880 of headers: it all has to be read. It has the
	 * same shape as unlocks, and that is already measured as harmless at startup
	 * (docs/devlog/12-open-items.md). */
	status = ra_net_post("retroachievements.org", "/dorequest.php", body,
			     resp, (int)sizeof(resp), RA_NET_READ_ALL);
	if (status != 200) {
		char l[96];
		int m = 0;

		m = app(l, m, (int)sizeof(l), "[api] gameid failed, HTTP ");
		m = app_num(l, m, (int)sizeof(l), (unsigned)(status < 0 ? 0 : status));
		app(l, m, (int)sizeof(l), "\n");
		ra_net_log(l);
		return 0;
	}

	{
		const char *b = ra_net_body(resp);
		int i;

		for (i = 0; b[i]; i++) {
			if (b[i] == '"' && sceClibStrncmp(&b[i], "\"GameID\":", 9) == 0) {
				const char *p = &b[i + 9];
				unsigned int v = 0;

				while (*p >= '0' && *p <= '9')
					v = v * 10 + (unsigned int)(*p++ - '0');
				/* GameID 0 is what it answers for a hash it does not know.
				 * It is not a network error: it is "this game is not on
				 * RA". */
				return v;
			}
		}
	}
	ra_net_log("[api] the gameid response has no GameID\n");
	return 0;
}

/* ------------------------------------------------ inflating the gzip */

/*
 * The download and the inflate happen in TWO STEPS, with a file in between.
 *
 * They could be chained -- de-chunk, inflate and write in one pass -- and it
 * would be worse: httpbody.c PUSHES bytes to a sink and the inflate PULLS them
 * on its own, so joining them forces suspending the decoder mid-symbol. With a
 * 21 KB file in between, each piece does what it knows how to do.
 *
 * And the intermediate file is cheap precisely because it is compressed.
 */

struct fd_io {
	SceUID fd;
	int    error;
};

static int inf_read(void *user, char *buf, int max)
{
	struct fd_io *io = (struct fd_io *)user;
	int n = sceIoRead(io->fd, buf, (unsigned)max);

	return n < 0 ? -1 : n;
}

static int inf_write(void *user, const char *buf, int len)
{
	struct fd_io *io = (struct fd_io *)user;

	if (sceIoWrite(io->fd, buf, (unsigned)len) != len) {
		io->error = 1;
		return 0;
	}
	return 1;
}

/* 1 on success. `z` is static: the window is 32 KB and does not fit on the
 * stack. */
static int inflate_file(const char *gz_path, const char *out_path)
{
	static struct ra_inflate z;
	struct fd_io in, out;
	int r;

	in.fd = sceIoOpen(gz_path, SCE_O_RDONLY, 0);
	if (in.fd < 0)
		return 0;
	out.fd = sceIoOpen(out_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (out.fd < 0) {
		sceIoClose(in.fd);
		return 0;
	}
	in.error = 0;
	out.error = 0;

	r = ra_inflate_run(&z, inf_read, &in, inf_write, &out, 1);

	sceIoClose(in.fd);
	sceIoClose(out.fd);

	{
		char l[128];
		int m = 0;

		m = app(l, m, (int)sizeof(l), "[set] inflated: ");
		m = app_num(l, m, (int)sizeof(l), z.out_bytes);
		m = app(l, m, (int)sizeof(l), " bytes");
		if (r != RA_INF_OK) {
			m = app(l, m, (int)sizeof(l), ", ERROR ");
			m = app_num(l, m, (int)sizeof(l), (unsigned)(-r));
			m = app(l, m, (int)sizeof(l),
				out.error ? " (could not write)" : " (invalid gzip)");
		}
		app(l, m, (int)sizeof(l), "\n");
		ra_net_log(l);
	}
	return r == RA_INF_OK && !out.error;
}

int ra_api_download_patch(unsigned int ra_game_id, const char *out_path)
{
	struct ra_net_download info;
	char body[256];
	char tmp[224];
	int n = 0;

	if (ra_game_id == 0)
		return 0;
	/*
	 * r=patch DOES carry credentials: without a token the server answers 401.
	 * That is why the auth file is needed to download a set, even when nothing
	 * is going to be reported. It is checked here and said out loud, because
	 * without this the symptom would be an unexplained 401.
	 */
	if (!g_loaded || !g_user[0] || !g_token[0]) {
		ra_net_log("[api] downloading a set needs credentials: r=patch answers "
			   "401 without a token. Create "
			   "ux0:pspemu/RA/ra_psp_auth.txt\n");
		return 0;
	}

	n = app(body, n, (int)sizeof(body), "r=patch&u=");
	n = app_enc(body, n, (int)sizeof(body), g_user);
	n = app(body, n, (int)sizeof(body), "&t=");
	n = app_enc(body, n, (int)sizeof(body), g_token);
	n = app(body, n, (int)sizeof(body), "&g=");
	app_num(body, n, (int)sizeof(body), ra_game_id);

	/*
	 * It is ALWAYS downloaded to an intermediate file, compressed or not, and
	 * converted afterwards. One path: knowing in advance whether the server will
	 * compress is impossible, and two paths depending on the response would be
	 * two paths to test.
	 */
	n = app(tmp, 0, (int)sizeof(tmp), out_path);
	app(tmp, n, (int)sizeof(tmp), ".DL");

	if (!ra_net_post_to_file("retroachievements.org", "/dorequest.php", body,
				 tmp, &info))
		return 0;

	if (info.gzipped) {
		if (!inflate_file(tmp, out_path)) {
			ra_net_log("[set] the download arrived but the gzip could not be "
				   "inflated. The file is NOT usable\n");
			return 0;
		}
		sceIoRemove(tmp);
		return 1;
	}

	/*
	 * Uncompressed. It should not happen -- the server compresses, measured --
	 * but if it does we still have to work, so it is copied. And it is reported,
	 * because it means 226 KB were read and this session's notifications are
	 * gone.
	 */
	ra_net_log("[set] WARNING: the server did NOT compress. It still works, but "
		   "226 KB were read and this session's notifications are lost\n");
	{
		static char buf[2048];
		SceUID a = sceIoOpen(tmp, SCE_O_RDONLY, 0);
		SceUID b;
		int r, ok = 1;

		if (a < 0)
			return 0;
		b = sceIoOpen(out_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
		if (b < 0) {
			sceIoClose(a);
			return 0;
		}
		while ((r = sceIoRead(a, buf, sizeof(buf))) > 0) {
			if (sceIoWrite(b, buf, (unsigned)r) != r) {
				ok = 0;
				break;
			}
		}
		sceIoClose(a);
		sceIoClose(b);
		if (ok)
			sceIoRemove(tmp);
		return ok;
	}
}

/* ------------------------------------- from the JSON to the set file */

struct set_out {
	SceUID fd;
	int    error;
};

static void wr(struct set_out *o, const char *s, int n)
{
	if (o->fd < 0 || o->error)
		return;
	if (sceIoWrite(o->fd, s, (unsigned)n) != n)
		o->error = 1;
}

static void wr_z(struct set_out *o, const char *s)
{
	wr(o, s, (int)slen(s));
}

static void wr_num(struct set_out *o, unsigned int v)
{
	char t[12];
	int n = 0;

	n = app_num(t, n, (int)sizeof(t), v);
	wr(o, t, n);
}

/* One `cheevo <TAB> id <TAB> title <TAB> definition` line. */
static void set_sink(void *user, unsigned int id, const char *title,
		     const char *memaddr)
{
	struct set_out *o = (struct set_out *)user;

	wr_z(o, "cheevo\t");
	wr_num(o, id);
	wr_z(o, "\t");
	wr_z(o, title);
	wr_z(o, "\t");
	wr_z(o, memaddr);
	wr_z(o, "\n");
}

/*
 * The first pass writes nothing: it only looks for the game's id and title. A
 * do-nothing sink is needed, because passing the real one with a null pointer
 * would dereference it.
 */
static void set_sink_null(void *user, unsigned int id, const char *title,
			  const char *memaddr)
{
	(void)user; (void)id; (void)title; (void)memaddr;
}

int ra_api_json_to_set(const char *json_path, const char *set_path,
		      const char *disc_id)
{
	/*
	 * 2 KB reads. The JSON is 226 KB and does not fit in bss, so it is fed
	 * through the scanner in pieces, just as it was received from the network.
	 */
	static char buf[2048];
	static struct ra_setjson sj;   /* ~8 KB, because of the MemAddr buffer */
	struct set_out out;
	SceUID in;
	char partial[224];
	int n, ok = 1;

	in = sceIoOpen(json_path, SCE_O_RDONLY, 0);
	if (in < 0) {
		ra_net_log("[set] could not open the downloaded JSON\n");
		return 0;
	}

	/*
	 * IT IS WRITTEN TO `<set>.PART` AND ONLY RENAMED AT THE END.
	 *
	 * This is not generic caution: the PSP side NOW WAITS for this file to
	 * appear, and loads it as soon as it sees it (wait_and_load_set in
	 * src/main.c). Writing straight to the final name, the PSP could open it
	 * with 30 of 143 achievements written -- and it would keep those 30 for the
	 * whole session, with nothing in any log to say why. With the rename, the
	 * final name does not exist until the content is whole, and "exists" comes
	 * to mean "is complete".
	 */
	n = app(partial, 0, (int)sizeof(partial), set_path);
	app(partial, n, (int)sizeof(partial), ".PART");
	out.fd = sceIoOpen(partial, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (out.fd < 0) {
		sceIoClose(in);
		ra_net_log("[set] could not create the definitions file\n");
		return 0;
	}
	out.error = 0;

	ra_setjson_init(&sj);

	/*
	 * FIRST PASS: only to learn the game's id and title, which go in the file's
	 * header BEFORE the definitions.
	 *
	 * The header could be written at the end and the pass saved, but then the
	 * file would carry the `game` line at the bottom, and the plugin's reader
	 * looks for it in the first 2 KB. Reading 226 KB twice off a card is cheap;
	 * changing the format to avoid it is not.
	 */
	while ((n = sceIoRead(in, buf, sizeof(buf))) > 0) {
		if (!ra_setjson_feed(&sj, buf, n, set_sink_null, 0)) {
			ok = 0;
			break;
		}
	}
	if (sj.game_id == 0 || sj.malformed)
		ok = 0;

	if (ok) {
		wr_z(&out, "# RetroAchievements definitions, downloaded by the console\n"
			  "# from dorequest.php?r=patch. Do NOT edit by hand.\n"
			  "#\n"
			  "# FORMAT: fields are TAB-separated, because RA definitions\n"
			  "# contain spaces ('N:0x af680a=17036').\n"
			  "#\n"
			  "#     cheevo <TAB> id <TAB> title <TAB> definition\n"
			  "#\n");
		if (disc_id && disc_id[0]) {
			wr_z(&out, "# PSP disc ID: ");
			wr_z(&out, disc_id);
			wr_z(&out, "\n#\n");
		}
		wr_z(&out, "game\t");
		wr_num(&out, sj.game_id);
		wr_z(&out, "\t");
		wr_z(&out, sj.game_title);
		wr_z(&out, "\n\n");

		/* SECOND PASS: now the definitions are actually written. */
		sceIoLseek(in, 0, SCE_SEEK_SET);
		ra_setjson_init(&sj);
		while ((n = sceIoRead(in, buf, sizeof(buf))) > 0) {
			if (!ra_setjson_feed(&sj, buf, n, set_sink, &out)) {
				ok = 0;
				break;
			}
		}
	}

	sceIoClose(in);
	sceIoClose(out.fd);

	{
		char l[192];
		int m = 0;

		m = app(l, m, (int)sizeof(l), "[set] converted: game ");
		m = app_num(l, m, (int)sizeof(l), sj.game_id);
		m = app(l, m, (int)sizeof(l), ", ");
		m = app_num(l, m, (int)sizeof(l), (unsigned)sj.emitted);
		m = app(l, m, (int)sizeof(l), " achievements; skipped ");
		m = app_num(l, m, (int)sizeof(l), (unsigned)sj.skipped_unofficial);
		m = app(l, m, (int)sizeof(l), " unofficial, ");
		m = app_num(l, m, (int)sizeof(l), (unsigned)(sj.skipped_nomem +
							     sj.skipped_long +
							     sj.skipped_tab +
							     sj.skipped_cap));
		app(l, m, (int)sizeof(l), " for their definition or the cap\n");
		ra_net_log(l);
	}
	if (sj.titles_escaped)
		ra_net_log("[set] some title carried JSON escapes. They were decoded, but "
			   "it is worth a look: it had not been seen before\n");
	if (out.error) {
		ra_net_log("[set] failed to write the definitions. The card may be full. "
			   "The file is NOT usable\n");
		sceIoRemove(partial);
		return 0;
	}
	if (!ok || sj.emitted == 0) {
		ra_net_log("[set] the JSON yielded no usable definition. The file is NOT "
			   "usable\n");
		sceIoRemove(partial);
		return 0;
	}

	/*
	 * The partial becomes the real one. The destination is removed first because
	 * sceIoRename does not promise to replace, and a failed rename would leave
	 * the set in the .PART -- i.e. invisible to everyone.
	 *
	 * If the rename fails it is reported AND THE .PART IS KEPT. It is a valid
	 * file with the wrong name: renaming it by hand from a PC makes the game
	 * work, and that is better than deleting 143 already-downloaded definitions.
	 */
	sceIoRemove(set_path);
	n = sceIoRename(partial, set_path);
	if (n < 0) {
		char l[192];
		int m = 0;

		m = app(l, m, (int)sizeof(l), "[set] the set was written but the rename "
			"failed (0x");
		m = app_hex(l, m, (int)sizeof(l), (unsigned)n);
		m = app(l, m, (int)sizeof(l), "). It is left at ");
		m = app(l, m, (int)sizeof(l), partial);
		app(l, m, (int)sizeof(l), ": rename it by hand, dropping .PART\n");
		ra_net_log(l);
		return 0;
	}
	return 1;
}

int ra_api_set_path(char *out, int out_size, const char *dir, const char *disc)
{
	int m = 0;

	if (out_size < 8)
		return 0;
	m = app(out, m, out_size, dir);
	m = app(out, m, out_size, "/");
	m = app(out, m, out_size, disc);
	m = app(out, m, out_size, ".TXT");
	/* If it did not fit, the path is truncated and opening it would create a
	 * file with the wrong name, which is worse than doing nothing. */
	return m < out_size - 1;
}

int ra_api_set_present(const char *dir, const char *disc)
{
	char path[224];
	SceUID fd;

	if (!ra_api_set_path(path, (int)sizeof(path), dir, disc))
		return 0;
	fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return 0;
	sceIoClose(fd);
	return 1;
}

int ra_api_download_set(const char *dir, const char *disc, const char *hash)
{
	char json[224], set[224], rp[224];
	unsigned int gid;
	int m;

	if (!dir || !disc || !hash || !dir[0] || !disc[0])
		return 0;

	if (!ra_api_set_path(set, (int)sizeof(set), dir, disc)) {
		ra_net_log("[set] the set path does not fit; shorten the memory stick "
			   "location\n");
		return 0;
	}
	m = app(json, 0, (int)sizeof(json), dir);
	m = app(json, m, (int)sizeof(json), "/");
	m = app(json, m, (int)sizeof(json), disc);
	app(json, m, (int)sizeof(json), ".JSON");

	if (!ra_api_load_auth()) {
		ra_net_log("[set] a set cannot be downloaded without credentials: "
			   "r=patch requires a token. Create "
			   "ux0:pspemu/RA/ra_psp_auth.txt\n");
		return 0;
	}

	gid = ra_api_resolve_game(hash);
	if (gid == 0) {
		char l[192];
		int k = 0;

		k = app(l, k, (int)sizeof(l), "[set] RetroAchievements does not recognise "
			"the hash of ");
		k = app(l, k, (int)sizeof(l), disc);
		app(l, k, (int)sizeof(l), ". Either the game has no set, or this dump is "
		    "not the one RA knows\n");
		ra_net_log(l);
		return 0;
	}

	if (!ra_api_download_patch(gid, json)) {
		ra_net_log("[set] the download was NOT usable. The reason is above in "
			   "this log\n");
		return 0;
	}

	/*
	 * The .JSON is deliberately LEFT on the card: it is already downloaded, and
	 * keeping it allows re-converting without asking again if the format or the
	 * plugin's achievement cap ever changes. And if something goes wrong, it is
	 * what can be inspected from a PC.
	 */
	/*
	 * The rich presence script FIRST, and that is not a style detail: the PSP
	 * side waits for the set's `.TXT` to appear and loads both things as soon as
	 * it sees it. ra_api_json_to_set renames its output at the end, so by writing
	 * the script first, the `.TXT` appearing still means "everything ready". The
	 * other way round there would be a window -- short, real and hard to
	 * reproduce -- in which you play with achievements and without presence.
	 *
	 * Having no script is normal: many games do not.
	 */
	m = app(rp, 0, (int)sizeof(rp), dir);
	m = app(rp, m, (int)sizeof(rp), "/");
	m = app(rp, m, (int)sizeof(rp), disc);
	app(rp, m, (int)sizeof(rp), ".RP.TXT");
	if (!ra_api_json_to_rp(json, rp))
		ra_net_log("[rp] this game ships no rich presence script. Achievements "
			   "are unaffected\n");

	if (!ra_api_json_to_set(json, set, disc)) {
		char l[192];
		int k = 0;

		k = app(l, k, (int)sizeof(l), "[set] the JSON downloaded but the "
			"conversion failed. The reason is above; the JSON is kept at ");
		k = app(l, k, (int)sizeof(l), json);
		app(l, k, (int)sizeof(l), " so it can be inspected\n");
		ra_net_log(l);
		return 0;
	}

	{
		char l[192];
		int k = 0;

		k = app(l, k, (int)sizeof(l), "[set] READY: ");
		k = app(l, k, (int)sizeof(l), set);
		app(l, k, (int)sizeof(l), " written. The PSP side is waiting for it and "
		    "loads it without a reboot\n");
		ra_net_log(l);
	}
	return 1;
}

/* ------------------------------------------ the rich presence script */

/*
 * Extracts `RichPresencePatch` from the r=patch JSON and leaves it in `rp_path`.
 *
 * WHY A SEPARATE FILE
 * ===================
 * It is ~5 KB of script WITH NEWLINES IN IT, and the set's `.TXT` format is one
 * definition per line. Putting it inside would mean inventing an escaping
 * scheme, and the PSP-side reader would have to undo it -- two more places to
 * get it wrong, all to avoid creating a file.
 *
 * WHY IT IS WRITTEN BEFORE THE SET
 * ================================
 * Because the PSP side waits for the `.TXT` to appear and loads both things as
 * soon as it sees it. `ra_api_json_to_set` renames its output at the end, so if
 * the script is written first, the `.TXT` appearing is still the single signal
 * and means "everything ready". The other way round there would be a window --
 * short, real and extremely hard to reproduce -- in which the game starts with
 * achievements and without presence.
 *
 * It is NOT written to a partial and renamed, and that is deliberate: nobody is
 * waiting for it. The only thing the PSP side waits for is the `.TXT`.
 *
 * Returns 1 if the script was written. Having NO script is normal -- many games
 * do not -- and returns 0 without noise.
 */
static int is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int hex_val(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return 0;
}

/* Writes `cp` as UTF-8 and returns how many bytes it took (1..4). */
static int utf8_put(char *dst, unsigned cp)
{
	if (cp < 0x80u) {
		dst[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800u) {
		dst[0] = (char)(0xC0u | (cp >> 6));
		dst[1] = (char)(0x80u | (cp & 0x3Fu));
		return 2;
	}
	if (cp < 0x10000u) {
		dst[0] = (char)(0xE0u | (cp >> 12));
		dst[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
		dst[2] = (char)(0x80u | (cp & 0x3Fu));
		return 3;
	}
	dst[0] = (char)(0xF0u | (cp >> 18));
	dst[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
	dst[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
	dst[3] = (char)(0x80u | (cp & 0x3Fu));
	return 4;
}

int ra_api_json_to_rp(const char *json_path, const char *rp_path)
{
	static const char key[] = "\"RichPresencePatch\"";
	static char buf[1024];
	static char outbuf[512];
	SceUID in, out = -1;
	int n, i, m = 0, ns = 0;
	int matched = 0;           /* letters of `key` seen so far */
	int prev_ok = 1;           /* the previous character allows a key to start */
	int phase = 0;             /* 0 searching, 1 past key, 2 inside, 3 done */
	int escape = 0, u_left = 0;
	unsigned cp = 0, high = 0;
	unsigned total = 0;

	in = sceIoOpen(json_path, SCE_O_RDONLY, 0);
	if (in < 0)
		return 0;

	while (phase != 3 && (n = sceIoRead(in, buf, sizeof(buf))) > 0) {
		for (i = 0; i < n && phase != 3; i++) {
			char c = buf[i];

			if (phase == 0) {
				/*
				 * The key only counts if it starts where a key can start:
				 * after a `{` or a `,`. Without this, an achievement title
				 * containing the literal text would trigger it -- unlikely,
				 * but the JSON carries 144 titles written by people.
				 */
				if (c == key[matched] && (matched > 0 || prev_ok)) {
					matched++;
					if (matched == (int)sizeof(key) - 1) {
						phase = 1;
						matched = 0;
					}
				} else {
					matched = (c == key[0] && prev_ok) ? 1 : 0;
				}
				if (!is_space(c))
					prev_ok = (c == '{' || c == ',');
				continue;
			}

			if (phase == 1) {
				if (is_space(c) || c == ':')
					continue;
				if (c != '"') {
					/* `"RichPresencePatch": null` -- the game has none. */
					phase = 3;
					break;
				}
				out = sceIoOpen(rp_path,
						SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
				if (out < 0) {
					sceIoClose(in);
					ra_net_log("[rp] could not create the script file\n");
					return 0;
				}
				phase = 2;
				continue;
			}

			/* phase 2: inside the JSON string. */
			if (u_left > 0) {
				/*
				 * \uXXXX -> REAL UTF-8, not a '?'.
				 *
				 * setjson.c does write '?' in achievement titles, and there
				 * that is correct: a title is seen in a local banner. This is
				 * a different thing -- the text ends up PUBLISHED on the
				 * RetroAchievements profile, and the Mega Man set uses a heart
				 * for lives. Turning that into "??x3" would be breaking
				 * something visible to save twenty lines.
				 *
				 * It passes through whole: rcheevos copies Display text as
				 * opaque bytes, and the `m=` app_enc escapes any non-
				 * alphanumeric byte, so UTF-8 reaches the server correctly.
				 */
				u_left--;
				cp = cp * 16u + (unsigned)hex_val(c);
				if (u_left == 0) {
					if (cp >= 0xD800u && cp <= 0xDBFFu) {
						/* High half of a surrogate pair: the real
						 * character is unknown until the other half. */
						high = cp;
					} else {
						if (high && cp >= 0xDC00u && cp <= 0xDFFFu) {
							cp = 0x10000u + ((high - 0xD800u) << 10) +
							     (cp - 0xDC00u);
							high = 0;
						}
						ns += utf8_put(outbuf + ns, cp);
					}
					cp = 0;
				}
			} else if (escape) {
				escape = 0;
				switch (c) {
				case 'n': outbuf[ns++] = '\n'; break;
				case 't': outbuf[ns++] = '\t'; break;
				case 'r': break;   /* the PSP side splits on '\n' */
				case 'b': case 'f': break;
				case 'u': u_left = 4; break;
				default:  outbuf[ns++] = c; break;   /* \" \\ \/ */
				}
			} else if (c == '\\') {
				escape = 1;
			} else if (c == '"') {
				phase = 3;
			} else {
				outbuf[ns++] = c;
			}

			if (ns >= (int)sizeof(outbuf) - 8) {
				sceIoWrite(out, outbuf, ns);
				total += (unsigned)ns;
				ns = 0;
			}
		}
		(void)m;
	}

	sceIoClose(in);
	if (out < 0)
		return 0;
	if (ns > 0) {
		sceIoWrite(out, outbuf, ns);
		total += (unsigned)ns;
	}
	sceIoClose(out);

	if (total == 0) {
		/* Empty string: not a script, and leaving the file would make the PSP
		 * side log "it is empty" on every boot over something that is not a
		 * failure. */
		sceIoRemove(rp_path);
		return 0;
	}

	{
		char l[160];
		int k = 0;

		k = app(l, k, (int)sizeof(l), "[rp] rich presence script: ");
		k = app_num(l, k, (int)sizeof(l), total);
		k = app(l, k, (int)sizeof(l), " bytes at ");
		k = app(l, k, (int)sizeof(l), rp_path);
		app(l, k, (int)sizeof(l), "\n");
		ra_net_log(l);
	}
	return 1;
}

void ra_api_remember_unlock(unsigned int ra_game_id, unsigned int achievement_id)
{
	int slot;

	if (ra_game_id == 0 || achievement_id == 0)
		return;
	if (ra_api_already_unlocked(ra_game_id, achievement_id))
		return;

	/*
	 * g_unlocks is deliberately NOT consulted. `unlocks=0` switches off
	 * REQUESTING the list from the server, which is the risky part; remembering
	 * what we have just celebrated costs not one byte of network. With the
	 * setting off, banners still do not repeat within the same Vita session.
	 */
	slot = unl_slot(ra_game_id);
	if (slot < 0 || g_unl_count[slot] >= RA_API_UNLOCK_PER_GAME) {
		ra_net_log("[api] no room to remember this unlock; it may raise a banner "
			   "again if the game is restarted\n");
		return;
	}
	g_unl_id[slot][g_unl_count[slot]++] = achievement_id;

	{
		char l[96];
		int m = 0;

		m = app(l, m, (int)sizeof(l), "[api] achievement ");
		m = app_num(l, m, (int)sizeof(l), achievement_id);
		app(l, m, (int)sizeof(l), " recorded: it will not raise another banner "
		    "this session\n");
		ra_net_log(l);
	}
}

int ra_api_already_unlocked(unsigned int ra_game_id, unsigned int achievement_id)
{
	int i, j;

	for (i = 0; i < g_unl_games; i++) {
		if (g_unl_game[i] != ra_game_id)
			continue;
		for (j = 0; j < g_unl_count[i]; j++)
			if (g_unl_id[i][j] == achievement_id)
				return 1;
		return 0;
	}
	return 0;
}

/* ----------------------------------------------------------- the session */

/*
 * startsession and ping share everything but the name and one parameter, so
 * they share a function. See ra_api.h for where each one's shape comes from.
 *
 * Both read ONLY the status line (RA_NET_READ_STATUS): startsession's response
 * carries the unlocks you already have, which would be useful, but reading it
 * costs the session's notifications. That trade is not worth it for a presence
 * request.
 */
/*
 * RICH PRESENCE: the text the PSP side sends through the mailbox as `RP <text>`.
 *
 * It lives here and not in main.c because the ping is what uses it, and because
 * this way the mailbox thread only has to copy it: one writes, the other reads,
 * and there is no shared state beyond these bytes.
 *
 * `volatile` for the same reason as g_ra_game_id: the mailbox thread writes it
 * and the session thread reads it. There is no lock, and that is acceptable --
 * the worst that can happen is a ping sending text from ten seconds ago, which
 * is exactly what it would have sent had the ping arrived slightly earlier.
 */
static volatile char g_rp[256];

void ra_api_set_rich_presence(const char *text)
{
	unsigned i = 0;

	if (!text) {
		g_rp[0] = '\0';
		return;
	}
	while (text[i] && i < sizeof(g_rp) - 1) {
		g_rp[i] = text[i];
		i++;
	}
	g_rp[i] = '\0';
}

static int session_call(const char *r, unsigned int ra_game_id, int with_version)
{
	/*
	 * 512, not 256. The body now carries the escaped rich presence text, and a
	 * 256-character `m=` with escapes can triple in size. With 256 the ping
	 * would have been silently trimmed: app_enc respects the cap and says
	 * nothing, so the symptom would have been a presence truncated mid-word and
	 * no log line to explain it.
	 */
	char body[512];
	static char resp[256];
	int n = 0, status;

	if (!ra_api_submit_enabled())
		return 0;
	if (ra_game_id == 0) {
		ra_net_log("[api] no RetroAchievements id in the HELLO: no session is "
			   "opened. The set has to carry the `game` line -- regenerate it "
			   "with tools/ra_fetch.py\n");
		return 0;
	}

	n = app(body, n, (int)sizeof(body), "r=");
	n = app(body, n, (int)sizeof(body), r);
	n = app(body, n, (int)sizeof(body), "&u=");
	n = app_enc(body, n, (int)sizeof(body), g_user);
	n = app(body, n, (int)sizeof(body), "&t=");
	n = app_enc(body, n, (int)sizeof(body), g_token);
	n = app(body, n, (int)sizeof(body), "&g=");
	n = app_num(body, n, (int)sizeof(body), ra_game_id);
	if (with_version) {
		/* `l` is the client version. rcheevos sends its own; we send ours,
		 * because we are not rcheevos and saying we are would be lying to the
		 * server about who is playing. */
		n = app(body, n, (int)sizeof(body), "&l=");
		n = app_enc(body, n, (int)sizeof(body), "ra_psp/0.1");
	}

	/*
	 * `m=` is the rich presence, and it is what makes the profile say "on stage
	 * 3 with 2 lives" instead of just "playing".
	 *
	 * Only if there is text: sending an empty `m=` is not the same as not
	 * sending it, and would wipe a previous ping's good presence.
	 */
	if (g_rp[0]) {
		n = app(body, n, (int)sizeof(body), "&m=");
		app_enc(body, n, (int)sizeof(body), (const char *)g_rp);
	}

	status = ra_net_post("retroachievements.org", "/dorequest.php", body,
			     resp, (int)sizeof(resp), RA_NET_READ_STATUS);

	{
		char line[128];
		int m = 0;

		m = app(line, m, (int)sizeof(line), "[api] ");
		m = app(line, m, (int)sizeof(line), r);
		m = app(line, m, (int)sizeof(line), " game ");
		m = app_num(line, m, (int)sizeof(line), ra_game_id);
		m = app(line, m, (int)sizeof(line), " -> HTTP ");
		m = app_num(line, m, (int)sizeof(line), (unsigned)(status < 0 ? 0 : status));
		if (status < 0)
			m = app(line, m, (int)sizeof(line), " (transport failure)");
		app(line, m, (int)sizeof(line), "\n");
		ra_net_log(line);
	}
	return status == 200;
}

int ra_api_start_session(unsigned int ra_game_id)
{
	return session_call("startsession", ra_game_id, 1);
}

int ra_api_ping(unsigned int ra_game_id)
{
	return session_call("ping", ra_game_id, 0);
}

/* -------------------------------------------------------------- the unlock */

int ra_api_award(unsigned int achievement_id)
{
	char body[512];
	char sig[33];
	/*
	 * 2560, not 768. Cloudflare's headers for this endpoint run to about 600
	 * bytes (Date, Server, Nel, Cf-Ray, Report-To, Alt-Svc, five X-*...) and the
	 * body comes AFTER all of them, so 768 left under 100 bytes of margin.
	 *
	 * It is not claimed that this cut the body on the first real unlock: the log
	 * trimmed the line to 400 characters and those headers' real size was never
	 * measured. What is certain is that the margin was under 100 bytes and one
	 * more header would have broken it silently. The demonstrated bug from that
	 * run is a different one: the first '{'.
	 */
	static char resp[2560];
	int n = 0, status;

	if (!ra_api_submit_enabled())
		return 0;

	/* The signature: MD5 of id + user + hardcore, concatenated as text. */
	{
		md5_state_t md5;
		md5_byte_t digest[16];
		char num[16];
		static const char *hex = "0123456789abcdef";
		int i, len;

		md5_init(&md5);

		len = app_num(num, 0, (int)sizeof(num), achievement_id);
		md5_append(&md5, (const md5_byte_t *)num, len);
		md5_append(&md5, (const md5_byte_t *)g_user, (int)slen(g_user));
		num[0] = g_hardcore ? '1' : '0';
		md5_append(&md5, (const md5_byte_t *)num, 1);

		md5_finish(&md5, digest);
		for (i = 0; i < 16; i++) {
			sig[i * 2]     = hex[(digest[i] >> 4) & 0xF];
			sig[i * 2 + 1] = hex[digest[i] & 0xF];
		}
		sig[32] = '\0';
	}

	n = app(body, n, (int)sizeof(body), "r=awardachievement&u=");
	n = app_enc(body, n, (int)sizeof(body), g_user);
	n = app(body, n, (int)sizeof(body), "&t=");
	n = app_enc(body, n, (int)sizeof(body), g_token);
	n = app(body, n, (int)sizeof(body), "&a=");
	n = app_num(body, n, (int)sizeof(body), achievement_id);
	n = app(body, n, (int)sizeof(body), "&h=");
	n = app(body, n, (int)sizeof(body), g_hardcore ? "1" : "0");
	n = app(body, n, (int)sizeof(body), "&v=");
	app(body, n, (int)sizeof(body), sig);

	/*
	 * The status line only. Reading the body here would cost the rest of the
	 * session's notifications, and this is the path taken on EVERY achievement.
	 *
	 * What is lost: telling {"Success":true} from {"Success":false} and the
	 * server's error text. What is NOT lost: the unlock is sent all the same and
	 * the HTTP code is logged. Nothing consumes this function's return value --
	 * main.c ignores it -- so the real cost is detail in the log, not behaviour.
	 */
	status = ra_net_post("retroachievements.org", "/dorequest.php", body,
			     resp, (int)sizeof(resp), RA_NET_READ_STATUS);

	{
		char line[256];
		int m = 0;

		m = app(line, m, (int)sizeof(line), "[api] awardachievement ");
		m = app_num(line, m, (int)sizeof(line), achievement_id);
		m = app(line, m, (int)sizeof(line), " -> HTTP ");
		m = app_num(line, m, (int)sizeof(line), (unsigned)(status < 0 ? 0 : status));
		if (status < 0)
			m = app(line, m, (int)sizeof(line), " (transport failure)");
		app(line, m, (int)sizeof(line), "\n");
		ra_net_log(line);
	}

	/*
	 * There is no body to interpret: with RA_NET_READ_STATUS there is only the
	 * header. The decision is made on the HTTP code, and what is known and what
	 * is not is stated plainly.
	 *
	 * That a 200 does not distinguish {"Success":true} from {"Success":false}
	 * matters less than it looks: RA uses HTTP codes for the serious cases -- an
	 * early connectivity test got a 401 for sending a request with no
	 * credentials -- and the "User already has this achievement awarded" case,
	 * which rcheevos treats as success, also arrives as 200. The two
	 * indistinguishable 200s are "accepted" and "you already had it", and both
	 * are success.
	 */
	if (status == 200) {
		ra_net_log("[api] HTTP 200: the server accepted the request. The body is "
			   "not read (it breaks the banners), so \"accepted\" cannot be "
			   "told from \"you already had it\" -- both are success\n");
		return 1;
	}

	if (status > 0)
		ra_net_log("[api] REJECTED: the server answered with a code other than "
			   "200. With bad credentials, RA returns 401\n");
	else
		ra_net_log("[api] REJECTED: there was no response. The code above says "
			   "where the transport failed\n");
	return 0;
}
