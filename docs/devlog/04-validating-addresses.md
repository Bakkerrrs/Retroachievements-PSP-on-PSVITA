# How to validate that an address holds the value you expect

The PSP equivalent of the *RAM viewer* used inside nds-bootstrap on the 3DS.

**Short conclusion:** do not build an on-screen viewer. Dump to file on both
sides and diff. It is more powerful for validation, and it drags in no graphics,
no input and no display hooks.

---

## ⚠️ First: the address bases do NOT line up

Three different conventions circulate for the same thing, and confusing them is
the most expensive mistake in this territory.

| Convention | Formula | Evidence |
|---|---|---|
| **RetroAchievements** | `psp = ra + 0x08000000` | `PPSSPP Core/RetroAchievements.cpp:174` |
| **CWCheat / TempAR / NitePR** | `psp = cw + 0x08800000` | `PPSSPP Core/CwCheat.h:62` |
| **Real PSP (this plugin)** | absolute address | — |

`PPSSPP Core/CwCheat.h:62`:

```c
static u32 GetAddress(u32 value) {
    // Returns static address used by ppsspp.
    u32 address = (value + 0x08800000) & 0x3FFFFFFF;
    return address;
}
```

That is:

```
ra = cwcheat + 0x00800000        (8 MB apart)
```

If you find an address with a cheat plugin on the console and compare it against
one from an RA set without converting, you will be 8 MB off and you will conclude
the mapping is wrong when it is not.

The plugin accepts all three forms and does the conversion itself:

```
watch     0x089A3000  4  psp_absolute
watch_ra  0x001A3000  4  from_an_ra_set
watch_rel 0x00001234  4  relative_to_the_game_module
```

and logs the resulting PSP address in each case.

---

## The recommended method: dump and diff

### 1. Real PSP side

In `RA_PSP.TXT`:

```
dump_auto 1
dump_delay_ms 20000
```

The plugin waits 20 s after the game module appears (time enough to reach a
reproducible state: title screen, save loaded), and then dumps the `data+bss`
segment **of the game module itself** to `ms0:/RA_DATABSS_0899C000.BIN`.

That range is game memory by construction — it comes from the `SceModule`, not
from any assumption.

You can also dump explicit ranges:

```
dump    0x08A00000 0x00010000 heap1
dump_ra 0x00200000 0x00010000 from_ra
```

The log records the address, the size, the equivalent RA address and a **32-bit
FNV-1a** of the contents, so you can compare without moving the file:

```
[RA-PSP] dump 'DATABSS': 0x0899C000 + 0x00038000 bytes -> ms0:/RA_DATABSS_0899C000.BIN
[RA-PSP]   RA address of the start: 0x0099C000
[RA-PSP]   fnv1a32=0x3B7A1F02 unreadable=0x00000000 bytes
```

Limits: 4 MB per dump (`RA_DUMP_MAX_BYTES`) and 4 explicit ranges queued. Chunks
that cannot be read are written as zeros, so the file does not shift and the
offsets stay comparable.

### 2. PPSSPP side

PPSSPP ships a debugger reachable over WebSocket. Verified in the code:

- `Core/Debugger/WebSocket.cpp:26` — subprotocol `debugger.ppsspp.org`, JSON.
- `Core/WebServer.cpp:775` — listens on `g_Config.iRemoteISOPort`, the same port
  as *Remote ISO sharing*; the server has to be enabled with the `DEBUGGER` flag.
- `Core/Debugger/WebSocket/MemorySubscriber.cpp:34-43` — available methods:

  ```
  memory.read        memory.read_u8 / read_u16 / read_u32
  memory.readString  memory.search
  memory.write
  ```

In other words, the PC side is **scriptable**: you can ask for exactly the same
range without clicking anything, and compute the same FNV-1a.

Careful: `memory.read`'s addresses are absolute PSP addresses (`0x08...`), not RA
addresses. Convert first.

### 3. Compare

```sh
cmp -l real.bin ppsspp.bin | head        # first bytes that differ
```

How to read it:

- **Identical files** → the layout matches, R1b resolved for that game at that
  point. Any address from the set is directly usable.
- **They differ only in scattered spots** → normal: counters, timers, RNG,
  pointers to buffers. What matters is that the *structures*' offsets line up.
  Compare the set's specific values, not the whole file.
- **They differ from the start, or the sizes do not match** → the module loaded
  at a different address, or the allocator differs. This is where the plugin's
  `scan` earns its keep: it finds the real address and measures the delta.

---

## If you really do want to search on the console

To *discover* new addresses on real hardware (not to validate ones you already
have), a cheat plugin with a Cheat Engine-style searcher is the right tool:
**TempAR**, **CWCheat** or **NitePR**. They have a hex viewer and value search
running on the console.

Two warnings:

1. **Their addresses use the `0x08800000` base**, not RA's. Convert with
   `ra = cwcheat + 0x00800000`.
2. I have not verified them in this project. They are user plugins that hook the
   display; in principle they coexist with `ra_psp.prx`, but if anything behaves
   oddly, try with only one of them loaded.

---

## What we deliberately do NOT do yet

An on-screen hex viewer inside `ra_psp.prx`. It would require hooking
`sceDisplaySetFrameBuf`, reading the pad and drawing — that is phase 7 (UX) work,
and for validating addresses it is strictly worse than a diffable file.

If interactive inspection on hardware turns out to be needed later, the right
call will be to use TempAR for that and leave this plugin doing only what it does
well.
