/*
 * ra_psp - route-a/vita/ra_notify/src/ra_api.h
 *
 * Reporting unlocks to RetroAchievements from the Vita.
 *
 *
 * THE LINE THIS CROSSES
 * =====================
 * Everything else in the project is READ-ONLY: memory is read, the API is read,
 * logs are written. This WRITES TO THE USER'S REAL ACCOUNT, and an unlock on
 * RetroAchievements is PERMANENT -- there is no undo from the client.
 *
 * The switch is `submit=`, in a file the user has to create and that does not
 * exist by default. `submit=1` ships set in the example: for a while it shipped
 * commented out, and that was dropped because the lock is already on twice --
 * for the file to do anything you have to write your own username and password
 * into it, which is a deliberate act in itself. Nobody ends up reporting by
 * accident. `submit=0` leaves everything else the same: detected and shown, not
 * reported.
 *
 * The check lives inside ra_api_award(), not in the caller, so no new call path
 * can skip it by accident.
 *
 *
 * CREDENTIALS
 * ===========
 * ux0:pspemu/RA/ra_psp_auth.txt, which is NOT versioned. A full commented
 * example is in dist/ra_psp_auth.txt.EXAMPLE. Settings: user, password, token,
 * submit, hardcore. Two ways to start:
 *
 *     user=YOUR_USERNAME           user=YOUR_USERNAME
 *     password=YOUR_PASSWORD       token=YOUR_CONNECT_TOKEN
 *     submit=1                     submit=1
 *     hardcore=0                   hardcore=0
 *
 * The left one calls login2 on the first run and REWRITES THE FILE, leaving
 * `token=` in place of `password=`, so the password lives on disk exactly until
 * that moment. That is what makes asking for it acceptable: without the rewrite
 * it would stay on the card forever and would be worse than demanding a token up
 * front. The rewrite happens AFTER a successful login -- were it before, a typo
 * would leave the user with neither password nor token -- and if it fails, the
 * log shouts, because the password would still be there.
 *
 * The right one writes no password to the console at all. The token comes from
 * `python3 tools/ra_fetch.py --user YOU --login` or from retroarch.cfg
 * (`cheevos_token`). If both are present, THE TOKEN WINS: there is no reason to
 * send a password over the network when a working token exists.
 *
 * IT TRAVELS IN THE CLEAR. The connection is HTTP without TLS, because the Vita
 * has no TLS usable against Cloudflare (docs/devlog/11-networking.md). With the
 * password route, that password crosses the network in plain text on the first
 * run, and a password opens the whole account while a token only opens the API
 * and can be invalidated. On a home network the risk is small and bounded, but it
 * is real and it is the user's call -- hence the example says so plainly and
 * offers the token route to anyone who does not trust their network.
 *
 *
 * SOFTCORE BY DEFAULT
 * ===================
 * `hardcore=0` unless stated otherwise. Hardcore has stricter rules at RA and
 * affects how the unlock counts on the profile; claiming less is reversible and
 * claiming more is not. On top of that this client is not recognised by the
 * server -- RA says so itself by injecting the "Warning: Unknown Emulator"
 * achievement into the set -- so the conservative option is the only defensible
 * default. See docs/devlog/14-client-recognition.md.
 */
#ifndef RA_API_H
#define RA_API_H

/* Reads ux0:pspemu/RA/ra_psp_auth.txt. Returns 1 if there are usable
 * credentials. Logs what it found, NEVER printing the token. */
int ra_api_load_auth(void);

/*
 * Re-read the file when we hold no token, WITHOUT logging in. 1 if we have one
 * now.
 *
 * This process reads the file once, at SceShell's startup -- which is before
 * the WiFi is up, so a file holding a password and no token gets a transport
 * failure and this process spends the boot unable to report anything. ra_fetch,
 * which starts with the game, gets a token minutes later and writes it to the
 * same file. This is how that token gets picked up without a reboot.
 *
 * It deliberately does NOT log in: that reads a whole response, and a read that
 * size in SceShell kills the banners for the rest of the boot. See the comment
 * on the definition.
 */
int ra_api_reload_auth(void);

/* 1 only if there are credentials AND submit is not 0. */
int ra_api_submit_enabled(void);

/*
 * Reports an unlock. Returns 1 if the server said yes.
 *
 * Does nothing and returns 0 if submission is not enabled: the check lives in
 * here on purpose, so no call path can skip it by accident.
 */
int ra_api_award(unsigned int achievement_id);

