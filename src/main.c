/*
 * ra_psp - main.c
 *
 * Phase 0-2 experiment: prove that a PRX plugin can run alongside a real PSP
 * game and observe its RAM reproducibly. No networking, no rcheevos, no UI.
 *
 * Why this is a KERNEL module (attribute 0x1006)
 * ----------------------------------------------
 * Everything the plugin needs to identify what is running is exported only to
 * kernel modules:
 *   sceKernelInitApitype / sceKernelInitFileName  -> InitForKernel
 *   sceKernelFindModuleByName / ByAddress         -> LoadCoreForKernel
 *   sceKernelQueryMemoryPartitionInfo             -> SysMemForKernel
 * (stubs verified in the .S files under pspsdk/src/kernel/).
 *
 * A kernel module also lives in the 4 MB kernel partition instead of the user
 * partition, so it does not compete with the game for the 24 MB the game
 * expects to have. The PSP runs one flat address space with no per-process
 * isolation, so kernel code can read the user partition directly.
 *
 * The cost is that a bad pointer takes the whole system down rather than just
 * the plugin. That is why every read goes through ra_mem_valid() first.
 *
 * Attribute 0x1006 = SCE_MODULE_KERNEL (0x1000)
 *                  | SCE_MODULE_ATTR_EXCLUSIVE_LOAD (0x2)
 *                  | SCE_MODULE_ATTR_EXCLUSIVE_START (0x4)
 * from pspsdk/src/kernel/psploadcore.h. SCE_MODULE_ATTR_CANT_STOP (0x1) is
 * deliberately NOT set so module_stop() can flush the log.
 */

#include <pspkernel.h>
#include <pspthreadman.h>
#include <pspiofilemgr.h>

#include "logger.h"
#include "memory.h"
#include "game.h"
#include "watch.h"
#include "config.h"
#include "mailbox.h"
#include "notify.h"
#include "cheevos.h"
#include "rahash.h"
#include "rp.h"
#include "rc_shim.h"
#include "util.h"
#include "dump.h"
#include "ra_map.h"

#include "addresses.h"

PSP_MODULE_INFO("ra_psp", 0x1006, 0, 1);

#define RA_PSP_VERSION "0.1.0-phase1"

/* Lower number = higher priority on the PSP. Game main threads sit around 0x20,
 * so 0x40 keeps the monitor strictly below the game. */
#define RA_THREAD_PRIORITY 0x40
#define RA_THREAD_STACK    0x4000

/* How long to keep retrying the log device before giving up on the banner.
 * The memory stick is not mounted when plugins are started. */
#define RA_LOG_OPEN_TIMEOUT_MS 30000
#define RA_LOG_OPEN_POLL_MS    250

static SceUID g_thread = -1;
static volatile int g_running;

/* 32-bit only: sceKernelGetSystemTimeWide() is 64-bit, but 64-bit division
 * would pull in libgcc's __udivdi3, which is not linked under -nostdlib.
 * Truncating the delta to 32 bits wraps after ~71 minutes; that is recorded in
 * the log header rather than worked around. */
static u32 g_start_us;

static u32 elapsed_ms(void)
{
	u32 now = (u32)sceKernelGetSystemTimeWide();
	return (now - g_start_us) / 1000u;
}

/* ---------------------------------------------------------------- notices */
/*
 * The bridge between the parts that already work separately: ra_watch_poll()
 * detects that a game value changed, ra_mailbox_send() crosses to the Vita side,
 * and ra_notify.suprx turns each line into a SceShell banner.
 *
 * All the policy -- when it goes out, what is merged, what is kept -- lives in
 * notify.c, apart and with no kernel dependencies, so it can be tested on the
 * host. That file's header explains why, with the numbers from the hardware run
 * that made it necessary.
 *
 * All that is left here are the two connections to the real world: the clock and
 * the mailbox.
 */
static int notify_write(const char *line)
{
	return ra_mailbox_send(line);
}

/*
 * An unlocked achievement does NOT go through ra_notify.
 *
 * ra_notify exists to tame noisy watches: it rate-limits per label, merges
 * repeated changes and queues what does not fit. All of that is right for
 * `health` dropping two at a time, and all of it is WRONG for an unlock. An
 * achievement unlocks once in the life of a run: there is nothing to merge,
 * nothing to rate-limit, and delaying it 800 ms behind a counter's banner would
 * be absurd. It goes straight to the mailbox.
 */
