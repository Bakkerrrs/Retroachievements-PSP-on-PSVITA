/*
 * ra_notify: native notifier and mailbox watcher, running in SceShell.
 *
 * WHY taiHEN DOES NOT LOAD THIS MODULE
 * ------------------------------------
 * Measured, not assumed. A probe importing only preloaded libraries loaded in
 * three processes. The same probe, identical except for importing
 * SceNotificationUtil, left no trace in any of them. A plugin injected by taiHEN
 * cannot statically import a sysmodule: the loader resolves every import before
 * starting the module, and the sysmodule is not in the process at that point.
 *
 * So this module is loaded by ra_spike_a2 with sceKernelLoadStartModule(), after
 * it has already called sceSysmoduleLoadModule(NOTIFICATION_UTIL). Verified on
 * hardware: six banners, send=0x00000000 for all six, and five of them visible
 * OVER Mega Man Powered Up running in Adrenaline.
 *
 * HOW THE MAILBOX IS READ
 * -----------------------
 * Reading Adrenaline/user/msfs.c, the PSP's `ms0:` is not a FAT image: every
 * PSP-side sceIo* travels over KERMIT and executes as a native Vita sceIo* on a
 * real file under <ms_location>/. That is why there is no cache to flush. But
 * the location is CONFIGURABLE from Adrenaline's menu -- ux0, ur0, imc0, xmc0 or
 * uma0 -- so all five are tried here instead of hardcoding ux0.
 *
 * The real risk is not visibility, it is atomicity: a read can land exactly when
 * the PSP is writing. Hence only lines ending in '\n' are consumed and whatever
 * is left half-written waits for the next round. Every time that happens it is
 * recorded.
 */

#include <psp2/kernel/modulemgr.h>
#ifdef RA_NOTIFY_PROBE
#include <psp2/sysmodule.h>
#endif
#include <psp2/kernel/threadmgr.h>
#include <psp2/notificationutil.h>
#include <psp2/io/dirent.h>
#include <psp2/kernel/clib.h>

#include "logmini.h"
#include "net.h"
#include "ra_api.h"

RA_LOG_DEFINE("ra_notify")

/* ------------------------------------------------------------ notifications */

/*
 * The header says the buffer must be 0x410 bytes, but also that
 * SCE_NOTIFICATIONUTIL_TEXT_MAX is 0x3F (63 wide characters = 126 bytes). All
 * three documented Progress structs start with:
 *
 *     SceWChar16 notificationText[0x3F];
 *     SceInt16   separator0;              // must be 0
 *     SceWChar16 notificationSubText[0x3F];
 *     SceInt16   separator1;              // must be 0
 *
 * so the simple send's buffer probably has the same layout. That was a guess by
 * analogy, not documentation, and an A/B pair on hardware settled it: see the
 * note in notify_thread() -- there is no subtitle.
 */
#define NOTIFY_WCHARS     (0x410 / 2)
#define NOTIFY_TEXT_MAX   SCE_NOTIFICATIONUTIL_TEXT_MAX
#define NOTIFY_SUBTEXT_AT 0x40

static SceWChar16 g_text[NOTIFY_WCHARS];

/*
 * There is ONE g_text and more than one thread notifies: the mailbox thread and,
 * in diagnostic builds, the heartbeat. Without a lock the two can write the same
 * buffer at once and send mixed-up text.
 *
 * If the mutex cannot be created we carry on without it: losing the banners
 * because a lock could not be created would be worse than the risk it avoids.
 */
static SceUID g_notify_lock = -1;

/*
 * The RetroAchievements game id, from HELLO's third field. 0 = it never arrived.
 * The mailbox thread writes it and the session thread reads it, hence volatile.
 */
static volatile unsigned int g_ra_game_id;

#ifdef RA_NOTIFY_PROBE
/*
 * Set to 1 as soon as the first mailbox line is consumed, which is the exact
 * moment the PSP side started -- i.e. with the game already running.
 *
 * The network probe waits for it. The two earlier rounds of staged probes all
 * came out clean and were worth nothing, because they ran with the game NOT
 * started: precisely the condition needed to reproduce the failure. Waiting for
 * this signal removes the dependency on a stopwatch and on how fast the user
 * gets into the game.
 */
static volatile int g_game_running;

int ra_probe_game_running(void)
{
	return g_game_running;
}
#endif

static void put_utf16(unsigned int at, const char *ascii)
{
	unsigned int i = 0;

	while (ascii[i] != '\0' && i + 1 < NOTIFY_TEXT_MAX) {
		g_text[at + i] = (SceWChar16)(unsigned char)ascii[i];
		i++;
	}
	g_text[at + i] = 0;
}

/* Banner cap. A long burst in the mailbox must not turn into a hundred
 * consecutive notifications; past the cap everything is still logged.
 *
 * It was 24, and in the first run with real events SEVEN were left at 180 s.
 * That made it the constraint that actually governed: the PSP side thought it
 * had budget to spare while the banners were being switched off from here, and
 * the PSP's log does not show that. The brake with judgement now lives on the
 * PSP side (src/notify.c: per-label clock, merging, queueing), which is the only
 * side that knows WHAT it is announcing. This is back to what it always should
 * have been: a valve against a corrupt or enormous mailbox, not a session
 * quota. */
#define NOTIFY_BUDGET 500
static int g_notify_left = NOTIFY_BUDGET;

static int notify(const char *text, const char *subtext)
{
	int res;

	if (g_notify_left <= 0) {
		logf_("[notify] budget spent, not sending: \"%s\"\n", text);
		return 0;
	}
	g_notify_left--;

	if (g_notify_lock >= 0)
		sceKernelLockMutex(g_notify_lock, 1, NULL);

	sceClibMemset(g_text, 0, sizeof(g_text));
	put_utf16(0, text);
	if (subtext != 0)
		put_utf16(NOTIFY_SUBTEXT_AT, subtext);

	res = sceNotificationUtilSendNotification(g_text);

	if (g_notify_lock >= 0)
		sceKernelUnlockMutex(g_notify_lock, 1);

	logf_("[notify] send=0x%08X \"%s\"%s\n", res, text,
	      subtext ? " +subtitle" : "");
	return res;
}

