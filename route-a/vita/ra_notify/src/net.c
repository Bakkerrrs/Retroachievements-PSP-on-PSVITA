/*
 * ra_psp - route-a/vita/ra_notify/src/net.c
 *
 * See net.h for why plain HTTP and why this lives on the Vita.
 *
 * Every signature comes from VitaSDK's headers, not from memory:
 *   psp2/net/net.h        sceNetInit, sceNetSocket, sceNetConnect, sceNetSend,
 *                         sceNetRecv, sceNetSocketClose, sceNetHtons,
 *                         sceNetResolverCreate, sceNetResolverStartNtoa
 *   psp2common/net.h      SceNetSockaddrIn, SCE_NET_AF_INET (402),
 *                         SCE_NET_SOCK_STREAM (329), SCE_NET_IPPROTO_TCP (282)
 */

#ifndef RA_NO_NET
#include <psp2/net/net.h>
#endif
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/clib.h>
#ifndef RA_NO_NET
#include <psp2/io/fcntl.h>
#endif

#include "net.h"
#ifndef RA_NO_NET
#include "httpbody.h"
#endif

/* The log is defined by logmini.h in the unit that includes it; here it is only
 * declared, so it can be used without duplicating the machinery. */
void ra_net_log(const char *s);

/*
 * memcpy and memset for the whole module.
 *
 * It links with -nostdlib, so there is no libc. They are needed for two reasons:
 * md5.c (vendored untouched) calls them by name, and GCC also synthesises calls
 * to them for struct copies even when nobody writes one. They are one-line
 * wrappers over what SceLibKernel already exports.
 */
void *memcpy(void *d, const void *s, unsigned int n)
{
	return sceClibMemcpy(d, s, n);
}

void *memset(void *d, int c, unsigned int n)
{
	return sceClibMemset(d, c, n);
}

/*
 * From here on, nothing under RA_NO_NET. The memcpy/memset above stay: the whole
 * module needs them and GCC synthesises calls to them on its own.
 */
#ifndef RA_NO_NET

/* Defined in the logging helpers section, further down. */
static void loghex(const char *a, int v);

/* Memory pool for the network stack. 64 KB is what VitaSDK's examples use;
 * SceNet asks for it up front and does not grow. */
#define RA_NET_POOL_SIZE (64 * 1024)
static char g_net_pool[RA_NET_POOL_SIZE];
static int  g_net_ready;

int ra_net_init(void)
{
	SceNetInitParam p;
	int res;

	if (g_net_ready)
		return 0;

	p.memory = g_net_pool;
	p.size = sizeof(g_net_pool);
	p.flags = 0;

	res = sceNetInit(&p);
	/*
	 * The RAW value goes to the log. Until now only this function's return value
	 * was logged (0 whether sceNetInit gave 0 or EBUSY), and those two cases are
	 * not the same: EBUSY is "SceShell already had it up" and 0 is "we brought it
	 * up ourselves inside SceShell". Telling them apart matters for diagnosing
	 * the notifications, and it was not possible.
	 */
	loghex("[net] sceNetInit (raw) = ", res);

	/*
	 * SCE_NET_ERROR_EBUSY = the stack is ALREADY up, and that is the normal case:
	 * SceShell has been connected since the console booted. It is not a failure.
	 *
	 * MEASURED on hardware: sceNetInit returned 0x80410110. The first version of
	 * this tolerated 0x80410103 with a comment saying "already initialised", and
	 * that number was invented -- the header says 0x80410103 is
	 * SCE_NET_ERROR_ESRCH, which has nothing to do with it. Hence the named
	 * constant from psp2common/net.h:33 and not a literal.
	 *
	 * We carry on without assuming the stack is usable: if it were not, the
	 * socket or the resolver would fail and it would show in the log with its
	 * code. That is preferable to assuming EBUSY means what I think it means.
	 */
	if (res < 0 && (unsigned)res != (unsigned)SCE_NET_ERROR_EBUSY)
		return res;

	g_net_ready = 1;
	return 0;
}

