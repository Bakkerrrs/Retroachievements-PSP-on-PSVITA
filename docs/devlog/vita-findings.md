# Route A — FINDINGS

Research done before writing any code. Everything carries its provenance; what I
could not verify is marked **ASSUMPTION**.

Repos read (cloned, not quoted from memory):
`Princess-of-Sleeping/SceShell-Notification-PoC`,
`DrinkingSubset/PS-Vita-Recovery-Menu-Project`,
`vitasdk/vita-headers`, `yifanlu/taiHEN`, `TheOfficialFloW/Adrenaline`.

---

## Executive summary

Three conclusions that change the plan as it arrived:

1. **Do not inject into SceShell.** The PoC you cite works with hardcoded raw
   offsets and only covers 3.60 Retail, 3.60 Devkit and 3.65 Retail. Your target
   range (3.60–3.74) is mostly outside it. There is a documented alternative with
   stubs: `SceNotificationUtil`.
2. **The right process is probably Adrenaline, not SceShell.** Its title id is
   `PSPEMUCFW`, so taiHEN's line is `*PSPEMUCFW`.
3. **Spike B is far less risky than you assume.** Adrenaline does not emulate a
   FAT: it serves the PSP's `ms0:` over KERMIT and translates it into native Vita
   `sceIoOpen`/`sceIoWrite` calls on `ux0:pspemu/...`. The sandbox's writes *already
   are* native writes. The real risk is not visibility, it is atomicity.

---

## Finding 1 — The entry point: `SceNotificationUtil`, not SceShell offsets

### What the PoC actually does

`SceShell-Notification-PoC/src/main.c` **does not use `SceNotificationUtil`**. It
resolves four internal SceShell functions by absolute offset, keyed on the module's
NID:

```c
switch(info.module_nid){
case 0x0552F692: // 3.60 Retail
  module_get_offset(info.modid, 0, 0x42930C | 1, &sceShellNoticeInit);
  module_get_offset(info.modid, 0, 0x408E14 | 1, &sceShellSetUtf8);
  ...
case 0x6CB01295: // 3.60 Devkit
case 0x5549BF1F: // 3.65 Retail
  ...
default:
  return SCE_KERNEL_START_FAILED;   // <-- everything else
}
```

And then it fills a 0x100-byte blob with magic offsets (`data[0x2C]`, `data[0xBC]`,
`data[0xCC]`, `data[0xFC]`…) and calls an undocumented `SceLsdb` export by NID
`0x315B9FD6`.

**Consequences:** on 3.65 it works; on 3.68, 3.69, 3.70, 3.71, 3.72, 3.73 and 3.74
it **does not even start**. Covering those would mean reverse-engineering SceShell
yourself, once per version. That is not "the boring option".

### The documented alternative

`vita-headers/include/psp2/notificationutil.h`:

```c
/**
 * \usergroup{SceNotificationUtil}
 * \usage{psp2/notificationutil.h,SceNotificationUtil_stub,SCE_SYSMODULE_NOTIFICATION_UTIL}
 */

/**
 * Send notification.
 *
 * Text buffer size must be 0x410.
 */
SceInt32 sceNotificationUtilSendNotification(const SceWChar16* text);
```

`vita-headers/db/360/SceNotificationUtil.yml`:

```yaml
modules:
  SceNotificationUtil:
    nid: 0x355BAF61
    libraries:
      SceNotificationUtil:
        kernel: false
        nid: 0xE19097C3
        functions:
          sceNotificationUtilSendNotification: 0xDE6F33F4
          sceNotificationUtilCleanHistory: 0xB0FFFB7B
```

And `vita-headers/include/psp2/sysmodule.h:78`:

```c
SCE_SYSMODULE_NOTIFICATION_UTIL = 0x0033,
```

It is a public user module, with a stub in VitaSDK (`SceNotificationUtil_stub`) and
NIDs derived from the function name. It links by NID, not by offset, so **it does
not depend on the firmware version**. It is exactly the robust option you asked
for.

**Verdict:** use `SceNotificationUtil`. The SceShell PoC stays as plan B if this
does not render over the game.

### A functional difference to keep in mind

The PoC allows setting the source app, an icon, and "open the app when the
notification is touched" (`data[0x28] = 2`).
`sceNotificationUtilSendNotification` takes only text — the notification is
attributed to the calling app. For the use case (an "Achievement unlocked: X"
banner) that is enough, and attributing it to Adrenaline is the semantically
correct thing.

---

## Finding 2 — Which process to inject into

`Adrenaline/adrenaline_compat.h:31`:

```c
#define ADRENALINE_TITLEID "PSPEMUCFW"
```

`taiHEN/README.md:44-73` documents the format of `ux0:tai/config.txt`:

```text
*KERNEL
ux0:tai/something.skprx
# the title id of the app to load the plugin in
*NPXS10015
ux0:tai/plugin.suprx
# SceShell has a special title id
*main
ux0:tai/shell_plugin.suprx
```

> `KERNEL` is a special section name (...). All other section names are the
> title id of the application/game in which to load the plugin at startup. Note
> that SceShell has a special title id of `main`.

So there are two candidate hosts, and **the same `.suprx` works for both** because
the code does not depend on the host process:

| Host | Config line | Reasoning |
|---|---|---|
| **Adrenaline (recommended)** | `*PSPEMUCFW` | it is the foreground app; the notification is attributed to it, which is correct |
| SceShell | `*main` | SceShell is what *draws* the notifications; whether it can also send them this way is unverified |

Trying both is a one-line text change, with no rebuild. Spike A is designed for
that.

**UNVERIFIED ASSUMPTION:** that taiHEN loads user plugins into Adrenaline's process
without side effects. Adrenaline is a normal Vita app, so it should, but I have not
confirmed it and I cannot test it.

---

## Finding 3 — Spike B: the channel already exists, and it is more solid than expected

Your prompt treats crossing the sandbox as "make-or-break". Reading Adrenaline, the
risk is considerably smaller.

`Adrenaline/user/msfs.c:35-45`:

```c
static void buildPspemuMsfsPath(char *out_path, const char *in_path) {
  if (in_path[0] == '/')
    in_path++;

  if (strncmp(in_path, "__ADRENALINE__", 14) == 0) {
    snprintf(out_path, MAX_PATH_LENGTH, "ux0:app/" ADRENALINE_TITLEID "/%s", in_path+14);
  } else {
    snprintf(out_path, MAX_PATH_LENGTH, "%s/%s", getPspemuMemoryStickLocation(), in_path);
  }
}
```