/* --------------------------------------------------- PSP-side diagnostics
 *
 * WHY THIS EXISTS
 *
 * The PSP side once stopped writing anything: neither its log nor the mailbox.
 * The first explanation -- that log_reset 1 made the truncation fail -- was
 * REFUTED: with log_reset 0 nothing appeared either. Instead of inventing
 * another theory and spending another run, this sweep looks at the PSP side from
 * the outside.
 *
 * SceShell sees the whole filesystem, <ms_location>/ included, which is what the
 * PSP calls ms0:. So it can check for itself whether the .prx is copied, whether
 * the config is there, whether game.txt mentions it and whether the log exists --
 * without anyone navigating folders by hand and without relying on memory.
 *
 * It runs once at startup and writes everything to the log. */

static const char *const k_ms_roots[] = {
	"ux0:pspemu", "ur0:pspemu", "imc0:pspemu", "xmc0:pspemu", "uma0:pspemu",
};
#define MS_ROOTS (int)(sizeof(k_ms_roots) / sizeof(k_ms_roots[0]))

/* -1 if it does not exist, otherwise the size in bytes (low 32 bits). */
static long stat_size(const char *path)
{
	SceIoStat st;

	sceClibMemset(&st, 0, sizeof(st));
	if (sceIoGetstat(path, &st) < 0)
		return -1;
	return (long)(unsigned int)st.st_size;
}

static void report(const char *root, const char *rel)
{
	char path[128];
	long size;

	sceClibSnprintf(path, sizeof(path), "%s%s", root, rel);
	size = stat_size(path);
	if (size < 0)
		logf_("[diag]     %-28s MISSING\n", rel);
	else
		logf_("[diag]     %-28s %ld bytes\n", rel, size);
}

/* game.txt is tiny and it is what decides whether the PSP plugin loads. It is
 * dumped in full, because "is the line there and is it set to 1?" is exactly the
 * question. */
static void dump_game_txt(const char *root)
{
	char path[128];
	char buf[513];
	SceUID fd;
	int n;

	sceClibSnprintf(path, sizeof(path), "%s/seplugins/game.txt", root);
	fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return;
	n = sceIoRead(fd, buf, sizeof(buf) - 1);
	sceIoClose(fd);
	if (n <= 0) {
		logf_("[diag]     game.txt is EMPTY\n");
		return;
	}
	buf[n] = '\0';
	{
		int i, start = 0;

		for (i = 0; i <= n; i++) {
			if (buf[i] != '\n' && buf[i] != '\r' && buf[i] != '\0')
				continue;
			if (i > start) {
				buf[i] = '\0';
				logf_("[diag]     game.txt| %s\n", &buf[start]);
			}
			start = i + 1;
		}
	}
}

static void diagnose_psp_side(void)
{
	int i;

	logf_("[diag] ---- what is on the PSP side ----\n");
	for (i = 0; i < MS_ROOTS; i++) {
		const char *root = k_ms_roots[i];

		if (stat_size(root) < 0) {
			logf_("[diag]   %s: missing\n", root);
			continue;
		}
		logf_("[diag]   %s: PRESENT\n", root);
		report(root, "/seplugins/ra_psp.prx");
		report(root, "/seplugins/game.txt");
		/*
		 * Both config paths: the current one and the old one. BOTH are checked
		 * because the plugin reads both too, and seeing which exists is exactly
		 * what explains which settings are in force when a forgotten copy is
		 * left in seplugins.
		 */
		report(root, "/RA/RA_PSP.TXT");
		report(root, "/seplugins/RA_PSP.TXT");
		report(root, "/RA/MAILBOX.TXT");
		report(root, "/RA/ra_psp_auth.txt");
		report(root, "/RA/logs/RA_PSP.LOG");
		dump_game_txt(root);
	}
	logf_("[diag] ---- end of sweep ----\n");
}

/* -------------------------------------------------------------- mailbox */

/* Adrenaline's getPspemuMemoryStickLocation() returns one of these five
 * depending on a menu setting. Do not hardcode ux0. */
static const char *const k_mailbox_paths[] = {
	"ux0:pspemu/RA/MAILBOX.TXT",
	"ur0:pspemu/RA/MAILBOX.TXT",
	"imc0:pspemu/RA/MAILBOX.TXT",
	"xmc0:pspemu/RA/MAILBOX.TXT",
	"uma0:pspemu/RA/MAILBOX.TXT",
};
#define MAILBOX_PATHS (int)(sizeof(k_mailbox_paths) / sizeof(k_mailbox_paths[0]))

#define MAILBOX_POLL_MS 1000
#define MAILBOX_CHUNK   512

static const char *g_mb_path;
static long g_mb_offset;
static int  g_partial_reads;

/*
 * Creates the mailbox EMPTY at startup, and binds at offset 0.
 *
 * WHY THIS WAY, AND NOT BY WAITING FOR IT TO APPEAR
 *
 * The first version waited for the PSP side to create the file and then bound to
 * its END, so that events from old sessions would not be replayed as
 * notifications. That sounds reasonable and it is wrong, and hardware proved it
 * with an exact number:
 *
 *     mailbox found: ux0:pspemu/RA/MAILBOX.TXT (starting at offset 31)
 *     "HELLO ULUS10091 RockmanRockman\n"  =  31 characters
 *
 * The PSP side CREATES the file with its first message already inside. So the
 * Vita side cannot bind before it exists, and by the time it exists the first
 * message is already written: **the first event is always lost**. In real use
 * that first event would be an unlocked achievement.
 *
 * The fix is to win the race instead of always losing it. SceShell starts long
 * before Adrenaline, so this side creates the empty file first and binds at
 * offset 0. From then on EVERYTHING the PSP writes is new.
 *
 * Truncating here is safe: it is an ordinary native Vita sceIoOpen. What is not
 * verified is truncating from the PSP side, which goes through
 * Adrenaline/user/msfs.c's __TRUNC__ path -- that is why the PSP side only
 * appends, and emptying the mailbox is this side's job. The mailbox is a live
 * channel, not a record: the history is kept by the PSP's log.
 */
