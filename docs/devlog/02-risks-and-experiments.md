# Technical risks and open uncertainties

Each entry follows the same shape: **problem → available evidence → the minimal
experiment that settles it**. Nothing gets built on top of a risk before the risk
is resolved.

---

## R1 — ✅ RESOLVED: mapping an RA address to a PSP address

This was phase 3's blocker. It was settled by reading PPSSPP.

```
psp_address = ra_address + 0x08000000
```

The full evidence, with citations from `PPSSPP Core/RetroAchievements.cpp` and
`Core/MemMap.h`, is in [03-address-mapping.md](03-address-mapping.md).

Implemented in `src/ra_map.c`, as a layer **on top of** `src/memory.c` (which
still knows nothing about RetroAchievements). In `RA_PSP.TXT` you can write
`watch_ra <set_address> <size> <label>` and the plugin does the addition.

---

## R1b — 🔴 OPEN: does PPSSPP's layout match real hardware's?

### Problem

The arithmetic is settled, but that does not guarantee that a set's address
points at the same piece of game data on a real PSP. PPSSPP **emulates** the
firmware's allocator; if the real allocator places a block at a different address
for the same game, the set fails even though the offset is right.

### Available evidence

In favour of them matching: the main ELF loads at a fixed address
(`GAME_TEXT = 0x08804000` in `ARK-4 ark.h`), so `.data` and `.bss` are
deterministic, and that is where the values sets use usually live.

Against: any datum on the dynamic heap depends on the exact order and size of the
allocations that came before it.

**Not verified on any game.**

### Minimal experiment