`Adrenaline/user/msfs.c:152-173`, the open implementation:

```c
static SceUID ScePspemuMsfsOpen(const char *file, int flags, SceMode mode) {
  char msfs_path[MAX_PATH_LENGTH];
  buildPspemuMsfsPath(msfs_path, file);
  ...
  SceUID fd = sceIoOpen(msfs_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
```

And `Adrenaline/user/msfs.c:656`, the dispatch:

```c
case KERMIT_CMD_MSFS_OPEN:
  res = ScePspemuMsfsOpen(file, flags, mode);
```

### What this means

The `ms0:` the PSP sees **is not an emulated FAT image**. Every `sceIoOpen` /
`sceIoWrite` / `sceIoClose` from the PSP side travels over KERMIT to Adrenaline's
user module, which executes the **native Vita** `sceIo*` on a real file.

Therefore:

- **There is no sandbox-owned write cache** that has to be forced. When the PSP's
  `sceIoClose` returns, the Vita's `sceIoClose` has already run.
- **The path mapping is direct:** PSP `ms0:/RA/MAILBOX.TXT` → Vita
  `ux0:pspemu/RA/MAILBOX.TXT`.
- **⚠️ The location is configurable.** `getPspemuMemoryStickLocation()`
  (`user/utils.c:316`) returns `ux0:pspemu`, `ur0:pspemu`, `imc0:pspemu`,
  `xmc0:pspemu` or `uma0:pspemu` depending on `config.ms_location`, which is a
  setting in Adrenaline's menu (`user/menu.c:88`). **The Vita side must not hardcode
  `ux0:`** — it has to try all five, or read it from the config. I would have missed
  this without reading the code.

### The real risk, which does remain

It is not visibility, it is **atomicity**. The Vita consumer may read the mailbox
just as the PSP producer has opened it and not yet written, or halfway through
writing. The protocol has to be designed for that (one file per event + atomic
rename, or appending `\n`-terminated lines and consuming only complete lines). It
will be decided in step 1, after the spikes.

**UNVERIFIED ASSUMPTION:** that `SCE_O_TRUNC` from the PSP does the `__TRUNC__`
dance seen in `msfs.c:161-173` without surprises. The mailbox will append and avoid
truncating from the PSP side.

---

## Finding 4 — About the references you gave me

- **`SceShell-Notification-PoC`**: useful as proof that it *can* be done, and as
  plan B. Do not use it as a base: it is per-firmware offsets with no coverage of
  your range.
- **`PS-Vita-Recovery-Menu-Project`**: the pattern of a `.skprx` in `*KERNEL` plus a
  `.suprx` in `*main` coordinated by a flag file is real and is in
  `source/recovery_installer.c:12-13`. A good pattern. That said, its own README
  states that most of the code was written by an AI and that the author is not a
  professional developer. Take it as a reference for the *pattern*, not as an
  authority on API correctness — which is how I have used it.
- **For Route A we do not need a `.skprx` at all.** The recovery project's kernel
  plugin exists to hook boot and read the R trigger before SceShell starts. We need
  none of that: the consumer lives in a user process and only reads files. **One
  single `.suprx`.** Less surface, less risk of a brick.

---

## Build status of the Vita side

**Spike A compiles and links.** VitaSDK installed with `vdpm` (channel 2026.08,
arm-vita-eabi-gcc 15.2.0):

```
ra_spike_a.suprx   5449 bytes
undefined symbols: 0
imports: SceIofilemgr SceLibKernel SceNotificationUtil SceSysmodule SceThreadmgr
```

### Two things that only turned up on a real link

1. **`sceIoWrite` and `sceIoClose` are NOT in `SceLibKernel_stub`**, they are in
   `SceIofilemgr_stub` — while `sceIoOpen` *is* in `SceLibKernel_stub`. Split across
   two libraries. That cannot be deduced from the NID db; only the linker says so.
2. **`taihen_stub` is not needed at all.** The spike calls no taiHEN function:
   taiHEN only *loads* the module, and the notification goes through
   `SceNotificationUtil`, which is an ordinary sysmodule. The `#include <taihen.h>`
   and the stub were removed from the link. Added benefit: `taihen_stub` does not
   come with a stock VitaSDK install, so the spike builds against plain VitaSDK.

Compiling is not working: **none of this has been tested on hardware**, and the six
assumptions below are still open.

## Assumptions, listed explicitly

| # | Assumption | How it gets resolved |
|---|---|---|
| ~~S1~~ | **RESOLVED.** It works without `BgAppInitialize`: six sends with `send=0x00000000` and the retry never ran |
| ~~S2~~ | **RESOLVED.** Notice 1 came out in the Vita menu; notices 2-6 came out **inside Mega Man Powered Up running under Adrenaline**. The banner is drawn over the game |
| ~~S3~~ | **RESOLVED, with a nuance that changes everything.** taiHEN does load user plugins under `*PSPEMUCFW` (Spike A0 demonstrated it), but an injected plugin **cannot statically import a sysmodule**, and Adrenaline's process cannot load it at runtime either (`0x8002D0F3`, a preload failure). The notifier lives in SceShell |
| ~~S4~~ | **RESOLVED, with a negative.** UTF-16LE in a 0x410 buffer produces a visible banner. But the conjectured internal layout is **FALSE**: the A/B pair tested it and B came out with **a single line**. Writing at index `0x40` produces no subtitle. `sceNotificationUtilSendNotification` gives ONE line |
| S5 | The ms location is `ux0:pspemu` on your console | Spike B: try all five prefixes |
| S6 | `SceNotificationUtil`'s NIDs are the same across 3.60–3.74 | the db only has 3.60; NIDs are a hash of the name, so they should be stable, but it is an assumption |

---

## Next step

Spike A is in `route-a/vita/spike_a/`. Try it with `*PSPEMUCFW` first, and if
nothing appears, move the same line to `*main` without rebuilding.

Exact instructions and what to observe: `docs/devlog/spike-a-instructions.md`.

---

## Spike A redesigned before the first console test

The first version fired **one** notification at 40 s. That makes the run useless
unless the operator happened to be inside a game at that exact instant — and getting
there means starting Adrenaline, navigating the PSP XMB and launching an ISO, which
in the PSP side's logs took 25 s just to reach the main menu. Getting the delay
wrong costs a whole hardware run.