static void cheevo_unlock_sink(u32 id, const char *title)
{
	char line[96];

	/*
	 * Format: "UNLOCK <id> <title>".
	 *
	 * The id goes because the Vita side needs it to report the unlock to
	 * RetroAchievements, and this is the only channel between the two sides. The
	 * title still goes because it is the banner's text and the Vita side does not
	 * have the set: without it, it would have to download all 144 definitions
	 * just to learn what the achievement is called.
	 *
	 * The `UNLOCK ` prefix distinguishes this line from the mailbox's others --
	 * HELLO, the watch notices -- which the Vita side still shows verbatim. An
	 * old Vita side would show "UNLOCK 172692 Ach! You Followed Me?!" as a
	 * banner: ugly, but not broken. The two sides ship together.
	 */
	line[0] = '\0';
	ra_append_str(line, sizeof(line), "UNLOCK ");
	ra_append_u32(line, sizeof(line), id);
	ra_append_str(line, sizeof(line), " ");
	ra_append_str(line, sizeof(line), title);

	if (!ra_mailbox_send(line))
		ra_log_printf("[RA-PSP] ACHIEVEMENT %" RA_PRIu32 ": could not write the "
			      "notice to the mailbox\n", id);
}

static void notify_sink(const char *label, u32 old_value, u32 new_value, u8 size)
{
	(void)size;
	ra_notify_event(elapsed_ms(), label, old_value, new_value);
}

static void log_banner(const ra_config *cfg)
{
	ra_log_write("\n");
	ra_log_write("========================================\n");
	ra_log_write("[RA-PSP] plugin started\n");
	ra_log_printf("[RA-PSP] version: %s (built %s %s)\n",
		      RA_PSP_VERSION, __DATE__, __TIME__);
	ra_log_printf("[RA-PSP] log file: %s\n", ra_log_path());
	ra_log_printf("[RA-PSP] plugin path: %s\n", ra_config_plugin_path());
	ra_log_printf("[RA-PSP] timestamps are ms since start, wrapping every ~71 min\n");
	ra_log_printf("[RA-PSP] poll=%" RA_PRIu32 "ms flush=%" RA_PRIu32 "ms budget=%" RA_PRIu32 " cache_sync=%d\n",
		      cfg->poll_interval_ms, cfg->flush_interval_ms,
		      cfg->report_budget, cfg->cache_sync);
	if (ra_log_dropped() != 0)
		ra_log_printf("[RA-PSP] warn: %" RA_PRIu32 " bytes were dropped before storage "
			      "became writable\n", ra_log_dropped());
}

static void log_regions(void)
{
	int i;

	ra_log_printf("[RA-PSP] memory regions (%d):\n", ra_mem_region_count());
	for (i = 0; i < ra_mem_region_count(); i++) {
		const ra_mem_region *r = ra_mem_region_at(i);
		ra_log_printf("[RA-PSP]   %s: 0x%08" RA_PRIX32 "-0x%08" RA_PRIX32 " size=0x%08" RA_PRIX32 " game=%d\n",
			      r->name, r->start, r->start + r->size - 1,
			      r->size, r->game_visible);
	}
}

static void log_game(const ra_game_info *info)
{
	if (info->disc_id[0])
		ra_log_printf("[RA-PSP] game detected: %s (source: %s)\n",
			      info->disc_id, info->disc_id_source);
	else
		ra_log_printf("[RA-PSP] game detected: <unknown> (source: %s)\n",
			      info->disc_id_source);

	ra_log_printf("[RA-PSP] apitype: 0x%03" RA_PRIX32 " (%s)\n",
		      (u32)info->apitype, ra_game_apitype_name(info->apitype));
	ra_log_printf("[RA-PSP] boot path: %s\n", info->boot_path);

	if (info->main_module_found) {
		ra_log_printf("[RA-PSP] module: %s attr=0x%04" RA_PRIX32 "\n",
			      info->main_module, (u32)info->attribute);
		ra_log_printf("[RA-PSP] memory range: text 0x%08" RA_PRIX32 "-0x%08" RA_PRIX32 " "
			      "(0x%08" RA_PRIX32 " bytes)\n",
			      info->text_addr,
			      info->text_addr + info->text_size - 1,
			      info->text_size);
		ra_log_printf("[RA-PSP] memory range: data+bss 0x%08" RA_PRIX32 "-0x%08" RA_PRIX32 " "
			      "(data=0x%08" RA_PRIX32 " bss=0x%08" RA_PRIX32 ")\n",
			      info->text_addr + info->text_size,
			      info->text_addr + info->text_size +
				      info->data_size + info->bss_size - 1,
			      info->data_size, info->bss_size);
	} else {
		ra_log_write("[RA-PSP] module: <none found>\n");
	}
}

/* Arms the change scanner. Explicit config wins; otherwise the game's own
 * data+bss is used, which is game-owned by construction and needs no assumed
 * address. */
