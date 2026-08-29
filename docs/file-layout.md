# File layout

Everything this project reads or writes lives in **one folder**, which both
consoles see as the same place under different names:

| seen from | path |
|---|---|
| the Vita | `ux0:pspemu/RA/` |
| the PSP side, inside Adrenaline | `ms0:/RA/` |

They are the same directory. Adrenaline's `ms0:` is not an emulated FAT image:
every `sceIo*` call the PSP makes travels over KERMIT and runs as a native Vita
`sceIo*` on a real file under the memory stick location.

```
ux0:pspemu/RA/
    RA_PSP.TXT              settings for the PSP plugin
    ra_psp_auth.txt         RetroAchievements credentials
    MAILBOX.TXT             the PSP → Vita channel
    <DISCID>.TXT            achievement definitions for one game
    <DISCID>.RP.TXT         rich presence script for one game
    <DISCID>.JSON           the raw r=patch response, kept for inspection
    logs/
        RA_PSP.LOG          the PSP side
        ra_notify.log       banners, session, ping, reporting   (SceShell)
        ra_fetch.log        set downloads                       (Adrenaline)
        ra_adren.log        the Adrenaline-side loader
        ra_spike_a2.log     the SceShell-side loader
```

Outside that folder there are only the two things whose loaders decide where they
live:

| file | where | who requires it there |
|---|---|---|
| `ra_psp.prx` | `ms0:/SEPLUGINS/` | the CFW plugin loader, via `game.txt` |
| the four `.suprx` | `ur0:tai/` | taiHEN, via `config.txt` |

## Why the logs are together

Because the two halves of this project only make sense read side by side. The
PSP log says *"definitions requested from the Vita side through the mailbox"* and
the answer is in a different file. Before, the PSP log was at the root of the
memory stick and the four Vita logs were in `ux0:data/`, so collecting one case
meant visiting three places.

Logs are written, not searched for, so there is exactly one path and no fallback.
If you move Adrenaline's memory stick location off `ux0:`, the Vita-side logs stay
in `ux0:pspemu/RA/logs/` — it is a `#define` in
[`logmini.h`](../route-a/vita/ra_notify/src/logmini.h).

## Files the user creates

**`RA_PSP.TXT`** — plugin settings. Every option is documented in
[`configuration.md`](configuration.md), and the shipped
[`dist/RA_PSP.TXT`](../dist/RA_PSP.TXT) is commented throughout.

**`ra_psp_auth.txt`** — your RetroAchievements user and password. On the first
successful login the plugin **rewrites this file with an API token and without
the password**, so the password exists on the card exactly until the first run.
Format and options in [`dist/ra_psp_auth.txt.EXAMPLE`](../dist/ra_psp_auth.txt.EXAMPLE).

Reporting is **off by default**. Nothing reaches your account until you set
`submit=1` in that file.

Older locations still work — `SEPLUGINS/RA_PSP.TXT` and
`ux0:data/ra_psp_auth.txt` — so reorganising an installation that works cannot
break it. When one of them is used the log says so, and `RA/` wins if both exist.

## Files the console creates

**`MAILBOX.TXT`** is a live channel, not a record: the Vita empties it at boot.
The history is in the PSP log.

**`<DISCID>.TXT`** is tab-separated on purpose. RetroAchievements definitions
contain spaces — the 16-bit read prefix serialises as `0x ` with a space, as in
`N:0x af680a=17036` — so a space-separated format cut 8 of the 144 definitions of
*Mega Man: Powered Up* in half. Tabs appear in neither the definitions nor the
titles; that was checked, not assumed.

**`<DISCID>.JSON`** is left behind deliberately. It is already downloaded, and
keeping it means a set can be reconverted without asking the server again. It is
also the thing to look at from a PC when something goes wrong.

Deleting `<DISCID>.TXT` and `<DISCID>.JSON` makes the console download the set
again from scratch — which is the way to force a refresh.