It now fires **six numbered notices** at 15, 35, 60, 90, 130 and 190 s. Whatever
happens, some fall inside the game and some do not. The experiment becomes a
comparison of two lists: which numbers the LOG says were sent, and which numbers the
OPERATOR says they saw and where. That answers "does it fire?", "is it visible
in-game?" and "do they queue up until you exit?" in a single run.

### Two things from the header that shaped the design

`SCE_NOTIFICATIONUTIL_TEXT_MAX` is `0x3F` — 63 wide characters, i.e. 126 bytes — but
the send buffer "must be 0x410" (1040 bytes). That disproportion is not accidental:
the three documented `Progress` structs all begin with the same shape,

```c
SceWChar16 notificationText[0x3F];
SceInt16   separator0;              // must be 0
SceWChar16 notificationSubText[0x3F];
SceInt16   separator1;              // must be 0
... padding ...
```

so it is quite likely that `sceNotificationUtilSendNotification`'s buffer has that
same layout. **That is a conjecture by analogy, not documentation.** Shot 4 tests it:
it writes text at index 0 and a subtitle at index `0x40`. If a subtitle appears on
screen, the layout is confirmed and achievement notices can have two lines — which is
exactly the shape an "Achievement unlocked" + the achievement's name wants.

`sceNotificationUtilBgAppInitialize()` says it "does not need to be called for normal
applications", but it does not say that about sending itself (assumption S1). The
spike does not call it up front: if a send fails, it calls it **once** and repeats
that same shot. That way the log distinguishes "it worked without init" from "it
needed init", instead of mixing the two cases.

### Status

`ra_spike_a.suprx`, 6084 bytes, 0 undefined symbols. Untested on the console.

---

## First console test: nothing appeared, and the log did not exist

Result: no banner on screen, and **`ux0:data/ra_spike_a.log` does not exist**.

That last part is a design mistake of mine, not a datum. `sceIoOpen` with
`SCE_O_CREAT` creates the FILE, not the DIRECTORY. If `ux0:data/` did not exist, the
open fails, nothing is written, and a plugin that ran perfectly leaves no trace —
which is indistinguishable from a plugin that never loaded. Precisely the question
this spike exists to answer.

Fixed: `sceIoMkdir` for the directories (harmless if they are already there) and then
four paths in order, remembering the first one that opens:

```
ux0:data/ra_spike_a.log
ur0:data/ra_spike_a.log
ux0:ra_spike_a.log        <- partition root, always exists
ur0:ra_spike_a.log
```

### What is left to rule out, and how

The plugins the user already had in `ur0:tai/` work, so the `config.txt` is in the
right place, in the right format, and taiHEN works. That leaves three possible
causes:

| cause | how to tell it apart |
|---|---|
| C1 — taiHEN does not load the `.suprx` in any process (badly signed SELF, wrong path, not rebooted) | no log appears at ANY of the four paths, nor under `*main` |
| C2 — `*PSPEMUCFW` is not the right section for Adrenaline | a log appears with SceShell's pid, and none with any other pid |
| C3 — it loads fine and sends fine, but the banner is not drawn over Adrenaline (assumption S2 false) | a log appears with `send=0x00000000` and still nothing on screen |

They separate in a single run by listing the plugin under **`*main`** (SceShell,
which exists and always runs, no argument) **and** under `*PSPEMUCFW` at the same
time.

And the notice's text now carries the pid inside it. That way, if any banner does
appear, **the banner itself says which process it came from** — which is what makes
listing it in two sections at once useful.

An extra advantage of the SceShell instance: it starts with the console, so its shots
4, 5 and 6 (90, 130 and 190 s) fall once you are already inside Adrenaline. If those
are seen, the mechanism works and all that is missing is which process to send from —
a much better result than "nothing appeared".

---

## Second test: total silence, and the suspect is the import table

Not one log. Not in `ux0:data/`, not in `ur0:data/`, not at the root of either
partition, not under `*main` and not under `*PSPEMUCFW`.

What that **rules out**, with evidence:

- The `config.txt` is fine. Reviewed line by line: `*main` and `*PSPEMUCFW` both with
  `ur0:tai/ra_spike_a.suprx`.
- The path is fine. The `.suprx` is in `ur0:tai/`.
- taiHEN reads the right file. `ux0:tai/` has no `config.txt` (only an empty
  `game.txt` and a `kernel.txt`, which taiHEN does **not** read: it only reads
  `config.txt`), so `ur0:tai/config.txt` is the one in charge.
- User plugins work on that console: `VitaGrafix.suprx` is under `*ALL` and works.
- The log can no longer fail because of the directory: it does a `mkdir` and falls
  through four paths down to the partition root.

So the plugin **is not running**, it is not that it cannot write.

### The suspect

The `.velf`'s import table:

```
SceIofilemgr  SceLibKernel  SceNotificationUtil
SceNotificationUtilBgApp  SceSysmodule  SceThreadmgr
```

`SceNotificationUtil` is a **sysmodule**: it is not loaded in a process when taiHEN
injects the plugin at process startup. The loader has to resolve every static import
before starting the module, and an import against a library that is not present makes
the load fail — so `module_start` never runs and nothing is written.

That explains the silence exactly. And it also explains why the reference PoC used
SceShell offsets instead of this clean API: **from an injected plugin you cannot
statically import a sysmodule.**

Note that `sceNotificationUtilBgAppInitialize` made the problem worse without my
noticing: it added an import against `SceNotificationUtilBgApp`, which is a
**different** library from `SceNotificationUtil`.

### Spike A0: the control

`route-a/vita/spike_a0/` imports **only** libraries preloaded into every process:

```
SceIofilemgr  SceLibKernel  SceThreadmgr
```

No `SceSysmodule`, no `SceNotificationUtil`, no notifications. It only writes a log,
to `ra_spike_a0.log` so as not to stomp on A's. Running both at once, the pair is
decisive:

| A0 | A | conclusion |
|---|---|---|
| log | log | the import theory is false, look elsewhere |
| log | nothing | **confirmed**: the sysmodule import prevents loading |
| nothing | nothing | the problem is upstream of both: the SELF, or the firmware |

### If it is confirmed, the way out

