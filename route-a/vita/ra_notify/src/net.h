/*
 * ra_psp - route-a/vita/ra_notify/src/net.h
 *
 * Talking to retroachievements.org from inside SceShell.
 *
 *
 * WHY PLAIN HTTP AND NOT HTTPS
 * ============================
 * Because it works, and it is checked against the server, not assumed:
 *
 *     raw TCP socket to retroachievements.org port 80, no proxy:
 *       HTTP/1.1 422 Unprocessable Entity
 *       server: cloudflare
 *       x-powered-by: PHP/8.4.15
 *
 * It does not redirect to HTTPS. And rcheevos defines the non-SSL host as a
 * first-class constant (rc_api_common.c:14, RETROACHIEVEMENTS_HOST_NONSSL), so
 * this is not a forgotten corner: it is a supported route.
 *
 * That matters a great deal here. The Vita is from 2011: its certificate store
 * is expired and its TLS is old, and against Cloudflare that is exactly where
 * Vita applications fail today. Without HTTPS there is no need for SceSsl, for
 * SceHttp, or for a certificate chain. What is left is sockets and hand-written
 * HTTP/1.1, two things that do not expire.
 *
 * THE PRICE, plainly stated: the connect token travels in the clear over the
 * local network. It is not the password -- the token only works against RA's API
 * and can be invalidated -- but it is the user's decision, not ours, and the
 * credentials example says so without dressing it up.
 *
 *
 * WHY ON THE VITA AND NOT ON THE PSP
 * ==================================
 * The PSP has WiFi, but: the plugin is a KERNEL module and the PSP's network
 * libraries are user-mode; Adrenaline would have to bridge the network, which is
 * unverified; and the user would have to configure a PSP network profile.
 *
 * On the Vita side, SceShell is already connected, already runs our code, and
 * the PSP -> Vita channel already exists and is measured. The unlocks already
 * arrive here.
 */
#ifndef RA_NET_H
#define RA_NET_H

/* Brings up the network stack. Idempotent; returns 0 if it is ready. */
int ra_net_init(void);

/*
 * Form POST to http://<host><path>, with the body verbatim.
 * Writes the response into `out` (NUL-terminated) and returns the HTTP status
 * code, or negative if it failed before receiving one.
 *
 * Deliberately minimal: no chunked, no keep-alive, no redirects. RA's Connect
 * API answers a short JSON with a Content-Length and closes. Everything that is
 * not here is something that cannot fail on the console.
 */
/*
 * How much of the response may be READ.
 *
 * This is not a preference, it is a limit measured on hardware. Receiving more
 * than ~256 bytes in ONE transaction breaks SceNotificationUtil for the whole
 * process: sceNotificationUtilSendNotification starts returning 0x80106301 and
 * banners stop appearing, permanently until reboot. The whole chain of
 * measurements is in docs/devlog/11-networking.md.
 *
 * What IS safe, measured: 16 bytes per transaction, and in a real session three
 * unlocks in a row with 1135 accumulated bytes and all four banners intact. The
 * limit is NOT cumulative.
 *
 * And a contradiction worth knowing before touching this: in that same session,
 * login2 read 1087 bytes IN ONE GO and broke nothing, while in the probes a
 * single 256-byte read did break things. The systematic difference is WHEN: the
 * probes read with the game already running and the login reads at startup. So
 * the "more than 256 in one transaction" rule is INCOMPLETE and the candidate is
 * an interaction with the game being under way. Unmeasured. See
 * docs/devlog/11-networking.md.
 *
 * Hence the cap stays at 16: it is the configuration measured working, not the
 * one a hypothesis would allow.
 *
 * 16 bytes is enough for the status line -- "HTTP/1.1 200 OK" is 15 characters
 * -- which is all that is needed to know whether the server accepted an unlock.
 * The JSON body is out of reach: Cloudflare's headers alone take ~600 bytes.
 */
#define RA_NET_READ_STATUS  16   /* status line only. Does NOT break banners. */
#define RA_NET_READ_ALL     0    /* the whole response. BREAKS THE BANNERS. */

/*
 * `max_read`: RA_NET_READ_STATUS, RA_NET_READ_ALL, or a cap in bytes.
 *
 * RA_NET_READ_ALL is only justified when the body is genuinely needed and losing
 * that session's banners is accepted -- today, only the login2 that brings back
 * the token, which happens once and stops happening as soon as the token is in
 * the file. ra_net_post warns about it in the log when it happens.
 */
int ra_net_post(const char *host, const char *path, const char *body,
		char *out, int out_size, int max_read);

