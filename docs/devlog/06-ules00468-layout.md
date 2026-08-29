# A real data structure, read on hardware

**Status: first run with 100 % coverage. Field by field, in live RAM.**

Sixth run on hardware. Every Extend Extra (ULES00468), PSP-1000 under
Adrenaline, plugin v6. An 8 KB window at `0x0938C000`-`0x0938E000`, stride 4,
2048 slots, **100 % coverage**. 1000 events, a single collapsed sweep.

The five previous runs used `scan_auto` over 18.5 MB of `data+bss`, which gives
stride 9452 and 0.04 % coverage: good for seeing which neighbourhood moves, never
for understanding what is inside it. This is the difference between the two.

---

## An array of 44-byte records

The base is at `0x0938C624` and the step is `0x2C` = 44 bytes. **50 records**
were observed, 0 through 49, and all 50 consecutive gaps are exactly `0x2C`,
without a single exception. The records appear one at a time as you play, not all
at once.

| offset | contents | evidence |
|---|---|---|
| `+0x00` | life counter, climbs to `0x19` (25) and stays there | `7 → 0F → 18 → 19`, `2 → 0A → 13 → 19`, `1 → 09 → 12 → 19` |
| `+0x04` | alive flag, `1` while it lives and `0` when it dies | goes to `0` on the same poll in which `+0x00` reaches `0x19` |
| `+0x08` | float, varies per record | `C0B0BCC5` = −5.52, `C0E9F878` = −7.31, `C10749CE` = −8.46 |
| `+0x0C` | float, varies per record | `BFEE23EF` = −1.86, `C009CCAF` = −2.15, `3F426638` = +0.76 |
| `+0x10` | `C1C80000` = **exactly −25.0f**, identical in all of them | 50 records, same value |
| `+0x20` | `3FA66666` = **exactly 1.3f**, identical in all of them | 49 records, same value |

`+0x14`, `+0x18`, `+0x1C`, `+0x24` and `+0x28` did not move off zero in any
record during the run.

Two fields that vary and two exact constants per record is the signature of an
**entity pool**: variable position, fixed depth and scale. The counter that
climbs to 25 and clears the flag is a lifetime in frames.

None of this is an assumption about the game: these are the log's values.

---

## The confirmation that closes the circle

In the fourth run, with stride 9452, slot 1142 landed on `0x0938CB20` and showed
an integer counter: `0 → 5 → 0D → 16 → 19`. It was noted as a candidate without
knowing what it was.

Now we know:

```
0x0938C624 + 29 × 44 = 0x0938C624 + 0x4FC = 0x0938CB20
```

Exactly the `+0x00` field of record number 29 — which is also in the list of the
50 observed. It was a pool entity's lifetime, and its ceiling of `0x19` was no
coincidence: it is the same ceiling every record shows under full coverage.

In this sixth run, that same `0x0938CB20` moved again:

```
run 4:  0 → 05 → 0D → 16 → 19
run 6:  0 → 03 → 0B → 13 → 19
```

**The same address, two different boots, the same semantics and the same
ceiling.** That is reproducibility of a `.bss` address across boots, demonstrated
rather than argued. And it was the precondition for everything else: without it
there is no point comparing anything against PPSSPP.

Independent reinforcement, the four slots from runs 4 and 5:

| slot | address | run 4 | run 5 |
|---|---|---|---|
| 303 | `0x08BFC9AC` | t=36343 | t=47927 |
| 304 | `0x08BFEE98` | t=56851 | t=84923 |
| 305 | `0x08C01384` | t=63916 | t=100065 |
| 306 | `0x08C03870` | t=90178 | t=120061 |

The same four, in the same order, across two boots. The times differ because the
game was played at a different pace.

---

## Two more findings from the same window

**`0x0938C160`: a monotonic counter `0 → 1 → 2 → … → 7`.** It goes up one at a
time, never back, at a pace of seconds. It is the closest thing to a set value
that has turned up so far — level, wave, or a count of something accumulated.
RA = `0x0138C160`.

**A header at `0x0938C164`-`0x0938C16C`**, written all at once at t=42847 along
with the array's fill:

```
0x0938C164 = 0x0000012C   = 300, plausibly the pool's capacity
0x0938C168 = 0x0937E000   pointer, 56 KB below the window
0x0938C16C = 0x091B98D8   pointer
```

300 records × 44 bytes = 13,200 bytes. The 8 KB window covers from the base up to
record ~186, and 50 were actually seen. Consistent with a capacity of 300.

---

## The sweep criterion, validated by accident

At t=42847 the game wrote `0xFFFFFFFF` into some 304 consecutive words — the
pool's initialisation. The plugin did **not** classify it as a sweep, and that is
why the detail is visible: the span was `0x0938C620 − 0x0938C164` = 1212 bytes,
below the `0x1000` threshold.

Under the previous criterion, which counted slots, 304 > 8 would have collapsed it
into one line and this page would not exist. The span rule was added by reasoning
about the stride, before this data existed; the data confirmed it.

---

## What is still open

`0x0938C160` is a good candidate to compare against PPSSPP: a small integer,
monotonic, easy to recognise by eye in a memory viewer.

What **cannot** be done with this game is half B of R1b. Every Extend Extra has no
RetroAchievements set — `API_GetGameExtended.php?i=15392` returns
`NumAchievements: 0` and `Achievements: {}`. Another game has to be chosen; see
`docs/devlog/05-psp-games-with-sets.md` and `tools/ra_sets.py`.

And one API limitation worth writing down: **it does not give addresses**. Each
achievement's `MemAddr` field comes back as an MD5 hash, and there is no code
notes endpoint (`API_GetCodeNotes`, `API_GetGameNotes` and variants all return
404). To get an address out of a set you have to open the code notes tab in a
browser.
