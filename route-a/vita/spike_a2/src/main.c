/*
 * ra_spike_a2: the SceShell-side loader.
 *
 * This is the plugin taiHEN DOES load in `*main`. It imports only libraries
 * preloaded in every process, so its imports always resolve.
 *
 * Its only job is to order in time two things that used to be done at once and
 * therefore did not work:
 *
 *   1. sceSysmoduleLoadModule(NET)
 *        -> without this, ra_notify's SceNet imports do not resolve
 *
 *   2. sceSysmoduleLoadModule(NOTIFICATION_UTIL)
 *        -> puts the notifications library into the process
 *
 *   3. sceKernelLoadStartModule("...ra_notify.suprx")
 *        -> the notifier, once both libraries are available
 *
 * WHY taiHEN DOES NOT LOAD ra_notify DIRECTLY
 * -------------------------------------------
 * Because a plugin injected by taiHEN cannot statically import a sysmodule that
 * is not already in the process: the loader resolves every import before starting
 * the module. That is the Spike A finding, measured with the A0/A pair, and it is
 * the reason there is a loader and a notifier instead of one module.
 *
 * SETS ARE NO LONGER DOWNLOADED HERE
 * ----------------------------------
 * There was a version that loaded ra_fetch at this point -- between NET and
 * NOTIFICATION_UTIL -- betting that a sysmodule loaded AFTER the download would
 * start clean. The download needs to know what to fetch, and at SceShell's
 * startup that can only be known from the previous session, recorded in a file:
 * i.e. it required a reboot. Now ra_fetch runs in the ADRENALINE process, loaded
 * by ra_adren, and learns through the mailbox while you play. See
 * route-a/vita/ra_adren/src/main.c.
 *
 * Everything is logged with its error code. If something fails, the log says
 * which step and with what code, which is the difference between knowing and
 * trying again.
 */
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>

#include "logmini.h"

RA_LOG_DEFINE("ra_spike_a2")

/* Where to look for ra_notify.suprx. Two paths, in case the .suprx ends up on
 * the other partition; the log says which one worked. */
static const char *const k_notify_paths[] = {
	"ur0:tai/ra_notify.suprx",
	"ux0:tai/ra_notify.suprx",
};
#define NOTIFY_PATHS (int)(sizeof(k_notify_paths) / sizeof(k_notify_paths[0]))

/* Wait before loading. The process has to be up and running. */
#define LOAD_DELAY_S 20

static int loader_thread(SceSize args, void *argp)
{
	int res;
	int i;

	(void)args;
	(void)argp;

	logf_("[a2] thread up, pid=0x%08X, waiting %ds\n",
	      sceKernelGetProcessId(), LOAD_DELAY_S);
	sceKernelDelayThread(LOAD_DELAY_S * 1000 * 1000);

#ifdef RA_NO_NET
	/*
	 * The "no networking" arm of the banner A/B. ra_notify built with RA_NO_NET
	 * does not import SceNet, so the sysmodule does not need loading -- and that
	 * way the configuration is EXACTLY what it was when the banners did show over
	 * the game. Both modules have to carry the same define.
	 */
	logf_("[a2] built with RA_NO_NET: SCE_SYSMODULE_NET is NOT loaded\n");
#else
	/*
	 * STEP 1: SceNet. It goes FIRST because ra_notify imports it statically, and
	 * a loaded plugin does not resolve the import of a sysmodule that is not
	 * already in the process (the Spike A finding).
	 *
	 * SceShell almost certainly has it already -- it is the application that
	 * talks to PSN -- so it will usually say "already there". It is done anyway:
	 * it costs nothing and does not rest on an assumption about SceShell.
	 */
	res = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
	logf_("[a2] sceSysmoduleLoadModule(NET) = 0x%08X\n", res);
	if (res < 0)
		logf_("[a2] warning: the network sysmodule did not load; ra_notify will "
		      "fail to load\n");

#endif

	/* STEP 2: the notifications sysmodule. */
	res = sceSysmoduleLoadModule(SCE_SYSMODULE_NOTIFICATION_UTIL);
	logf_("[a2] sceSysmoduleLoadModule(NOTIFICATION_UTIL) = 0x%08X\n", res);

	/* STEP 3: the notifier, with both libraries already in the process. */
	for (i = 0; i < NOTIFY_PATHS; i++) {
		int status = 0;
		SceUID modid = sceKernelLoadStartModule(k_notify_paths[i], 0, NULL,
							0, NULL, &status);

		logf_("[a2] sceKernelLoadStartModule(\"%s\") = 0x%08X status=0x%08X\n",
		      k_notify_paths[i], modid, status);
		if (modid >= 0) {
			logf_("[a2] loaded. From here on ra_notify.log is what matters\n");
			return sceKernelExitDeleteThread(0);
		}
	}

	logf_("[a2] no path loaded. If the error is 0x8002D082 the library is still\n");
	logf_("[a2] unresolved; if it is 0x80010002 the file is not where we looked\n");
	return sceKernelExitDeleteThread(0);
}

void _start() __attribute__ ((weak, alias("module_start")));

int module_start(SceSize argc, const void *args)
{
	SceUID thid;

	(void)argc;
	(void)args;

	logf_("[a2] ---- module_start, pid=0x%08X ----\n", sceKernelGetProcessId());
	logf_("[a2] log at %s\n", g_log_path ? g_log_path : "(none)");

	/* No work in module_start: it runs during the process's startup and blocking
	 * or failing here could take the host down. */
	thid = sceKernelCreateThread("ra_spike_a2", loader_thread, 0x80, 0x4000, 0, 0, NULL);
	if (thid < 0) {
		logf_("[a2] sceKernelCreateThread failed 0x%08X\n", thid);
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
