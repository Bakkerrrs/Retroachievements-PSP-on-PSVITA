# R1c — the addresses that read zero

**Status: 3 of 5 resolved. One with a surprise. Two still open.**

## The question

Across the two Mega Man runs with real events, five of the set's addresses read
`0` and stayed at `0` for the whole session:

```
character   difficulty   current_mode   selected_char_low   score
```

That is ambiguous between two cases that produce **the same reading**:

- **(a)** the correct value *is* 0 — Mega Man = character 0, New Style = mode 0,
  Normal = difficulty 0
- **(b)** the address is **dead**: `.bss` nobody ever wrote to

You cannot tell them apart by watching. You have to make the value move.

It matters for phase 4 in a concrete way: an achievement condition of the form
`difficulty == 0` over a dead address is **permanently true**. An achievement
that never fires gets noticed; one that fires too often is worse and much harder
to see.

## The experiment

`docs/devlog/configs/r1c-ambiguous-addresses.txt`. All five marked `notify` so
the result shows on screen while you play: if the banner comes out, the address
is alive.

Run of 22 Aug, ~130 s. The player changed difficulty in Stage Select, played a
stage, went back to the menu, switched to Old Style (which required starting a
new game) and entered another stage.

## Results

| address | label | result |
|---|---|---|
| `0x00ae8957` | `current_mode` | **CONFIRMED** |
| `0x00af62f8` | `score` | **CONFIRMED** (and the 32-bit size was right) |
| `0x00ae8956` | `difficulty` | **ALIVE**, but it produced a value the note does not cover |
| `0x00ae8955` | `character` | still not exercised |
| `0x00a6c400` | `selected_char_low` | still not exercised |

### `current_mode` — confirmed, by double entry

```
t=108244  current_mode  0 -> 1
```

The note: `00=New Style 01=Old Style`. Exact.

But the good part is that **two other watches corroborate it without knowing
they do**:

1. `stage_id` took `0x0D` (13) on entering the next stage. In the previous run,
   in New Style, Cut Man gave `0x01`. A different range for the same kind of
   place. *(Which stage 13 exactly is, I cannot check: I do not have the full
   list of 365 notes to hand, and RA's API does not expose code notes. Left
   pending to cross-check.)*
2. `health` changed granularity. In the two previous runs it **always** dropped
   two at a time. With `current_mode = 1` a `28 -> 25` appeared, a hit of 3. Old
   Style is the original Mega Man 1, where damage varies by enemy. That is
   **behavioural** evidence, independent of the address's value.

Three signals from three different places saying the same thing. This is no
longer "the note matches", it is the game's state being consistent with itself.

### `score` — confirmed, and the size too

```
t=63739   score  0   -> 200
t=65518   score  200 -> 400
t=76337   score  400 -> 600
t=122633  score  600 -> 0     <- resets when a new stage starts
t=129162  score  0   -> 500
```

200 / 400 / 600 are round point values, not garbage. **The risk I had noted did
not materialise:** the note says only `"Score"`, with no size marker, and we were
reading it as 32 bits by elimination. If the size had been wrong, killing an
enemy would produce millions. It did not.

The reset to 0 at `t=122633` happens **on the same poll** as `health 24 -> 28`
(a full refill). The two together are a stage starting, so the two addresses
agree about the same event.

### `difficulty` — alive, but the note is incomplete

This is the real finding.

```
t=45137   difficulty  0 -> 2     Stage Select, the player picks Hard
t=101716  difficulty  2 -> 0     back to the main menu, resets to Normal
t=108244  difficulty  0 -> 3     <- and at the same time  current_mode 0 -> 1
```

The note says:

> `Current Difficulty (More Consistent): 01=Easy 00=Normal 02=Hard`

`0` and `2` come out exactly as it says. But **`3` is not in the note**, and it
does not appear just anywhere: it appears **on the same poll** as the switch to
Old Style. It is not noise, it is a fourth face of the same state — probably "Old
Style, no selectable difficulty", which the set's author never wrote down because
they most likely never looked there.

Two consequences:

1. **The address is alive and responds causally.** That was the point of the
   experiment, and it is settled: this is not dead `.bss`.
2. **The note is incomplete**, and we would have inherited that without noticing.
   An achievement with a condition like `difficulty != 0` or `difficulty >= 2`
   behaves differently than expected in Old Style. A `== 2` (Hard) condition is
   fine.

Worth pointing out that the note itself is called *"(More Consistent)"*, which
implies the author knew of **another**, less reliable difficulty address.
Cross-checking the two against the 365 notes is still pending.

### `character` and `selected_char_low` — still open

Neither one moved. **That is not a negative result yet**, because there is no
record of another character having been selected: in Mega Man Powered Up, Roll
and the robot masters have to be unlocked, and Old Style is played as Mega Man
only. If no alternative character was available, the action that would move them
never happened, and "it did not move" says nothing about the address.

They stay marked **NOT verified**. Phase 4 must not use them blind.

## What this changes for phase 4

The experiment cost five minutes of play and zero lines of code, and returned
three things we did not have:

- two more confirmed addresses, one of them with its size validated
- a set note **demonstrated to be incomplete**, with the missing value and the
  exact condition that produces it
- two addresses that still cannot be backed up, now marked as such instead of
  assumed correct

And a lesson that generalises beyond these five: **an address that reads 0 and
never moves is not verified, even if 0 is the value you expected.** Of R1b's 15,
4 were in that state. Before rcheevos evaluates conditions over an address, that
address has to have been seen changing at least once.

## An incidental note about the channel

The Vita's notifier was **not** restarted in this run (there was no need: no code
changed). It had been alive for ~15 minutes from an earlier boot, lost the
mailbox when Adrenaline restarted, and re-bound itself:

```
[notify] the mailbox stopped opening; retrying the bind
[notify] mailbox found: ux0:pspemu/RA/MAILBOX.TXT (starting at offset 31)
[notify] t=919s: bound to the mailbox
```

It re-attaches with no help, which had not been seen in practice until now.

The price: it bound at offset 31, which is exactly the length of
`"HELLO ULUS10091 RockmanRockman\n"`, so **the HELLO was lost**. It is the same
race that "create the mailbox empty when the Vita boots" fixed, and it comes back
when the mailbox is deleted **without** rebooting the console: the notifier is
already running, it does not go through creation again, and it binds to the end
of whatever it finds. A known and understood limitation, not a new bug. The 16
messages that followed arrived whole, 0 partial reads, `lost=0`, `merged=0`.
