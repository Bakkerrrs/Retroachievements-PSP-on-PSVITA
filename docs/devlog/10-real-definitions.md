# Phase 5 — where the definitions come from, and whether they fit

**Both questions are answered with measurements, not estimates.**

## 1. The API: my earlier note was incomplete

I had written down that RetroAchievements returns `MemAddr` hashed as MD5, and had
marked it as a possible ceiling for the project. **That was true of only one of the
two APIs.**

| | Web API | Connect API |
|---|---|---|
| endpoint | `/API/API_GetGameExtended.php` | `/dorequest.php?r=patch` |
| credential | user + **Web API key** | user + **connect token** |
| `MemAddr` | **a 32-character MD5** | **the real definition** |
| who uses it | query tooling | RetroArch, PPSSPP, every emulator with RA |

Checked against the server:

```
Web API,      143 achievements:  MemAddr = 'ebed488cf65e67b0bd656d81299f8ee2'  (32 hex)
Connect API,  144 achievements:  MemAddr = '0xHae7676=33_T:0xQae8465=1_C:...'  (up to 5436 chars)
```

And in the official client's code, `rcheevos/src/rapi/rc_api_runtime.c:151`:

```c
rc_json_get_required_string(&achievement->definition, response,
                            &achievement_fields[5], "MemAddr")
```

`MemAddr` is read straight into the `definition` field. There is no unhashing
anywhere because there is nothing to unhash: down that route it arrives in the
clear.

**The Web API key does not work as a connect token.** `dorequest.php` answers
`401 invalid_credentials`. An expired key was ruled out by checking that *that same
key* works against the Web API (200, 143 achievements). They are different
credentials, not a broken one.

The token comes from `login2` with a username and password, and it is what
emulators store after the first login. `tools/ra_fetch.py` obtains it and
downloads the set.

## 2. Do the 144 definitions fit on the console?

The real definitions are **much** bigger than the hand-written ones suggested:

```
144 official achievements
  shortest       8 characters
  median       107
  longest    5,436
  total     26,552 bytes of text
```

### The first thing, and it was not obvious: all 144 parse

**Not one fails.** Our vendored core swallows the whole set, the 5436-character one
included, with all the syntax it uses: `T:` and `C:` flags, hit counts (`.1.`), bit
operands (`0xM`…`0xT`), delta. That was not guaranteed — nine rcheevos files were
left out — and it was the cheapest way for phase 5 to fall over.

### The second thing: the current arena is not enough

Measured with the plugin's real allocator:

| strategy | arena | average per achievement |
|---|---|---|
| memrefs per trigger (what `cheevos.c` does today) | **403,264 B** (394 KB) | 2,800 B |
| **one shared `rc_memrefs_t`** (what `rc_runtime` does) | **240,080 B** (235 KB) | 1,667 B |
| current arena | 196,608 B (192 KB) | — |

Sharing memrefs saves **163 KB, 40 %**. And even so it is not enough: both things
are needed, sharing **and** raising the arena to around 320 KB with headroom.

One loose figure that explains the variance: the most expensive achievement
consumes **40,104 bytes on its own** — the 5436-character definition. The average
does not describe this distribution well.

*(How the sharing was measured: `rc_preparse_state_t` with
`parse.existing_memrefs` pointing at a common `rc_memrefs_t`, exactly as
`rc_runtime_activate_achievement()` does in `runtime.c:172-189`. It is **internal**
API, from `rc_internal.h`, not public. We can use it because we vendor the sources
and control the version, but it is a tie worth writing down.)*

### And the NULL bug again, now with real data

Measuring the complete set with the 192 KB arena, **the program blew up again**:
rcheevos ran out of memory partway through `rc_parse_trigger` and dereferenced
NULL. It is exactly the bug already documented in
[`docs/09`](09-rcheevos-viability.md), reproduced now with the real definitions
instead of synthetic ones.

The headroom guard that was added turns it into a clean rejection with a log line.
Without it, loading the whole set on the console would have switched it off.

## 3. What has to change for phase 5

None of it is hard; the order matters because the third depends on the second.

| today | needed | why |
|---|---|---|
| `RA_CHEEVO_MEMADDR_SIZE 256` | **a shared pool** | 144 × 5,437 in fixed arrays would be 780 KB. All the definitions together take 26,552 bytes: a 48 KB pool is more than enough |
| `RA_CHEEVO_MAX 32` | 256 | the set has 144 |
| `RA_CONFIG_LINE 512` | ~6 KB | a definition is **one** line, and the longest is 5,436 |
| memrefs per trigger | shared | 403 KB → 240 KB |
| `RA_RC_ARENA_SIZE 192 KB` | ~320 KB | 240 KB measured, plus headroom |

