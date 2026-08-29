/*
 * ra_psp - ra_fetch: the one that downloads sets, and NOTHING else.
 *
 *
 * WHERE IT RUNS, AND WHY THERE
 * ============================
 * In the ADRENALINE process, not in SceShell. It is loaded by ra_adren, the
 * plugin taiHEN injects into `*PSPEMUCFW`.
 *
 * What breaks SceNotificationUtil is receiving from the network, and the ceiling
 * is low: measured, 256 bytes with the game running and something between 2954
 * and 20842 at startup. A set is 21 KB even compressed, so the download ALWAYS
 * crosses the ceiling. As long as the download lived in SceShell -- which is
 * where ra_notify has to live, because it is the only process where
 * notifications work -- the only thing you could choose was WHICH session went
 * silent.
 *
 * This module's bet is that the damage is LOCAL TO THE PROCESS that receives.
 * VERIFIED on hardware: ra_fetch read 20827 bytes in the Adrenaline process and
 * ra_notify's banners in SceShell kept coming out with send=0x00000000,
 * including the unlock one over the running game.
 *
 * If it ever turns out not to be, nothing is lost: ra_notify downloads the set
 * itself from SceShell when it sees nobody did, and all it costs is that
 * session's banners. There is still no reboot.
 *
 *
 * HOW IT KNOWS WHAT TO DOWNLOAD
 * =============================
 * By watching the mailbox -- `<ms>/RA/MAILBOX.TXT` -- like ra_notify, waiting for
 * the line the PSP side writes when a game has no definitions:
 *
 *     NOSET <disc id> <32 hex hash>
 *
 * The hash is computed by the PSP side, which is the side that can: Adrenaline
 * mounts the ISO, so the PSP reads PSP_GAME/PARAM.SFO and
 * PSP_GAME/SYSDIR/EBOOT.BIN -- exactly the two files RetroAchievements'
 * algorithm asks for. From the Vita an ISO is an opaque file: it would take
 * implementing ISO9660 by hand, plus decompression for .cso. The check stays
 * where it is cheap and already verified against two games.
 *
 * Watching the mailbox and not a notes file is deliberate: the notice arrives in
 * the SAME session it happens in, with the game already running, and that is why
 * the set can be on the card before the PSP side finishes waiting for it. A
 * notes file can only be read on the NEXT boot, and that was exactly the reboot
 * that had to go.
 *
 * The work runs on a THREAD, not in module_start, for precisely that reason: it
 * has to stay alive while you play, not finish before you start.
 */

#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/io/fcntl.h>

#include "logmini.h"
#include "mspath.h"
#include "ra_api.h"

RA_LOG_DEFINE("ra_fetch")

/* net.c's and ra_api.c's logging comes through here. */
void ra_net_log(const char *s)
{
	logf_("%s", s);
}

#define MAILBOX_REL   "RA/MAILBOX.TXT"
#define POLL_MS       1000
#define CHUNK         512

/* The mailbox's path and the folder containing it. That folder is where the sets
 * go: the SAME root the mailbox is in, not the first of the five -- that is the
 * one Adrenaline is actually configured with. */
static char g_mb_path[192];
static char g_dir[192];
static long g_mb_offset;

/* How many sets have been downloaded and how many failed, for the log's
 * heartbeat. */
static int g_downloaded;
static int g_failed;

/* Cleared by module_stop so the thread exits on its own instead of being killed
 * mid-write to the log -- or mid-download. */
static volatile int g_running = 1;

/* Leaves `g_mb_path`'s folder in `g_dir`, without a trailing slash. */
static int resolve_dir(void)
{
	int len = (int)sceClibStrnlen(g_mb_path, sizeof(g_mb_path));
	int i, cut = -1;

	for (i = len - 1; i >= 0; i--)
		if (g_mb_path[i] == '/') {
			cut = i;
			break;
		}
	if (cut <= 0)
		return 0;
	sceClibMemcpy(g_dir, g_mb_path, (unsigned)cut);
	g_dir[cut] = '\0';
	return 1;
}

static int bind_mailbox(void)
{
	if (!ra_ms_find(MAILBOX_REL, g_mb_path, (int)sizeof(g_mb_path)))
		return 0;
	if (!resolve_dir()) {
		logf_("[fetch] the mailbox path has no folder: %s\n", g_mb_path);
		g_mb_path[0] = '\0';
		return 0;
	}
	/*
	 * It starts at offset 0, not at the end.
	 *
	 * ra_notify creates the mailbox EMPTY when SceShell starts, and we start with
	 * Adrenaline, much later -- but before the user picks a game. Even so it is
	 * read from the beginning: if the user already played something in this same
	 * session and its NOSET went unattended, that line is still there and
	 * deserves another attempt. Re-reading old lines costs no extra downloads
	 * because we check whether the set is already there before downloading.
	 */
	g_mb_offset = 0;
	logf_("[fetch] mailbox: %s (offset 0), sets go to %s\n", g_mb_path, g_dir);
	return 1;
}

