# Up-front technical assessment (phases 0-1)

This document answers the six questions raised before any code was written. Every
claim carries its provenance. Where there is no evidence, it says so explicitly.

Sources consulted (cloned and read, not quoted from memory):

- `pspdev/pspsdk` — headers and stubs (`src/kernel/*.h`, `src/kernel/*.S`,
  `src/user/*.h`, `lib/build_prx.mak`).
- `PSP-Archive/ARK-4` — the target CFW (`core/systemctrl/`, `common/include/`,
  `extras/modules/bsod/` as an example of a real plugin).

---

## 1. The right mechanism for building a GAME PRX plugin

### How ARK-4 loads plugins

`ARK-4/core/systemctrl/src/plugin.c`:

```c
// Load and Start Plugin Module
static void startPlugins()
{
    for (int i=0; i<plugins->count; i++){
        char* path = plugins->paths[i];
        int uid = sceKernelLoadModule(path, 0, NULL);
        if (uid >= 0){
            ...
            res = sceKernelStartModule(uid, strlen(path) + 1, path, NULL, NULL);
```

Two direct consequences for our code:

1. It is an ordinary PRX loaded with `sceKernelLoadModule`. **There is no special
   "plugin" API**: `PSP_MODULE_INFO` + `module_start` is enough.
2. `module_start`'s `argp` is **the plugin's own path**. We use it to find the
   config file next to the `.prx`.

### Registering the plugin

`ProcessConfigFile` reads `PLUGINS.TXT`, in the format `runlevel, path, on|off`.
Locations (in order), from `LoadPlugins()`:

1. `<ARK path>/PLUGINS.TXT`
2. `ms0:/SEPLUGINS/PLUGINS.TXT`
3. `ef0:/SEPLUGINS/PLUGINS.TXT` (PSP Go)
4. `flash0:/...`

`matchingRunlevel()` accepts, as a runlevel, `all`/`always`, `vsh`/`xmb`,
`pops`/`ps1`/`psx`, `umd`/`psp`/`umdemu`/`game`, `homebrew`/`app`, a full path,
or **one specific game ID** (`isGameId()`), which will be very useful later for
loading only on games that have a RetroAchievements set.

For us: `game, ms0:/SEPLUGINS/ra_psp.prx, on`.

### Build

From `pspsdk/lib/build_prx.mak`:

```make
LDFLAGS := ... -Wl,-q,-T$(PSPSDK)/lib/linkfile.prx -nostartfiles ...
ifeq ($(USE_KERNEL_LIBS),1)
LIBS := -nostdlib $(LIBS) -lpspdebug -lpspdisplay_driver -lpspctrl_driver \
        -lpspmodinfo -lpspsdk -lpspkernel
%.prx: %.elf
	psp-prxgen $< $@
%.c: %.exp
	psp-build-exports -b $< > $@
```

`build_prx.mak` does **not** add `exports.o` to `OBJS` for you; it has to be
listed by hand (as ARK-4 does in `extras/modules/bsod/kernel/Makefile`). Our
`src/Makefile` does that.

**Important:** `-nostdlib` means there is no newlib. See §3 of
[02-risks-and-experiments.md](02-risks-and-experiments.md) for why the log's
formatter is hand-written.

---

## 2. ⚠️ The plugin starts BEFORE the game

This is phase 1's most important architectural constraint, and it conditions the
whole design.

`ARK-4/core/systemctrl/src/loadercore.c`, inside the `sceKernelStartModule` hook
during boot:

```c
    // load plugins before starting mediasync
    if (!pluginLoaded && strcmp(modname, "sceMediaSync") == 0)
    {
        loadXmbControl();
        LoadPlugins();
        pluginLoaded = 1;
    }
```

`sceMediaSync` is a kernel module that starts during boot. At the moment our
`module_start` runs:

- The game's EBOOT is **not loaded**.
- The Memory Stick is **not mounted** (`ms0:/` cannot be opened).
- `disc0:` may not be available yet.

That is why `module_start` only creates a thread and returns. All the real work
(waiting for the game module, opening the log, reading memory) happens in that
thread, with retries. Any design that assumes "there is already a game by
`module_start`" is wrong.

---

## 3. Permissions and context with respect to the game's memory

### The PSP has a single address space

There is no POSIX-style per-process isolation. The game, the system modules and
the plugins share the same address map. Reading the game's memory is, literally,
dereferencing a pointer — as long as the privilege mode allows it.

### We chose kernel mode (`attribute 0x1006`)

`PSP_MODULE_INFO("ra_psp", 0x1006, 0, 1)` where, per
`pspsdk/src/kernel/psploadcore.h`:

| bit | name | effect |
|---|---|---|
| `0x1000` | `SCE_MODULE_KERNEL` | maximum privilege |
| `0x0002` | `SCE_MODULE_ATTR_EXCLUSIVE_LOAD` | only one instance loaded |
| `0x0004` | `SCE_MODULE_ATTR_EXCLUSIVE_START` | only one instance started |

We deliberately do **not** set `SCE_MODULE_ATTR_CANT_STOP` (`0x0001`), so that
`module_stop()` can flush the log.

Why this choice:

1. **The identification APIs are kernel-only.** Verified stub by stub against
   PSPSDK's `.S` files:

   | function | library | stub |
   |---|---|---|
   | `sceKernelInitApitype` | `InitForKernel` | ✅ `src/kernel/InitForKernel.S` |
   | `sceKernelInitFileName` | `InitForKernel` | ✅ |
   | `sceKernelFindModuleByName` | `LoadCoreForKernel` | ✅ `src/kernel/LoadCoreForKernel.S` |
   | `sceKernelFindModuleByAddress` | `LoadCoreForKernel` | ✅ |
   | `sceKernelQueryMemoryPartitionInfo` | `SysMemForKernel` | ✅ `src/kernel/SysMemForKernel.S` |
   | `sceKernelGetModuleIdListForKernel` | `LoadCoreForKernel` | ❌ **declared in `psploadcore.h` but with NO stub** — cannot be linked, not used |

2. **It does not compete for the game's RAM.** A kernel module lives in partition
   1 (4 MB), not in the 24 MB of user memory the game expects to have whole.

3. **It can read the entire address space.**

**The cost:** in kernel mode a read to an invalid address takes down the whole
system, not just the plugin. PSPSDK exposes no "probe this address without
faulting" primitive. The only defence is validating against ranges obtained at
runtime **before** dereferencing; that is exactly what `ra_mem_valid()` does, and
every read goes through it.

---

## 4. How to identify the running game

Four sources, in order of confidence:

### 4.1 `disc0:/UMD_DATA.BIN` (primary source)

`ARK-4/core/systemctrl/src/gameinfo.c`:

```c
int readGameIdFromDisc(){
    int disc = sceIoOpen("disc0:/UMD_DATA.BIN", PSP_O_RDONLY, 0777);
    if(disc >= 0) {
        sceIoRead(disc, rebootex_config.game_id, 4);       // "ULUS"
        sceIoLseek32(disc, 1, PSP_SEEK_CUR);               // '-'
        sceIoRead(disc, rebootex_config.game_id + 0x4, 5); // "01234"
```

The file starts with `ULUS-01234`. Under ARK-4 the ISO driver (Inferno) emulates
`disc0:`, so this **works for games launched from ISO/CSO too**, not just from a
physical UMD.

### 4.2 `PARAM.SFO` → `DISC_ID` (fallback)

The PSF format is documented by the community, not exposed by PSPSDK. It is
isolated in a single function (`read_disc_id_from_sfo` in `src/game.c`) so that
if it turns out wrong on hardware, only that one place has to be touched.

### 4.3 `sceKernelInitApitype()` + `sceKernelInitFileName()`

They tell us *how* the system booted and from which file. The apitype values are
cross-referenced with the runlevel helpers in `ARK-4 plugin.c` (`isUmdRunlevel`,
`isPopsRunlevel`, `isHomebrewRunlevel`, `isVshRunlevel`).

### 4.4 What exists but we do NOT use yet

- **`sceKernelGetGameInfo()`** — declared in
  `pspsdk/src/kernel/pspsysmem_kernel.h` with the `SceGameInfo` struct
  (`title_id[16]` at offset 68 = `0x44`), but **there is no stub in
  `SysMemForKernel.S`**, so it cannot be linked as is. ARK-4 calls it by NID:
  `SysMemForKernel` `0xEF29061C`, and writes the game id at `gameinfo + 0x44` —
  which independently confirms PSPSDK's struct offset. A stub could be added by
  hand; noted, not done.
- **ARK-4's `sctrlGetInitPARAM("DISC_ID", ...)`**, which solves the EBOOT.PBP
  case (where `PARAM.SFO` lives inside the container). It would mean a hard
  dependency on `libpspsystemctrl_kernel`, and for now we want the PRX
  self-contained.

### 4.5 Identifying the game module

PSPSDK exposes `sceKernelFindModuleByName/ByUID/ByAddress` (stubs confirmed) and
`SceModule` carries a `next` pointer (`psploadcore.h`), so **enumeration is done
by walking the linked list**.

We do not know a priori whether the list is built front-first or back-first, so
we walk from two anchors — `sceSystemMemoryManager` (the first module the kernel
loads) and our own module — and record both counts in the log. It is decided by
the real output, not by an assumption.

The *main module* is chosen as the user module with the lowest `text_addr` inside
the user partition. That is a heuristic; which is why the log dumps the full
module list, so it can be audited.

Reference marker: `ARK-4/common/include/ark.h` defines
`GAME_TEXT (USER_BASE + 0x4000)` = `0x08804000` as the main ELF's load address.
It is used **as a diagnostic only** (if the detected module is not there, that
goes in the log), never as an assumption.

---

## 5. Relevant memory regions

See [01-memory-map.md](01-memory-map.md).

In short: the user partition is queried at runtime with
`sceKernelQueryMemoryPartitionInfo(2, ...)`, precisely because its size changes
with the *highmem* setting on the PSP-2000 and later. ARK-4's values
(`0x08800000`, 24 MB) are used only as a documented fallback.

---

## 6. Technical risks

See [02-risks-and-experiments.md](02-risks-and-experiments.md).

The risk that could invalidate the whole approach is not in phase 1 but in phase
3: **we do not yet know how an address from a RetroAchievements set (defined
against PPSSPP) relates to a physical address on a real PSP**. It is written up
as risk R1, with a minimal experiment to settle it before building anything on
top.
