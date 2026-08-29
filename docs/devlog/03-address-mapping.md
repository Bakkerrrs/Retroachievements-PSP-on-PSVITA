# Mapping a RetroAchievements address to a real PSP address

**Status: RESOLVED. The arithmetic was settled from PPSSPP's code; layout
equivalence was verified on hardware on 22 August 2026 with 15 addresses from the
Mega Man: Powered Up set. Not one contradicted its note. The full result, with
the evidence, is in [`07-r1b-resolved.md`](07-r1b-resolved.md).**

This was risk R1, phase 3's blocker. It was settled by reading PPSSPP's code, not
by assuming.

---

## The mapping

```
psp_address = ra_address + 0x08000000
```

An addition. No per-game component, no tables, no calibration.

### Evidence

`PPSSPP Core/RetroAchievements.cpp:174`:

```c
#define PSP_MEMORY_OFFSET 0x08000000
```

`PPSSPP Core/RetroAchievements.cpp:272`, the callback PPSSPP passes to
`rc_client_create()`:

```c
static uint32_t read_memory_callback(uint32_t address, uint8_t *buffer,
                                     uint32_t num_bytes, rc_client_t *client) {
    // Achievements are traditionally defined relative to the base of main memory
    // of the emulated console. This is some kind of RetroArch-related legacy.
    // In the PSP's case, this is simply a straight offset of 0x08000000.
    const uint32_t realAddress = address + PSP_MEMORY_OFFSET;

    if (!Memory::IsValidRange(realAddress, num_bytes)) {
        Achievements::g_stats.badMemoryAccessCount++;
        ...
        return 0;
    }

    Memory::MemcpyUnchecked(buffer, realAddress, num_bytes);
    return num_bytes;
}
```

Where the callback is registered, `Core/RetroAchievements.cpp:659`:

```c
g_rcClient = rc_client_create(read_memory_callback, server_call_callback);
```

Cross-confirmation: RAIntegration's write handler
(`Core/RetroAchievements.cpp:257`) uses exactly the same conversion and its
comment names it: `// convert_retroachievements_address_to_real_address`.

Note as well that the callback's signature

```c
uint32_t (uint32_t address, uint8_t *buffer, uint32_t num_bytes, rc_client_t *)
```

is the same one we gave `ra_mem_read()` in `src/memory.h`, so the adapter for
`rc_client` will be literally one address translation plus one call.

---

## What window PPSSPP considers valid

`PPSSPP Core/MemMap.h`, `IsValidAddress()` / `MaxSizeAtAddress()`:

| Region | Condition | Size |
|---|---|---|
| Main RAM | `(addr & 0x3E000000) == 0x08000000` | `g_MemorySize` from `0x08000000` |
| VRAM | `(addr & 0x3F800000) == 0x04000000` | up to `0x04800000`, without the kernel flag |
| Scratchpad | `(addr & 0xBFFFC000) == 0x00010000` | 16 KB |

with `RAM_NORMAL_SIZE = 0x02000000` (32 MB) and `RAM_DOUBLE_SIZE` (64 MB) for
Slim models and remastered games (`Core/MemMap.h:77`).

`constexpr u32 PSP_GetKernelMemoryBase() { return 0x08000000; }` — that is,
PPSSPP models main RAM as a single block starting at `0x08000000` and **does not
distinguish the kernel partition from the user partition**.

### Practical consequences

1. **VRAM and the scratchpad are unreachable from an RA set.** The callback
   always adds `0x08000000`, so reaching `0x04000000` would require an RA address
   that overflows. PSP sets address main RAM only.

2. **RA addresses below `0x00800000` land in the kernel partition** on real
   hardware (`0x08000000`-`0x087FFFFF`). PPSSPP accepts them without comment; the
   plugin rejects them by default, because they are not game memory. If some real
   set used them, it would show up in the log as a rejected read — which is
   exactly the signal we want, not a silent failure.

