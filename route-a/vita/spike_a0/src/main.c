/*
 * Route A - Spike A0: does the plugin load AT ALL?
 *
 * Spike A produced no log whatsoever -- not in ux0:data/, not in ur0:data/, not
 * at either partition root, neither under *main nor under *PSPEMUCFW. The user's
 * taiHEN config is correct (verified line by line) and other user plugins on the
 * same console work (VitaGrafix.suprx under *ALL). So the plugin is not failing
 * to write its log; it is not running at all.
 *
 * The suspect is the import table. Spike A imports:
 *
 *     SceIofilemgr  SceLibKernel  SceNotificationUtil
 *     SceNotificationUtilBgApp  SceSysmodule  SceThreadmgr
 *
 * SceNotificationUtil is a SYSMODULE. It is not loaded in a process when taiHEN
 * injects a plugin at process start. The loader has to resolve every static
 * import before starting the module, and an import against a library that is not
 * present fails the load -- so module_start never runs and nothing is logged.
 * That would explain the total silence exactly, and it also explains why the
 * reference PoC used hardcoded SceShell offsets instead of this clean API.
 *
 * This spike is the control. It imports ONLY libraries that are preloaded in
 * every process:
 *
 *     SceLibKernel     sceClibVsnprintf, sceClibMemset, sceIoOpen
 *     SceIofilemgr     sceIoWrite, sceIoClose, sceIoMkdir
 *     SceKernelThreadMgr  sceKernelGetProcessId and the thread calls
 *
 * No SceSysmodule, no SceNotificationUtil, no notification of any kind. It only
 * writes a log. Run it alongside Spike A and the pair is decisive:
 *
 *   A0 logs, A logs      -> the import theory is wrong, look elsewhere
 *   A0 logs, A does not  -> confirmed: the sysmodule import blocks the load
 *   neither logs         -> the problem is upstream of both (SELF, firmware)
 */

#include <stdarg.h>

#include <psp2/kernel/modulemgr.h>   /* only for SCE_KERNEL_START_SUCCESS: constants, generates no import */
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

static const char *const k_log_paths[] = {
	"ux0:data/ra_spike_a0.log",
	"ur0:data/ra_spike_a0.log",
	"ux0:ra_spike_a0.log",
	"ur0:ra_spike_a0.log",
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

	fd = log_open();
	if (fd < 0)
		return;
	sceIoWrite(fd, line, n);
	sceIoClose(fd);
}

static int spike_thread(SceSize args, void *argp)
{
	int i;

	(void)args;
	(void)argp;

	/* Six ticks over three minutes, matching Spike A's schedule so the two logs
	 * line up in time. */
	for (i = 1; i <= 18; i++) {
		sceKernelDelayThread(10 * 1000 * 1000);
		logf_("[spike-a0] alive t=%ds pid=0x%08X\n", i * 10,
		      sceKernelGetProcessId());
	}
	logf_("[spike-a0] done\n");
	return sceKernelExitDeleteThread(0);
}

void _start() __attribute__ ((weak, alias("module_start")));

int module_start(SceSize argc, const void *args)
{
	SceUID thid;

	(void)argc;
	(void)args;

	logf_("[spike-a0] ---- module_start, pid=0x%08X ----\n",
	      sceKernelGetProcessId());
	logf_("[spike-a0] log path resolved to %s\n",
	      g_log_path ? g_log_path : "(none)");

	thid = sceKernelCreateThread("ra_spike_a0", spike_thread,
				     0x80, 0x4000, 0, 0, NULL);
	if (thid < 0) {
		logf_("[spike-a0] sceKernelCreateThread failed 0x%08X\n", thid);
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