Detailed in [03-address-mapping.md](03-address-mapping.md#r1b-the-risk-and-how-it-was-closed).
In short: take a known address from a set, verify it in PPSSPP, put it in
`RA_PSP.TXT` with `watch_ra`, trigger the same action on real hardware and
compare. Repeat with several addresses and with a second game.

**Until this experiment has been run, no achievement-evaluation code should be
written.**

---

## R2 — 🟠 Kernel mode: one bad read takes down the system

### Problem

The plugin is a kernel module. An `lw` to an unmapped address does not produce a
segfault: it raises an unhandled exception and the console hangs.

### Evidence

PSPSDK exports no "probe" primitive that tests an address without faulting. I
went through the stubs in `UtilsForKernel.S` (there is `sceKernelDcacheProbe`,
which queries the cache, not the validity of the mapping) and in
`SysMemForKernel.S`.

ARK-4 does solve this elsewhere: `KUBridge` exposes `kuKernelPeekw(void*)`
(`ARK-4/common/include/kubridge.h:150`), but that is for *user code* to read
kernel memory, not a guard against invalid addresses, and it would add a
dependency on `libpspkubridge`.

### Mitigation implemented

Mandatory up-front validation against ranges obtained at runtime
(`ra_mem_valid()`), plus:

- rejection of misaligned 16/32-bit reads (misaligned `lh`/`lw` fault on MIPS),
- a range-overflow check,
- rejection by default of anything that is not `game_visible`,
- an iteration cap and pointer validation while walking the module list.

### Residual risk

If the user partition the kernel reports contained unmapped holes, range
validation would not be enough. **We do not know whether that happens.** The
first boot on hardware will say: the `scan` walks the whole region and, if there
are holes that fault, the system will hang in `ra_scan_prime()`. If that happens,
the right answer is to narrow the scan range to the game module's `data+bss`
(which is mapped by construction), not to widen the validation blindly.

---

## R3 — 🟠 Which module is "the game" is a heuristic

### Problem

We pick as the main module the user module with the lowest `text_addr` in the
user partition. An ARK-4 plugin loaded in **user mode** could sit below the EBOOT
and be picked by mistake.

### Evidence

- `ARK-4 plugin.c` loads plugins with `sceKernelLoadModule` before the game, so
  in principle they occupy lower addresses.
- Our plugin is a kernel one, so it does not interfere with itself.
- `ark.h`'s `GAME_TEXT = 0x08804000` suggests the EBOOT loads at a fixed place,
  but that is an ARK `#define`, not a firmware guarantee.

### Mitigation implemented

The log dumps **the full module list** twice (before and after the game appears),
with name, attributes, `text_addr`, `text_size`, `data_size` and `bss_size`. And
it notes explicitly if the chosen module is not at `0x08804000`.

### Minimal experiment

Boot a game with the plugin and read `RA_PSP.LOG`. If the heuristic fails, the
correct rule can be derived from the real list (filtering by `mod_state`, say, or
by the name `sceKernelInitFileName()` reports).

---

## R4 — 🟡 Cache coherency

### Problem

Do we see the game's writes, or stale cache values?

### Evidence

- The game and the plugin's thread run on the same core (the main Allegrex) and
  share the same data cache. Reads through the **cached** view (`0x088xxxxx`)
  should be coherent with the game's writes with nothing further.
- **An unverified exception:** memory written by the Media Engine (the second
  core, with its own cache) or by DMA. There, incoherency really could occur.

### Mitigation implemented

`cache_sync` in the config file. When it is on,
`sceKernelDcacheWritebackInvalidateRange()` is called over the range before
reading. **Off by default**, because invalidating somebody else's cache has a
cost and, if the hypothesis above is right, it is unnecessary.

### Minimal experiment

Run the same game and the same action twice, with `cache_sync 0` and
`cache_sync 1`, and compare whether it detects the same changes. If they are
identical, the hypothesis is confirmed and it can stay off permanently.

---

## R5 — 🟡 The log has to survive the game closing

### Problem

Returning to the XMB makes the PSP restart the entire kernel. An open file
descriptor with buffered data is lost.

### Mitigation implemented

- A RAM buffer plus a full `open`/`write`/`close` cycle on every flush. The file
  is never held open.
- An immediate flush whenever a change is detected, plus a periodic one
  (`flush_ms`, 2 s by default).
- The Memory Stick is not mounted when the plugin starts, so writes accumulate in
  RAM and opening is retried for up to 30 s; bytes dropped to overflow are
  counted and reported.
- If the device disappears midway (USB mode, card removed), it is re-probed on
  the next flush.

### Residual risk

A hard hang between two flushes loses up to `flush_ms` of log. Acceptable for
this phase.

---

## R6 — ✅ RESOLVED: the PRX compiles and links

A toolchain was obtained in the development environment: GitHub's release assets
**can** be downloaded (only the HTML page and `api.github.com` are blocked), and
`git ls-remote --tags` substitutes for the API when discovering the tag.

```sh
git ls-remote --tags https://github.com/pspdev/pspdev.git   # -> v20260801
curl -L -o pspdev.tar.gz \
  https://github.com/pspdev/pspdev/releases/download/v20260801/pspdev-ubuntu-latest-x86_64.tar.gz
```

Result with psp-gcc 15.2.0: **0 errors, 0 warnings**, a 26698-byte `ra_psp.prx`,
0 undefined symbols, attribute `0x1006`, name `ra_psp`, and it imports exactly
the six kernel libraries planned.

### What the real link exposed and the host check did not

| Finding | Impact |
|---|---|
| `u32` is `long unsigned int` under psp-gcc | 62 `-Wformat` warnings; resolved with `RA_PRIX32`/`RA_PRIu32` macros |
| this newlib's `PRIX32` expands to nothing | which is why the macros are our own |
| `va_list *` is not portable | the formatter's helper became a macro |

### What is still unverified

Compiling is not working. Behaviour on hardware is still 0 % verified: R2 (an
invalid read in kernel mode), R3 (the module heuristic) and R4 (cache coherency)
can only be closed with the console in hand.

---

## R7 — 🟢 EBOOT.PBP games with no `disc0:`

`PARAM.SFO` lives inside the PBP container, which this reader does not unpack, so
`disc_id` will go unresolved for homebrew and some PSN titles. It does not block
phase 1 (the game module is detected either way). It gets solved later by
unpacking the PBP or by using ARK-4's `sctrlGetInitPARAM`.

---

## R8 — 🟢 Reuse on the PS Vita / Adrenaline

Deliberately not investigated in this phase. Noted so it is not lost: Adrenaline
runs a real PSP environment under the Vita's hypervisor, and ARK-4 already
accounts for the Vita (`ark.h` defines `FLASH_SONY 0x8B000000` and
`VITA_FLASH_SIZE`, both Vita-specific). That suggests the same PRX is reusable,
but it **has not been verified** and must not be taken for granted.