**The risk to check on hardware:** the kernel partition is 3 MB
(`0x08000000-0x082FFFFF`, read on the console) and the ~42 system modules live
there too. The plugin's `.bss` would go from 237 KB to about 365 KB. It should fit,
but "should" is not a measurement: if the module does not load, this is why.

## 4. What is still unresolved

**How the definitions get onto the memory stick.** Today `tools/ra_fetch.py`
downloads them on a PC and they are copied by hand. That is the right thing for
phase 5 — it decouples the definitions from the network — but it means the game has
to be known in advance. Identifying the game and downloading its set from the
console itself is phase 6, and it needs networking on the PSP or on the Vita side.

**Credentials.** The connect token lives outside the repository and is not
versioned. `tools/ra_fetch.py` only reads environment variables and the terminal.


---

# Implemented

Every change in the table above is done, and the whole set goes through the
plugin's code on the host:

```
loaded        144
active        144 of 144
pool          26696 / 49152 bytes
arena        240080 / 327680 bytes  (73%)
50 polls      ok, 0 unlocked
```

`make -C tests bench DEFS=...` redoes the memory measurement whenever it is needed.

## The bug that turned up while implementing it, and it was the dangerous one

The file format's first version separated fields by spaces:

```
cheevo <id> <definition> <title>
```

And it gave **136 active of 144**, which looked almost right. It was not.

**RetroAchievements' definitions contain spaces.** The 16-bit read prefix
serialises as `0x ` with a space:

```
N:0x af680a=17036_N:0x af680e=16800_0x af67f5=768.1._T:0xHae8952=17_...
```

In the Mega Man set that is **8 of 144, 6 %**, and the format cut them in half. All
eight failed to parse — but **by luck, not by design**: the cut always falls right
after a dangling `0x`, which is not valid syntax. A cut elsewhere would have given
a **valid but different** definition: an achievement firing when it should not,
without a single error line anywhere.

Fixed with **tabs**, verified before choosing them: not one definition and not one
title in the set contains a tab. A line without all three tabs is rejected with a
warning; no attempt is made to guess with spaces, because guessing is exactly what
produced the bug.

There is a regression test with a definition containing spaces taken from the real
set, and going back to space separation makes it fail.

## What the mutation tests made clear

| mutation | result |
|---|---|
| remove `rc_update_memref_values` | **caught** — without it memrefs are never refreshed and nothing would ever fire |
| call it inside the loop instead of once | **caught** — it would break `delta` silently |
| separate by spaces instead of tabs | **caught** |
| accept lines with fewer than three tabs | **caught** (after adding the two-tab case) |
| a pool with no room for the NUL | **caught** |
| **stop sharing memrefs** | **not caught, and that is right** |

The last one deserves an explanation. Without sharing, each trigger owns its
memrefs, `rc_evaluate_trigger` refreshes them itself, and the observable behaviour
is identical: only the memory changes. A behavioural test cannot see that, and
forcing it to would be faking the test. That is why `tests/arena_bench.c` exists —
it is where that property is measured.

## The risk that is still open

The plugin's `.bss` goes from 237 KB to **440 KB** (65 KB of code, the rest a
320 KB arena and a 48 KB pool), in a 3 MB kernel partition shared with ~42 system
modules.

It should fit — that is 14 % — but that is not a measurement. **If the plugin stops
loading, this is the cause**, and the way out is to lower `RA_RC_ARENA_SIZE` and
rebuild. It is this version's only new risk, and it is detected instantly:
`RA_PSP.LOG` does not appear.


---

# First run on hardware

**The plugin loads.** That was this version's real risk — a 440 KB `.bss` in a 3 MB
kernel partition shared with ~42 system modules — and it did not materialise.
`RA_PSP.LOG` appeared, the module started, and the console held up for 14 minutes
of play without incident.

But no achievement fired, and the log says why in one line:

```
[RA-PSP] cheevos: could not open ms0:/RA/CHEEVOS.TXT
...
alive t=30195 ... cheevos=0/0
```

Zero definitions loaded: there was nothing that could fire. The file was not where
the config was looking for it. The `ms0:/RA/` directory exists and works —
`MAILBOX.TXT` was written into it without trouble in that same run — so it was the
file, not the folder.

