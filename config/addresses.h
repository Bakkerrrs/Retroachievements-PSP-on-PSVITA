/*
 * ra_psp - config/addresses.h
 *
 * Compile-time defaults.
 *
 * POLICY: this file contains NO absolute game addresses.
 * ------------------------------------------------------
 * We do not yet know a single verified address on real PSP hardware for any
 * game, so hardcoding one here would be a guess dressed up as a constant. Every
 * default below is either a policy value (an interval, a budget) or an address
 * expressed as an offset from something the plugin discovers at runtime.
 *
 * Anything absolute belongs in the runtime config file (RA_PSP.TXT), where it
 * can be changed per game without a rebuild, and where its provenance can be
 * written down next to it.
 */
#ifndef RA_PSP_ADDRESSES_H
#define RA_PSP_ADDRESSES_H

/* How often the watch list and the scanner are sampled. 250 ms is deliberately
 * slow: this phase is about reproducibility, not latency, and a low-priority
 * poll must not perturb the game's own timing. */
#define RA_DEFAULT_POLL_INTERVAL_MS 250

/* How often the RAM log buffer is pushed to storage even if nothing changed. */
#define RA_DEFAULT_FLUSH_INTERVAL_MS 2000

/* The game module does not exist when the plugin starts (ARK-4 loads plugins
 * before sceMediaSync). How long to keep looking, and how often. */
#define RA_DEFAULT_MODULE_WAIT_MS 30000
#define RA_DEFAULT_MODULE_POLL_MS 250

/* Minimum text size for a user module to count as "the game".
 *
 * Measured on hardware: sceKernelLibrary, a system library mapped at
 * 0x08800000, has a 0xB80-byte text segment. A retail EBOOT is hundreds of KB
 * to several MB. 64 KB sits comfortably between the two. Without this gate the
 * search settled on sceKernelLibrary 250 ms into boot and everything
 * downstream watched a library's heap instead of game state. */
#define RA_DEFAULT_MAIN_MODULE_MIN_TEXT 0x10000u

/* Upper bound on logged change events, so a busy game cannot fill the memory
 * stick during a long session. */
#define RA_DEFAULT_REPORT_BUDGET 200

/* How often to write the "alive" line. This is not decoration: once the report
 * budget is spent the log stops growing, which is indistinguishable from a
 * crash -- that ambiguity cost a debugging round on hardware. The line also
 * carries the sweep count, which is what says "narrow the scan range" rather
 * than "raise the budget". 0 turns it off. */
#define RA_DEFAULT_HEARTBEAT_MS 30000

/*
 * Set directory, one file per game, named after the DISC ID:
 * ms0:/RA/ULUS10091.TXT. See cheevos_dir in src/config.h.
 */
#define RA_DEFAULT_CHEEVOS_DIR     "ms0:/RA/"

/*
 * Compute the disc's RetroAchievements hash. On: it is the step that lets the
 * console download its own definitions, and by itself it sends nothing anywhere
 * -- it only reads the disc and logs the result. See src/rahash.h.
 */
#define RA_DEFAULT_DISC_HASH       1

/*
 * Wait for the Vita side to write the set just requested, instead of writing the
 * session off and making the player re-enter the game.
 *
 * Two minutes, generous on purpose: waiting too long costs nothing -- the game
 * runs the same, this is the monitor thread -- and waiting too little costs a
 * whole session without achievements. See set_wait_ms in src/config.h.
 */
#define RA_DEFAULT_SET_WAIT_MS     120000
#define RA_DEFAULT_SET_POLL_MS     1000

/*
 * Rich presence on. Costs 17968 bytes of arena, measured -- see
 * docs/devlog/12-open-items.md and src/rp.h -- and if it does not fit, or there
 * is no script, nothing happens.
 */
#define RA_DEFAULT_RP              1
#define RA_DEFAULT_RP_INTERVAL_MS  10000

/* PSP -> Vita mailbox. Off by default: it writes to the memory stick and that
 * should not start by surprise. See src/mailbox.h and
 * docs/devlog/vita-findings.md. */
#define RA_DEFAULT_MAILBOX         0