/* Resolves a name to IPv4. Returns 0 and fills in `addr`, or negative. */
static int resolve(const char *host, SceNetInAddr *addr)
{
	int rid, res;

	rid = sceNetResolverCreate("ra_psp", 0, 0);
	if (rid < 0)
		return rid;

	/* 5 s timeout, 3 retries. Cloudflare answers fast; if it does not answer,
	 * better to give up early than leave the thread hanging. */
	res = sceNetResolverStartNtoa(rid, host, addr, 5 * 1000 * 1000, 3, 0);
	sceNetResolverDestroy(rid);
	return res;
}

/* The SDK's, not a hand-written one: GCC recognises the equivalent loop and
 * emits a call to strlen(), which does not exist under -nostdlib. Learned at
 * link time. */
static unsigned int str_len(const char *s)
{
	return s ? (unsigned int)sceClibStrnlen(s, 0x10000) : 0;
}

/* Appends to a buffer, respecting the cap. Returns the new length. */
static int append(char *dst, int used, int cap, const char *s)
{
	while (s && *s && used < cap - 1)
		dst[used++] = *s++;
	dst[used] = '\0';
	return used;
}

static int append_num(char *dst, int used, int cap, unsigned int v)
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

/*
 * How many bytes have been received in total across the session. For the log
 * only.
 *
 * The ~256-byte limit is measured to be PER TRANSACTION -- eight of 16 bytes in
 * a row, 128 in total, broke nothing -- but no more than 128 was ever
 * accumulated, so a cumulative cap between 129 and 256 is not ruled out. This
 * counter turns that doubt into something the ordinary logs answer: if the
 * banners ever die after several unlocks, the number here says at what cumulative
 * total it happened.
 */
static int g_net_total_read;