## The third time the same thing happens

Three hardware runs lost to "the file was not where the code looked":

| run | file | how it was resolved |
|---|---|---|
| Spike B | `game.txt` | an `sceIoGetstat` sweep from SceShell |
| Spike B | the mailbox | the same sweep |
| phase 5 | `CHEEVOS.TXT` | this time it gets fixed properly |

All three times the log said the same thing: **"could not open X"**. True, and
useless: it does not distinguish "you did not copy it" from "it has a different
name" from "it is in another folder".

`ra_cheevos_load_file` now **lists the directory** when the open fails:

```
[RA-PSP] cheevos: could not open ms0:/RA/CHEEVOS.TXT (sceIoOpen = 0x80010002)
[RA-PSP] cheevos: here is what IS in ms0:/RA:
[RA-PSP]   MAILBOX.TXT
[RA-PSP] cheevos: if a name above looks like the one you wanted, it is a naming
                  problem; if nothing looks close, the file was never copied
```

Twenty lines, only on the failure path, and it answers all three questions at once.
There is a host test that creates a neighbouring file and checks the log names it;
removing the listing makes it fail.

## What the run did confirm

Even with no achievements, the watches kept producing useful data:

- **`player_status` took the value 4** at `t=824997`, exactly when the player beat
  Cut Man. The set's note says `04=Stage Clear`. A new confirmation: until now only
  1, 2 and 3 had been seen.
- **`player_status = 0`** also appeared briefly on respawn (`t=184949`), a value the
  note does not cover. The second case, after R1c's `difficulty = 3`, of an
  incomplete set note.
- `health` dropped in irregular steps (−3, −4, −6): damage varies by enemy,
  consistent with what was seen when Old Style was enabled.


---

# It works on hardware

Second run, with `CHEEVOS.TXT` where it belongs:

```
[RA-PSP] cheevos: ms0:/RA/CHEEVOS.TXT -> 144 registered, 0 rejected, 0 over-long
                  lines, pool 26696/49152 bytes
[RA-PSP] cheevos: 144 active of 144, arena 215072/327680 bytes, pool 26696/49152
```

**144 of 144 parse on the console**, and the numbers match the ones measured on the
PC. The arena reads 215 KB instead of the host's 240 KB — 25 KB less, because
`size_t` is 32 bits on the PSP and 64 on the host, so rcheevos' pointers and struct
padding take less room. The host's measurement was conservative, which is the right
direction to be wrong in.

And **real achievements from the set unlocked while playing**:

```
[RA-PSP] ACHIEVEMENT 172692 unlocked: Ach! You Followed Me?!
[RA-PSP] ACHIEVEMENT 172647 unlocked: I Will Finish This!
```

Both right after `player_status 2 -> 4`, which the set's note describes as
`04=Stage Clear`. Nothing fired at startup and nothing repeated.

## The third banner: a server warning, not an achievement

This came out too, and it was not the game's:

```
[RA-PSP] ACHIEVEMENT 101000001 unlocked: Warning: Unknown Emulator
```

The id is out of place — the set's are 172xxx — and the definition explains it:

```
cheevo <TAB> 101000001 <TAB> Warning: Unknown Emulator <TAB> 1=1.300.
```

`1=1` is always true, with a hit count of **300**. That is: "wait 300 rounds and
warn". It came out at ~72 s, about 300 polling rounds at 250 ms.

**It is RetroAchievements' server saying it does not recognise the client.** It is
not an anomaly of ours: rcheevos has that number as a named constant,
`rc_client.c:25`, and filters it with this rule (`rc_client.c:954`):

```c
if (achievement->public_.id >= RC_CLIENT_ACHIEVEMENT_WARNING_ID) {
  /* ignore warning achievements */
  continue;
}
```

RA identifies the client by its **User-Agent**, and `tools/ra_fetch.py` sends
`ra_psp/0.1`. The server does not know it and says so. That is correct on their
part, and in fact it is a good sign: it means the server processes our requests as
a real client's and does not discard them.

`ra_cheevos_load_file` now filters them with the same threshold, and writes it in
the log instead of swallowing it: the server not recognising us is a fact that
matters for phase 6, when unlocks have to be reported.

## An unexpected gift: hit counts work

`1=1.300.` was true from the very first poll and **still waited 300 rounds**. That
exercises rcheevos' hit-count mechanism, which none of phase 4's three hand-written
achievements touched, and it demonstrates that it works on hardware. The server
tested it for us by accident.
