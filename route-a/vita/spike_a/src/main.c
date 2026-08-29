/*
 * Route A - Spike A
 *
 * Smallest possible test of ONE question: can a taiHEN user plugin fire a
 * native PS Vita notification, and does the banner appear while the pspemu game
 * is in the foreground?
 *
 * Deliberately uses SceNotificationUtil (a documented module with VitaSDK stubs
 * and name-derived NIDs) instead of the hardcoded SceShell offsets used by
 * Princess-of-Sleeping/SceShell-Notification-PoC. That PoC only covers 3.60
 * Retail, 3.60 Devkit and 3.65 Retail and returns SCE_KERNEL_START_FAILED on
 * anything else, which excludes most of the 3.60-3.74 target range.
 * See ../../FINDINGS.md, hallazgo 1.
 *
 * The plugin does NOT inspect its host process, so the same .suprx can be
 * tested under *PSPEMUCFW (the Adrenaline app) and under *main (SceShell) by
 * moving one line in the taiHEN config. The log records the process id so the
 * two runs can be told apart.
 *
 * Everything is logged to a file because there is no console to print to.
 *
 * WHY SIX NUMBERED SHOTS INSTEAD OF ONE
 * -------------------------------------
 * The first version fired once, 40 s in. That makes the run useless unless the
 * operator happened to be inside a game at exactly that moment -- and getting
 * there means booting Adrenaline, navigating the PSP XMB and launching an ISO,
 * which took 25 s just to reach the main menu in the PSP-side logs. Guessing the
 * delay wrong costs a whole on-device run.
 *
 * So it fires six numbered banners across three minutes. Whatever the operator
 * is doing, some of them land in-game and some do not. The experiment is then a
 * comparison of two lists: which numbers the LOG says were sent, and which
 * numbers the OPERATOR says appeared on screen and where. That answers "does it
 * fire", "is it visible in-game" and "do they queue until you leave" in one run.
 */

#include <stdarg.h> /* compiler header, available under -nostdlib */

#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/sysmodule.h>
#include <psp2/notificationutil.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>   /* sceIoMkdir */

/* No <taihen.h>: this spike calls no taiHEN function. taiHEN only *loads* the
 * module; the notification path goes through SceNotificationUtil, which is a
 * plain sysmodule. Dropping the dependency also drops the taihen_stub link,
 * which is not part of a base VitaSDK install. */

/*
 * Where the log goes.
 *
 * The first version hardcoded "ux0:data/ra_spike_a.log". That is a silent
 * failure waiting to happen: sceIoOpen with SCE_O_CREAT creates the FILE, not
 * the DIRECTORY. If ux0:data/ does not exist the open fails, nothing is logged,
 * and a plugin that ran perfectly leaves no trace -- which is indistinguishable
 * from a plugin that never loaded. That is exactly the question this spike
 * exists to answer, so it must not be able to fail that way.
 *
 * So: mkdir the data directories (harmless if they already exist), then try each
 * path in turn and remember the first that opens. The last two are partition
 * roots, which always exist.
 */
static const char *const k_log_paths[] = {
	"ux0:data/ra_spike_a.log",
	"ur0:data/ra_spike_a.log",
	"ux0:ra_spike_a.log",
	"ur0:ra_spike_a.log",
};
#define LOG_PATHS (int)(sizeof(k_log_paths) / sizeof(k_log_paths[0]))

static const char *g_log_path;

static SceUID log_open(void)
{
	int i;
	SceUID fd;

	if (g_log_path != NULL)
		return sceIoOpen(g_log_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);

	sceIoMkdir("ux0:data", 0777);
	sceIoMkdir("ur0:data", 0777);

	for (i = 0; i < LOG_PATHS; i++) {
		fd = sceIoOpen(k_log_paths[i],
			       SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
		if (fd >= 0) {
			g_log_path = k_log_paths[i];
			return fd;
		}
	}
	return -1;
}

/*
 * The header says the text buffer must be 0x410 bytes, but also that
 * SCE_NOTIFICATIONUTIL_TEXT_MAX is 0x3F -- 63 wide chars, which is only 126 of
 * those 1040 bytes. The three documented Progress structs all start with the
 * same shape:
 *
 *     SceWChar16 notificationText[0x3F];
 *     SceInt16   separator0;              // must be 0
 *     SceWChar16 notificationSubText[0x3F];
 *     SceInt16   separator1;              // must be 0
 *     ... padding ...
 *
 * so the plain send buffer is very likely the same layout. That is a GUESS by
 * analogy, not documentation (assumption S4 in FINDINGS.md), and shot 4 below
 * is what tests it: if a subtitle shows up, the layout is confirmed and
 * achievement banners can have two lines.
 */
#define NOTIFY_BUF_BYTES  0x410
#define NOTIFY_WCHARS     (NOTIFY_BUF_BYTES / 2)
#define NOTIFY_TEXT_MAX   SCE_NOTIFICATIONUTIL_TEXT_MAX  /* 0x3F */
#define NOTIFY_SUBTEXT_AT 0x40   /* wchar index, right after text + separator0 */

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void logf_(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	SceUID fd;
	int n;

	va_start(ap, fmt);
	n = sceClibVsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);

	if (n <= 0)
		return;
	if (n > (int)sizeof(line) - 1)
		n = (int)sizeof(line) - 1;

	/* Open/write/close every time: this has to survive the console being
	 * powered off mid-test. */
	fd = log_open();
	if (fd < 0)
		return;
	sceIoWrite(fd, line, n);
	sceIoClose(fd);
}

/* ASCII -> UTF-16LE at a wchar offset, capped at NOTIFY_TEXT_MAX-1 so it can
 * never spill past its field into the next one. */