/*
 * SESSION: telling the server you are playing this.
 *
 * It is what makes your RetroAchievements profile show the game. It unlocks
 * nothing and writes nothing to the account beyond presence.
 *
 * Both requests come from the vendored rcheevos commit, read there:
 *
 *   r=startsession  u  t  g=<RA id>  l=<version>   (rc_api_user.c:120)
 *   r=ping          u  t  g=<RA id>                (rc_api_runtime.c:567)
 *
 * `h` and `m` are only sent when there is a game hash, and there is none here:
 * identification is by disc ID, not by hash. They are omitted, as rcheevos does
 * when game_hash is empty.
 *
 * `g` is RetroAchievements' NUMERIC id and arrives through the mailbox in the
 * HELLO line; without it there is no session to open and both functions do
 * nothing.
 *
 * Cadence, measured in rc_client.c and not picked by eye: the first ping at 30 s
 * (line 1899) and every 120 s after that (line 5771).
 */
#define RA_API_PING_FIRST_S  30
#define RA_API_PING_EVERY_S  120

/*
 * UNLOCKS YOU ALREADY HAVE, so the same thing is not celebrated twice.
 *
 * THE PROBLEM. Without this list, an achievement you already had fires again on
 * a replay and pops a banner. The server does not mind -- it answers "User
 * already has this achievement awarded" -- but the player sees a celebration for
 * something they already owned, and that is the banner lying.
 *
 * WHY AT STARTUP AND NOT WHEN NEEDED. The r=unlocks response is ~906 bytes, of
 * which the BODY is 77: the rest is Cloudflare headers that have to be traversed
 * to reach the useful part. Reading that breaks notifications (see
 * RA_NET_READ_STATUS in net.h)... with the game running.
 *
 * At STARTUP it does not: login2 reads 1087 bytes right there and breaks
 * nothing, measured across two separate sessions. So this is done at the same
 * moment and in the same shape as something that already works.
 *
 * Hence the unlocks for ALL installed sets are requested, not just the game
 * about to be played: at startup we do not yet know which it will be -- that
 * arrives in the HELLO, by which point the game is running and reading large is
 * no longer safe.
 *
 * VERIFIED ON HARDWARE (23-Aug-2026). A boot with two sets made THREE large
 * reads -- login 1089 + unlocks 936 + unlocks 929 = 2954 bytes -- and every
 * banner came out, including the ones with the game already running, with
 * send=0x00000000. This stops being a hypothesis. The `unlocks=0` setting stays
 * anyway: the measurement is from ONE console and keeping it costs one line.
 *
 *
 * THE LIST HAS TWO SOURCES, AND BOTH ARE NEEDED
 * =============================================
 * The above is a SNAPSHOT taken when the Vita boots. It is enough for
 * achievements from earlier sessions, and it is NOT enough for the most common
 * case of all:
 *
 *     you boot the Vita  ->  the list is requested (you do not have it yet)
 *     you play, you earn it, the banner shows, it is reported. Correct.
 *     you quit to the XMB and re-enter the game
 *     the game fires again  ->  the snapshot is stale  ->  REPEATED BANNER
 *
 * Measured, exactly like that, in the first console test. The snapshot said "you
 * already had 1 achievements" and that 1 was 101000001 'Warning: Unknown
 * Emulator', which the PSP side does not even load: the filter was empty in
 * practice.
 *
 * Hence ra_api_remember_unlock(): when the server accepts an unlock, it is
 * recorded in the same list. No network, no file, and no waiting for the next
 * boot. The two sources together cover both cases -- the snapshot for the old
 * ones, the recording for the new.
 */
#define RA_API_UNLOCK_GAMES     6    /* distinct sets remembered */
#define RA_API_UNLOCK_PER_GAME  200  /* unlocks per set */

/* Requests a game's unlocks and stores them. 1 if anything was stored. */
int ra_api_fetch_unlocks(unsigned int ra_game_id);

/* 1 if you already had that achievement: either it was in the boot snapshot, or
 * you unlocked it yourself during this Vita session. */
int ra_api_already_unlocked(unsigned int ra_game_id, unsigned int achievement_id);

/*
 * Records an unlock that has just happened, so it is not celebrated again if the
 * game is restarted without rebooting the Vita.
 *
 * Does NOT look at `unlocks=`: that setting switches off REQUESTING the list
 * from the server, which is the part that carries risk. Remembering what has
 * already been celebrated costs no network.
 *
 * The caller decides when: only if the server accepted it, or if submission is
 * off. A FAILED submission is deliberately not recorded -- the server does not
 * have it and it has to be retried.
 */