static void arm_scanner(const ra_config *cfg, const ra_game_info *info)
{
	if (cfg->explicit_scan) {
		if (ra_scan_configure(cfg->scan_start, cfg->scan_end, cfg->scan_stride))
			ra_log_printf("[RA-PSP] scan range from config: "
				      "0x%08" RA_PRIX32 "-0x%08" RA_PRIX32 "\n", cfg->scan_start, cfg->scan_end);
		else
			ra_log_write("[RA-PSP] scan range from config was rejected\n");
		return;
	}

	if (!cfg->scan_auto)
		return;

	if (!info->main_module_found) {
		ra_log_write("[RA-PSP] scan_auto: no main module, scanner not armed\n");
		return;
	}

	{
		u32 start = info->text_addr + info->text_size;
		u32 end = start + info->data_size + info->bss_size;

		if (end <= start) {
			ra_log_write("[RA-PSP] scan_auto: module has no data+bss\n");
			return;
		}
		if (ra_scan_configure(start, end, 0)) /* 0 = finest stride that fits */
			ra_log_printf("[RA-PSP] scan range (auto, module data+bss): "
				      "0x%08" RA_PRIX32 "-0x%08" RA_PRIX32 "\n", start, end);
		else
			ra_log_write("[RA-PSP] scan_auto: range rejected\n");
	}
}

/*
 * The rich presence script's path, derived from the set's:
 *
 *     ms0:/RA/ULUS10091.TXT  ->  ms0:/RA/ULUS10091.RP.TXT
 *
 * Derived rather than composed separately so the two cannot disagree: a set and
 * its script have to come from the same place, and `cheevos_file` allows that
 * place to be anywhere. Anything not ending in `.TXT` simply gets the suffix
 * appended, which is the only reasonable thing to do without guessing.
 *
 * Returns 0 if it does not fit, and then there is no rich presence: composing
 * half a path would open a file that is not the one meant.
 */
static int rp_path_for_set(char *out, unsigned int out_size, const char *set_path)
{
	unsigned int n = ra_strlen(set_path);
	unsigned int base = n;

	if (n >= 4 && ra_strncasecmp(set_path + n - 4, ".TXT", 4) == 0)
		base = n - 4;
	if (base + 8 >= out_size)   /* ".RP.TXT" + NUL */
		return 0;

	ra_strlcpy(out, set_path, base + 1);
	ra_append_str(out, out_size, ".RP.TXT");
	return 1;
}

/*
 * WAIT FOR THE VITA SIDE TO WRITE THE SET, AND LOAD IT.
 *
 * WHY THIS EXISTS
 * ===============
 * Because without it a reboot was needed, and the reboot was not imposed by the
 * Vita: it was imposed by this side. The plugin loaded the set ONCE, when the
 * game started. If it was not there, it sent `NOSET` through the mailbox and
 * carried on as if there were no achievements. When the download finished --
 * seconds later, with the game still on its loading screen -- the file was
 * already on the card and nobody cared, because the decision had been made. You
 * had to quit and come back in.
 *
 * The timings leave plenty of room to wait for it: NOSET goes out around t=1.2 s
 * and the game's first memory change does not arrive until t=14 s in the
 * measured runs.
 *
 * WAITING HERE FREEZES NOTHING. This runs on the monitor thread, at priority
 * 0x40, below the game's threads (~0x20). While it waits the game runs exactly
 * the same; the only thing delayed is memory watching, which without definitions
 * had nothing to watch. Hence the timeout can be generous.
 *
 * WHY THE FILE MERELY EXISTING IS ENOUGH
 * ======================================
 * Because the Vita side writes to `<set>.PART` and only then renames (see
 * ra_api_json_to_set in route-a/vita/ra_notify/src/ra_api.c). The final name does
 * not appear until the content is complete, so there is no need to guess whether
 * what you see is a half-written file.
 */
static void wait_and_load_set(const char *path, u32 timeout_ms, u32 poll_ms)
{
	u32 waited = 0;

	if (poll_ms == 0)
		poll_ms = 1000;

	ra_log_printf("[RA-PSP] set: waiting up to %" RA_PRIu32 " ms for the Vita "
		      "side to write %s\n", timeout_ms, path);
	ra_log_flush();

	for (;;) {
		SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0777);

		if (fd >= 0) {
			sceIoClose(fd);
			ra_log_printf("[RA-PSP] set: %s appeared after %" RA_PRIu32 " ms. "
				      "Loading it without a reboot\n", path, waited);
			ra_cheevos_load_file(path);
			return;
		}
		if (waited >= timeout_ms) {
			ra_log_printf("[RA-PSP] set: %" RA_PRIu32 " ms and %s never appeared. "
				      "This session goes without achievements; the reason is in "
				      "the Vita-side log (ra_fetch.log or ra_notify.log), which "
				      "is what downloads it\n", waited, path);
			return;
		}
		sceKernelDelayThread(poll_ms * 1000);
		waited += poll_ms;
		/* Every 5 s, not every round: a two-minute wait should not leave 120
		 * identical lines in the log. */
		if (waited % 5000 == 0) {
			ra_log_printf("[RA-PSP] set: t=%" RA_PRIu32 " ms, still not there\n",
				      waited);
			ra_log_flush();
		}
	}
}

