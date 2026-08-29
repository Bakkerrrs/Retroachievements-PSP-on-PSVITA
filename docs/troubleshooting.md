# Troubleshooting

Five logs, all in `ux0:pspemu/RA/logs/`. They are meant to be read together —
the PSP log says *"requested from the Vita side"* and the answer is in another
file.

| log | process | what it knows |
|---|---|---|
| `RA_PSP.LOG` | the game, inside Adrenaline | the game, its memory, the set, the hash, the achievements |
| `ra_spike_a2.log` | SceShell | whether the SceShell-side modules loaded |
| `ra_notify.log` | SceShell | banners, session, ping, unlock reporting |
| `ra_adren.log` | Adrenaline | whether the Adrenaline-side modules loaded |
| `ra_fetch.log` | Adrenaline | set downloads |

When something is wrong, read them in loading order: `ra_spike_a2` →
`ra_adren` → `ra_fetch` → `ra_notify` → `RA_PSP`. Each step records its own error
code, so the first one that fails is the one to fix.

## Nothing happens at all

**No `RA_PSP.LOG`.** The PSP plugin never ran. Check that `ra_psp.prx` is in
`ms0:/SEPLUGINS/` and that `game.txt` names it. `ra_notify.log` has a `[diag]`
sweep at startup that reports exactly this from the outside — file sizes and the
contents of `game.txt` — without you having to browse folders.

**`RA_PSP.LOG` exists but nothing crosses to the Vita.** Look for:

```
[RA-PSP] mailbox: ms0:/RA/MAILBOX.TXT
```

If it is missing, `mailbox` is `0` in the config. That is the default, and it is
the most common reason for "it does nothing".

**No Vita log at all.** taiHEN is not loading the modules. Check `config.txt`
really is the one your installation reads — `ur0:tai/config.txt` wins over
`ux0:tai/config.txt` when both exist.

## No banners

Check the `send=` code in `ra_notify.log`:

```
[notify] send=0x00000000 "..."      the banner was accepted
[notify] send=0x80106301 "..."      the notification library is broken
```

`0x80106301` means something in **SceShell** read from the network past the
ceiling. It does not recover until the Vita is rebooted. In normal operation this
should not happen — downloads run in the Adrenaline process precisely to avoid it
— so if you see it, `ra_notify.log` will also show a large `[net] read N bytes`
just before.

If the loader failed instead, `ra_spike_a2.log` says which step:

| code | meaning |
|---|---|
| `0x8002D082` | the import did not resolve — the sysmodule is not in the process |
| `0x8002D0F3` | the sysmodule refused to load in this process |
| `0x80010002` | the `.suprx` is not where it was looked for |

`0x8002D0F3` on `NOTIFICATION_UTIL` in the **Adrenaline** process is expected and
harmless: that library genuinely cannot load there. It only means you have
`ra_spike_a2.suprx` listed under `*PSPEMUCFW`, where it does nothing.

## The game has no achievements

```
[RA-PSP] cheevos: could not open ms0:/RA/ULUS10091.TXT (sceIoOpen = 0x80010002)
[RA-PSP] set: no definitions for ULUS10091. Requested from the Vita side through the mailbox
[RA-PSP] set: waiting up to 120000 ms for the Vita side to write ...
```

That is the normal first run. The answer is in `ra_fetch.log`:

| what it says | what it means |
|---|---|
| `READY: ... written` | it worked; the PSP picks it up within a second or two |
| `RetroAchievements does not recognise the hash` | either the game has no set, or this dump is not the one RA knows |
| `a set cannot be downloaded without credentials` | `r=patch` needs a token — fill in `ra_psp_auth.txt` |
| `no mailbox at any of the 5 roots` | `ra_fetch` started before SceShell created the mailbox. It keeps waiting; this is only a problem if it never stops |

If `ra_fetch` never ran at all, check `ra_adren.log` for
`sceSysmoduleLoadModule(NET)`.

## Achievements do not reach my account

```
[api] awardachievement 172692 -> HTTP 200
```

is success. `HTTP 200` is all the plugin can tell you: the response body is not
read, because reading it in SceShell is what breaks the banners, so "accepted"
and "you already had it" look the same from here — and both are fine.

If instead you see:

| what it says | what it means |
|---|---|
| `submission off` | `submit=1` is missing from `ra_psp_auth.txt` |
| `you already had it, neither announced nor reported` | the already-earned filter. Correct behaviour, not a failure |
| `no credentials file` | it is not where the plugin looks; the message names the path |
| `HTTP 401` | the token is no longer valid. Delete the `token=` line, put `password=` back, restart |

**The already-earned list is a snapshot from when `ra_notify` started.** If you
delete an achievement on the website while the Vita is running, that snapshot
still says you own it and the filter will keep suppressing it. Reboot the Vita to
refetch.

## Rich presence does not show up

```
[RA-PSP] rp: 5014-byte script parsed. Arena: 12872 used ...
[RA-PSP] rp: Mega Man is rushing through Proto Eye's Stage | Normal | ❤️x2
[rp]         Mega Man is rushing through Proto Eye's Stage | Normal | ❤️x2
[api] ping game 3582 -> HTTP 200
```

Four lines, four places it can stop. The third one is in `ra_notify.log` and
proves the text crossed the mailbox; the fourth is the ping that carries it.

If the script fails to parse, the log names the offending line:

```
[RA-PSP] rp: the script does not parse: error -11 on line 16 (5014 bytes read from ...)
[RA-PSP] rp:   line 16: 0x0b=Mega
```

If the text appears as a **banner**, you are running a `ra_notify.suprx` that
predates rich presence support: it does not recognise the `RP ` line, shows it as
generic text, and never puts it in the ping.

The profile takes up to two minutes to update, because rich presence rides along
with the ping and that goes every 120 s — the cadence `rc_client` uses.

## "Warning: Unknown Emulator" in my achievement list

```
[RA-PSP] cheevos: SERVER WARNING 101000001 'Warning: Unknown Emulator' -- not loaded
```

Not a bug and not something you can fix locally. RetroAchievements injects that
entry into the set of any client it does not recognise. Softcore unlocks work
normally; hardcore ones would be silently converted to softcore. The full
mechanism, taken from the server's own source, is in
[`devlog/14`](devlog/14-client-recognition.md).

## Forcing a fresh download

Delete `<DISCID>.TXT` and `<DISCID>.JSON` from `ux0:pspemu/RA/`. The next time
you enter the game the console hashes it, asks the server again and rewrites
both. Keeping `<DISCID>.RP.TXT` is fine; it will be overwritten too.