/*
 * The mailbox heartbeat: a numbered `TEST n` line every N ms. OFF.
 *
 * It was Spike B's instrument -- numbered lines are how the Vita side proved it
 * lost none and read none half-written -- and it defaulted to 15000 back when
 * measuring the channel was the whole point. The channel has been measured
 * since (0 partial reads over 24 lines, docs/devlog/vita-findings.md), and the
 * default outlived its reason.
 *
 * Leaving it on costs the thing banners are scarcest for: a `TEST n` every 15 s
 * is filler on top of the game, and it hides the unlock it was sharing the
 * screen with. Every experiment config written after Spike B turns it off by
 * hand, which is the tell -- if everyone has to disable a default, the default
 * is wrong.
 *
 * Set it to 15000 to measure the channel again.
 */
#define RA_DEFAULT_MAILBOX_TEST_MS 0

/* Brakes on the on-screen notices. A banner takes over the player's screen, so
 * it is a far scarcer resource than a log line.
 *
 * MIN_MS is PER LABEL, not global: with a global clock the noisiest watch kills
 * the rarest ones, and on hardware that cost all three player_status events of a
 * whole run, the death among them. The why and the numbers are in src/notify.h.
 *
 * GAP_MS only keeps two banners from overlapping on screen, so it is short. What
 * does not fit in the gap is kept and goes out later; nothing is lost. */
#define RA_DEFAULT_NOTIFY_MIN_MS 3000
#define RA_DEFAULT_NOTIFY_GAP_MS 800
#define RA_DEFAULT_NOTIFY_BUDGET 100

/* Refuse reads outside memory a game can own. Only turn this off for debugging.
 * The plugin runs in kernel mode; a bad address takes the system down with it. */
#define RA_DEFAULT_ALLOW_NONGAME 0

/* Issue a dcache writeback+invalidate before each read. Off by default: the
 * plugin and the game share the same CPU and the same data cache, so ordinary
 * reads already observe the game's stores. See
 * docs/devlog/02-risks-and-experiments.md, risk R4. */
#define RA_DEFAULT_CACHE_SYNC 0

/* Dump every registered kernel module to the log. This is the phase-1
 * introspection deliverable; turn it off once the layout is understood. */
#define RA_DEFAULT_LOG_MODULE_LIST 1

/* When no explicit `scan` line is present, arm the change scanner over the main
 * module's data+bss segment. That range is game-owned by construction (it comes
 * from the module's own SceModule entry), which is what makes the first
 * experiment meaningful without knowing any address in advance. */
#define RA_DEFAULT_SCAN_AUTO 1

/* How long to wait after the game module appears before taking the scanner's
 * baseline snapshot.
 *
 * Measured on hardware (ULES00468): the game memsets its arenas at startup with
 * fill patterns (0xFFFFFFFF, 0x11111111, 0x44444444, 0x13131313), which burned
 * the entire 200-event report budget in the first 5 seconds and buried anything
 * that happened afterwards. Taking the baseline after the fill has settled makes
 * those writes part of the baseline instead of events. */
#define RA_DEFAULT_SCAN_SETTLE_MS 10000

/* Memory dumps are off by default: they write megabytes to the memory stick and
 * should never happen as a surprise. Turn `dump_auto` on in RA_PSP.TXT when you
 * are running the address-validation experiment. The delay exists so you can
 * bring the game to a known state before the snapshot is taken. */
/* Sweep classification lives in watch.h (RA_SCAN_DEFAULT_BULK_THRESHOLD and
 * RA_SCAN_DEFAULT_BULK_SPAN), next to the code that applies it. */

#define RA_DEFAULT_DUMP_AUTO     0
#define RA_DEFAULT_DUMP_DELAY_MS 20000

/*
 * Default watch entries, expressed as offsets from the main module's text_addr.
 *
 * RA_DEFAULT_WATCH_TEXT_OFFSET reads the first word of the game's own code
 * segment. It should never change while the game runs, so it is a control: if
 * this "changes", the read path or the address model is wrong, not the game.
 */
#define RA_DEFAULT_WATCH_TEXT_OFFSET 0x00000000u
#define RA_DEFAULT_WATCH_TEXT_SIZE   4
#define RA_DEFAULT_WATCH_TEXT_LABEL  "text_word0_control"

#endif /* RA_PSP_ADDRESSES_H */
