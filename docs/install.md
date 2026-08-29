# Install

Two halves, two toolchains, two places to copy things. Nothing here is difficult,
but the pieces have to end up where their loaders look for them.

## What you need

- A PS Vita with **Adrenaline** and **taiHEN**
- A PSP game with a RetroAchievements set
- A RetroAchievements account

Everything was developed and verified against Adrenaline. See
[the note on bare PSP hardware](#bare-psp-hardware) at the end.

## 1. Build, or take the binaries

```bash
make dist
```

That leaves an `out/` directory with the three destinations already separated.

**Everything goes on the Vita.** There is no second device: Adrenaline serves
the emulated PSP's memory stick out of a folder on the Vita, so what the PSP
calls `ms0:/` is `ux0:pspemu/` when you are looking at it from the Vita. Same
place, two names — worth fixing in your head now, because the logs speak in
`ms0:` and the file manager speaks in `ux0:pspemu`.

```
out/seplugins/ra_psp.prx        →  ux0:pspemu/seplugins/   (= ms0:/seplugins/)
out/RA/RA_PSP.TXT               →  ux0:pspemu/RA/          (= ms0:/RA/)
out/RA/ra_psp_auth.txt.EXAMPLE  →  ux0:pspemu/RA/          (rename it, see step 4)
out/tai/*.suprx                 →  ur0:tai/                (the Vita's own plugins)
```

`make dist` needs both toolchains. If you only have one, `make psp` and
`make vita` build their half and each tells you what it is missing.

## 2. The PSP plugin

Copy `ra_psp.prx` to `ux0:pspemu/seplugins/` and register it so Adrenaline loads
it for games. In `ux0:pspemu/seplugins/game.txt` — create it if it is not there:

```
ms0:/seplugins/ra_psp.prx 1
```

The path inside the file is written the way the PSP sees it, even though you are
editing from the Vita. The trailing `1` enables it.

**Do not use the `PLUGINS.TXT` form here.** A different CFW — ARK-4, on real PSP
hardware — uses this instead:

```
game, ms0:/SEPLUGINS/ra_psp.prx, on
```

Put that line in `game.txt` and nothing loads, with no error anywhere: they are
two different plugin loaders that happen to do the same job. See
[`dist/game.txt.README`](../dist/game.txt.README).

## 3. The Vita modules

Copy all four `.suprx` to `ur0:tai/` (or `ux0:tai/`; the loaders try both), then
add two lines to `ux0:tai/config.txt` — or `ur0:tai/config.txt`, whichever your
installation actually uses:

```
*main
ur0:tai/ra_spike_a2.suprx

*PSPEMUCFW
ur0:tai/ra_adren.suprx
```

`*main` is SceShell and `*PSPEMUCFW` is Adrenaline.

**`ra_notify.suprx` and `ra_fetch.suprx` do not go in `config.txt`.** They are
started at runtime by the two above, and that is not a style choice: a plugin
injected by taiHEN cannot statically import a sysmodule that is not already in
the process, so a module importing `SceNotificationUtil` never starts at all —
silently, with no log. [`architecture.md`](architecture.md) has the A/B pair that
established this.

Putting `ra_spike_a2` under `*PSPEMUCFW` as well is harmless but useless: it will
fail to load the notification sysmodule there with `0x8002D0F3` on every boot and
leave five lines of noise in the log.

## 4. Credentials

Rename `ra_psp_auth.txt.EXAMPLE` to `ra_psp_auth.txt` in `ux0:pspemu/RA/` and
fill in:

```
user=YOUR_RA_USERNAME
password=YOUR_RA_PASSWORD
submit=1
```

On the first successful login the plugin obtains an API token and **rewrites the
file with the token and without the password**. The password exists on the card
until the first run and no longer.

Three things worth knowing before you type a password:

- **Reporting is off by default.** Without `submit=1` nothing reaches your
  account, and the plugin still evaluates achievements and shows banners. That is
  a reasonable way to try it first.
- **The connection is plain HTTP.** The Vita has no TLS usable against
  Cloudflare, so on that first run — and only that run — your password crosses
  the network in the clear. Afterwards only the token travels.
- **You can skip the password entirely** by putting `token=` in directly. If you
  use RetroArch you already have one in `retroarch.cfg` as `cheevos_token`, or
  `python3 tools/ra_fetch.py --user YOU --login` will print one.

The full explanation, including what happens if the rewrite fails, is in the
comments of [`dist/ra_psp_auth.txt.EXAMPLE`](../dist/ra_psp_auth.txt.EXAMPLE).

## 5. Settings

Copy `dist/RA_PSP.TXT` to `ux0:pspemu/RA/`. The defaults are meant to work as
they are; every option is documented in [`configuration.md`](configuration.md).

One setting is worth checking before the first run:

```
mailbox 1
```

Without it the PSP side never writes to the mailbox, so nothing crosses to the
Vita: no banners, no reporting. It ships off because it writes to the memory
stick and that should not happen by surprise.

## 6. Run it

Start the game and give it a minute. On a game whose set has never been
downloaded, the first session goes:

```
banner   "RA: downloading achievements..."
banner   "RA: achievements ready"
banner   "Mega Man: Powered Up"
```

and from then on, an unlock banner whenever you earn something. Downloading the
set takes about 16 seconds and happens while you are still on the game's title
screens — there is no reboot and no PC step.

If nothing happens, [`troubleshooting.md`](troubleshooting.md) maps each symptom
to the log that explains it.

## Bare PSP hardware

The plugin itself is a PSP kernel PRX written against ARK-4, and it does run
there. But the networking and the notifications live entirely on the Vita side,
so on a PSP that is not inside a Vita there is nothing on the other end of the
mailbox: achievements would be evaluated and written to a file, and nothing else.

Making that work needs its own network stack (`sceNetInet`/`sceHttp`) and an
on-screen display of its own. It is not planned. See
[`devlog/12`](devlog/12-open-items.md) §6.