static int ra_monitor_thread(SceSize args, void *argp)
{
	ra_config cfg;
	ra_game_info info;
	u32 waited = 0;
	u32 since_flush = 0;
	u32 last_heartbeat = 0;
	u32 last_mailbox = 0;
	u32 last_rp = 0;
	u32 mailbox_seq = 0;
	int mailbox_ok = 0;
	int notify_exhausted = 0;
	/* Path to THIS game's definition file. It is kept because if there is no set
	 * the same path has to be tried again after requesting it, and composing it
	 * twice would be two places to get it wrong. "" = could not be composed. */
	char set_path[RA_CONFIG_PATH_SIZE];

	(void)args;
	(void)argp;

	g_start_us = (u32)sceKernelGetSystemTimeWide();

	ra_config_defaults(&cfg);

	/* Before ra_config_load: the config's `cheevo` lines call ra_cheevos_add(),
	 * and the shim has to have its ctype table built before rcheevos parses
	 * anything. */
	ra_rc_shim_init();
	ra_cheevos_init();
	ra_rp_init();

	/* Storage is not up yet when plugins are started. Keep trying; log writes
	 * are buffered in RAM in the meantime. */
	while (!ra_log_open() && waited < RA_LOG_OPEN_TIMEOUT_MS) {
		sceKernelDelayThread(RA_LOG_OPEN_POLL_MS * 1000);
		waited += RA_LOG_OPEN_POLL_MS;
	}

	/* The config file may override the log device, so load it before the
	 * banner, then re-point the logger if asked. */
	ra_config_load(&cfg);
	if (cfg.device[0]) {
		if (ra_log_set_device(cfg.device))
			ra_log_open();
		else
			ra_log_printf("[RA-PSP] config: device '%s' rejected, "
				      "keeping the probed device\n", cfg.device);
	}

	/* Before the first flush, which is where the truncation happens. */
	ra_log_set_reset(cfg.log_reset);

	log_banner(&cfg);
	ra_log_printf("[RA-PSP] storage became writable after %" RA_PRIu32 " ms\n", waited);
	if (cfg.log_reset)
		ra_log_write("[RA-PSP] log_reset: this file was emptied at the start "
			     "of this session\n");
	ra_log_flush();
	/* After the first flush, which is where the truncation is attempted. */
	if (cfg.log_reset && ra_log_reset_failed())
		ra_log_write("[RA-PSP] log_reset: the truncation failed and the log was "
			     "appended to. Under Adrenaline a PSP-side truncation goes "
			     "through msfs.c's __TRUNC__ path\n");

	ra_mem_init();
	ra_mem_allow_nongame(cfg.allow_nongame);
	ra_mem_set_cache_sync(cfg.cache_sync);
	log_regions();
	ra_map_log_summary();
	ra_log_flush();

	ra_game_identify(&info);

	if (cfg.log_module_list)
		ra_game_log_module_list(0); /* full dump once, for the record */

	ra_game_wait_for_main_module(&info, cfg.module_wait_ms, cfg.module_poll_ms,
				     cfg.main_module_min_text);

	/* Only the user partition this time: that is where the game lives, and a
	 * second full dump is ~42 kernel modules of noise. */
	if (cfg.log_module_list) {
		ra_log_write("[RA-PSP] user modules after the wait:\n");
		ra_game_log_module_list(1);
	}

	log_game(&info);

	/* PSP -> Vita mailbox. Opened after identifying the game so the first line
	 * already carries the disc ID: that way the Vita side can check what reaches
	 * it comes from this game and not from an earlier session. */
	if (cfg.mailbox) {
		if (ra_mailbox_open(ra_log_path())) {
			mailbox_ok = 1;
			ra_log_printf("[RA-PSP] mailbox: %s\n", ra_mailbox_path());
			/* HELLO is sent further down, AFTER loading the set: it carries
			 * the RetroAchievements id, which is not known yet here. */
		} else {
			ra_log_write("[RA-PSP] mailbox: could not be opened\n");
		}
	}
	ra_log_flush();

	/* Dumps run before priming, so the snapshot on disk is the baseline the
	 * change detection starts from. This blocks for dump_delay_ms on purpose:
	 * it gives you time to bring the game to a reproducible state. */
	ra_dump_set_auto(cfg.dump_auto);
	ra_dump_set_delay(cfg.dump_delay_ms);
	ra_dump_run(info.text_addr + info.text_size,
		    info.main_module_found ? info.data_size + info.bss_size : 0);

	ra_watch_set_report_budget(cfg.report_budget);
	ra_scan_set_bulk_threshold(cfg.scan_bulk_threshold);
	ra_scan_set_bulk_span(cfg.scan_bulk_span);

	if (ra_watch_count() == 0) {
		/* No watch was configured: install the control entry from
		 * config/addresses.h, expressed relative to the module text.
		 * notify=0: it is a control that must NEVER change; if it does,
		 * that is a log line to investigate, not a banner. */
		ra_watch_add_relative(RA_DEFAULT_WATCH_TEXT_OFFSET,
				      RA_DEFAULT_WATCH_TEXT_SIZE,
				      RA_DEFAULT_WATCH_TEXT_LABEL, 0);
	}

	/* The watch -> mailbox -> banner hookup. Only if the mailbox exists: without
	 * it, every change marked `notify` would produce an error line and no
	 * notification at all. */
	ra_notify_init(cfg.notify_min_ms, cfg.notify_gap_ms, cfg.notify_budget);
	if (mailbox_ok) {
		ra_notify_set_sender(notify_write);
		ra_watch_set_event_sink(notify_sink);
		ra_log_printf("[RA-PSP] notify: active, min=%" RA_PRIu32 "ms/label "
			      "gap=%" RA_PRIu32 "ms budget=%" RA_PRIu32 "\n",
			      cfg.notify_min_ms, cfg.notify_gap_ms, cfg.notify_budget);
	} else if (cfg.mailbox) {
		ra_log_write("[RA-PSP] notify: inactive, the mailbox could not be "
			     "opened\n");
	}

	ra_watch_resolve(info.text_addr);
	ra_watch_prime();

	arm_scanner(&cfg, &info);

	/*
	 * Where the definitions come from, and why in this order.
	 *
	 * Achievements are parsed here and not while reading the config:
	 * rc_parse_trigger writes into the arena, and the log wants to be open
	 * already so a parse failure shows up with its error code, and so it is
	 * visible how many lines went in and how many were rejected.
	 *
	 * `cheevos_file` wins when set: it is the way to test one specific set
	 * without renaming files. Otherwise the path is composed from the DISC ID the
	 * plugin has ALREADY detected -- ms0:/RA/ULUS10091.TXT -- and that is what
	 * allows changing games without touching the config.
	 *
	 * Which file belongs to which game is NOT guessed by this code:
	 * RetroAchievements identifies games by a hash of the executable, that hash
	 * is computed a few lines below and it is the Vita side -- the one with the
	 * network -- that resolves it. Here we only open the file named after the
	 * game that is running, and if it does not exist we request it and wait.
	 */
	set_path[0] = '\0';
	if (cfg.cheevos_file[0]) {
		ra_log_printf("[RA-PSP] cheevos: cheevos_file overrides cheevos_dir: %s\n",
			      cfg.cheevos_file);
		ra_strlcpy(set_path, cfg.cheevos_file, sizeof(set_path));
		/* The module itself logs the failure, with sceIoOpen's code and the
		 * folder's contents. No need to repeat it here. */
		ra_cheevos_load_file(set_path);
	} else if (cfg.cheevos_dir[0] && info.disc_id[0]) {
		if (ra_cheevos_path_for_game(set_path, sizeof(set_path), cfg.cheevos_dir,
					     info.disc_id)) {
			ra_log_printf("[RA-PSP] cheevos: set for the detected game -> %s\n",
				      set_path);
			ra_cheevos_load_file(set_path);
		} else {
			set_path[0] = '\0';
			ra_log_printf("[RA-PSP] cheevos: the path does not fit: "
				      "cheevos_dir=%s disc=%s. Shorten cheevos_dir\n",
				      cfg.cheevos_dir, info.disc_id);
		}
	} else if (cfg.cheevos_dir[0]) {
		/* With no disc ID there is no file name to compose. This happens with
		 * some memory-stick boots, where UMD_DATA.BIN does not exist. */
		ra_log_printf("[RA-PSP] cheevos: there is no disc ID, so no set can be "
			      "picked from %s. Set cheevos_file by hand\n",
			      cfg.cheevos_dir);
	}

	/*
	 * THE RETROACHIEVEMENTS HASH, and why it goes right here.
	 *
	 * It reads the whole EBOOT, so it takes ~1.1 s. It goes in the dead window
	 * before the loop: in the measured runs the loop starts around t=2-3 s and
	 * the game's first memory change does not arrive until t=14 s, so whatever
	 * fits in there takes time from nothing.
	 *
	 * And it runs on the monitor thread, not a separate one, so there are never
	 * two threads writing to the log at once.
	 *
	 * WHY IT GOES BEFORE HELLO
	 * ========================
	 * It used to come after, and THAT was what forced the reboot. If there is no
	 * set, what follows the hash is requesting it and waiting for it to arrive;
	 * and HELLO has to carry the RetroAchievements id of the set ALREADY loaded,
	 * because that is all the Vita side has to open a session with. With the hash
	 * behind HELLO, the file appeared once the decision had been made and you had
	 * to quit and come back in. Now everything that depends on the set comes
	 * after the wait.
	 */
	if (cfg.disc_hash) {
		struct ra_hash_result h;
		u32 t0 = elapsed_ms();

		ra_log_printf("[RA-PSP] hash: reading %s and %s (this takes a while)\n",
			      RA_HASH_SFO, RA_HASH_EBOOT);
		ra_log_flush();

		if (ra_hash_disc(&h)) {
			ra_log_printf("[RA-PSP] hash: %s\n", h.hash);
			ra_log_printf("[RA-PSP] hash: sfo=%" RA_PRIu32 " eboot=%" RA_PRIu32
				      " bytes, %" RA_PRIu32 " ms\n",
				      h.sfo_bytes, h.eboot_bytes, elapsed_ms() - t0);
			if (h.truncated)
				ra_log_printf("[RA-PSP] hash: WARNING: rcheevos' 64 MB cap was "
					      "reached, so this hash will NOT match RA's\n");

			/*
			 * REQUEST THE SET, if none is loaded, AND WAIT FOR IT.
			 *
			 *     NOSET <disc id> <hash>
			 *
			 * The Vita side is the one with the network: it resolves the hash
			 * with r=gameid and downloads the definitions. Here we only say "I
			 * have no set for this, and this is the hash it identifies by" --
			 * and then wait for it to appear, which is what removes the reboot.
			 * See wait_and_load_set().
			 *
			 * Only when NOTHING is loaded. A partially loaded set is not
			 * requested again: that would mean downloading 226 KB on every boot
			 * for a file that nearly works, and the log already says how many
			 * definitions were rejected.
			 */
			if (ra_cheevos_count() == 0 && info.disc_id[0]) {
				char line[96];

				line[0] = '\0';
				ra_append_str(line, sizeof(line), "NOSET ");
				ra_append_str(line, sizeof(line), info.disc_id);
				ra_append_str(line, sizeof(line), " ");
				ra_append_str(line, sizeof(line), h.hash);

				if (!ra_mailbox_send(line)) {
					ra_log_printf("[RA-PSP] set: no definitions for %s and the "
						      "request could not be written to the mailbox\n",
						      info.disc_id);
				} else if (set_path[0] == '\0') {
					ra_log_printf("[RA-PSP] set: requested the one for %s, but "
						      "there is no composed path to wait on. Set "
						      "cheevos_file or fix cheevos_dir\n",
						      info.disc_id);
				} else if (cfg.set_wait_ms == 0) {
					ra_log_printf("[RA-PSP] set: requested the one for %s. "
						      "set_wait_ms is 0, so nothing is waited for: "
						      "you will have to re-enter the game\n",
						      info.disc_id);
				} else {
					ra_log_printf("[RA-PSP] set: no definitions for %s. "
						      "Requested from the Vita side through the "
						      "mailbox\n", info.disc_id);
					wait_and_load_set(set_path, cfg.set_wait_ms,
							  cfg.set_poll_ms);
				}
			}
		}
		ra_log_flush();
	}

	/*
	 * HELLO, and why it goes HERE and not when the mailbox is opened.
	 *
	 *     HELLO <disc id> <module> <RetroAchievements id> <title>
	 *
	 * The disc ID goes so the Vita side can check that what reaches it is from
	 * this game and not from an earlier session. The third field is RA's NUMERIC
	 * id, which comes from the set's `game` line, and that is why this has to
	 * come after loading it: before that it is 0.
	 *
	 * The Vita side needs it for startsession and ping, which identify the game
	 * by that number and not by the disc ID. If the set carried no `game` line --
	 * older files -- a 0 goes out and the Vita side simply does not open a
	 * session; unlocks still work, because those go by achievement id.
	 *
	 * The TITLE is the fourth field and it is the rest of the line, spaces
	 * included. It is what the Vita side puts on screen, and it is here because
	 * that side cannot work it out: the module name is "RockmanRockman", which
	 * is what the loader calls the executable, not what anybody calls the game.
	 *
	 * Appending it is backwards-compatible in the direction that matters: the
	 * Vita side finds the id by counting to the third space and stops there, so
	 * a field after it changes nothing for the parse.
	 */
	if (mailbox_ok) {
		char hello[192];
		const char *title = ra_cheevos_game_title();

		hello[0] = '\0';
		ra_append_str(hello, sizeof(hello), "HELLO ");
		ra_append_str(hello, sizeof(hello),
			      info.disc_id[0] ? info.disc_id : "UNKNOWN");
		ra_append_str(hello, sizeof(hello), " ");
		ra_append_str(hello, sizeof(hello),
			      info.main_module_found ? info.main_module : "nomodule");
		ra_append_str(hello, sizeof(hello), " ");
		ra_append_u32(hello, sizeof(hello), ra_cheevos_game_id());
		if (title[0]) {
			ra_append_str(hello, sizeof(hello), " ");
			ra_append_str(hello, sizeof(hello), title);
		}
		ra_mailbox_send(hello);
	}

	if (ra_cheevos_count() > 0) {
		if (mailbox_ok)
			ra_cheevos_set_unlock_sink(cheevo_unlock_sink);
		ra_cheevos_parse_all();
		ra_log_flush();
	}

	/*
	 * RICH PRESENCE, and why it goes right AFTER parsing the achievements.
	 *
	 * Because it shares the arena with them and it is the one that yields. The
	 * ra_rp guard looks at what is left free to decide whether to go on, so it
	 * has to see that with the set already in; the other way round, rich presence
	 * would take room and the achievements -- the main feature -- would lose it.
	 *
	 * The script goes in its own file, `<same as the set>.RP.TXT`, because it is
	 * 5 KB with newlines in it and the set format is one definition per line. See
	 * src/rp.h.
	 */
	if (cfg.rp && set_path[0]) {
		char rp_path[RA_CONFIG_PATH_SIZE];

		if (rp_path_for_set(rp_path, sizeof(rp_path), set_path))
			ra_rp_load_file(rp_path);
		else
			ra_log_printf("[RA-PSP] rp: the script path does not fit starting "
				      "from %s. No rich presence\n", set_path);
		ra_log_flush();
	} else if (cfg.rp) {
		ra_log_write("[RA-PSP] rp: with no set there is no script to look "
			     "for\n");
	}

	/* Settle before taking the baseline. On hardware the game's startup memsets
	 * burned the whole report budget in 5 seconds; letting them finish first
	 * folds them into the baseline instead. */
	if (ra_scan_is_armed() && cfg.scan_settle_ms > 0) {
		ra_log_printf("[RA-PSP] settling %" RA_PRIu32 " ms before the scan baseline\n",
			      cfg.scan_settle_ms);
		ra_log_flush();
		sceKernelDelayThread(cfg.scan_settle_ms * 1000);
	}

	ra_log_printf("[RA-PSP] monitoring: %d watches, %" RA_PRIu32 " scan slots (stride %" RA_PRIu32
		      "), sweep if >%" RA_PRIu32 " slots and span >=0x%" RA_PRIX32 "\n",
		      ra_watch_count(), ra_scan_slots(), ra_scan_stride(),
		      ra_scan_bulk_threshold(), ra_scan_bulk_span());
	ra_log_flush();

	g_running = 1;
	while (g_running) {
		u32 now = elapsed_ms();
		u32 logged_before = ra_watch_events_logged();

		/* Heartbeat. Without it there is no way to tell a live plugin from a
		 * hung one: after the report budget is spent the log simply stops
		 * growing, which is exactly what a crash looks like. It also reports
		 * the sweep count, which is what tells you the scan range needs
		 * narrowing rather than the budget raising. */
		if (cfg.heartbeat_ms > 0 && now - last_heartbeat >= cfg.heartbeat_ms) {
			ra_log_printf("[RA-PSP] alive t=%" RA_PRIu32 " logged=%" RA_PRIu32
				      " sweeps=%" RA_PRIu32 " budget_left=%" RA_PRIu32
				      " notify=%" RA_PRIu32 " pend=%" RA_PRIu32
				      " merged=%" RA_PRIu32 " lost=%" RA_PRIu32
				      " cheevos=%d/%d\n",
				      now, ra_watch_events_logged(),
				      ra_scan_bulk_events(), ra_watch_reports_left(),
				      ra_notify_sent(), ra_notify_pending(),
				      ra_notify_merged(), ra_notify_lost(),
				      ra_cheevos_unlocked(), ra_cheevos_count());
			ra_log_flush();
			last_heartbeat = now;
			since_flush = 0;
		}

		/* Mailbox heartbeat. Lines are numbered so the Vita side can detect
		 * gaps: if it sees TEST 3 after TEST 1, one was lost. */
		if (cfg.mailbox && cfg.mailbox_test_ms > 0 &&
		    now - last_mailbox >= cfg.mailbox_test_ms) {
			char line[96];

			mailbox_seq++;
			line[0] = '\0';
			ra_append_str(line, sizeof(line), "TEST ");
			ra_append_u32(line, sizeof(line), mailbox_seq);
			ra_append_str(line, sizeof(line), " t=");
			ra_append_u32(line, sizeof(line), now);
			if (!ra_mailbox_send(line))
				ra_log_printf("[RA-PSP] mailbox: failed to send %" RA_PRIu32 "\n",
					      mailbox_seq);
			last_mailbox = now;
		}

		/*
		 * RICH PRESENCE. Every rp_interval_ms and not every poll: evaluating
		 * walks every `Display:` with its triggers, and what consumes it -- the
		 * Vita side's ping -- runs every 120 s.
		 *
		 * ra_rp_eval only returns 1 if the text CHANGED, so in a normal run this
		 * is a handful of mailbox lines across the whole session, not one every
		 * ten seconds.
		 */
		if (cfg.rp && ra_rp_active() && cfg.rp_interval_ms > 0 &&
		    now - last_rp >= cfg.rp_interval_ms) {
			char text[RA_RP_TEXT_MAX];

			last_rp = now;
			if (ra_rp_eval(text, sizeof(text))) {
				char line[RA_RP_TEXT_MAX + 8];

				line[0] = '\0';
				ra_append_str(line, sizeof(line), "RP ");
				ra_append_str(line, sizeof(line), text);
				if (mailbox_ok && ra_mailbox_send(line))
					ra_log_printf("[RA-PSP] rp: %s\n", text);
				else
					ra_log_printf("[RA-PSP] rp: %s (could not be sent to "
						      "the mailbox)\n", text);
			}
		}

		/* Flush only when something was actually WRITTEN. The poll functions
		 * return changes DETECTED, which is not the same thing: once the report
		 * budget is spent they keep counting while nothing reaches the log, and
		 * the old code emitted a bare timestamp every poll -- 380 useless lines
		 * in the first hardware run. */
		ra_watch_poll(now);
		ra_scan_poll(now);

		/* Achievements are evaluated AFTER the watches and BEFORE the notice
		 * pump, so an unlock in this very poll goes out without waiting a
		 * round. The pump then runs in the same tick to add no latency:
		 * ra_watch_poll only RECORDS notices, the pump is what sends them, at
		 * most one banner per round -- which is what keeps a burst from turning
		 * into a pile of notifications. */
		ra_cheevos_poll();

		ra_notify_pump(now);
		if (ra_notify_budget_left() == 0 && !notify_exhausted) {
			notify_exhausted = 1;
			ra_log_write("[RA-PSP] notify: budget spent; changes are still "
				     "logged but no longer shown on screen\n");
		}

		if (ra_watch_events_logged() != logged_before) {
			ra_log_flush();
			since_flush = 0;
		}

		sceKernelDelayThread(cfg.poll_interval_ms * 1000);

		since_flush += cfg.poll_interval_ms;
		if (since_flush >= cfg.flush_interval_ms) {
			ra_log_flush();
			since_flush = 0;
		}
	}

	ra_log_write("[RA-PSP] monitor thread exiting\n");
	ra_log_flush();
	return 0;
}

int module_start(SceSize args, void *argp)
{
	/* The ARK-4/PRO plugin loader passes the plugin's own path here:
	 * sceKernelStartModule(uid, strlen(path) + 1, path, NULL, NULL)
	 * -- ARK-4 core/systemctrl/src/plugin.c startPlugins(). */
	if (args > 0 && argp != NULL)
		ra_config_set_plugin_path((const char *)argp);

	/* Nothing else happens here. module_start() runs inside the kernel boot
	 * path, before sceMediaSync; there is no storage to write to and no game
	 * module to inspect yet. All real work is deferred to the thread. */
	g_thread = sceKernelCreateThread("ra_psp_monitor", ra_monitor_thread,
					 RA_THREAD_PRIORITY, RA_THREAD_STACK,
					 0, NULL);
	if (g_thread < 0)
		return 0; /* never fail the boot because of the plugin */

	sceKernelStartThread(g_thread, 0, NULL);
	return 0;
}

int module_stop(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	g_running = 0;
	ra_log_write("[RA-PSP] module_stop\n");
	ra_log_flush();
	return 0;
}