Load the sysmodule at runtime and resolve the function **dynamically**, with
`taiGetModuleExportFunc()`. That needs `taihen.h` and `libtaihen_stub.a`, which do
not come with a stock VitaSDK install — but taiHEN's `exports.yml` is in the
references and `vita-libs-gen` is in the toolchain, so the stub can be generated. A
route verified as available, not as working.

---

## CONFIRMED: it was the sysmodule import

`ra_spike_a0.log` appeared, and it says this:

```
---- module_start, pid=0x0001196D ----     SceShell (*main), from boot
---- module_start, pid=0x000C262B ----     another process, ~100 s later
---- module_start, pid=0x000B2397 ----     Adrenaline (*PSPEMUCFW)
log path resolved to ux0:data/ra_spike_a0.log
```

Three processes loaded it. The one with pid `0x000B2397` starts ~100 s after SceShell
and runs for 90 s: that is Adrenaline. Spike A, identical except for importing
`SceNotificationUtil` and `SceNotificationUtilBgApp`, left no trace at any of the four
paths or in any process.

**Ruled out, with evidence rather than by argument:** the SELF is properly signed,
`vita_create_self ... UNSAFE` is correct, the `config.txt` is fine, `*PSPEMUCFW` is
the right section for Adrenaline, and taiHEN loads user plugins without trouble on
this console.

**Established:** a plugin injected by taiHEN **cannot statically import a
sysmodule**. The loader resolves every import before starting the module, and
`SceNotificationUtil` is not in the process at that moment. The load fails and
`module_start` does not run. That turns assumption S3 into a fact, and explains why
the reference PoC fell back on SceShell offsets instead of this API.

### Why taiGetModuleExportFunc is not used

It would be the usual route, but it needs `libtaihen_stub.a`, which does not come with
base VitaSDK. Generating it requires taiHEN's NIDs, and **I checked that they cannot
be derived from the name**: against `vita-headers`' database, the SHA1(name) rule gets
352 right and 8409 wrong. Vita's NIDs are the firmware's real ones, not a hash of the
name. You would have to build the whole of taiHEN so that `vita-elf-export` emitted
them. Route dropped on cost, not on impossibility.

### The solution: separate the two things in time

If the problem is that the library is not loaded **at the moment the imports are
resolved**, it is enough for the code that imports it to be loaded afterwards.

```
ra_spike_a2.suprx     loaded by taiHEN. Imports only preloaded libraries
  |                   (SceIofilemgr, SceLibKernel, SceSysmodule, SceThreadmgr),
  |                   the same class as A0, which we know loads.
  |
  |-- 1. sceSysmoduleLoadModule(SCE_SYSMODULE_NOTIFICATION_UTIL)
  |         puts the library into the process
  |
  '-- 2. sceKernelLoadStartModule("ur0:tai/ra_notify.suprx")
            loads the module that imports it, once it IS available

ra_notify.suprx       NOT listed in config.txt. Imports SceNotificationUtil and
                      fires six numbered notices with the pid in the text.
```

`sceKernelLoadStartModule` is in `SceLibKernel`, which is preloaded, so the loader
cannot fail for that reason either. Documented APIs only, with no dependency on
taiHEN.

Each step is logged with its error code, so if it fails, the log says which of the two
and with what code:

- `0x8002D082` at step 2 → the library is still unresolved, and the whole approach has
  to be rethought.
- `0x80010002` at step 2 → the file is not at the path being looked at.
- Step 2 fine and `ra_notify.log` with `send=0x00000000` but nothing on screen → we
  finally reach the original question, assumption S2.

`ra_spike_a2.suprx` 5700 bytes, `ra_notify.suprx` 5999 bytes, 0 undefined symbols in
both.

---

## SPIKE A PASSED: the native notification works

Six banners on screen. The logs say where it worked and where it did not, which is
more useful than a plain "it worked".

### What worked: from SceShell

`ra_spike_a2.log`, pid `0x00011981` (SceShell, `*main`):

```
sceSysmoduleLoadModule(NOTIFICATION_UTIL) = 0x00000000
sceKernelLoadStartModule("ur0:tai/ra_notify.suprx") = 0x400209D5  status=0x00000000
```

`ra_notify.log`, same pid:

```
shot 1..6  send=0x00000000
```

All six sends fine, and the operator saw all six. **The strategy of separating the
sysmodule's load from the load of the module that imports it, in time, works.** No
taiHEN, only documented APIs.

### What did not work: from Adrenaline's process

Same log, pid `0x0002302F`:

```
sceSysmoduleLoadModule(NOTIFICATION_UTIL) = 0x8002D0F3
sceKernelLoadStartModule(...ur0...) = 0x8002D0F3
sceKernelLoadStartModule(...ux0...) = 0x8002D0F3
```

`0x8002D0F3` is not named in VitaSDK's header, but it falls right after the documented
series `SCE_KERNEL_ERROR_PRELOAD_FAILED` (`0x8002D0F0`), `..._LIBC_FAILED`
(`0x8002D0F1`) and `..._FIOS2_FAILED` (`0x8002D0F2`). It is a *preload* failure: in
that process the application-level module loading machinery is not available.
Consistent with the PSP emulator's process being a special process rather than a
normal app.

(A third pid, `0x00013725`, wrote its `module_start` and its "waiting 20s" and never
reappeared: a short-lived process that died before the 20 seconds were up.)

### Why that blocks nothing, and in fact settles the architecture well

Route A's design was never to notify from inside Adrenaline. It was:

```
the PSP plugin detects the unlock
        |
        v  (file channel, crossing the sandbox -- Spike B)
        |
Vita-side notifier  --->  sceNotificationUtilSendNotification
```

Adrenaline's process being unable to load the sysmodule only decides **who hosts the
notifier: SceShell**. Which is also the right choice for other reasons: it is the
process that owns the interface, it is always alive, and it does not die when you exit
the game.

Assumptions S1, S3 and S4 are resolved:

| | |
|---|---|
| S1 | `sceNotificationUtilSendNotification` works **without** `BgAppInitialize`: all six sends returned 0 and the retry was never reached |
| S3 | taiHEN loads user plugins into the expected processes — but **it cannot statically import a sysmodule**, and that is the real constraint |
| S4 | the 0x410 buffer is accepted and produces a visible banner |

### What is still open

**S2, the original question**: is the banner drawn **over Adrenaline in the
foreground**? All six were seen, but what the console was doing during each one is
still unknown. The shots fall at ~25, 40, 60, 90, 130 and 180 s from boot, and
starting Adrenaline and entering a game takes on the order of 60 s, so the later ones
should have fallen inside the game. Still to be confirmed.