static void put_utf16(SceWChar16 *buf, unsigned int at, const char *ascii)
{
	unsigned int i = 0;

	while (ascii[i] != '\0' && i + 1 < NOTIFY_TEXT_MAX) {
		buf[at + i] = (SceWChar16)(unsigned char)ascii[i];
		i++;
	}
	buf[at + i] = 0;
}

static SceWChar16 g_text[NOTIFY_WCHARS];

/*
 * Fires one banner. The TEXT CARRIES THE PID on purpose.
 *
 * The plugin does not know which process it landed in, and the whole "nothing
 * appeared" question splits into "it never loaded", "it loaded in the wrong
 * process" and "it sent fine but the banner is not drawn over Adrenaline".
 * Putting the pid in the visible text means that if a banner ever does appear,
 * it names its own origin -- so the plugin can be listed under two taiHEN
 * sections at once and the screen itself says which host won.
 *
 * Returns the API's result. Logs it either way.
 */
static int fire(int shot, SceUInt32 elapsed_s, const char *text, const char *subtext)
{
	char line[80];
	int res;

	sceClibSnprintf(line, sizeof(line), "%s #%d pid %08X",
			text, shot, (unsigned int)sceKernelGetProcessId());

	sceClibMemset(g_text, 0, sizeof(g_text));
	put_utf16(g_text, 0, line);
	if (subtext != NULL)
		put_utf16(g_text, NOTIFY_SUBTEXT_AT, subtext);

	res = sceNotificationUtilSendNotification(g_text);
	logf_("[spike-a] shot %d at t=%us  send=0x%08X  text=\"%s\"%s\n",
	      shot, elapsed_s, res, line,
	      subtext ? " (+subtext, tests the 0x410 layout guess)" : "");
	return res;
}

/* When to fire, in seconds from thread start. Spread so that at least a few
 * land after Adrenaline has booted and an ISO is running. */
static const SceUInt32 k_schedule_s[] = { 15, 35, 60, 90, 130, 190 };
#define SHOTS (int)(sizeof(k_schedule_s) / sizeof(k_schedule_s[0]))

/* Shot 4 carries a subtitle. That is the one testing the buffer layout. */
#define SUBTEXT_SHOT 4

static int spike_thread(SceSize args, void *argp)
{
	SceUInt32 elapsed = 0;
	int bg_init_done = 0;
	int i;
	int res;

	(void)args;
	(void)argp;

	logf_("[spike-a] thread up, pid=0x%08X, %d shots over %us\n",
	      sceKernelGetProcessId(), SHOTS, k_schedule_s[SHOTS - 1]);

	/* SceNotificationUtil is a sysmodule; it is not loaded in an arbitrary
	 * process by default. Loading it twice is harmless. */
	res = sceSysmoduleLoadModule(SCE_SYSMODULE_NOTIFICATION_UTIL);
	logf_("[spike-a] sceSysmoduleLoadModule(NOTIFICATION_UTIL) = 0x%08X\n", res);

	for (i = 0; i < SHOTS; i++) {
		/* Sleep to the next scheduled instant, logging on the way so a
		 * truncated log still says how far it got. */
		while (elapsed < k_schedule_s[i]) {
			sceKernelDelayThread(10 * 1000 * 1000);
			elapsed += 10;
			logf_("[spike-a] alive t=%us\n", elapsed);
		}

		res = fire(i + 1, elapsed,
			   (i + 1 == SUBTEXT_SHOT) ? "RA-PSP shot 4" : "RA-PSP shot",
			   (i + 1 == SUBTEXT_SHOT) ? "subtitle line" : NULL);

		/* Assumption S1: the header says BgAppInitialize "does not need to be
		 * called for normal applications", but does not say that about the
		 * send itself. If a send fails, call it once and retry the same shot.
		 * Doing it here rather than up front means the log distinguishes
		 * "worked without init" from "needed init". */
		if (res < 0 && !bg_init_done) {
			int ini = sceNotificationUtilBgAppInitialize();

			bg_init_done = 1;
			logf_("[spike-a] send failed; sceNotificationUtilBgAppInitialize()"
			      " = 0x%08X, retrying shot %d\n", ini, i + 1);
			res = fire(i + 1, elapsed, "RA-PSP retry", NULL);
			if (res < 0)
				logf_("[spike-a] retry also failed. "
				      "SCE_NOTIFICATIONUTIL_ERROR_INTERNAL is 0x80106300. "
				      "See FINDINGS.md S1/S3/S4\n");
		}
	}

	logf_("[spike-a] done, %d shots attempted\n", SHOTS);
	return sceKernelExitDeleteThread(0);
}

void _start() __attribute__ ((weak, alias("module_start")));

int module_start(SceSize argc, const void *args)
{
	SceUID thid;

	(void)argc;
	(void)args;

	logf_("[spike-a] ---- module_start, pid=0x%08X ----\n",
	      sceKernelGetProcessId());
	logf_("[spike-a] log path resolved to %s\n",
	      g_log_path ? g_log_path : "(none: nothing was writable)");

	/* No work in module_start: it runs during process startup and blocking or
	 * failing here could take the host process down with it. */
	thid = sceKernelCreateThread("ra_spike_a", spike_thread,
				     0x80, 0x4000, 0, 0, NULL);
	if (thid < 0) {
		logf_("[spike-a] sceKernelCreateThread failed 0x%08X\n", thid);
		/* Never fail the host process because of the spike. */
		return SCE_KERNEL_START_SUCCESS;
	}

	sceKernelStartThread(thid, 0, NULL);
	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize argc, const void *args)
{
	(void)argc;
	(void)args;
	return SCE_KERNEL_STOP_SUCCESS;
}