int ra_net_post(const char *host, const char *path, const char *body,
		char *out, int out_size, int max_read)
{
	SceNetInAddr ip;
	SceNetSockaddrIn sa;
	char req[1024];
	int sock, res, len, got = 0, status = -1;

	if (out_size < 2)
		return -1;
	out[0] = '\0';

	res = ra_net_init();
	if (res < 0)
		return res;

	res = resolve(host, &ip);
	if (res < 0)
		return res;

	sock = sceNetSocket("ra_psp", SCE_NET_AF_INET, SCE_NET_SOCK_STREAM,
			    SCE_NET_IPPROTO_TCP);
	if (sock < 0)
		return sock;

	sceClibMemset(&sa, 0, sizeof(sa));
	sa.sin_family = SCE_NET_AF_INET;
	sa.sin_port = sceNetHtons(80);
	sa.sin_addr = ip;

	res = sceNetConnect(sock, (SceNetSockaddr *)&sa, sizeof(sa));
	if (res < 0) {
		sceNetSocketClose(sock);
		return res;
	}

	/* HTTP/1.1 by hand. `Connection: close` on purpose: with no keep-alive, the
	 * end of the body is the socket closing and neither Content-Length nor
	 * chunked has to be interpreted. Less code, less to go wrong. */
	len = 0;
	len = append(req, len, (int)sizeof(req), "POST ");
	len = append(req, len, (int)sizeof(req), path);
	len = append(req, len, (int)sizeof(req), " HTTP/1.1\r\nHost: ");
	len = append(req, len, (int)sizeof(req), host);
	len = append(req, len, (int)sizeof(req),
		     "\r\nUser-Agent: ra_psp/0.1\r\n"
		     "Content-Type: application/x-www-form-urlencoded\r\n"
		     "Connection: close\r\nContent-Length: ");
	len = append_num(req, len, (int)sizeof(req), str_len(body));
	len = append(req, len, (int)sizeof(req), "\r\n\r\n");
	len = append(req, len, (int)sizeof(req), body);

	res = sceNetSend(sock, req, (unsigned)len, 0);
	if (res < 0) {
		sceNetSocketClose(sock);
		return res;
	}

	/*
	 * The read cap is half the fix for the banner failure: see
	 * RA_NET_READ_STATUS in net.h. Reading too much gives no error, it gives a
	 * PROCESS with no notifications until the Vita is rebooted, so the cap is
	 * enforced here and not left to the caller's judgement.
	 */
	{
		int cap = out_size - 1;

		if (max_read > 0 && max_read < cap)
			cap = max_read;
		else if (max_read == RA_NET_READ_ALL)
			/*
			 * The warning says "this process" and not "this session", and the
			 * difference is measured: in the 24-Aug-2026 run ra_fetch read 20827
			 * bytes in the Adrenaline process and ra_notify's next four banners,
			 * in SceShell, came out with send=0x00000000 -- the achievement one
			 * with the game running included.
			 *
			 * That is why who reads matters: it cannot be known from in here, so
			 * the warning describes the consequence and leaves the judgement to
			 * the module's log. In ra_fetch it is harmless; in ra_notify it is
			 * the session.
			 */
			ra_net_log("[net] WARNING: about to read the WHOLE response. That "
				   "breaks THIS PROCESS's notifications (0x80106301) until the "
				   "Vita is rebooted. Harmless in ra_fetch, which runs in the "
				   "Adrenaline process and notifies nothing; serious in "
				   "ra_notify. See docs/devlog/13-sets-without-a-pc.md\n");

		for (;;) {
			res = sceNetRecv(sock, out + got, (unsigned)(cap - got), 0);
			if (res <= 0)
				break;
			got += res;
			if (got >= cap)
				break;
		}
	}
	out[got] = '\0';
	sceNetSocketClose(sock);

	g_net_total_read += got;
	{
		char l[96];
		int n = 0;

		n = append(l, n, (int)sizeof(l), "[net] read ");
		n = append_num(l, n, (int)sizeof(l), (unsigned)got);
		n = append(l, n, (int)sizeof(l), " bytes (session total: ");
		n = append_num(l, n, (int)sizeof(l), (unsigned)g_net_total_read);
		append(l, n, (int)sizeof(l), ")\n");
		ra_net_log(l);
	}

	/* "HTTP/1.1 200 OK" -> 200. No parser: the three digits are at a fixed
	 * position on the first line. */
	if (got > 12 && out[0] == 'H' && out[4] == '/')
		status = (out[9] - '0') * 100 + (out[10] - '0') * 10 + (out[11] - '0');

	/*
	 * With a read cap, falling short is NORMAL and not a warning: it stops on
	 * purpose. The warning only makes sense when the whole response was asked for
	 * and it still did not fit.
	 */
	if (max_read == RA_NET_READ_ALL && got >= out_size - 1)
		ra_net_log("[net] WARNING: the response filled the buffer; the body may "
			   "be cut short and unusable\n");

	return status;
}

/* --------------------------------------------------------- download to file */
/*
 * The same as ra_net_post but with NO response buffer: the body is written to a
 * file as it arrives.
 *
 * It exists because r=patch is 226 KB and there are not 226 KB of bss in a
 * SceShell module. The chunking is undone by httpbody.c, which is tested on the
 * host against the real response. See docs/devlog/13-sets-without-a-pc.md.
 *
 * THIS BREAKS THE SESSION'S NOTIFICATIONS, with no remedy until reboot. It is
 * not a tolerated side effect, it is part of the design: it is only called when
 * there is NO set for the game, and a session without a set has no achievement
 * to announce.
 */

struct sink_ctx {
	SceUID fd;
	int    write_error;
	unsigned written;
};

static void file_sink(void *user, const char *data, int len)
{
	struct sink_ctx *c = (struct sink_ctx *)user;
	int n;

	if (c->fd < 0 || c->write_error)
		return;
	n = sceIoWrite(c->fd, data, (unsigned)len);
	if (n != len) {
		/* Full card, or the file closed. It is flagged and writing stops:
		 * carrying on would leave a half-file that looks good. */
		c->write_error = n < 0 ? n : -1;
		return;
	}
	c->written += (unsigned)len;
}