**The subtitle**: shot 3 wrote text at index 0 and a subtitle at `0x40`. If it came
out in two lines, the conjectured layout of the 0x410 buffer is confirmed and an
achievement notice can carry "Achievement unlocked" and the name on separate lines.

---

## S2 confirmed: the banner is drawn over the game

The operator's answer about the six-notice run:

> Notice 1 appeared in the Vita's main menu, after rebooting the console. The other 5
> appeared with Adrenaline already running, inside Mega Man Powered Up.

That is exactly assumption S2, and it was the question that justified the whole spike.
**A native banner sent from SceShell is drawn over a PSP game running in Adrenaline in
the foreground.**

It also fits the timings: the shots fall at ~25, 40, 60, 90, 130 and 180 s from boot,
and getting from a reboot to inside a game takes on the order of a minute. The first
one fell before, the next five after.

### Spike A is closed

| | |
|---|---|
| does it fire? | yes, `send=0x00000000` six out of six |
| is it visible in-game? | **yes, five out of six** |
| do they queue until you exit? | no: they appeared right then |
| from where? | **SceShell** (`*main`). Adrenaline's process cannot |
| is taiHEN needed? | no. Only documented APIs |
| is `BgAppInitialize` needed? | no |

### The only thing left of S4: the subtitle

The operator thinks they remember two lines in notice 3, but is not sure. **It is not
recorded as confirmed.** Confirming it costs zero extra runs: the first time Spike B's
notifier sends banners, the first two will be an A/B pair — one with a subtitle and
one without, back to back — and comparing two shapes on screen does not depend on
memory.

---

## Spike B built: the PSP → Vita channel

Both ends work. This is the cable.

```
the PSP plugin detects       <- phase 3, it knows how to read the game's memory
      |
      v  src/mailbox.c  ->  ms0:/RA/MAILBOX.TXT
      |
      v  ra_notify      <-  <ms_location>/RA/MAILBOX.TXT, polled every 1 s
      |
notifier in SceShell         <- Spike A, verified
```

### PSP side: `src/mailbox.c`

It only appends, never truncates. The `'\n'` goes in the **same** `sceIoWrite` call as
the text: writing it separately would leave a window in which the Vita reader sees an
unterminated line. That does not make the write atomic at the filesystem level, but it
narrows the window to a single call.

Not truncating from the PSP is deliberate: truncation goes through `msfs.c`'s
`__TRUNC__` path, which is still unverified. If the mailbox has to be emptied, the
Vita side does it, where it is an ordinary native `sceIoOpen`.

The directory comes from the log path the logger has already resolved by probing
`ms0:` and `ef0:`, so the mailbox always ends up on the same device as the log and
there is no second probe that could disagree.

New keys: `mailbox` (off by default) and `mailbox_test_ms`.

### Vita side: `ra_notify` starts watching the mailbox

- **It tries all five paths**, not just `ux0:`. `getPspemuMemoryStickLocation()`
  returns `ux0`, `ur0`, `imc0`, `xmc0` or `uma0` depending on a setting in
  Adrenaline's menu, and I would have missed that without reading the code.
- **It starts from the end of the file.** The mailbox survives between sessions
  because the PSP only appends; reading from zero would replay every event of earlier
  sessions as notifications.
- **It only consumes `'\n'`-terminated lines.** Whatever is left half-written is kept
  for the next round **and counted**. That counter is the atomicity measurement Spike
  B has to produce.
- It handles the file shrinking (somebody truncated it underneath): it re-anchors to
  the end instead of reading garbage.
- A budget of 24 banners, so that a long burst does not become a hundred consecutive
  notifications.

### The subtitle's A/B pair, for free

The first two banners are `"A: ONE LINE"` and, six seconds later, `"B: TWO LINES"` +
a subtitle. Back to back with nothing in between. Comparing two shapes on screen one
after the other does not depend on remembering what the one three minutes ago looked
like, which is what left S4 unclosed last time.

### Status

`ra_psp.prx` 31354 bytes, `ra_notify.suprx` 6910 bytes, `ra_spike_a2.suprx`
unchanged. 0 undefined symbols in all three, 0 compiler warnings, host tests green —
including two new cases for `ra_append_str` and `ra_append_u32`, the helpers that
compose the mailbox's lines without `snprintf`.

Untested on the console.

---

## The subtitle does not exist, and a mistake of mine that cost a run

### The negative: one line, not two

The A/B pair worked as a test and gave a **no**. Both banners came out, and B — the
one with text at index 0 and a subtitle at `0x40` — appeared with **a single line**,
the main text's.

So the conjecture by analogy with the `Progress` structs was false. That the buffer
must be 0x410 bytes does not imply it has the layout
`text[0x3F] + sep + subText[0x3F] + sep` inside.
**`sceNotificationUtilSendNotification` gives one line.** The bytes from `0x40`
onwards are either ignored, or they are not that.

Design consequence: an achievement notice has **one line**. The achievement's name and
its context have to fit in a single string of up to 63 characters, or two banners have
to be sent. It is not a problem, but it conditions the format and it is worth knowing
before designing it.

This is exactly what the A/B pair was for: turning "something tells me it was two
lines" into a datum.

### The mistake: `log_reset 1` in Spike B's config

I wrote in `src/mailbox.h`, in the same commit:

> *Do not truncate from the PSP: truncation goes through `msfs.c`'s `__TRUNC__` path,
> which is unverified.*

And I put `log_reset 1` in `docs/devlog/configs/spike-b-mailbox.txt`, which makes the
**logger** truncate from the PSP side. I contradicted my own warning, in my own file.

One cause, three symptoms:

```
log_reset 1  ->  ra_log_flush() opens with PSP_O_TRUNC
             ->  if that path fails, fd < 0
             ->  g_have_path = 0, and the next flush retries the same thing
             ->  the log is never written           <- symptom 1
             ->  ra_log_path() returns ""
             ->  ra_mailbox_open("") fails          <- symptom 2: no mailbox
             ->  ra_notify finds nothing            <- symptom 3: zero banners in-game
```

### Two fixes, so it does not depend on remembering

**Truncation is a convenience, never a requirement.** If the `PSP_O_TRUNC` fails, the
logger appends and says so in the log (`ra_log_reset_failed()`). A log that cannot be
emptied is still a log. Before, the failure was permanent: `g_reset_pending` stayed
set and retried the same failing open on every flush.

