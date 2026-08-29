# Architecture

Five modules across two consoles that cannot talk to each other directly. Every
split below exists because something was measured, not because it seemed tidy —
the measurements are in [`devlog/`](devlog/).

## The problem this shape solves

The PSP side can read the game's memory and nothing else: under Adrenaline it has
no route to the network, and it cannot draw anything the Vita's UI would show.
The Vita side has the network and the notification API, and no way to see inside
the emulated PSP's RAM.

So the two halves exchange lines of text through a file on the memory stick.

```
   PSP (kernel PRX, inside Adrenaline)        Vita (taiHEN modules)
   ───────────────────────────────────        ─────────────────────
   ra_psp.prx                                 ra_spike_a2   in SceShell
     reads the game's RAM                       loads SceNet + notifications,
     evaluates rcheevos triggers                then starts ra_notify
     computes the RetroAchievements hash
     writes lines to the mailbox              ra_notify     in SceShell
        │                                       banners, session, ping,
        │                                       unlock reporting
        ▼
   ms0:/RA/MAILBOX.TXT ─────────────────▶    ra_adren      in Adrenaline
   = ux0:pspemu/RA/MAILBOX.TXT                 loads SceNet, then starts ra_fetch

                                             ra_fetch      in Adrenaline
                                               downloads and converts sets
```

## The mailbox

An append-only text file. The PSP writes lines, the Vita reads the ones it has
not seen yet.

| line | meaning |
|---|---|
| `HELLO <disc id> <module> <ra game id>` | a game started; the third field is what `startsession` and `ping` need |
| `UNLOCK <id> <title>` | an achievement fired |
| `RP <text>` | rich presence changed |
| `NOSET <disc id> <hash>` | no definitions for this game, and this is its RetroAchievements hash |

Three properties matter, and each one cost a hardware run to learn:

**Only complete lines are consumed.** The reader can arrive mid-write, so
anything without a trailing newline is left for the next pass.

**The Vita creates the file empty at boot and binds at offset 0.** The first
version waited for the PSP to create it and then bound to the *end* — which
sounds careful and loses the first message every time, because the PSP creates
the file *with* its first message already in it. In real use that first message
would be an unlock.

**The PSP only appends.** Truncating from the PSP side goes through Adrenaline's
`__TRUNC__` path in `msfs.c`, which is unverified. Emptying the mailbox is the
Vita's job.

## Why four Vita modules and not one

Two findings force the shape.

**A taiHEN-injected plugin cannot statically import a sysmodule.** The loader
resolves every import before starting the module, and `SceNotificationUtil` is
not in the process at that moment, so the module never starts — no log, no trace,
indistinguishable from a module that failed to load. Measured with an A/B pair:
`spike_a0`, which imports only preloaded libraries, loaded in three processes;
`spike_a`, identical but importing the sysmodule, left nothing anywhere.

That is why `ra_spike_a2` and `ra_adren` exist. They import only preloaded
libraries, so they always load; they call `sceSysmoduleLoadModule()` and only
then start the module that needs it.

**Receiving from the network breaks the notification library in the process that
receives.** Above a low ceiling — measured at 256 bytes with a game running —
`sceNotificationUtilSendNotification()` starts returning `0x80106301` and never
recovers until the Vita is rebooted. Reloading the sysmodule, `BgAppInitialize`
and `CleanHistory` were all tried; all three failed.

A set is 21 KB even compressed, so downloading one always crosses the ceiling.
For three iterations the only choice seemed to be *which* session went silent.

The way out was that the damage is **local to the process that receives**. So the
download lives in the Adrenaline process, where nothing notifies, and SceShell —
where the banners come from — never touches a large read. Verified: one process
downloaded 20 827 bytes while the other kept emitting banners with `send=0`,
including the unlock banner over the running game.

| module | process | imports | why |
|---|---|---|---|
| `ra_spike_a2` | SceShell | preloaded only | loads `SceNet` + `SceNotificationUtil`, starts `ra_notify` |
| `ra_notify` | SceShell | `SceNet`, `SceNotificationUtil` | banners, session, ping, unlock reporting |
| `ra_adren` | Adrenaline | preloaded only | loads `SceNet`, starts `ra_fetch` |
| `ra_fetch` | Adrenaline | `SceNet` | downloads and converts sets |

Only `ra_spike_a2` and `ra_adren` go in `config.txt`. The other two are started
at runtime by those two.

## Getting a set without a PC

All of it happens inside the session you are already playing.

1. The PSP computes `md5(PARAM.SFO ++ EBOOT.BIN)` — the same algorithm as
   `rc_hash_psp()` — and writes `NOSET <disc id> <hash>`.
2. `ra_fetch`, watching the mailbox from the Adrenaline process, resolves the
   hash with `r=gameid` and downloads `r=patch`.
3. The response arrives gzipped and chunked. Both are undone on the console: a
   hand-written inflate, because the Vita's `SceDeflt` has no user-mode stub.
4. The JSON becomes `<DISCID>.TXT` (definitions) and `<DISCID>.RP.TXT` (rich
   presence script).
5. The PSP side, which has been **waiting** for that file, loads it and carries
   on.

The waiting is what removes the reboot. The PSP used to load its set once at
startup and give up; by the time the file appeared, the decision was made. Timing
is comfortable: `NOSET` goes out around t=1.2 s, the download takes about 16 s,
and the game is not playable much before that anyway.

Two ordering details are load-bearing:

- The definitions file is written to `<name>.PART` and **renamed** at the end, so
  the PSP can never open a half-written set. "It exists" has to mean "it is
  complete".
- The rich presence script is written **before** the definitions, so the arrival
  of `<DISCID>.TXT` means everything is ready.

## Memory, on the PSP side

`rcheevos` is vendored and runs inside the kernel plugin, with a shim
(`src/rc_shim.c`) supplying the few libc pieces a `-nostdlib` kernel module does
not have: the ctype table, an allocator, `fmod`, and `strtoul`.

`strtoul` is there for a reason worth knowing: the firmware's version is not the
C one. It treats `0b` as a binary prefix, so `strtoul("0b=Mega", &e, 16)` returns
0 instead of 11. That broke a rich presence script and would have silently
misread any achievement address starting with `0b`.

The allocator is a bump allocator with no real `free()`, because `rcheevos`
allocates when parsing and not per frame. The arena is 320 KB; a 143-achievement
set uses 215 KB and the rich presence script 13 KB more.

Rich presence appeared not to fit — until the cost was measured block by block
and 85% of it turned out to be memory that is already dead when parsing ends.
Two rewinds recover it. Both are used in exactly one place each, and both have a
justification recorded next to them: one is safe by construction (the function
returns an `int32_t`, so nothing can survive it), the other is safe by
measurement (`make -C tests churn` counts the live bytes above the buffer; it is
zero). Changing the vendored `rcheevos` commit means redoing that measurement.