3. **The useful RA window on a real PSP is `0x00800000`-`0x01FFFFFF`** (the 24 MB
   user partition). The plugin computes it and writes it to the log at startup,
   from the partition queried at runtime, not from a literal.

---

## R1b: the risk, and how it was closed

The arithmetic is right. The open question is a different one:

> Does an address from an RA set point at the same piece of game data on real
> hardware as it does under PPSSPP?

PPSSPP **emulates** the firmware's memory allocator; it is not the firmware. If
the real allocator places a heap block at a different address from the one PPSSPP
picks for the same game, the set's addresses would be wrong on real hardware even
though the offset is right.

Arguments for them matching:

- The main ELF loads at a fixed address (`0x08804000` per `ARK-4 ark.h
  GAME_TEXT`), so the game's `.data` and `.bss` are at deterministic addresses.
  Most of the values RA sets use (counters, lives, level state) live there, not on
  the heap.
- PPSSPP reimplements `sceKernelAllocPartitionMemory` with the same partition and
  allocation-mode semantics (`PSP_SMEM_Low`/`High`), precisely in order to be
  compatible.

Arguments against:

- Any datum on the dynamic heap depends on the exact order and size of the
  allocations that came before it. A one-block difference shifts everything.
- ~~We have not verified it on any game.~~ Verified on ULUS10091. And the heap
  turned out to be the qualified case that was feared: correct while the
  allocation exists. See [`07-r1b-resolved.md`](07-r1b-resolved.md).

### Restated after the fourth run on hardware

The original experiment required an address from an RA set. Hardware gave
something better, and it is worth seeing why before getting hold of the set.

Every Extend Extra (ULES00468), plugin v4, a 284-line log. Nine addresses moved.
**All of them are in `.bss`, none on the heap.** The ranges, read from the game's
own `SceModule`:

```
text  0x08804000 - 0x08941657   (0x0013D658)
data  0x08941658 - 0x08BF9AA3   (0x002B844C)
bss   0x08BF9AA4 - 0x09BB6ADF   (0x00FBD03C)
```

That reorders the reasoning. Risk R1b was stated as "the real allocator may place
a block where PPSSPP would not". But `.bss` is **not placed by the allocator**:
the linker places it, at a fixed offset from the module's base, and the base is
`0x08804000` in both environments. So for `.bss` addresses the determinism
argument is not a hope, it is a consequence of the executable format.

What makes this a better experiment than the original: if a `.bss` address does
**not** match between PPSSPP and hardware, the explanation cannot be "the heap
came out differently". It would be something structural — a different load base,
a different segment size, a different build of the executable — and that has to be
known before writing achievement code, not after.

Candidates, with their full provenance:

| PSP | RA | offset | Values observed |
|---|---|---|---|
| `0x0938CB20` | `0x0138CB20` | `0xB88B20` | `0 → 5 → 0D → 16 → 19` over 834 ms |
| `0x09342DA0` | `0x01342DA0` | `0xB3EDA0` | floats −25.14 → −33.52, ~1.2/280 ms |
| `0x093408B4` | `0x013408B4` | `0xB3C8B4` | `40000000` ↔ `3FFEB852` (2.0f ↔ 1.99f) |

The first is the best: a small integer growing monotonically is what an RA set
would use, and it is the easiest thing to recognise by eye in a memory viewer.

A config ready for this: `docs/devlog/configs/ules00468-r1b.txt`.

### A real set's notes land inside `.bss`

Seventh run on hardware. **Mega Man: Powered Up**, disc ID **ULUS10091**, module
`RockmanRockman`, RetroAchievements ID 3582, 143 achievements, **365 code notes**
written by somebody else using PPSSPP.

Ranges read from the game's own `SceModule`:

```
text  0x08804000 - 0x08A27ABF   2,243,264 bytes
data  0x08A27AC0 - 0x08A6C381     280,770 bytes
bss   0x08A6C382 - 0x08AFB96D     587,244 bytes
```