/* "NOSET <disc> <hash>" -> download. `args` points past "NOSET ". */
static void handle_noset(const char *args)
{
	char disc[16], hash[33];
	int i = 0, n = 0;

	while (args[i] == ' ')
		i++;
	while (args[i] && args[i] > ' ' && n < (int)sizeof(disc) - 1)
		disc[n++] = args[i++];
	disc[n] = '\0';
	while (args[i] == ' ')
		i++;
	n = 0;
	while (args[i] && args[i] > ' ' && n < (int)sizeof(hash) - 1)
		hash[n++] = args[i++];
	hash[n] = '\0';

	if (!disc[0] || n != 32) {
		logf_("[fetch] malformed NOSET (disc='%s', %d-character hash, 32 "
		      "expected)\n", disc, n);
		return;
	}

	if (ra_api_set_present(g_dir, disc)) {
		/* Happens when re-entering the same game within the same session: the
		 * PSP side sends the NOSET before waiting for the file, so the line
		 * arrives even when the set is already there. It is not a failure. */
		logf_("[fetch] %s already has a set in %s; not downloading again\n",
		      disc, g_dir);
		return;
	}

	logf_("[fetch] %s has no definitions (hash=%s). Downloading them NOW, from "
	      "the Adrenaline process\n", disc, hash);

	if (ra_api_download_set(g_dir, disc, hash)) {
		g_downloaded++;
	} else {
		g_failed++;
		logf_("[fetch] could not download %s's set. The reason is above. "
		      "ra_notify will try from SceShell, at the price of this session's "
		      "banners\n", disc);
	}
}

/* Reads what is new in the mailbox and handles the NOSET lines. Returns the
 * number of lines consumed. */
static int drain_mailbox(void)
{
	char buf[CHUNK + 1];
	SceUID fd;
	int n, i, start = 0, consumed = 0;

	fd = sceIoOpen(g_mb_path, SCE_O_RDONLY, 0);
	if (fd < 0) {
		/* The device may have gone away, or Adrenaline may have changed memory
		 * stick location. Bind again. */
		logf_("[fetch] the mailbox stopped opening; retrying the bind\n");
		g_mb_path[0] = '\0';
		return 0;
	}

	/* sceIoLseek32 and not sceIoLseek: the mailbox is hundreds of bytes and the
	 * offset is kept in a long, so bringing in the 64-bit one would only add a
	 * conversion where none is needed. Same as ra_notify does. */
	if (sceIoLseek32(fd, g_mb_offset, SCE_SEEK_SET) != g_mb_offset) {
		long end = sceIoLseek32(fd, 0, SCE_SEEK_END);

		logf_("[fetch] the mailbox shrank (offset %ld > size %ld), "
		      "re-anchoring\n", g_mb_offset, end);
		g_mb_offset = (end > 0) ? end : 0;
		sceIoClose(fd);
		return 0;
	}

	n = sceIoRead(fd, buf, CHUNK);
	sceIoClose(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';

	/* COMPLETE lines only: whatever is left without a '\n' waits for the next
	 * round. It is the only defence against reading a PSP-side write half-done,
	 * and it matters more here than in ra_notify -- half a NOSET line is half a
	 * hash, and half a hash resolves to "unknown game". */
	for (i = 0; i < n; i++) {
		if (buf[i] != '\n')
			continue;
		buf[i] = '\0';
		if (sceClibStrncmp(&buf[start], "NOSET ", 6) == 0)
			handle_noset(&buf[start] + 6);
		consumed++;
		start = i + 1;
	}

	g_mb_offset += start;
	return consumed;
}

static int fetch_thread(SceSize args, void *argp)
{
	int ticks = 0;

	(void)args;
	(void)argp;

	logf_("[fetch] thread up, pid=0x%08X. Watching the mailbox for a NOSET\n",
	      sceKernelGetProcessId());

	while (g_running) {
		sceKernelDelayThread(POLL_MS * 1000);
		ticks++;

		if (g_mb_path[0] == '\0') {
			if (!bind_mailbox()) {
				/* Every 30 s, not every round: if ra_notify is not loaded the
				 * mailbox does not exist and this would be one line a second
				 * forever. */
				if (ticks % 30 == 0)
					logf_("[fetch] t=%ds: no mailbox at any of the %d roots. "
					      "Without ra_notify in SceShell there is no "
					      "mailbox to watch\n", ticks, RA_MS_ROOTS);
				continue;
			}
		}

		drain_mailbox();

		if (ticks % 120 == 0)
			logf_("[fetch] t=%ds alive, %d set(s) downloaded, %d failed\n",
			      ticks, g_downloaded, g_failed);
	}

	logf_("[fetch] stopped after %ds, %d set(s) downloaded, %d failed\n",
	      ticks, g_downloaded, g_failed);
	return sceKernelExitDeleteThread(0);
}

void _start() __attribute__ ((weak, alias("module_start")));

int module_start(SceSize argc, const void *args)
{
	SceUID thid;

	(void)argc;
	(void)args;

	logf_("[fetch] ---- module_start, pid=0x%08X ----\n", sceKernelGetProcessId());
	logf_("[fetch] log at %s\n", g_log_path ? g_log_path : "(none)");

	/*
	 * The work runs on a thread, and that is a change from the earlier version --
	 * which deliberately blocked in module_start so the download would finish
	 * before the notifications sysmodule was loaded.
	 *
	 * That design required knowing WHAT to download before starting, and that was
	 * only known from the previous session, recorded in a file: hence the reboot.
	 * Now the notice arrives live through the mailbox while you play, so we have
	 * to be awake when it comes. The stack is 0x8000 like ra_notify's network
	 * thread: DNS, sockets and the JSON scanner use more than a file poll.
	 */
	thid = sceKernelCreateThread("ra_fetch", fetch_thread, 0x80, 0x8000, 0, 0, NULL);
	if (thid < 0) {
		logf_("[fetch] sceKernelCreateThread failed 0x%08X. No download from the "
		      "Adrenaline process; ra_notify will do it\n", thid);
		return SCE_KERNEL_START_SUCCESS;
	}
	sceKernelStartThread(thid, 0, NULL);
	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize argc, const void *args)
{
	(void)argc;
	(void)args;
	g_running = 0;
	return SCE_KERNEL_STOP_SUCCESS;
}
