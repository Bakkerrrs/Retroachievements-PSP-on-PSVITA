/*
 * ra_adren: the Adrenaline-side loader.
 *
 *
 * WHAT THIS MODULE IS FOR
 * =======================
 * Downloading a set from a process that is NOT SceShell.
 *
 * What is measured is this: when SceShell receives from the network above a low
 * ceiling (256 bytes with the game running, something between 2954 and 20842 at
 * startup), sceNotificationUtilSendNotification starts returning 0x80106301 and
 * does not recover until the Vita is rebooted. Reloading the sysmodule,
 * BgAppInitialize and CleanHistory were all three tried and all three failed.
 *
 * A set is 21 KB even compressed, so the download ALWAYS crosses the ceiling. As
 * long as the download lived in SceShell -- which is where ra_notify lives,
 * because it is the only process where notifications work -- the only thing you
 * could choose was WHICH session went silent.
 *
 * The damage turns out to be local to the process that receives: downloading the
 * set from the Adrenaline process, SceShell never notices, and there is neither a
 * silent session nor a reboot. Verified on hardware, 24-Aug-2026.
 *
 * This is the module that makes that possible: it runs in the Adrenaline
 * process, which is the one alive exactly when it is needed -- while you play.
 *
 *
 * WHY IT IS A LOADER AND NOT THE THING THAT DOWNLOADS
 * ===================================================
 * Because taiHEN DOES load this one (`*PSPEMUCFW` in ux0:tai/config.txt), and a
 * plugin injected by taiHEN cannot statically import a sysmodule that is not
 * already in the process: the loader resolves every import before starting the
 * module. That is the Spike A finding, measured with the A0/A pair.
 *
 * So this module imports only preloaded libraries, loads SceNet, and only then
 * starts ra_fetch.suprx, which does import SceNet. It is exactly the same
 * manoeuvre ra_spike_a2 performs in SceShell with the notifications.
 *
 *
 * WHAT WAS UNVERIFIED, STATED BEFORE TRYING IT
 * ============================================
 * 1. That sceSysmoduleLoadModule(NET) works in this process. In the Adrenaline
 *    process, NOTIFICATION_UTIL could NOT be loaded: it returned 0x8002D0F3, a
 *    preload failure. NET is a different library and Adrenaline does networking
 *    for PSP games, so there was reason to expect it would -- but that was an
 *    expectation, not a fact. The log gives the exact code. (It works: NET
 *    returns 0x00000000 here.)
 * 2. That the breakage is per process. That was the whole question, and the
 *    answer is yes.
 * 3. That receiving 21 KB in the Adrenaline process does not upset Adrenaline.
 *
 * Every step is logged with its code. If it fails, the log says which step and
 * with what code, which is the difference between knowing and trying again.
 */
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>

#include "logmini.h"

RA_LOG_DEFINE("ra_adren")

/* Two paths, in case the .suprx ends up on the other partition; the log says
 * which one worked. */
static const char *const k_fetch_paths[] = {
	"ur0:tai/ra_fetch.suprx",
	"ux0:tai/ra_fetch.suprx",
};
#define FETCH_PATHS (int)(sizeof(k_fetch_paths) / sizeof(k_fetch_paths[0]))

/*
 * Wait before loading. Shorter than a2's (20 s) on purpose: a2 waits for SceShell
 * to finish bringing up the system, and here the process already exists because
 * you have just opened Adrenaline. All that has to pass is its own startup, and
 * afterwards ra_fetch sits waiting for the NOSET for as long as it takes, so
 * arriving early costs nothing.
 */
#define LOAD_DELAY_S 5

static int loader_thread(SceSize args, void *argp)
{
	int res;
	int i;

	(void)args;
	(void)argp;

	logf_("[adren] thread up, pid=0x%08X, waiting %ds\n",
	      sceKernelGetProcessId(), LOAD_DELAY_S);
	sceKernelDelayThread(LOAD_DELAY_S * 1000 * 1000);

	/*
	 * STEP 1: SceNet, because ra_fetch imports it statically and an import of a
	 * sysmodule that is not in the process does not resolve.
	 *
	 * This is where it shows whether this path exists at all: in this process
	 * NOTIFICATION_UTIL gave 0x8002D0F3. If NET gave the same, step 2 would fail
	 * with 0x8002D082 and downloading would have to go back to SceShell.
	 */
	res = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
	logf_("[adren] sceSysmoduleLoadModule(NET) = 0x%08X\n", res);
	if (res < 0)
		logf_("[adren] the network sysmodule did NOT load in the Adrenaline "
		      "process. If step 2 gives 0x8002D082 this is why, and downloading "
		      "from this process is not possible: ra_notify will do it from "
		      "SceShell\n");

	/* STEP 2: the downloader. It keeps running -- it watches the mailbox while
	 * you play -- so it is NOT unloaded on return, unlike in a2. */
	for (i = 0; i < FETCH_PATHS; i++) {
		int status = 0;
		SceUID modid = sceKernelLoadStartModule(k_fetch_paths[i], 0, NULL,
							0, NULL, &status);

		logf_("[adren] sceKernelLoadStartModule(\"%s\") = 0x%08X status=0x%08X\n",
		      k_fetch_paths[i], modid, status);
		if (modid >= 0) {
			logf_("[adren] loaded. From here on ra_fetch.log is what matters\n");
			return sceKernelExitDeleteThread(0);
		}
	}

	logf_("[adren] ra_fetch loaded from no path. If the error is 0x8002D082 the "
	      "SceNet import did not resolve (see step 1); if it is 0x80010002 the "
	      "file is not where we looked\n");
	logf_("[adren] achievements are NOT lost without this: ra_notify downloads "
	      "the set from SceShell if it sees nobody did, at the price of this "
	      "session's banners\n");
	return sceKernelExitDeleteThread(0);
}

void _start() __attribute__ ((weak, alias("module_start")));

int module_start(SceSize argc, const void *args)
{
	SceUID thid;

	(void)argc;
	(void)args;

	logf_("[adren] ---- module_start, pid=0x%08X ----\n", sceKernelGetProcessId());
	logf_("[adren] log at %s\n", g_log_path ? g_log_path : "(none)");

	/* No work in module_start: it runs during the process's startup and blocking
	 * or failing here could take Adrenaline down. */
	thid = sceKernelCreateThread("ra_adren", loader_thread, 0x80, 0x4000, 0, 0, NULL);
	if (thid < 0) {
		logf_("[adren] sceKernelCreateThread failed 0x%08X\n", thid);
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