Crossing that with the 365 notes, converted with `psp = ra + 0x08000000`:

| group | PSP range | segment |
|---|---|---|
| 360 notes | `0x08A6C400` – `0x08AF6FEB` | **`.bss`, all of them** |
| 5 notes | `0x0900009D`, `0x0908009D`, `0x0922036C`, `0x095A0044`, `0x095A008C` | outside the module (heap) |

And how the main group fits `.bss`:

```
starts        126 bytes after the start of bss
ends       18,818 bytes before the end of bss
covers       96.8 % of bss's 587,244 bytes
```

**Why this matters.** The notes were written by someone who does not know this
plugin exists, looking at PPSSPP. Adding `0x08000000` to them lands them inside
the `.bss` segment measured on real hardware, and they fill it almost end to end.
That does not happen to a wrong offset: the notes would scatter across `text`,
across the heap, or outside the user partition — they would not line up with
`.bss` at 96.8 %.

It is still not a value-by-value check — that is what the experiment below is for
— but it is the first evidence for the mapping that does **not** depend on our own
scanner.

**And it yields a prediction that can fail**, which is what separates an
experiment from an illustration:

- `.bss` is placed by the **linker**, at a fixed offset from the module's base,
  and the base is `0x08804000` in both environments → **the 360 `.bss` notes
  should match.**
- the heap depends on the order and size of previous allocations, and PPSSPP
  *reimplements* the allocator rather than running it → **the 5 loose ones may
  not match.**

`docs/devlog/configs/megaman-r1b.txt` watches 14 addresses from the first group
and one from the second, precisely so the second can fail on its own.

An honest note about the control: `text_word0_control` read `0xC48C0044`, which
decodes as `lwc1 $f12, 0x44($a0)` — a valid MIPS instruction, but not the
canonical prologue ULES00468 gave (`0x27BDFFE0` = `addiu $sp, $sp, -32`). Not a
problem, `text_addr` is the segment's base and does not have to be a function's
entry point, but here the control says less than it did in the other game.

### The minimal experiment for R1b

Two independent halves. The first no longer needs the set.

**Half A — does the layout match?** (settles the structural risk)

1. Open Every Extend Extra in PPSSPP.
2. Memory viewer at `0x0938CB20`. Play.
3. Does a small integer counter appear there and grow? Repeat with `0x09342DA0`
   (floats moving smoothly).
4. It matches → a `.bss` address means the same thing in both environments, and
   phase 4 has a floor. It does not match → stop and find out why before going on.

**Half B — does a real set's address work?** (settles the use case)

1. Take **one** address from the game's RA set (visible in the code notes tab of
   the game's page; from this environment the site returns a Cloudflare 403, so it
   has to be pulled out by hand).
2. In PPSSPP: confirm the value, and that it changes with the expected action.
3. On a real PSP: `watch_ra <set_address> <size> <label>` — the plugin does the
   addition and logs both addresses.
4. Trigger the same action and compare the log.
5. Repeat with 3-4 addresses from the same set, then with another game.

Possible outcomes:

- **Everything matches** → phase 4 (offline rcheevos) is viable as it stands.
- **The `.data`/`.bss` ones match and the heap ones fail** → viable with a
  per-set caveat; addresses have to be classified by region.
- **Nothing matches** → the hypothesis has to be revisited before going on; the
  plugin's `scan` is what finds the real address and measures the delta.

~~Until this experiment has been run, **no achievement-evaluation code should be
written**.~~

**Run and passed.** See [`07-r1b-resolved.md`](07-r1b-resolved.md). The result by
group was the one the `.bss` reasoning predicts:

- 10 `.bss` addresses confirmed against their note's documented value.
- 4 `.bss` ones consistent but unexercised (they stayed at `0x00`, which is the
  documented value for what was played).
- 1 heap address correct **while the stage is loaded**, with something else in it
  when it is not — the mapping's only caveat, and the one that has to be
  documented per set.
