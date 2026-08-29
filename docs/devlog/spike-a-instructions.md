# Spike A — does a native notification fire, and is it visible in-game?

It answers **one** question and nothing else. There is no architecture here, on
purpose.

**It compiles and links** with VitaSDK (channel 2026.08, arm-vita-eabi-gcc
15.2.0): `ra_spike_a.suprx`, 5449 bytes, 0 undefined symbols. What is **not**
tested is the behaviour on the console — which is exactly what this spike
answers.

Note: it does not need `taihen_stub`. The spike calls no taiHEN function, so it
builds against a stock VitaSDK install.

---

## Build

```sh
cd route-a/vita/spike_a
mkdir -p build && cd build
cmake .. && make
```

Out comes `build/ra_spike_a.suprx`.

## Install

1. Copy `ra_spike_a.suprx` to `ux0:tai/`.
2. Edit `ux0:tai/config.txt` and add the **PSPEMUCFW** section (Adrenaline's
   title id, from `Adrenaline/adrenaline_compat.h:31`):

   ```text
   *PSPEMUCFW
   ux0:tai/ra_spike_a.suprx
   ```

   If a `*PSPEMUCFW` section already exists, add only the path line.
3. Reboot the Vita (or reload taiHEN's config however you usually do).

## Run it

1. Start **Adrenaline**.
2. Enter a PSP game and keep playing. Watch the clock.
3. The plugin waits **40 s from the moment Adrenaline's process starts** and then
   sends the first notification. 15 s later it sends a second one.
4. Leave the game and go back to the Vita's LiveArea.

## What to observe — this is the spike's result

Write down **all three**:

| # | Observation | What it means |
|---|---|---|
| 1 | Did the banner appear **while you were playing**? | Route A is viable as it stands |
| 2 | Did it appear **only on leaving the game**? | Route A needs rethinking: the banner is not drawn over pspemu in the foreground |
| 3 | Did it never appear, inside or outside? | read the log before concluding anything |

And read `ux0:data/ra_spike_a.log`. It should contain something like:

```
[spike-a] module_start, pid=0x0040XXXX
[spike-a] thread up, pid=0x0040XXXX, waiting 40 s
[spike-a] sceSysmoduleLoadModule(0x33) = 0x00000000
[spike-a] sceNotificationUtilSendNotification = 0x00000000
[spike-a] second send = 0x00000000
```

How to read it:

- **The log does not exist** → the plugin did not load. Check the path in
  `config.txt`, that the `.suprx` really is where you say, and that taiHEN
  re-read the config. Rules out assumption S3 in `vita-findings.md`.
- **`module_start` yes, `thread up` no** → thread creation failed. The log will
  say so.
- **`sceSysmoduleLoadModule` returns negative** → the sysmodule cannot be loaded
  in that process. That is an important finding; send me the code.
- **`SendNotification` returns `0x80106300`**
  (`SCE_NOTIFICATIONUTIL_ERROR_INTERNAL`) → the call arrived but the system
  rejected it. Probably `sceNotificationUtilBgAppInitialize` is needed, or the
  process has no permission. Assumption S1 down.
- **`SendNotification` returns 0 but you see no banner** → sending works and the
  problem is rendering over pspemu. That is the interesting case, and it decides
  whether Route A stays alive.

## If nothing shows up with `*PSPEMUCFW`

Try the other host **without rebuilding**: the same `.suprx` does not depend on
the host process. Change `config.txt` to:

```text
*main
ux0:tai/ra_spike_a.suprx
```

`*main` is SceShell's special title id (`taiHEN/README.md`). The log will tell
the two runs apart by their `pid`.

With `*main` the plugin starts when SceShell starts, so the 40 s begin counting
from the console's boot, not from when you open Adrenaline. You will have to
start Adrenaline quickly, or raise `FIRE_DELAY_US` in `src/main.c` and rebuild.

## How to uninstall

Delete or comment out the line in `ux0:tai/config.txt`. The plugin touches
nothing in the system: it only creates `ux0:data/ra_spike_a.log`.

## A note on risk

This is a **user** plugin (`.suprx`), not a kernel one. There is no `.skprx` in
Route A and there will not need to be: the consumer only reads files and sends
notifications, and none of that requires kernel. A badly written `.suprx` can
take down the host process, not the console.

---

When you have the result, tell me **which of the three observations happened**
and paste the log. With that I decide whether the next step is Spike B or
rethinking Route A.