**The mailbox no longer depends on the log.** If the logger has not resolved a path,
the mailbox probes `ms0:` and `ef0:` on its own, trying to actually create the file
rather than probing the directory (opening a directory as a file fails even when the
device is mounted). Chaining the two meant a log failure took the whole channel down
with it, which is a far worse failure mode than having no log.

Incidentally, the "truncate failed" message is **not** written from inside
`ra_log_flush()`: `ra_log_write()` calls `ra_log_flush()` when the buffer is full, and
that would have been recursion. A flag is stored and `main.c` reports it.

---

## Theory refuted, and giving up on asking

With `log_reset 0` the PSP side **still writes nothing**: neither
`ms0:/RA/logs/RA_PSP.LOG` nor the mailbox. So the truncation explanation was false.
The fixes it brought still stand — a log that cannot be emptied should still be a log,
and the mailbox should not die with it — but they were not the cause.

What was established, and it is clean:

`ra_notify.log`:
```
send=0x00000000 "RA-PSP notifier alive"
t=30s ... t=180s: still no mailbox at any of the 5 paths
```

**The Vita side works.** It loads, it notifies, and it probes the five possible memory
stick locations for three minutes without finding anything. The failure is entirely on
the PSP side, and it is upstream of the mailbox: not even its own log appears.

### Instead of a fourth theory, a sweep

I am three explanations in, one of them refuted. Guessing on costs a hardware run each
time. And there is a much better route I was not using:

**SceShell sees the whole filesystem**, including `<ms_location>/`, which is what the
PSP calls `ms0:`. So the Vita side can check for itself what is on the PSP side,
without anyone navigating folders or remembering what they copied.

`ra_notify` now does a one-off sweep at startup. For each of the five possible roots:

```
<ms>/seplugins/ra_psp.prx      exists? size?
<ms>/seplugins/RA_PSP.TXT      exists? size?
<ms>/seplugins/game.txt        exists? size?
<ms>/RA_PSP.LOG                exists? size?
<ms>/RA/MAILBOX.TXT            exists? size?
```

and it **dumps `game.txt` whole**, which is tiny and is exactly what decides whether
the PSP plugin loads. "Is the line there, and is it set to 1?" stops being a question.

The `.prx`'s size is the other key datum: if it does not match what was sent, the copy
did not arrive, and that explains the silence with no further analysis.

---

## The cause, found by looking instead of theorising

The sweep solved it on its first run:

```
ux0:pspemu: EXISTS
    /seplugins/ra_psp.prx        32026 bytes    <- the new one, matches to the byte
    /seplugins/RA_PSP.TXT        3956 bytes     <- the config is there
    /seplugins/game.txt          DOES NOT EXIST <- the cause
    /RA_PSP.LOG                  DOES NOT EXIST
    /RA/MAILBOX.TXT              DOES NOT EXIST
ur0:pspemu: EXISTS  (empty of all of this)
imc0/xmc0/uma0: do not exist
```

**`game.txt` was missing**, the PSP side's plugin list. Without it Adrenaline's loader
has nothing to load, so `ra_psp.prx` never starts — even though it is copied and is
the right binary.

One single fact explains all three symptoms: no plugin means no log, no log means no
mailbox, and no mailbox means `ra_notify` probes into the void for minutes. And it also
explains why `log_reset 0` changed nothing: **that code never ran.**

Along the way, the sweep answers a question that had been open from the start: this
console's memory stick location is **`ux0:pspemu`**. It is no longer an assumption.

### The lesson, and it is about method

I spent three hardware runs on three theories — one of them refuted — about code that
was never executing. The datum that settled it was available from the first, and it
cost twenty lines of `sceIoGetstat` from a process that already had access to the whole
filesystem.

When something leaves no trace, the first question is not *why is my code failing* but
**whether my code is running**. And when there is a way to look instead of deduce,
looking is cheaper.

This had already happened once, in miniature: Spike A's log did not appear because
`ux0:data/` did not exist, and I confused "does not write" with "does not load". The
same family of error, twice. That is why the sweep stays in `ra_notify` permanently: it
runs once at startup and costs nothing.

---

## SPIKE B PASSED: the channel crosses

PSP side:
```
[RA-PSP] mailbox: ms0:/RA/MAILBOX.TXT
```

Vita side:
```
mailbox found: ux0:pspemu/RA/MAILBOX.TXT (starting at offset 31)
send=0x00000000 "TEST 1 t=15166"   offset  31 -> 46
send=0x00000000 "TEST 2 t=30186"   offset  46 -> 61
send=0x00000000 "TEST 3 t=45216"   offset  61 -> 76
send=0x00000000 "TEST 4 t=60229"   offset  76 -> 91
send=0x00000000 "TEST 5 t=75260"   offset  91 -> 106
t=180s alive, 5 lines in total, 0 partials, 18 banners left
```

And all five banners were seen on screen, with the game running.

| Spike B's question | answer |
|---|---|
| does the file cross the sandbox? | **yes** |
| with what latency? | below the 1 s poll, and **without accumulating lag**: five lines written every 15 s, five consumed at the same rate |
| are split lines read? | **zero across five writes.** The atomicity risk that came out of reading `msfs.c` did not materialise |
| integrity? | the offsets advance by exactly 15 bytes each — `"TEST n t=NNNNN\n"` — with no jumps and no lost bytes |
| where is the memory stick? | `ux0:pspemu`, confirmed by the sweep |

### The bug the number gave away

`(starting at offset 31)`, and `"HELLO ULUS10091 RockmanRockman\n"` is **exactly 31
characters**. The operator saw the `TEST n`s but not the `HELLO`, and the reason is not
that it was lost at random:

The PSP side **creates** the file with its first message inside it. The Vita side
cannot bind to a file that does not exist, so it binds just afterwards — and since it
started from the end so as not to replay old sessions, the first message is always
behind the starting point. **The first event is always lost.** In real use, that first
event would be an unlocked achievement.

Fixed by inverting the race instead of losing it: SceShell starts long before
Adrenaline, so the Vita side **creates the mailbox empty at startup** and binds at
offset 0. From then on everything the PSP writes is new by construction.