/*
 * LARGE DOWNLOAD: the body goes to a file as it arrives, unbuffered.
 *
 * It exists for r=patch, which is 226 KB measured -- there is not that much bss
 * in a SceShell module. The chunked encoding is undone by httpbody.c.
 *
 * IT BREAKS THE SESSION'S NOTIFICATIONS and that is part of the design, not an
 * oversight: it is only called when there is NO set for the game, and a session
 * without a set has no achievement to announce. See
 * docs/devlog/13-sets-without-a-pc.md.
 *
 * Returns 1 only if the file is COMPLETE and usable. Anything else -- a cut-off
 * transfer, unreadable chunking, a full card -- returns 0 and leaves the reason
 * in the log and in `info`. There is no such thing as a good half-file.
 */
struct ra_net_download {
	int      status;    /* HTTP status code */
	unsigned bytes;     /* body bytes written */
	int      complete;  /* 1 = the final chunk arrived and everything was written */
	int      error;     /* code of the network or file call that failed */
	int      gzipped;   /* 1 = what was written is gzip and has to be inflated */
};

/*
 * `Accept-Encoding: gzip` is requested ALWAYS, and that is not an optimisation.
 *
 * 226 KB breaks notifications both with the game running and at startup -- both
 * measured. 21 KB is the only thing left between what is verified safe (2954
 * bytes) and what is verified broken (225884). See
 * docs/devlog/13-sets-without-a-pc.md.
 *
 * If the server does not compress, `gzipped` comes out 0 and what was written is
 * the body verbatim: it works the same, it just loses the advantage.
 */

int ra_net_post_to_file(const char *host, const char *path, const char *body,
			const char *out_path, struct ra_net_download *info);

/*
 * Returns the BODY of a response saved by ra_net_post: whatever follows the
 * first "\r\n\r\n". If it cannot find one, it returns the whole response.
 *
 * It exists because looking for the first '{' does NOT work, and that cost a
 * debugging round: Cloudflare's `NEL:` header is itself a JSON object
 * ({"report_to":"cf-nel",...}), so the response's first '{' is in the headers
 * and not in the body. Measured on hardware, on the first real awardachievement
 * request.
 *
 * It lives in the header, and `inline`, so tests/auth_test.c exercises THIS
 * function and not a copy of it: the test cannot compile net.c, which needs
 * VitaSDK's network headers.
 */
static inline const char *ra_net_body(const char *resp)
{
	int i;

	for (i = 0; resp[i]; i++) {
		if (resp[i] == '\r' && resp[i + 1] == '\n' &&
		    resp[i + 2] == '\r' && resp[i + 3] == '\n')
			return &resp[i + 4];
	}
	return resp;
}

/*
 * The old connectivity spike is gone: it made a test POST on every boot and read
 * the whole response, i.e. it broke the banners every time, to re-prove
 * something already proven. Its result is in the comment at the top of this file
 * and in docs/devlog/11-networking.md.
 */

#if defined(RA_NOTIFY_PROBE) && !defined(RA_NO_NET)
/*
 * STEPPED PROBE: which of our network calls breaks the banners.
 *
 * MEASURED, and in this order:
 *
 *   1. With networking (a2 loads the sysmodule and the module makes a POST):
 *        the first banner is seen; every one after it returns 0x80106301 and is
 *        NOT seen, the achievement one with the game running included.
 *   2. With NO networking at all (RA_NO_NET in both modules):
 *        all three real banners are seen, the achievement one included. The
 *        "Adrenaline in the foreground" hypothesis is REFUTED.
 *   3. With the sysmodule loaded but no calls of ours:
 *        13 heartbeats, HELLO and the achievement, all visible. The sysmodule is
 *        INNOCENT.
 *
 * That leaves one of our own calls as the culprit. Two earlier rounds of stepped
 * probes were worthless because they ran with the game not started, and that
 * does not reproduce it. Hence this WAITS for ra_probe_game_running() -- the
 * first mailbox line -- before starting, and leaves 50 s between steps so the
 * heartbeat (every 20 s) says clearly after which one they stop appearing.
 *
 * FIRST USEFUL RUN, with the game running. Three steps ruled out:
 *
 *   STEP 1  sceNetInit    (EBUSY, no-op)  -> heartbeats 3,4,5   send=0  OK
 *   STEP 2  resolve DNS   (resolve = 0)   -> heartbeats 6,7     send=0  OK
 *                                             and the achievement banner too
 *   STEP 3  sceNetSocket  (socket = 172)  -> heartbeats 8,9     send=0  OK
 *
 * The run ended at t=180s, before steps 4, 5 and 6. Remaining suspects: connect,
 * send+recv, and closing the socket. Reaching them all needs ~7 minutes of
 * uninterrupted play.
 *
 * `ra_probe_game_running` is implemented by main.c, which is what reads the
 * mailbox.
 */
int  ra_probe_game_running(void);
void ra_net_probe_steps(void);
#endif


#endif /* RA_NET_H */
