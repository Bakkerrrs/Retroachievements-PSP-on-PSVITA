# Configuration

`ux0:pspemu/RA/RA_PSP.TXT`, read by the PSP plugin at startup. One `key value`
per line; `#`, `;` and `//` start a comment.

The shipped [`dist/RA_PSP.TXT`](../dist/RA_PSP.TXT) has every option with its
reasoning inline, so editing it in place is usually easier than starting from
scratch.

Older locations are still read (`SEPLUGINS/RA_PSP.TXT`, then the device root), so
moving the file cannot leave the console without settings. `RA/` wins if more
than one exists, and the log says when an old one was used.

## The ones that matter

| key | default | what it does |
|---|---|---|
| `mailbox` | `0` | The PSP → Vita channel. **Without this there are no banners and no reporting.** Off by default because it writes to the memory stick |
| `mailbox_test_ms` | `0` | The channel's heartbeat: a numbered `TEST n` banner every N ms. Off. It is Spike B's instrument — the numbering is how the Vita side proved it lost no line — so turn it on (`15000` was the value used) only to measure the channel again. Left on, it is filler over the game every 15 s and hides the unlock it shares the screen with |
| `cheevos_dir` | `ms0:/RA/` | Where per-game definition files live. The plugin appends the disc ID it already detected: `ms0:/RA/ULUS10091.TXT` |
| `rp` | `1` | Rich presence — the "playing X, on stage Y" line on your profile |
| `disc_hash` | `1` | Compute the RetroAchievements hash of the disc. This is what lets the console download its own definitions |
| `set_wait_ms` | `120000` | How long to wait for the Vita to write a set that was just requested. **This is what removes the reboot.** Waiting costs nothing: it happens on the monitor thread, below the game's own threads |

## Achievements and sets

| key | default | what it does |
|---|---|---|
| `cheevos_dir` | `ms0:/RA/` | see above |
| `cheevos_file` | — | An explicit set file. Overrides `cheevos_dir`, and the log says so. For testing one set without renaming anything |
| `cheevo <id> <memaddr> <title>` | — | A single achievement written by hand. Useful for experiments; a real set comes from the file |
| `set_wait_ms` | `120000` | see above. `0` disables waiting, which restores the old behaviour of needing to re-enter the game |
| `set_poll_ms` | `1000` | How often to check whether the set has appeared |
| `disc_hash` | `1` | see above. Costs about 1 s of reading the EBOOT, and sends nothing anywhere by itself |

## Rich presence

| key | default | what it does |
|---|---|---|
| `rp` | `1` | On. Costs about 13 KB of the parse arena and sends nothing by itself: it writes an `RP <text>` line to the mailbox and the Vita side puts it in the ping |
| `rp_interval_ms` | `10000` | How often to evaluate the script. Deliberately more often than the 120 s ping, because the text is only sent when it **changes** — evaluating often is what makes a stage change already be in place when the ping comes round |

## Notifications

Banner policy lives on the PSP side, because it is the only side that knows
*what* it is announcing.

| key | default | what it does |
|---|---|---|
| `notify_min_ms` | `3000` | Minimum gap between banners **for the same label**. Per-label and not global: with one global clock the noisiest watch starves the rare ones, and on hardware that cost all three `player_status` events of a run, including the death |
| `notify_gap_ms` | `800` | Minimum gap between any two banners. Short — it only stops two overlapping on screen. What does not fit is queued, not dropped |
| `notify_budget` | `100` | Total banners per session |

An unlock does not go through any of this. There is nothing to merge or rate
limit about an achievement that fires once in the life of a run, and delaying it
800 ms behind a counter's banner would be absurd — it goes straight to the
mailbox.

## Logging

| key | default | what it does |
|---|---|---|
| `flush_ms` | `2000` | How often the RAM buffer is pushed to storage |
| `heartbeat_ms` | `30000` | The "alive" line. Not decoration: once the report budget is spent the log stops growing, which is indistinguishable from a crash. `0` turns it off |
| `log_reset` | `0` | Start the log empty instead of appending |
| `log_module_list` | `1` | Dump every registered module once at startup |
| `device` | probe | Force the log device (`ms0:/`, `ef0:/`) instead of probing |

## Memory watching

These are an **investigation tool**, not part of normal use. Achievements do not
depend on them. They are how you find an address in a new game.

| key | default | what it does |
|---|---|---|
| `watch <addr> <size> <label> [notify]` | — | Watch an absolute PSP address |
| `watch_rel <off> <size> <label> [notify]` | — | …relative to the game module's text segment, so it survives relocation |
| `watch_ra <addr> <size> <label> [notify]` | — | …given as a RetroAchievements address, translated with `psp = ra + 0x08000000` |
| `interval_ms` | `250` | How often watches and the scanner are sampled. Deliberately slow: a low-priority poll must not perturb the game's timing |
| `report_budget` | `200` | Upper bound on logged change events, so a busy game cannot fill the memory stick |

Watches are **not per game**. They live in the config and apply to whatever is
running, so entering a different game with the previous game's config keeps
watching addresses that mean nothing there. Harmless without `notify`, confusing
with it.

## Change scanner

| key | default | what it does |
|---|---|---|
| `scan_auto` | `1` | With no explicit `scan` line, watch the game module's own data+bss — a range that is game-owned by construction |
| `scan <start> <end> [stride]` | — | An explicit range instead |
| `scan_settle_ms` | `10000` | Wait before taking the baseline. Measured: a game's startup memsets burned the entire 200-event budget in the first 5 seconds |
| `scan_bulk_threshold` | `8` | Polls where more slots than this changed collapse into one summary line |
| `scan_bulk_span` | `4096` | …but only if they also span at least this many bytes, so a fine-stride scan does not suppress a struct write |

## Memory dumps

| key | default | what it does |
|---|---|---|
| `dump_auto` | `0` | Off: writes megabytes to the memory stick and should never happen by surprise |
| `dump_delay_ms` | `20000` | Delay before the snapshot, so you can bring the game to a known state |
| `dump <start> <end> <name>` | — | An explicit region |
| `dump_ra <ra_addr> <len> <name>` | — | …given as a RetroAchievements address |

## Safety

| key | default | what it does |
|---|---|---|
| `allow_nongame` | `0` | Refuse reads outside memory a game can own. **Only turn this off for debugging.** The plugin runs in kernel mode; a bad address takes the system down, not just the plugin |
| `cache_sync` | `0` | Write back and invalidate the data cache before each read. Off: the plugin and the game share the same CPU and cache, so ordinary reads already see the game's stores |
| `module_wait_ms` | `30000` | How long to keep looking for the game module, which does not exist yet when plugins start |
| `main_module_min_text` | `0x10000` | Minimum text size for a module to count as "the game". Measured: without this the search settled on `sceKernelLibrary` 250 ms into boot and everything downstream watched a library's heap |