Truncating from this side is safe — it is an ordinary native Vita `sceIoOpen`. What is
still unverified is truncating from the PSP side (`msfs.c`'s `__TRUNC__`), and that is
why the division of responsibility stands: **the PSP only appends, the Vita empties.**
The mailbox is a live channel, not a record; the history is kept by the PSP's log.

### Route A's status

Both ends and the cable, verified on hardware:

```
the PSP plugin reads the game's memory   phase 3, 15 addresses from a real set
      |
      v  ms0:/RA/MAILBOX.TXT  ->  ux0:pspemu/RA/MAILBOX.TXT     Spike B
      |
notifier in SceShell  ->  a native banner over the game          Spike A
```

What is left is no longer spikes, it is building: replacing the `TEST n` lines with
real unlock events.

---

## ROUTE A COMPLETE: both spikes passed

Final run, with the first-message fix:

```
mailbox created empty: ux0:pspemu/RA/MAILBOX.TXT (offset 0)
send=0x00000000 "HELLO ULUS10091 RockmanRockman"   offset   0 -> 31
send=0x00000000 "TEST 1 t=15168"                            -> 46
send=0x00000000 "TEST 2 t=30184"                            -> 61
send=0x00000000 "TEST 3 t=45215"                            -> 76
send=0x00000000 "TEST 4 t=60230"                            -> 91
send=0x00000000 "TEST 5 t=75262"                            -> 106
send=0x00000000 "TEST 6 t=90277"                            -> 121
send=0x00000000 "TEST 7 t=105308"                           -> 137
t=180s alive, 8 lines in total, 0 partials, 15 banners left
```

`MAILBOX.TXT` matches what was consumed byte for byte. The `HELLO` appears: the race is
won instead of lost.

### The chain, verified end to end on hardware

```
the PSP plugin reads the game's memory    phase 3: 15 addresses from a real
        |                                 RetroAchievements set, none failed
        v
ms0:/RA/MAILBOX.TXT                       Spike B: crosses the sandbox, 0 partials,
        |                                 sub-1 s latency, no accumulated lag
        v
ux0:pspemu/RA/MAILBOX.TXT
        |
        v
notifier in SceShell                      Spike A: a native banner drawn OVER a
        |                                 PSP game in the foreground
        v
banner on screen
```

### Everything that was established, and how

| fact | how it was learned |
|---|---|
| The native banner is drawn over Adrenaline in the foreground | 5 of 6 notices seen inside Mega Man |
| It has to be sent from **SceShell**, not from Adrenaline | Adrenaline's process cannot load the sysmodule: `0x8002D0F3`, a preload failure |
| A taiHEN plugin **cannot statically import a sysmodule** | Spike A0 (without that import) loaded in three processes; Spike A loaded in none |
| The way out is to load the sysmodule and **then** the module that imports it | `sceSysmoduleLoadModule` + `sceKernelLoadStartModule`, documented APIs only, no taiHEN |
| The notice is **one line** | the A/B pair: the one with a subtitle came out with a single line |
| The file channel crosses the sandbox | 8 lines, 8 banners |
| Atomicity was **not** a problem | 0 partial reads; the `'\n'` in the same write is enough |
| The memory stick is at `ux0:pspemu` | an `sceIoGetstat` sweep from SceShell |
| `BgAppInitialize` is not needed | every send returned 0 without calling it |

All five assumptions S1–S5 are resolved. None was left as "probably".

### What comes next is no longer a spike

Replacing the `TEST n` lines with real events: wiring the `ra_watch_poll()` that already
detects changes in the game's memory to the `ra_mailbox_send()` that already crosses to
the Vita side. Both pieces work separately and on hardware; what is missing is the line
that joins them.

---

## The real events, run on hardware

A watch can carry a fourth `notify` token in the config, and then its change does not
only go to the log: it goes to the mailbox and comes out as a banner.

```
watch_ra 0x00af6af8 1 health notify
```

Run of 22 Aug on Mega Man, ~100 s played, one death.

### What went right

`MAILBOX.TXT` and `ra_notify.log` match **line by line, byte by byte**: 16 written, 16
consumed, final offset 263, **0 partial reads**, all 16 `send=0x00000000`. The channel
lost and corrupted nothing, and the `HELLO` arrived first, so the fix of creating the
mailbox empty at startup held.

And the addresses behaved causally, with the player watching it on screen:

| action | memory | RA note |
|---|---|---|
| main menu | `stage_id 0 -> 33` | `21 = Main Menu` ✓ |
| stage select | `stage_id 33 -> 34` | `22 = Stage Select` ✓ |
| entering Cut Man | `stage_id 34 -> 1` | `01 = Cut Man (New Style)` ✓ |
| starting the stage | `health 0 -> 28` | 14 hearts × 2 ✓ |
| each hit | exactly `-2`, 13 times | ✓ |
| dying | `health 2 -> 0`, `player_status 1 -> 3` | `03 = Dead` ✓ |
| respawning | `health 0 -> 28`, `lives 2 -> 1` | ✓ |

`player_status` and the drop in `lives` are **new** confirmations the R1b run had not
managed. `text_word0_control` did not move in 100 s.

### The bug it exposed, which is what the run was really worth

Of 24 candidate events, 15 came out and 9 were discarded. Those 9 were not a random
sample:

| watch | changes | banners | discarded |
|---|---|---|---|
| `health` | 16 | 10 | 6 |
| `stage_id` | 3 | 3 | 0 |
| `lives` | 2 | 1 | 1 ← the death one |
| `player_status` | 3 | **0** | **3** |

The cause, verbatim from the console's log:

```
t=93632 health        2 -> 0
t=93632 player_status 1 -> 3
t=93642 notify player_status discarded (10 ms since the last one, minimum 3000)
```

Both change on the same poll, `health` comes earlier in the list, it takes the 3 s
slot, and the death is lost by 10 ms. The same at `t=47147` and `t=98200`.

**A global brake makes the noisiest watch systematically kill the rarest ones.**
Exactly the wrong way round, and worse still for achievements: the instant an
achievement fires almost always coincides with some counter moving.

With an aggravating factor I did not see while writing it: the discard was
**permanent**. The watch updates its last value as soon as the notice returns, so the
event was never retried. "Discarded" did not mean "later", it meant "lost".

A second finding, smaller but real: the Vita side had its own cap of 24 banners and **7**
were left at 180 s. That was the constraint actually in charge, and from the PSP's log
it is invisible — the PSP side believed it had budget to spare while the banners were
being switched off from the other end.

*(A useful loose datum: the `10 ms` / `12 ms` in the discards are what a mailbox write
costs, `sceIoWrite` over KERMIT down to the Vita's filesystem.)*

### The fix: `src/notify.c`

All the policy was pulled out of `main.c` into a module of its own that **does not
include `<pspkernel.h>`**, so it can be tested on the host. Time comes in as a
parameter and output goes out through a function pointer.

| before | now |
|---|---|
| one global clock | a clock **per label** (`notify_min_ms`) |
| — | a short gap between any two banners (`notify_gap_ms`, 800 ms) |
| what does not fit is lost | what does not fit is **kept** and comes out later |
| — | repeated changes are **merged**: 28→26→24 comes out as `health 28 -> 24` |
| — | among pending ones, **the longest-waiting** wins |
| a write failure loses the notice | it is retried at the next gap |
| Vita cap 24 (the one in charge) | Vita cap 500 (a relief valve), the policy lives on the PSP |

Twelve host tests, and **verified by mutation**: putting the global clock back drops 14
assertions; not keeping the old value in a merge, 4; losing the event on a send failure,
3; using signed subtraction, 2.

`test_notify_real_death()` reproduces the console's sequence with its literal numbers
and requires all five changes to come out.

A methodological note on that last mutation: the first version of the clock-wrap test
used `0xFFFFF000` and **passed with both signed and unsigned subtraction**, i.e. it
checked nothing. `elapsed_ms()` does not get there: the microsecond subtraction is u32,
so it wraps at 4,294,967 ms. With the real values the test does discriminate, and what
was at stake was 71 minutes without a single banner after each wrap. A test that passes
with broken code is worse than not having it, and mutation is the only thing that gives
it away.

### The fix, verified on hardware

Run of 22 Aug, same session: Cut Man, one death.

`MAILBOX.TXT` and `ra_notify.log`: 24 lines written, 24 consumed, offset 403, **0
partial reads**, all 24 `send=0x00000000`. Byte for byte again.

**The accounting balances exactly:**

| watch | changes in the log | banners | merges |
|---|---|---|---|
| `health` | 17 | 15 | 2 |
| `stage_id` | 3 | 3 | 0 |
| `lives` | 2 | 2 | 0 |
| `player_status` | 3 | 3 | 0 |
| **total** | **25** | **23** | **2** |

25 − 2 = 23. And the heartbeat confirms it from inside: `lost=0`. **No event was
lost.** Before: 24 candidates, 15 banners, 9 lost including all three
`player_status` ones.

The death sequence, which was the acceptance criterion, came out whole:

```
player_status 1 -> 3      <- the death
health 2 -> 0
lives 2 -> 1
health 0 -> 28
player_status 3 -> 1      <- the respawn
```

**The merging worked, and it can be checked without taking the counter on trust.** The
PSP's log records `health` dropping two at a time:

```
20 -> 18    18 -> 16          10 -> 8    8 -> 6
```

and in the mailbox each pair appears as **a single line**:

```
health 20 -> 16             health 10 -> 6
```

Two merged pairs, and the heartbeat says `merged=2`. The two pieces of evidence are
independent: one is the channel's contents, the other the internal counter.

**The observed ordering is the one the model predicts.** At `t=93974` `health`, `lives`
and `player_status` all change on the same poll, all three with their window open and
the same time in the queue; they come out in slot order — `lives`, `health`,
`player_status` — which is the order in which they were first seen. That is not a lucky
coincidence: it is the tie-breaking rule doing what it says.

And the Vita's cap: 475 of 500 at the end. With the old 24 it would have run out
exactly on this run's last line.

### What is still unchecked

- `character` and `selected_char_low` are still unexercised. `current_mode`,
  `difficulty` and `score` were settled in R1c — and `difficulty` produced a value the
  set's note does not cover. See
  [`docs/devlog/08-r1c-ambiguous-addresses.md`](08-r1c-ambiguous-addresses.md).
- `watch.c`'s sweep suppression still has no host test; it would need the memory reader
  behind a function pointer, the same way it was done with `notify.c`.
- The mailbox grows without limit (403 bytes in 105 s). It is not a problem yet and the
  PSP side deliberately does not truncate it — `msfs.c`'s `__TRUNC__` path is still
  unverified — but in a session of hours it will need looking at.

### A feature, not a defect

The death's five banners take ~5 s to file past, because one comes out every 800 ms.
For a burst of counters that is right: they are readable. For achievements it does not
even apply, because an unlock is **one** event.

---

## The notification ceiling is PER PROCESS (24 Aug 2026)

The finding that closes Route A. Receiving from the network breaks
`sceNotificationUtilSendNotification` (`0x80106301`) until the Vita is rebooted, and
the three functions that exist to repair it were all tried and all failed (reloading
the sysmodule, `BgAppInitialize`, `CleanHistory`).

Everything measured up to now was **SceShell receiving**:

| bytes | when | banners |
|---|---|---|
| 128 (8×16) | in-game | intact |
| 256 | in-game | **dead** |
| 2954 (3 tx) | at startup | intact |
| 20842 (gzip) | at startup | **dead** |
| 225884 | at startup / in-game | **dead** |

None of them said anything about **another** process, and that was where the way out
was. Verified:

```
ra_adren.log   [adren] sceSysmoduleLoadModule(NET) = 0x00000000     pid=0x000927A1
ra_fetch.log   [net] download: HTTP 200, wrote 20827 bytes          (Adrenaline)
ra_notify.log  [notify] send=0x00000000 "RA: achievements downloaded"  pid=0x00011979
               [notify] send=0x00000000 "Unlocked: Ach! You Followed Me?!"
               [api]    awardachievement 172692 -> HTTP 200          (SceShell)
```

One process downloaded 20827 bytes and the other carried on notifying with `send=0` —
the achievement's banner with the game running included. **The damage is local to the
process that receives.**

Design consequence: whatever reads a lot lives in Adrenaline's process (`ra_fetch`,
loaded by `ra_adren` from `*PSPEMUCFW`), and SceShell keeps `ra_notify`, which only
reads 16-byte headers.

### And a nuance that confirms the earlier finding

`NET` does load under `*PSPEMUCFW` (`0x00000000`); `NOTIFICATION_UTIL` still gives
`0x8002D0F3` in that same process. So assumption S3's `0x8002D0F3` is about **that
specific library**, not about the mechanism of loading sysmodules in Adrenaline's
process. Loading libraries there is possible; loading *that* one is not.
