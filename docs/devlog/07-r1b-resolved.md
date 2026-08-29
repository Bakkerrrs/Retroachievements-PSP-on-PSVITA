# R1b resolved: a real set's addresses work on hardware

**Status: RESOLVED, positively. Phase 3 achieved.**

Eighth run on hardware. **Mega Man: Powered Up**, ULUS10091, module
`RockmanRockman`, PSP-1000 under Adrenaline, plugin v6 (stamp `03:38:48`).

15 addresses taken from the code notes of the RetroAchievements set (ID 3582, 143
achievements, 365 notes), converted by the plugin with
`psp = ra + 0x08000000`, watched over 210 seconds of real play.

**All 15 read what their note says.** Not one contradicted its note.

---

## The question being answered

> Does an address from an RA set point at the same piece of game data on real
> hardware as it does under PPSSPP?

The arithmetic (`+0x08000000`) had been settled from PPSSPP's code. What had not
been settled was layout equivalence: PPSSPP *reimplements* the firmware's memory
allocator rather than running it, so an address that is right in the emulator
could point at something else on the console.

The prediction, written **before** this run (see
`docs/devlog/configs/megaman-r1b.txt` and `docs/devlog/03-address-mapping.md`):

- 360 of the 365 notes fall in `.bss`, which the **linker** places at a fixed
  offset from a base that is `0x08804000` in both environments → **they should
  match**.
- 5 notes fall outside the module, on the heap → **they may not match**.

---

## The strongest proof: the buttons

`0xae7b80`, the note verbatim:

```
Player Inputs:
Bit0 = Select   Bit3 = Start   Bit4 = Up
Bit5 = Right    Bit6 = Down    Bit7 = Left
```

Nine distinct values observed at `0x08AE7B80`, each with its first appearance:

| value | bits | meaning per the note |
|---|---|---|
| `0x00` | — | nothing pressed |
| `0x08` | bit3 | Start |
| `0x10` | bit4 | Up |
| `0x20` | bit5 | Right |
| `0x30` | bit4+5 | Up+Right |
| `0x40` | bit6 | Down |
| `0x60` | bit5+6 | Right+Down |
| `0x80` | bit7 | Left |
| `0x90` | bit4+7 | Up+Left |

**All nine are valid combinations of the documented bits. Not a single one has a
bit set that the note does not assign.** Bits 1 and 2, which the note leaves
unassigned, never appeared. The three double combinations are d-pad diagonals,
which is exactly what a d-pad produces.

If the address were the wrong one, we would see arbitrary bytes. That is what
makes the proof conclusive rather than circumstantial: the input is controlled by
the operator, the bit map is published, and the relationship is causal and
immediate.

`0xae7b81` (note: `Bit0=L Bit1=R Bit6=X Bit7=Triangle`) gave `0x00`, `0x40` (X),
`0x80` (Triangle) and `0xC0` (X+Triangle). Again, not one bit outside the note.
L and R were not pressed and their bits never appeared.

---

## The values with a documented enum

`0xae7676` — note: `Stage ID: ... 21 = Main Menu, 22 = Stage Select`

```
t=24943   0x00 -> 0x21     main menu
t=40598   0x21 -> 0x00     leaving it
t=191366  0x00 -> 0x22     stage select
```

Both documented values, in the order they happened.

`0xaf67f4` — note: `01=Normal 02=Uncontrolable 03=Dead 04=Stage Clear`

```
t=58791   -> 02   entering the stage, no control
t=61249   -> 01   playable
t=77848   -> 02      t=113016 -> 01
t=136976  -> 02      t=150255 -> 01
t=176992  -> 02
t=181224  -> 04   STAGE CLEAR
```

The 02↔01 alternation is transition/cutscene ↔ playable, and it ends at `04`. The
stage was completed.