static int mailbox_create(void)
{
	int i;

	for (i = 0; i < MAILBOX_PATHS; i++) {
		char dir[64];
		SceUID fd;
		int n = 0;

		/* "<ms>:pspemu/RA" out of "<ms>:pspemu/RA/MAILBOX.TXT". */
		while (k_mailbox_paths[i][n] != '\0' && n < (int)sizeof(dir) - 1)
			n++;
		while (n > 0 && k_mailbox_paths[i][n] != '/')
			n--;
		if (n <= 0)
			continue;
		sceClibMemcpy(dir, k_mailbox_paths[i], n);
		dir[n] = '\0';

		/* Only on partitions that exist: mkdir on an absent one fails and we
		 * move to the next without noise. */
		sceIoMkdir(dir, 0777);

		fd = sceIoOpen(k_mailbox_paths[i],
			       SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
		if (fd >= 0) {
			sceIoClose(fd);
			g_mb_path = k_mailbox_paths[i];
			g_mb_offset = 0;
			logf_("[notify] mailbox created empty: %s (offset 0)\n", g_mb_path);
			return 1;
		}
	}
	logf_("[notify] could not create the mailbox at any of the %d paths\n",
	      MAILBOX_PATHS);
	return 0;
}

/* Fallback: if the mailbox was created some other way, bind to its end. Only
 * used if mailbox_create() failed, so the channel is not lost entirely. */
static int mailbox_bind(void)
{
	int i;

	for (i = 0; i < MAILBOX_PATHS; i++) {
		SceUID fd = sceIoOpen(k_mailbox_paths[i], SCE_O_RDONLY, 0);

		if (fd >= 0) {
			long end = sceIoLseek32(fd, 0, SCE_SEEK_END);

			sceIoClose(fd);
			g_mb_path = k_mailbox_paths[i];
			g_mb_offset = (end > 0) ? end : 0;
			logf_("[notify] mailbox found: %s (starting at offset %ld)\n",
			      g_mb_path, g_mb_offset);
			return 1;
		}
	}
	return 0;
}

/*
 * One mailbox line.
 *
 * "UNLOCK <id> <title>" is an achievement unlock: the banner says
 * "Unlocked: <title>" and, if the user enabled it, the id is reported to
 * RetroAchievements. Any other line is shown verbatim, which is what keeps HELLO
 * and the watch notices working.
 *
 * The submission goes AFTER the banner on purpose: the network can take seconds,
 * and what the player has to see first is that they unlocked something. Whether
 * the report lands is a matter for afterwards and for the log.
 */
/*
 * THE GAME HAS NO SET.
 *
 *     NOSET <disc id> <32 hex hash>
 *
 * THIS IS THE FALLBACK PATH, AND THAT IS THE IMPORTANT PART
 * ========================================================
 * The one that should download the set is ra_fetch, from the ADRENALINE process,
 * because downloading here costs the whole session's notifications. The ceiling
 * is measured and it is low:
 *
 *     128 bytes (8 x 16)   in game     intact
 *     256 bytes            in game     DEAD
 *     2954 over 3 tx       at startup  intact
 *     20842 (gzip)         at startup  DEAD
 *     225884               at startup  DEAD
 *
 * A set is 21 KB even compressed, so the download always crosses the ceiling.
 * The damage is LOCAL TO THE PROCESS, so downloading it from Adrenaline costs
 * this session nothing. See ra_fetch/src/main.c.
 *
 * So nothing is downloaded here up front: we wait to see whether ra_fetch did
 * it. Only if it does not appear do we download from here, and then we say so on
 * screen BEFORE starting -- afterwards nothing can be said, which is exactly the
 * problem.
 *
 * What neither branch does any more is ask for a reboot. The PSP side waits for
 * the file (wait_and_load_set in src/main.c), so the set arrives in time for the
 * run you are playing either way. The difference between the branches is whether
 * that session keeps its banners, not whether achievements work.
 */
#ifndef RA_NO_NET

/*
 * How long ra_fetch is given before downloading from here.
 *
 * It has to cover r=gameid (~1 s measured) + downloading 21 KB + converting it
 * (reads 226 KB twice from the card), and stay below what the PSP side waits
 * (set_wait_ms, 120 s by default) with room to spare so the fallback download
 * also fits inside that window.
 */
#define FETCH_WAIT_S 45

/* One fallback at a time. If two games lack a set in the same session, the
 * second NOSET is ignored and the PSP side will ask again on the next entry:
 * better than two threads downloading into the same folder at once. */
static volatile int g_fallback_active;
static char g_pend_disc[16];
static char g_pend_hash[33];
static char g_pend_dir[192];

static int fallback_thread(SceSize args, void *argp)
{
	int i;

	(void)args;
	(void)argp;

	for (i = 1; i <= FETCH_WAIT_S; i++) {
		sceKernelDelayThread(1000 * 1000);
		if (!ra_api_set_present(g_pend_dir, g_pend_disc))
			continue;
		logf_("[set] ra_fetch downloaded %s in %ds, from the Adrenaline process. "
		      "The network was never touched here: if the banners keep coming, "
		      "the separate-process bet paid off\n", g_pend_disc, i);
		/* This banner is the visible proof that it worked: it goes out AFTER
		 * another process downloaded 21 KB. If it appears, the damage is local
		 * to the process. */
		notify("RA: achievements ready", 0);
		g_fallback_active = 0;
		return sceKernelExitDeleteThread(0);
	}

	logf_("[set] %ds and ra_fetch left no set for %s. Downloading from here, and "
	      "this session loses its banners: receiving from the network breaks this "
	      "process's notifications. Achievements DO still count and ARE still "
	      "reported\n", FETCH_WAIT_S, g_pend_disc);

	/* The warning goes BEFORE the download because afterwards there is no way to
	 * warn about anything. */
	notify("RA: downloading; no banners till reboot", 0);

	if (ra_api_download_set(g_pend_dir, g_pend_disc, g_pend_hash))
		logf_("[set] downloaded from SceShell. The PSP side is waiting for it "
		      "and loads it without a reboot\n");
	else
		logf_("[set] it did not work from here either. The reason is above; this "
		      "session goes without achievements for %s\n", g_pend_disc);

	g_fallback_active = 0;
	return sceKernelExitDeleteThread(0);
}

static void download_set(const char *args)
{
	SceUID thid;
	int i = 0, n = 0;

	while (args[i] == ' ')
		i++;
	while (args[i] && args[i] > ' ' && n < (int)sizeof(g_pend_disc) - 1)
		g_pend_disc[n++] = args[i++];
	g_pend_disc[n] = '\0';
	while (args[i] == ' ')
		i++;
	n = 0;
	while (args[i] && args[i] > ' ' && n < (int)sizeof(g_pend_hash) - 1)
		g_pend_hash[n++] = args[i++];
	g_pend_hash[n] = '\0';

	if (!g_pend_disc[0] || n != 32) {
		logf_("[set] malformed NOSET (disc='%s', %d-character hash, 32 "
		      "expected)\n", g_pend_disc, n);
		return;
	}
	if (g_fallback_active) {
		logf_("[set] %s has no set either, but a download is already in "
		      "progress; it will be requested on the next entry to this "
		      "game\n", g_pend_disc);
		return;
	}

	/*
	 * The folder is the SAME root the mailbox is in, not the first of the five:
	 * it is the one Adrenaline is actually configured with, and it is where the
	 * PSP side waits for the file (ms0:/RA/<DISCID>.TXT).
	 */
	if (!g_mb_path) {
		logf_("[set] no mailbox path resolved, nowhere to put the set\n");
		return;
	}
	{
		/* sceClibStrnlen and not a hand-written loop: GCC recognises the loop
		 * and replaces it with strlen(), which does not exist under -nostdlib.
		 * That has already happened once. */
		int len = (int)sceClibStrnlen(g_mb_path, 256);
		int cut = -1;

		for (i = len - 1; i >= 0; i--)
			if (g_mb_path[i] == '/') {
				cut = i;
				break;
			}
		if (cut <= 0 || cut >= (int)sizeof(g_pend_dir)) {
			logf_("[set] the mailbox path is no use for deriving the folder: "
			      "%s\n", g_mb_path);
			return;
		}
		sceClibMemcpy(g_pend_dir, g_mb_path, (unsigned)cut);
		g_pend_dir[cut] = '\0';
	}

	if (ra_api_set_present(g_pend_dir, g_pend_disc)) {
		/* Happens if ra_fetch beat the mailbox to it. Nothing to do. */
		logf_("[set] %s already has a set in %s; nothing to download\n",
		      g_pend_disc, g_pend_dir);
		return;
	}

	logf_("[set] %s has no definitions (hash=%s). ra_fetch gets %ds before we "
	      "download it from here\n", g_pend_disc, g_pend_hash, FETCH_WAIT_S);
	notify("RA: downloading achievements...", 0);

	/*
	 * On a thread, not here: this is called by the mailbox thread, which has to
	 * keep pushing achievement banners out immediately. Blocking it for 45 s
	 * would leave unlocks queued.
	 */
	g_fallback_active = 1;
	thid = sceKernelCreateThread("ra_fallback", fallback_thread, 0x80, 0x8000,
				     0, 0, NULL);
	if (thid < 0) {
		logf_("[set] could not create the fallback thread (0x%08X). If ra_fetch "
		      "does not download it, this game goes without achievements\n",
		      thid);
		g_fallback_active = 0;
		return;
	}
	sceKernelStartThread(thid, 0, NULL);
}
#else
static void download_set(const char *args)
{
	(void)args;
	logf_("[set] built without networking (RA_NO_NET): nothing can be "
	      "downloaded\n");
}
#endif

static void handle_line(char *line)
{
	unsigned int id = 0;
	char *p = line;
	char banner[96];
	int n = 0;

	/*
	 * HELLO <disc id> <module> <RetroAchievements id>
	 *
	 * The third field is all this side has to know which game the user is
	 * playing IN RETROACHIEVEMENTS' TERMS: startsession and ping identify by
	 * that number, not by the disc ID. The PSP side takes it from the set's
	 * `game` line.
	 *
	 * A HELLO without that field -- an old PSP side, or a set regenerated
	 * without the `game` line -- leaves the id at 0 and simply opens no
	 * session. Unlocks keep working: those go by achievement id.
	 */
	if (sceClibStrncmp(line, "HELLO ", 6) == 0) {
		unsigned int gid = 0;
		const char *title = 0;
		int fields = 0, i;

		for (i = 0; line[i]; i++) {
			if (line[i] != ' ')
				continue;
			fields++;
			if (fields == 3) {
				const char *q = &line[i + 1];

				while (*q >= '0' && *q <= '9')
					gid = gid * 10 + (unsigned int)(*q++ - '0');
				/*
				 * The fourth field is the game's title, and it is the rest of
				 * the line: it has spaces in it, so it is not a field to be
				 * counted, it is everything after the id.
				 */
				if (*q == ' ' && q[1] != '\0')
					title = q + 1;
				break;
			}
		}
		g_ra_game_id = gid;
		if (gid)
			logf_("[api] RetroAchievements game %u; a session will be "
			      "opened\n", gid);
		else
			/*
			 * Two different causes and the advice is NOT the same, so a single
			 * message will not do: either there is no set (and then a NOSET
			 * follows and there is nothing to do), or the set is old and
			 * missing its `game` line.
			 */
			logf_("[api] the HELLO carries no RetroAchievements id: there will "
			      "be no session and no ping. If there is no set for this game "
			      "that is normal and a NOSET follows; if there IS a set, it is "
			      "old and missing its `game` line\n");
		/*
		 * On screen: the game's title and nothing else.
		 *
		 * The banner used to be the raw line -- "HELLO ULUS10091 RockmanRockman
		 * 3582" -- which spends most of a scarce 63 characters on a keyword the
		 * player did not ask for, a disc ID, the loader's name for the
		 * executable, and a number that means something to the server. None of
		 * it is for the person holding the console.
		 *
		 * With no title (an old PSP side, or a set with no `game` line) it falls
		 * back to the raw line: worse, but it still says the channel is alive,
		 * which is what this banner is for.
		 */
		notify(title ? title : line, 0);
		return;
	}

	/*
	 * NOSET <disc id> <hash>
	 *
	 * The PSP side found no definitions for this game and sends the hash
	 * RetroAchievements identifies it by. ra_fetch reads the same line from the
	 * Adrenaline process, and that is the one that should download it; this is
	 * the fallback. See download_set().
	 */
	if (sceClibStrncmp(line, "NOSET ", 6) == 0) {
		download_set(line + 6);
		return;
	}

	/*
	 * RP <text>
	 *
	 * Rich presence: the "on stage 3 with 2 lives" line on the profile. The PSP
	 * side evaluates the script and sends the text ONLY when it changes; here it
	 * is stored and travels as `m=` in the next ping.
	 *
	 * It does NOT raise a banner, and that is why this `if` has to exist.
	 * Without it the line falls through to the generic path below -- "anything I
	 * do not recognise, I show" -- and two things happen at once: a banner with
	 * the raw text every time you change stage, and `m=` never gets filled in,
	 * so the profile never learns anything. Both were seen on hardware.
	 *
	 * It goes to the log, which is where you check that it arrived.
	 */
	if (sceClibStrncmp(line, "RP ", 3) == 0) {
#ifdef RA_NO_NET
		logf_("[rp] %s (built without networking: not sent)\n", line + 3);
#else
		ra_api_set_rich_presence(line + 3);
		logf_("[rp] %s\n", line + 3);
#endif
		return;
	}

	if (sceClibStrncmp(line, "UNLOCK ", 7) != 0) {
		notify(line, 0);
		return;
	}

	p += 7;
	while (*p >= '0' && *p <= '9') {
		id = id * 10 + (unsigned int)(*p - '0');
		p++;
	}
	while (*p == ' ')
		p++;

	/* With no usable id there is nothing to report, but the text is shown all
	 * the same: losing the banner over a malformed id would be the worst of both
	 * worlds. */
	/*
	 * "RA: " and not "Unlocked: ".
	 *
	 * The banner is ONE line of at most 63 wide characters (the subtitle does
	 * not exist -- the A/B pair proved that on hardware), and the achievement's
	 * name is RetroAchievements' own and cannot be shortened. A ten-character
	 * prefix was spending a sixth of the line on a word, and real set titles
	 * were running off the end. Four characters, and they match the prefix the
	 * plugin's other notices use.
	 */
	n = 0;
	while (n < (int)sizeof(banner) - 1 && "RA: "[n]) {
		banner[n] = "RA: "[n];
		n++;
	}
	while (n < (int)sizeof(banner) - 1 && *p)
		banner[n++] = *p++;
	banner[n] = '\0';

	/*
	 * If you already had it, neither banner nor submission.
	 *
	 * It is the difference between "you have just achieved something" and "the
	 * game passed again through somewhere you had already been". The second is
	 * not a celebration, and showing it as one is the banner lying.
	 *
	 * The list was requested at startup (see ra_api.h). If it could not be
	 * requested it is empty and everything goes out as before: the filter must
	 * never turn into achievements that stop being reported.
	 *
	 * Without networking there is no list to consult, and the A/B control arm
	 * has to see EVERY banner to serve as a comparison.
	 */
#ifndef RA_NO_NET
	if (id != 0 && ra_api_already_unlocked(g_ra_game_id, id)) {
		logf_("[api] achievement %u '%s': you already had it, neither announced "
		      "nor reported\n",
		      id, banner);
		return;
	}
#endif

	notify(banner, 0);

	if (id == 0) {
		logf_("[api] UNLOCK line with no valid id, not reported: %s\n", line);
		return;
	}
#ifdef RA_NO_NET
	/* The A/B control arm: the banner goes out all the same, but there is
	 * nowhere to send it. It is logged, so a log from this build is not confused
	 * with one where the submission failed. */
	logf_("[api] RA_NO_NET: achievement %u is NOT reported (built without "
	      "networking)\n", id);
#else
	/* Before giving up on an unlock, look at the file once more: ra_fetch may
	 * have obtained a token after this process read it at boot. Costs one open
	 * and no network. See ra_api_reload_auth. */
	if (!ra_api_submit_enabled())
		ra_api_reload_auth();

	if (!ra_api_submit_enabled()) {
		/* There is nothing to report, but it has already been celebrated: do
		 * not repeat it on the next launch of the game within this session. */
		ra_api_remember_unlock(g_ra_game_id, id);
		return;
	}

	/*
	 * Record it ONLY if the server accepted it.
	 *
	 * If the submission failed, the server does not have it and next time it has
	 * to be retried -- and the repeated banner is precisely the signal that it
	 * is still not registered. Remembering it here would turn a network failure
	 * into a silently lost unlock, which is worse than one banner too many.
	 */
	if (ra_api_award(id))
		ra_api_remember_unlock(g_ra_game_id, id);
#endif
}

/* Reads what is new and notifies one complete line per banner. Returns the
 * number of lines consumed. */
static int mailbox_drain(void)
{
	char buf[MAILBOX_CHUNK + 1];
	SceUID fd;
	int n;
	int consumed = 0;
	int start = 0;
	int i;

	fd = sceIoOpen(g_mb_path, SCE_O_RDONLY, 0);
	if (fd < 0) {
		/* The device may have gone away. Retry the bind. */
		logf_("[notify] the mailbox stopped opening; retrying the bind\n");
		g_mb_path = 0;
		return 0;
	}

	if (sceIoLseek32(fd, g_mb_offset, SCE_SEEK_SET) != g_mb_offset) {
		/* The file shrank: someone truncated it underneath us. Go to the end. */
		long end = sceIoLseek32(fd, 0, SCE_SEEK_END);

		logf_("[notify] the mailbox shrank (offset %ld > size %ld), "
		      "re-anchoring\n",
		      g_mb_offset, end);
		g_mb_offset = (end > 0) ? end : 0;
		sceIoClose(fd);
		return 0;
	}

	n = sceIoRead(fd, buf, MAILBOX_CHUNK);
	sceIoClose(fd);

	if (n <= 0)
		return 0;
	buf[n] = '\0';

	/* COMPLETE lines only. Whatever is left without a '\n' waits for the next
	 * round: it is the only defence against reading a PSP write half-done, and
	 * counting it is how we know it happens. */
	for (i = 0; i < n; i++) {
		if (buf[i] != '\n')
			continue;
		buf[i] = '\0';
		if (buf[start] != '\0')
			handle_line(&buf[start]);
		consumed++;
		start = i + 1;
	}

	if (start < n) {
		g_partial_reads++;
		logf_("[notify] incomplete line at the end (%d bytes), left for the "
		      "next round (partials so far: %d)\n",
		      n - start, g_partial_reads);
	}

	g_mb_offset += start;
#ifdef RA_NOTIFY_PROBE
	/* First mailbox line = the PSP side started = the game is running. It is the
	 * signal the network probe waits for. */
	if (consumed > 0 && !g_game_running) {
		g_game_running = 1;
		logf_("[probe] the game is running; the network probe can start\n");
	}
#endif
	if (consumed > 0)
		logf_("[notify] %d line(s) consumed, offset now %ld\n",
		      consumed, g_mb_offset);
	return consumed;
}

/* ----------------------------------------------------------------- thread */

/* Cleared by module_stop so the thread exits cleanly instead of being killed
 * mid-write to the log. */
static volatile int g_running = 1;

static int notify_thread(SceSize args, void *argp)
{
	int ticks = 0;
	int total = 0;

	(void)args;
	(void)argp;

	logf_("[notify] thread up, pid=0x%08X\n", sceKernelGetProcessId());

	/* The A/B pair was run and the result was NEGATIVE: B came out with a single
	 * line, the main text. Writing at index 0x40 of the 0x410 buffer produces no
	 * subtitle, so the guess by analogy with the Progress structs was false.
	 * sceNotificationUtilSendNotification gives ONE line. Recorded in
	 * docs/devlog/vita-findings.md; not to be tried again.
	 *
	 * notify()'s subtext parameter is kept because it is harmless and it
	 * documents that this was attempted, but nobody uses it any more. */
	sceKernelDelayThread(5 * 1000 * 1000);
	notify("RA: ready", 0);

	/* Before starting to poll the mailbox, put on record what is actually on the
	 * PSP side. If the .prx is not copied or game.txt does not mention it, that
	 * explains everything and no second run is needed to find out. */
	diagnose_psp_side();

	/* Create the mailbox empty NOW, before Adrenaline starts, so the PSP side's
	 * first message is not lost. See the comment on mailbox_create(). */
	mailbox_create();

	while (g_running) {
		sceKernelDelayThread(MAILBOX_POLL_MS * 1000);
		ticks++;

		if (g_mb_path == 0) {
			if (!mailbox_bind()) {
				/* Every 30 s, so the log does not fill up while
				 * Adrenaline has not started yet. */
				if (ticks % 30 == 0)
					logf_("[notify] t=%ds: still no mailbox at any of "
					      "the %d paths\n", ticks, MAILBOX_PATHS);
				continue;
			}
			logf_("[notify] t=%ds: bound to the mailbox\n", ticks);
		}

		total += mailbox_drain();
		if (ticks % 60 == 0)
			logf_("[notify] t=%ds alive, %d lines in total, %d partials, "
			      "%d banners left\n",
			      ticks, total, g_partial_reads, g_notify_left);
	}

	logf_("[notify] stopped after %d ticks, %d lines\n", ticks, total);
	return sceKernelExitDeleteThread(0);
}

/*
 * The log for net.c. It is exposed this way rather than including logmini.h
 * there because the macro defines state of its own (the chosen path, the
 * descriptor), and duplicating it would give two logs stepping on each other.
 */
#ifndef RA_NO_NET
void ra_net_log(const char *s)
{
	logf_("%s", s);
}
#endif

/*
 * NETWORK STARTUP on its OWN thread.
 *
 * It is kept apart from the mailbox thread on purpose: DNS and connect can take
 * seconds or hang if SceShell has no network at that moment, and the notifier --
 * which works and is verified -- cannot sit waiting on a newer piece. If this
 * thread hangs, the banners keep coming.
 */
#ifndef RA_NO_NET
/* The probe build does not request unlocks: it makes measured network steps and
 * nothing else, and slipping an extra request in there would invalidate the
 * measurement. */
#ifndef RA_NOTIFY_PROBE
/*
 * Reads the RetroAchievements id out of a set file: the
 * `game <TAB> <id> <TAB> <title>` line. 0 if it does not have one.
 *
 * Only the first 2 KB are read: the `game` line goes in the file's header,
 * before the definitions, and a whole set is 32 KB that need not be brought into
 * memory to extract one number.
 */
static unsigned int game_id_from_set(const char *path)
{
	char buf[2048];
	SceUID fd;
	int n, i;

	fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return 0;
	n = sceIoRead(fd, buf, sizeof(buf) - 1);
	sceIoClose(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';

	for (i = 0; i + 5 < n; i++) {
		if (buf[i] != 'g' || sceClibStrncmp(&buf[i], "game\t", 5) != 0)
			continue;
		/* It must start the line, not appear in the middle of a comment. */
		if (i > 0 && buf[i - 1] != '\n')
			continue;
		{
			unsigned int v = 0;
			const char *p = &buf[i + 5];

			while (*p >= '0' && *p <= '9')
				v = v * 10 + (unsigned int)(*p++ - '0');
			return v;
		}
	}
	return 0;
}

/*
 * Walks the memory stick's RA folder and requests the unlocks for each set.
 *
 * The five roots are the same ones tried for the mailbox: the memory stick's
 * location is configurable from Adrenaline's menu.
 */
static void fetch_unlocks_for_all_sets(void)
{
	int r;

	if (!ra_api_unlocks_enabled()) {
		logf_("[api] already-unlocked filter disabled (unlocks=0 or no "
		      "credentials); everything will come out as before\n");
		return;
	}

	for (r = 0; r < MS_ROOTS; r++) {
		char dir[128];
		SceUID dd;
		SceIoDirent ent;
		int requested = 0;

		sceClibSnprintf(dir, sizeof(dir), "%s/RA", k_ms_roots[r]);
		dd = sceIoDopen(dir);
		if (dd < 0)
			continue;

		while (sceIoDread(dd, &ent) > 0) {
			char path[192];
			unsigned int gid;
			int len = (int)sceClibStrnlen(ent.d_name, sizeof(ent.d_name));

			/* Set files only: <DISCID>.TXT. The mailbox is skipped. */
			if (len < 5 || sceClibStrncmp(&ent.d_name[len - 4], ".TXT", 4) != 0)
				continue;
			if (sceClibStrncmp(ent.d_name, "MAILBOX", 7) == 0)
				continue;
			/*
			 * And the rich presence script, which ALSO ends in .TXT
			 * (<DISCID>.RP.TXT). Without this it is treated as a set, fails to
			 * find the `game` line, and emits an error on every boot that is
			 * not one:
			 *
			 *     [api] ULUS10091.RP.TXT has no `game` line: no filter for that
			 *           game. Regenerate it with tools/ra_fetch.py
			 *
			 * Seen on hardware. False advice repeated on every boot is worse
			 * than no message at all: it tells you to regenerate a file that is
			 * perfectly fine.
			 */
			if (len >= 8 &&
			    sceClibStrncmp(&ent.d_name[len - 7], ".RP.TXT", 7) == 0)
				continue;

			sceClibSnprintf(path, sizeof(path), "%s/%s", dir, ent.d_name);
			gid = game_id_from_set(path);
			if (gid == 0) {
				logf_("[api] %s has no `game` line: no filter for that "
				      "game. Regenerate it with tools/ra_fetch.py\n",
				      ent.d_name);
				continue;
			}
			ra_api_fetch_unlocks(gid);
			requested++;
		}
		sceIoDclose(dd);

		if (requested > 0) {
			logf_("[api] unlocks requested for %d set(s) in %s\n", requested,
			      dir);
			return;   /* the first root with sets in it is the right one */
		}
	}
	logf_("[api] no set found under <ms>/RA; no already-unlocked filter\n");
}
#endif /* RA_NOTIFY_PROBE */

static int net_spike_thread(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	/* A moment for SceShell to finish bringing up its own things. */
	sceKernelDelayThread(10 * 1000 * 1000);

#ifdef RA_NOTIFY_PROBE
	/*
	 * In probe mode, no credentials and no API calls: only the network steps,
	 * one at a time and spaced out, so the heartbeat says which one breaks the
	 * banners. Doing nothing else on the network is part of the experiment.
	 */
	ra_net_probe_steps();

	/*
	 * THE RECOVERY ATTEMPTS WERE MADE, AND ALL THREE FAILED.
	 *
	 *   IsLoaded(NOTIFICATION_UTIL) = 0   the sysmodule is still loaded
	 *   reloading the sysmodule     = 0   heartbeats 16,17,18 broken
	 *   BgAppInitialize             = 0   heartbeats 19,20,21 broken
	 *   CleanHistory       = 0xFB37E97E   heartbeats 22,23,24 broken
	 *
	 * Those are the three functions that exist in psp2/notificationutil.h; there
	 * is no fourth to try. (0xFB37E97E does not have the shape of a Sony error
	 * code and no meaning is attributed to it.)
	 *
	 * So the path stops being "repair" and becomes "do not break". That is what
	 * net.c measures now: how much can be read without consequences.
	 */

#else
	/*
	 * The old connectivity spike is gone: it made a test POST on every boot and
	 * read the whole response, breaking the banners EVERY time to re-prove
	 * something already proven. Its result is in net.h and in
	 * docs/devlog/11-networking.md.
	 */
	ra_api_load_auth();

	/*
	 * The unlocks you already have, HERE, at startup: it is the only moment when
	 * reading a large response is measured as harmless (see ra_api.h).
	 *
	 * They are requested for every set installed, because at this point we do
	 * not yet know what is going to be played -- that arrives with the HELLO,
	 * and by then it is too late to read anything large.
	 */
	fetch_unlocks_for_all_sets();
#endif

	return sceKernelExitDeleteThread(0);
}
#endif /* RA_NO_NET */

#ifdef RA_NOTIFY_PROBE
/*
 * HEARTBEAT: a banner every 20 s, no matter what.
 *
 * WHY THIS ONE AND NOT ANOTHER. The two earlier rounds ruled out the network
 * entirely:
 *
 *   probe A (before any networking)     send=0  VISIBLE
 *   sceNetInit                          0x80410110 = EBUSY, did nothing
 *   probe B (after sceNetInit)          send=0  VISIBLE
 *   resolve / socket / connect / send+recv / close, a banner after each
 *                                       send=0  ALL SIX VISIBLE
 *   probe D, 30 s after the close       send=0  VISIBLE
 *
 * THEN: Adrenaline being in the foreground came under suspicion, and the control
 * arm REFUTED it. Built with RA_NO_NET (no SceNet import, no network thread, and
 * with a2 not loading the sysmodule), all three real banners returned send=0 and
 * all three WERE SEEN -- the achievement one included, with the game running.
 * Banners work perfectly over Adrenaline, just as the note at the top of this
 * file says. The network is the cause.
 */
static int heartbeat_thread(SceSize args, void *argp)
{
	int i;

	(void)args;
	(void)argp;

	for (i = 1; i <= 45; i++) {
		char line[64];

		sceKernelDelayThread(20 * 1000 * 1000);
		sceClibSnprintf(line, sizeof(line), "ra_psp heartbeat %d (t=%ds)",
				i, i * 20);
		notify(line, 0);
	}
	return sceKernelExitDeleteThread(0);
}
#endif

#ifndef RA_NO_NET
/*
 * SESSION AND PING, on their own thread.
 *
 * It waits for the HELLO carrying the id -- there is nothing to announce before
 * knowing what is being played -- and then keeps presence alive at the cadence
 * rcheevos uses: the first ping at 30 s and every 120 s after that
 * (rc_client.c:1899 and 5771).
 *
 * Kept apart from the mailbox thread because a ping can take seconds and the
 * mailbox cannot sit waiting: achievement banners have to go out immediately.
 * And apart from the initial network thread because that one finishes after
 * reading credentials.
 */
static int session_thread(SceSize args, void *argp)
{
	unsigned int gid = 0;
	int waited = 0;

	(void)args;
	(void)argp;

	/* With no credentials, or with submission off, there is nothing to
	 * announce. */
	while (!g_ra_game_id) {
		sceKernelDelayThread(2 * 1000 * 1000);
		waited += 2;
		if (waited >= 600) {
			logf_("[api] 10 minutes without a HELLO carrying a game id; the "
			      "session thread gives up\n");
			return sceKernelExitDeleteThread(0);
		}
	}
	gid = g_ra_game_id;

	/* Same as in the unlock path: the token may have arrived after boot, and
	 * this thread has been waiting for the HELLO anyway, so by now the game --
	 * and ra_fetch with it -- has had time to run. */
	if (!ra_api_submit_enabled())
		ra_api_reload_auth();

	if (!ra_api_submit_enabled()) {
		logf_("[api] submission off: no session opened for game %u\n", gid);
		return sceKernelExitDeleteThread(0);
	}

	ra_api_start_session(gid);

	sceKernelDelayThread(RA_API_PING_FIRST_S * 1000 * 1000);
	for (;;) {
		/* If the user switches games, the new HELLO changes the id and the ping
		 * follows it. Same thread: no need to create another. */
		gid = g_ra_game_id;
		if (gid)
			ra_api_ping(gid);
		sceKernelDelayThread(RA_API_PING_EVERY_S * 1000 * 1000);
	}
}
#endif /* RA_NO_NET */

void _start() __attribute__ ((weak, alias("module_start")));

int module_start(SceSize argc, const void *args)
{
	SceUID thid;

	(void)argc;
	(void)args;

	logf_("[notify] ---- module_start, pid=0x%08X ----\n",
	      sceKernelGetProcessId());
	logf_("[notify] log at %s\n", g_log_path ? g_log_path : "(none)");

	g_notify_lock = sceKernelCreateMutex("ra_notify_text", 0, 0, NULL);
	if (g_notify_lock < 0)
		logf_("[notify] no mutex (0x%08X); carrying on without it\n",
		      g_notify_lock);

	thid = sceKernelCreateThread("ra_notify", notify_thread, 0x80, 0x4000, 0, 0, NULL);
	if (thid < 0) {
		logf_("[notify] sceKernelCreateThread failed 0x%08X\n", thid);
		return SCE_KERNEL_START_SUCCESS;
	}
	sceKernelStartThread(thid, 0, NULL);

#ifdef RA_NOTIFY_PROBE
	thid = sceKernelCreateThread("ra_heartbeat", heartbeat_thread, 0x80, 0x2000,
				     0, 0, NULL);
	if (thid < 0)
		logf_("[probe] could not create the heartbeat thread: 0x%08X\n", thid);
	else
		sceKernelStartThread(thid, 0, NULL);
#endif

#ifdef RA_NO_NET
	/*
	 * The "no networking" arm of the A/B. See the heartbeat comment: this is the
	 * build that checks whether the banners fail during play WITHOUT any
	 * networking, because every failing run had both things at once.
	 */
	logf_("[probe] built with RA_NO_NET: no network thread is created, no "
	      "credentials are read, nothing is reported\n");
#else
	/* Session and ping: waits for the HELLO with the id and then keeps presence
	 * alive. Apart from the mailbox because a ping can take seconds. */
	thid = sceKernelCreateThread("ra_session", session_thread, 0x80, 0x8000,
				     0, 0, NULL);
	if (thid < 0)
		logf_("[api] could not create the session thread: 0x%08X\n", thid);
	else
		sceKernelStartThread(thid, 0, NULL);

	/* Network startup, separate. Bigger stack: DNS and sockets use more than the
	 * mailbox does. */
	thid = sceKernelCreateThread("ra_net_start", net_spike_thread, 0x80,
				     0x8000, 0, 0, NULL);
	if (thid < 0)
		logf_("[net] could not create the network thread: 0x%08X\n", thid);
	else
		sceKernelStartThread(thid, 0, NULL);
#endif

	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize argc, const void *args)
{
	(void)argc;
	(void)args;
	g_running = 0;
	return SCE_KERNEL_STOP_SUCCESS;
}