void ra_api_remember_unlock(unsigned int ra_game_id, unsigned int achievement_id);

/* 1 if the user left `unlocks=1` (the default) and there are credentials. It
 * governs only the request to the server, not ra_api_remember_unlock(). */
int ra_api_unlocks_enabled(void);

int ra_api_start_session(unsigned int ra_game_id);
int ra_api_ping(unsigned int ra_game_id);

/*
 * DOWNLOADING THE SET, with no PC.
 *
 * Two requests, both read from the vendored rcheevos commit:
 *
 *   r=gameid  m=<hash>            -> {"Success":true,"GameID":3582}
 *   r=patch   u  t  g=<id>        -> 226 KB of JSON
 *
 * The hash is computed by the PSP side -- md5(PARAM.SFO ++ EBOOT.BIN), see
 * src/rahash.h -- and arrives through the mailbox in the `NOSET <disc id>
 * <hash>` line. Verified on hardware with two games: both hashes resolved to the
 * right game.
 *
 * WHAT IT COSTS. r=gameid answers 30 bytes and risks nothing. r=patch is 226 KB
 * and that BREAKS the session's notifications. It is acceptable because it only
 * happens when there is no set, and with no set there are no achievements to
 * announce: no banner is lost because there would be none. On the next boot the
 * set is there and everything works as usual.
 *
 * See docs/devlog/13-sets-without-a-pc.md for the measurements and the full
 * plan.
 */

/* Resolves a disc hash to a RetroAchievements id. 0 if it does not know it. */
unsigned int ra_api_resolve_game(const char *hash);

/*
 * Downloads the r=patch JSON to `out_path`. 1 only if the file came out
 * COMPLETE.
 *
 * Any failure returns 0 and leaves the reason in the log. There is no such thing
 * as a good half-file: half a set loads halfway and there is no way to see that
 * from the inside.
 */
int ra_api_download_patch(unsigned int ra_game_id, const char *out_path);

/*
 * Extracts the rich presence script (`RichPresencePatch`) from the r=patch JSON
 * and leaves it in `rp_path`. 1 if it was written; 0 if the game has none, which
 * is normal.
 *
 * CALL THIS BEFORE ra_api_json_to_set: the PSP side waits for the set's `.TXT`
 * to appear and loads both things as soon as it sees it. Since json_to_set
 * renames its output at the end, writing the script first leaves the `.TXT` as
 * the single "everything ready" signal. The other way round there is a window in
 * which you play with achievements and without presence.
 */
int ra_api_json_to_rp(const char *json_path, const char *rp_path);

/*
 * The rich presence text the PSP side sends through the mailbox as `RP <text>`.
 * It is stored and travels as `m=` in the next ping. "" or NULL clears it.
 */
void ra_api_set_rich_presence(const char *text);

/*
 * Converts the downloaded JSON into the definition file the plugin reads.
 *
 * Reads `json_path` in chunks and writes `set_path`. 1 if a usable set came out.
 *
 * The format is defined by tools/ra_fetch.py, and that is NOT a detail: the host
 * test compares setjson.c's output against the script's over the same JSON, and
 * for both measured games it comes out IDENTICAL byte for byte. A set downloaded
 * on the console and one downloaded on a PC are the same file.
 */
int ra_api_json_to_set(const char *json_path, const char *set_path,
		      const char *disc_id);

/*
 * The three steps above in one call: resolve the hash, download the JSON,
 * convert it. `dir` is the folder to leave it in, WITHOUT a trailing slash --
 * e.g. "ux0:pspemu/RA". Returns 1 only if `<dir>/<disc>.TXT` ended up written
 * and complete.
 *
 * It exists because TWO modules download sets and both have to download them the
 * same way: ra_fetch from the Adrenaline process (the good path, with no cost in
 * notifications) and ra_notify from SceShell (the fallback, if the first could
 * not). Two copies of the path composition and the log messages is exactly the
 * kind of thing that drifts apart.
 */
int ra_api_download_set(const char *dir, const char *disc, const char *hash);

/* Composes "<dir>/<disc>.TXT", the set path the PSP side waits for. 1 if it
 * fit. */
int ra_api_set_path(char *out, int out_size, const char *dir, const char *disc);

/* 1 if that set is already on the card. Both paths check it before downloading
 * anything: a repeated NOSET -- re-entering the same game -- must not cost
 * another download. */
int ra_api_set_present(const char *dir, const char *disc);

#endif /* RA_API_H */