`0xaf6af8` — note: `Your Health <------ Use` (the `<-- Use` is the set author's)

```
28 -> 26 -> 24 -> 22 -> 24 -> 22 -> 20 -> 16
```

It drops two at a time, with one +2 rise. Hits taken in units of 2, plus an energy
pickup. 28 is Mega Man's full bar.

`0xae88d9` — note: `[8-bit] Lives` → `0x00 -> 0x02`. Two lives in reserve, which
is what the game starts with. He did not die, so it never decremented.

`0xaf62f8` — note: `Score`

```
t=117336  0 -> 300        t=123193  300 -> 600
t=127761  600 -> 900      t=176992  900 -> 5900
```

Multiples of 300, and a +5000 jump at exactly the instant `player_status` goes to
`02` — the end-of-stage bonus, 4 s before the `Stage Clear`.

---

## The ones that need careful reading

`0xae8b10` — note: `[32-Bits] IGT Timer?`. 241 events, **monotonically increasing
without a single exception**, from `0x3F800000` to `0x45788000`. Read as an
IEEE-754 float that is **1.0 → 3976.0**. A floating-point timer, not an integer.
The note carried a question mark and still deserves one, but it behaves like a
timer.

`0xaf680a` and `0xaf680e` — notes: `[16 Bits] Player Position X` / `Y`.

There is a detail here worth explaining. The two addresses end in `A` and `E`,
i.e. `+2` from `0xaf6808` and `0xaf680c`. In little-endian, two bytes at `A+2` are
**the high half of a 32-bit float at `A`**. And the observed ranges fit exactly
that:

| read | as the high half of a float |
|---|---|
| `0x3F61` – `0x44F2` (pos_x) | 0.88 → 1936.0 |
| `0x4120` – `0x4320` (pos_y) | 10.0 → 160.0 |

Level coordinates. The set's author deliberately picked a float's top 16 bits to
read it approximately as an integer — a common technique in RA. **And it works the
same on real hardware.**

---

## The four that did not move

`character`, `current_mode`, `difficulty` and `selected_char_low` stayed at `0x00`
for the whole run. Per their notes, `0x00` is Mega Man, New Style and Normal —
exactly what was played. So they are **consistent**, but it has to be said
plainly: they are not probative. A correct `0x00` and a `0x00` from uninitialised
memory are indistinguishable. To prove these four you have to play as another
character or on another difficulty.

---

## The heap one: correct, but conditionally

`0x0122036c` → PSP `0x0922036C`, outside the module (`bss` ends at `0x08AFB96D`).
Note: `[16-Bits] Paused? 67d0 = No, 0000 = Yes`.

My preliminary reading was that it failed, looking only at the first eight events.
That was wrong. The real behaviour, across all 49 events:

| stretch | what it holds |
|---|---|
| t=5211 – 42502, before the stage loads | arbitrary values: `8F77`, `4796`, `368F`, `210F`, `6754`, `5749`, `51BA`, `B620`, `E9E1`, `D254`… |
| t=58791 – 181746, with the stage loaded | **only three values**: `67D0`, `0000`, `00FF` |
| t=191366 onwards, back in the menus | arbitrary again: `0E05`, `A698`, `0403`, `3AA9` |

And within the play stretch, the correlation against `player_status` is exact:

| value | player_status | times |
|---|---|---|
| `0x67D0` (note: "No") | `01` Normal | **11 / 11** |
| `0x0000` (note: "Yes") | `02` Uncontrolable or `04` Stage Clear | **6 / 6** |
| `0x00FF` (undocumented) | `01` Normal, nearly always | 9 |

`0x67D0` is one value out of 65536 possible ones, and it appears eleven times,
always with the player in control, never in any other state. That is not
coincidence.

**Conclusion about the heap: the address is correct while the allocation exists,
and holds something else when it does not.** Which is precisely what the theory
predicted, only less badly than I expected. A heap allocation lives as long as its
owner does; outside the stage, that memory is reused. An achievement's logic runs
inside the stage anyway.

A third value also shows up, `0x00FF`, which the note does not mention. It
alternates with `0x67D0` during play. It is not a mapping failure — it is an
incomplete note.

---

## Causal correlations, on the same poll

These are not independent addresses moving on their own: they move together, and
sensibly.

```
t=115896   inputs_1 0x20 -> 0x60 (Right+Down)   and   health 28 -> 26
t=127761   health 24 -> 22   and   score 600 -> 900   and   paused_high -> 0x67D0
t=176992   score 900 -> 5900   and   player_status 01 -> 02   and   paused_high -> 0x0000
t=181224   player_status 02 -> 04  (Stage Clear)
```

Taking damage, scoring and finishing the stage, each showing up at the same moment
in the addresses the note says correspond to it.

---

## Verdict

| group | addresses | result |
|---|---|---|
| `.bss`, checkable | 10 | **confirmed**, each against its note's documented value |
| `.bss`, unexercised | 4 | consistent (`0x00` = the documented value for what was played), not probative |
| heap | 1 | **correct while the stage is loaded**; something else outside it |

**R1b is resolved and phase 3 is achieved.** An address from a RetroAchievements
set, converted with `psp = ra + 0x08000000`, reads the datum its note describes on
a real PSP.

Phase 4 (rcheevos without networking) has a floor. And the adapter will be what
`docs/03` anticipated: one addition and one call to `ra_mem_read()`, whose
signature is already `rc_client`'s callback signature.

## What is still open

1. **The four unexercised ones.** Play as another character and on another
   difficulty so that `character`, `current_mode` and `difficulty` stop being
   `0x00`.
2. **A second game.** All of this is one game. The conclusion about `.bss` is
   structural and should generalise, but that is an argument, not a measurement.
3. **Heap addresses, more carefully.** The result here is "correct while the
   allocation exists". We need to see whether that holds when the same stage is
   reloaded, or whether the address moves between loads. It is the only part of
   the mapping that may need a per-set caveat.
4. **The control is weak in this game.** `text_word0_control` reads `0xC48C0044` =
   `lwc1 $f12, 0x44($a0)`: a valid MIPS instruction, but not the canonical
   prologue ULES00468 gave. `text_addr` is the segment's base and does not have to
   be a function's entry point, so it is not a problem — but a better control
   would be worth having, for example a `watch_rel` at an offset known to hold an
   `addiu $sp`.