int ra_net_post_to_file(const char *host, const char *path, const char *body,
			const char *out_path, struct ra_net_download *info)
{
	static char buf[2048];
	struct ra_http_body h;
	struct sink_ctx ctx;
	SceNetInAddr ip;
	SceNetSockaddrIn sa;
	char req[1024];
	int sock, res, len, feeding = 1;

	info->status = 0;
	info->bytes = 0;
	info->complete = 0;
	info->error = 0;
	info->gzipped = 0;

	res = ra_net_init();
	if (res < 0) {
		info->error = res;
		return 0;
	}
	res = resolve(host, &ip);
	if (res < 0) {
		info->error = res;
		return 0;
	}

	ctx.fd = sceIoOpen(out_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (ctx.fd < 0) {
		info->error = ctx.fd;
		ra_net_log("[net] could not create the download file\n");
		return 0;
	}
	ctx.write_error = 0;
	ctx.written = 0;

	sock = sceNetSocket("ra_psp_dl", SCE_NET_AF_INET, SCE_NET_SOCK_STREAM,
			    SCE_NET_IPPROTO_TCP);
	if (sock < 0) {
		sceIoClose(ctx.fd);
		info->error = sock;
		return 0;
	}

	sceClibMemset(&sa, 0, sizeof(sa));
	sa.sin_family = SCE_NET_AF_INET;
	sa.sin_port = sceNetHtons(80);
	sa.sin_addr = ip;

	res = sceNetConnect(sock, (SceNetSockaddr *)&sa, sizeof(sa));
	if (res < 0) {
		sceNetSocketClose(sock);
		sceIoClose(ctx.fd);
		info->error = res;
		return 0;
	}

	len = 0;
	len = append(req, len, (int)sizeof(req), "POST ");
	len = append(req, len, (int)sizeof(req), path);
	len = append(req, len, (int)sizeof(req), " HTTP/1.1\r\nHost: ");
	len = append(req, len, (int)sizeof(req), host);
	len = append(req, len, (int)sizeof(req),
		     "\r\nUser-Agent: ra_psp/0.1\r\n"
		     "Content-Type: application/x-www-form-urlencoded\r\n"
		     "Accept-Encoding: gzip\r\n"
		     "Connection: close\r\nContent-Length: ");
	len = append_num(req, len, (int)sizeof(req), str_len(body));
	len = append(req, len, (int)sizeof(req), "\r\n\r\n");
	len = append(req, len, (int)sizeof(req), body);

	res = sceNetSend(sock, req, (unsigned)len, 0);
	if (res < 0) {
		sceNetSocketClose(sock);
		sceIoClose(ctx.fd);
		info->error = res;
		return 0;
	}

	ra_http_body_init(&h);
	for (;;) {
		res = sceNetRecv(sock, buf, (unsigned)sizeof(buf), 0);
		if (res <= 0)
			break;
		g_net_total_read += res;
		if (feeding) {
			feeding = ra_http_body_feed(&h, buf, res, file_sink, &ctx);
			if (feeding <= 0)
				break;
		}
		if (ctx.write_error)
			break;
	}

	sceNetSocketClose(sock);
	sceIoClose(ctx.fd);

	info->status = h.status;
	info->bytes = ctx.written;
	info->gzipped = ra_http_header_has(&h, "content-encoding", "gzip");
	info->complete = h.complete && !h.malformed && !ctx.write_error;
	if (ctx.write_error)
		info->error = ctx.write_error;

	{
		char l[192];
		int n = 0;

		n = append(l, n, (int)sizeof(l), "[net] download: HTTP ");
		n = append_num(l, n, (int)sizeof(l), (unsigned)h.status);
		n = append(l, n, (int)sizeof(l), ", wrote ");
		n = append_num(l, n, (int)sizeof(l), ctx.written);
		n = append(l, n, (int)sizeof(l), " bytes, chunked=");
		n = append(l, n, (int)sizeof(l), h.chunked ? "yes" : "no");
		n = append(l, n, (int)sizeof(l), ", gzip=");
		n = append(l, n, (int)sizeof(l), info->gzipped ? "yes" : "no");
		n = append(l, n, (int)sizeof(l), ", complete=");
		n = append(l, n, (int)sizeof(l), info->complete ? "yes" : "NO");
		append(l, n, (int)sizeof(l), "\n");
		ra_net_log(l);
	}
	if (h.malformed)
		ra_net_log("[net] download: the response could not be interpreted "
			   "(malformed chunking or enormous headers). The file is NOT "
			   "usable\n");
	if (ctx.write_error)
		ra_net_log("[net] download: failed to write. The card may be full. The "
			   "file is NOT usable\n");
	if (!h.malformed && !ctx.write_error && !h.complete)
		ra_net_log("[net] download: the server cut off before the end. The file "
			   "is NOT usable\n");

	return info->complete;
}

/* ------------------------------------------------------------ LOG HELPERS */

#ifdef RA_NOTIFY_PROBE
/* Only the probe uses this now. Outside the probe it would be an unused-function
 * warning, and those get fixed, not tolerated. */
static void logn(const char *a, const char *b)
{
	char line[256];
	int n = 0;

	n = append(line, n, (int)sizeof(line), a);
	n = append(line, n, (int)sizeof(line), b);
	append(line, n, (int)sizeof(line), "\n");
	ra_net_log(line);
}
#endif

/* In HEXADECIMAL. Sony's codes are 0x8041xxxx and in decimal they cannot be
 * looked up in any header -- the first diagnosis here cost a hand conversion
 * because the log said "-2143223536". */
static void loghex(const char *a, int v)
{
	static const char *hex = "0123456789ABCDEF";
	char line[128];
	unsigned u = (unsigned)v;
	int n = 0, i;

	n = append(line, n, (int)sizeof(line), a);
	if (v >= 0 && v < 1000) {
		/* HTTP status codes and zeros read better in decimal. */
		n = append_num(line, n, (int)sizeof(line), (unsigned)v);
	} else {
		n = append(line, n, (int)sizeof(line), "0x");
		for (i = 28; i >= 0; i -= 4)
			if (n < (int)sizeof(line) - 1)
				line[n++] = hex[(u >> i) & 0xF];
		line[n] = '\0';
	}
	append(line, n, (int)sizeof(line), "\n");
	ra_net_log(line);
}



/* ----------------------------------------------------------- STEPPED PROBE */
#ifdef RA_NOTIFY_PROBE
/* See net.h for what has been measured so far and why this probe waits for the
 * game. */

static SceNetInAddr g_probe_ip;

/*
 * A COMPLETE transaction with no pauses inside it.
 *
 * The previous version separated connect, send and recv by 50 s each, and that
 * invalidated it: Cloudflare closes the idle socket, so the recv returned 0
 * bytes. There was never a response to receive, and receiving data is precisely
 * the only thing the runs that break the banners do and that one did not.
 *
 * So the pauses now go BETWEEN transactions, not inside them. Each adds one
 * thing to the previous:
 *
 *   A  connect + close
 *   B  connect + send + close          (sends, does not read)
 *   C  connect + send + recv + close   (the real one)
 *
 * If the heartbeats die after C and not after A or B, what breaks things is
 * RECEIVING data.
 */
/*
 * recv_limit:  0 = do not read
 *             >0 = read UP TO that many bytes and close, without reaching the end
 *             -1 = drain until the server closes (EOF)
 * chunk:       how many bytes are asked for on EACH sceNetRecv call
 *
 * `chunk` is separate from the total on purpose. F asked for 16 bytes in one go
 * and broke nothing; G asked for 256 and broke. It is not known whether what
 * counts is the total read or the size asked for per call, and the difference is
 * everything: if it is the per-call size, the whole response can be read in
 * 16-byte chunks and nothing is lost.
 */
static void tx(const char *name, int do_send, int recv_limit, int chunk)
{
	static char resp[2560];
	SceNetSockaddrIn sa;
	char req[512];
	int sock, res, len, got = 0;

	logn("[probe] ---- TRANSACTION: ", name);

	sock = sceNetSocket("ra_psp_probe", SCE_NET_AF_INET, SCE_NET_SOCK_STREAM,
			    SCE_NET_IPPROTO_TCP);
	loghex("[probe]   socket = ", sock);
	if (sock < 0)
		return;

	sceClibMemset(&sa, 0, sizeof(sa));
	sa.sin_family = SCE_NET_AF_INET;
	sa.sin_port = sceNetHtons(80);
	sa.sin_addr = g_probe_ip;
	res = sceNetConnect(sock, (SceNetSockaddr *)&sa, sizeof(sa));
	loghex("[probe]   connect = ", res);
	if (res < 0) {
		sceNetSocketClose(sock);
		return;
	}

	if (do_send) {
		len = append(req, 0, (int)sizeof(req),
			     "POST /dorequest.php HTTP/1.1\r\n"
			     "Host: retroachievements.org\r\n"
			     "User-Agent: ra_psp/0.1\r\n"
			     "Content-Type: application/x-www-form-urlencoded\r\n"
			     "Connection: close\r\nContent-Length: 6\r\n\r\nr=ping");
		res = sceNetSend(sock, req, (unsigned)len, 0);
		loghex("[probe]   send = ", res);
	}

	if (recv_limit != 0) {
		int cap = recv_limit > 0 ? recv_limit : (int)sizeof(resp) - 1;
		int calls = 0;

		if (cap > (int)sizeof(resp) - 1)
			cap = (int)sizeof(resp) - 1;
		for (;;) {
			int want = cap - got;

			if (chunk > 0 && want > chunk)
				want = chunk;
			res = sceNetRecv(sock, resp + got, (unsigned)want, 0);
			calls++;
			if (res <= 0)
				break;
			got += res;
			if (got >= cap)
				break;
		}
		resp[got] = '\0';
		loghex("[probe]   bytes received = ", got);
		loghex("[probe]   recv calls = ", calls);
		if (got == 0)
			ra_net_log("[probe]   NOTE: 0 bytes. With no response to receive, "
				   "this transaction does NOT prove what it claims\n");
	}

	res = sceNetSocketClose(sock);
	loghex("[probe]   close = ", res);
	logn("[probe]   done: ", name);
}

void ra_net_probe_steps(void)
{
	int res;

	/*
	 * The wait says OUT LOUD that it is still waiting, and gives up at 180 s.
	 *
	 * The previous version was a mute `while` with no way out, and it cost a
	 * whole user boot: the signal it waited on never went to 1 (an edit of mine
	 * was lost), so the probe waited forever and the log said neither that it was
	 * still waiting nor why. A probe that can wait indefinitely will end up
	 * waiting indefinitely, and then it measures nothing. Giving up and saying so
	 * is worse than getting it right, but far better than staying quiet.
	 */
	{
		int waited = 0;

		ra_net_log("[probe] probe: waiting for the game to start\n");
		while (!ra_probe_game_running()) {
			sceKernelDelayThread(2 * 1000 * 1000);
			waited += 2;
			if (waited % 30 == 0)
				loghex("[probe] still waiting for the game, seconds = ", waited);
			if (waited >= 180) {
				ra_net_log("[probe] 180 s with no signal from the game. "
					   "Starting ANYWAY, but note: if the game was not "
					   "running, this result is NOT valid -- that is the "
					   "condition in which the failure does not "
					   "reproduce\n");
				break;
			}
		}
	}
	if (ra_probe_game_running())
		ra_net_log("[probe] game detected; 20 s of slack and then we start\n");
	sceKernelDelayThread(20 * 1000 * 1000);

	/* sceNetInit and the resolver were ruled out in an earlier run; they are done
	 * once and outside the transactions' clock. */
	res = ra_net_init();
	loghex("[probe] ra_net_init = ", res);
	res = resolve("retroachievements.org", &g_probe_ip);
	loghex("[probe] resolve = ", res);
	if (res < 0) {
		ra_net_log("[probe] with no DNS there is nothing to measure\n");
		return;
	}

	/*
	 * ALREADY MEASURED:
	 *
	 *   A  connect + close                -> heartbeats 7,8,9     send=0      OK
	 *   B  connect + send + close         -> heartbeats 10,11,12  send=0      OK
	 *   C  + a 990-byte recv              -> heartbeat 13 at      0x80106301  DEAD
	 *   D  + a ONE-byte recv              -> heartbeats 7,8,9     send=0      OK
	 *   E  + full recv, 997 bytes         -> heartbeat 10 at      0x80106301  DEAD
	 *
	 * And it does NOT recover. The sysmodule stays loaded (IsLoaded = 0),
	 * reloading it returns 0 and changes nothing,
	 * sceNotificationUtilBgAppInitialize likewise, and
	 * sceNotificationUtilCleanHistory returned 0xFB37E97E -- which does not even
	 * have the shape of a Sony error code (0x8xxxxxxx) and is given no meaning
	 * here. Those are the three functions that exist in
	 * psp2/notificationutil.h: there is no fourth to try.
	 *
	 * So the path is no longer to repair, it is NOT TO BREAK. And D leaves a
	 * crack: one byte can be read without consequences. If there is a cap below
	 * which reading is safe, the fix is to read only up to it.
	 *
	 * These four bound it, and also separate the two possible explanations:
	 *
	 *   F  16 bytes    (the status line "HTTP/1.1 200 OK" fits in 15)
	 *   G  256 bytes
	 *   H  768 bytes   -- the response is ~997, so this does NOT reach EOF
	 *   I  drain       -- if H holds and I breaks, what breaks is reaching the
	 *                     end, not the volume
	 */
	/*
	 * THE QUESTION THAT DECIDES WHETHER THE FIX HOLDS.
	 *
	 * It is already measured that what breaks things is the TOTAL received and
	 * not the per-call size: 990 bytes in 63 chunks of 16 broke just as 990 in
	 * one go did. And that 16 bytes in one go breaks nothing. The cap is between
	 * 16 and 256.
	 *
	 * What is NOT known is whether that cap is per transaction or CUMULATIVE
	 * across the process. And it changes everything: reading only the status line
	 * (16 bytes) would be a viable fix if it is per transaction, and a time bomb
	 * if it is cumulative -- it would work for the first few achievements and
	 * break around the sixteenth, which is exactly the kind of failure testing
	 * does not find.
	 *
	 * Twelve 16-byte transactions add up to 192, below the 256 that breaks. If
	 * the heartbeats die mid-series, it is cumulative. If they survive all twelve
	 * and are then killed by the 256-byte control, it is per transaction.
	 */
#define GAP() sceKernelDelayThread(30 * 1000 * 1000)
	{
		int i;

		for (i = 1; i <= 12; i++) {
			char name[64];
			int n = 0;

			GAP();
			n = append(name, n, (int)sizeof(name), "P");
			n = append_num(name, n, (int)sizeof(name), (unsigned)i);
			n = append(name, n, (int)sizeof(name), " of 12: 16 bytes, cumulative ");
			n = append_num(name, n, (int)sizeof(name), (unsigned)(i * 16));
			append(name, n, (int)sizeof(name), " bytes");
			tx(name, 1, 16, 0);
		}
	}
	GAP();
	/* Positive control: 256 in one go. It has to break. If it did not, something
	 * changed since the previous run and nothing in this one should be
	 * believed. */
	tx("Q 256 bytes in one go (control, should break)", 1, 256, 0);
	GAP();
	ra_net_log("[probe] series finished\n");
#undef GAP
}
#endif /* RA_NOTIFY_PROBE */

#endif /* RA_NO_NET */
