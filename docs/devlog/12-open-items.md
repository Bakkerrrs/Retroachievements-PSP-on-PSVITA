# Open items: what is missing, what it costs and what is known

The roadmap's seven phases are done and verified on hardware. This document is the
other side: what is **not** there, with what has been measured about each thing, so
a decision can be made without researching it again.

Every item follows the same shape: **what is known** (measured), **what is not
known**, **options with their cost**, and a **recommendation**. Where something is
conjecture, it says so.

---

## 1. Rich presence — DONE, pending a run on the console

### What is known

`startsession` and `ping` work and the session **is registered**: the profile shows
"Most Recently Played" with the game, in a run where nothing was unlocked, so only
the session could have put it there.

What does not appear is the descriptive status line. That is **rich presence**: the
ping's `m=` parameter (`rc_api_runtime.c:583`), which we do not send.

Both games tested ship a script:

| game | script |
|---|---|
| Mega Man Powered Up (3582) | 5292 bytes |
| Ridge Racer 2 (18080) | 5222 bytes |

And Mega Man's leans on memory we **already read**:

```
Display:
?0xHae7676=36_0xHae8957=2?@Character(0xhae8955) is rushing through ...

Lookup:Character
0x00=Mega Man
0x01=Cut Man
...
```

`0xHae7676` is exactly the `stage_id` watch. And `Lookup:Character` covers precisely
the `character` that could never be exercised for lack of unlocked characters.

**Dependencies: no new ones.** rcheevos' `richpresence.c` is 928 lines and uses 41
`rc_*` functions, of which **zero** are missing from what is already vendored.

### The problem, and why the first measurement misled

The first measurement said this:

```
parsed structure                17968 bytes   <- what stays alive
arena consumed by parsing it   116272 bytes   <- what it costs today
```

Against the ~112704 free on the console: **it did not fit, and by 4 KB.** Three
options came out of that, all uncomfortable: grow the arena, write a free-list
allocator in kernel mode, or give up.

**All three were unnecessary.** The error was not the figure, it was not having
looked at *where* that memory went. `tests/churn_bench.c` counts it block by block:

| | bytes |
|---|---|
| `rc_richpresence_size()` — the pre-parse | **38400** |
| the live structure's buffer | 17968 |
| churn from the real parse | **59904** |
| total | 116272 |

**85 % is two stretches of memory that are already dead by the time you reach the
end**, and both can be thrown away with a bump rewind — moving the pointer back.
What was needed was proof that nothing still points there, and those are two proofs
of different kinds:

1. **The pre-parse: safe by construction.** `rc_richpresence_size()` returns an
   `int32_t`. A function whose only output is a scalar cannot leave anything alive
   behind it. There is no case to analyse.
2. **The parse's churn: safe by counting.** Here it did have to be checked, because
   the parse writes into `buf` but asks for memory of its own along the way. The
   bench marks each block with who requested it and counts those still alive above
   `buf` at the end:

```
alive from rcheevos ABOVE the buffer  0 bytes   <- all of it can be thrown away
```

### The result

```
total requested by rich presence      17968 bytes    17.5 KB
  without rewinding it would be      116272 bytes   113.5 KB
```

Against the 320 KB arena, with the 143-achievement set already in it:

| | bytes | |
|---|---|---|
| host, set + rich presence | 258048 | **fits**, 69632 to spare |
| console (the set measures 214976, not 240080) | ~232944 | **fits**, ~94736 to spare |

**The arena does not need growing, no new allocator is needed, and nothing has to be
given up.**

### And what was learned about the set along the way

The same bench measures the whole set:

```
total requested (today's bump)       240080 bytes
live peak (an allocator that frees)  125392 bytes
alive at the end (the essential)     124880 bytes

alive at the end, by who requested it:
    rcheevos (malloc/calloc/realloc)  13232 bytes
    us (buffers and pool)            111648 bytes
```

So **48 % of what the achievements spend is churn too**. But here the same trick
does NOT work, for a specific reason: the shared-memrefs path keeps the
`rc_preparse_state_t` alive *across* the buffer's allocation, so the pre-parse's
churn ends up **below** live data and a bump cannot reach it. And those 13232 bytes
rcheevos keeps — the shared memref pool — are exactly what would leave dangling
pointers behind a blind rewind.

Recovering that would need a real allocator. **It is not needed for rich presence**,
and with 94 KB free on the console it is not urgent either.

### What is still unknown

- **The 17968 bytes on the console.** The measurement is from the host. For the
  achievements the host says 240080 and the console 214976 — the console spends
  *less* — so the real margin should be larger, not smaller. But that is an
  expectation.
- **Whether other scripts behave the same.** The "0 bytes above the buffer" is
  measured with Mega Man's script (5292 bytes) and this rcheevos pin. It is a
  property of the parser, not of the script, but it has not been tested with more
  than one. Ridge Racer 2 (5222 bytes) is the obvious next candidate.

That is why option C — the arena guard — **stays regardless**: if there is no room
when it comes time to parse, there is no `m=` and everything else keeps working. It
costs one `if` and turns any surprise into a missing feature rather than a switched-
off console.

### How to redo the measurement

```
make -C tests churn DEFS=<the game's set>.TXT RP=<script>.rp
```

The script comes from the `RichPresencePatch` field of the `r=patch` response. It
has to be redone **if the rcheevos pin changes**: `src/rp.c`'s second rewind depends
on nothing being left alive above the buffer, and that is a property of that
commit's parser, not an API guarantee.

### The bug that cost three rounds: the firmware's `strtoul` is not C's

The first run on the console failed like this:

```
[RA-PSP] rp: the script does not parse (rc_richpresence_size = -11)
```

`-11` is `RC_DUPLICATED_VALUE`: two `Lookup` entries with the same key. And the same
file, byte for byte, parsed **without error on the host**. What was ruled out, by
measuring rather than arguing:

| suspect | how it was ruled out |
|---|---|
| the file's contents | the card's exact 4998 bytes reconstructed from the JSON: they parse, 17952 bytes |
| memory | `tests/rp_test.c`: the real 320 KB arena, rcheevos allocating **from** that arena, filled with the log's exact 214976. It parses, 0 allocations refused |
| a script duplicated by a repeated read | that parses too |
| `strtoul` | *(ruled out in error: see below)* |

With the contents ruled out and memory ruled out, the only thing left different was
the freestanding libc. But the bare error code was not enough to go on, so
`rc_richpresence_size()` was swapped for `rc_richpresence_size_lines()` — it costs
the same and returns **where** it stopped — and the log began dumping the offending
line:

```
[RA-PSP] rp: the script does not parse: error -11 on line 16 (5014 bytes read from ...)
[RA-PSP] rp:   line 14: 0x09=Mega Man S
[RA-PSP] rp:   line 15: 0x0a=Mega Man C
[RA-PSP] rp:   line 16: 0x0b=Mega
```

With that the bug reads itself. `richpresence.c` strips the `0x` itself and calls
`strtoul("0b=Mega", &e, 16)`, which in C is **11**. The firmware treats the `0b` as
a **binary prefix** — an extension, not C — and returns **0**. So `0x0b` came in as
key 0, which `0x00=Mega Man` already had: a duplicate.

`0x0b` is the script's only key with a `b` after the zero. That is why `0x0a` passed
and `0x0b` did not, and why it looked like a content problem.

**And it is not only rich presence.** `operand.c`, `memref.c` and `condition.c`
parse with the same `strtoul`. An address like `0xH0b1234` would have been read as
**0**: the achievement watching the wrong memory, without a single error in any log.
That we have not seen one yet is luck, not design.

The fix is in `src/rc_shim.c`, which is exactly the right place: that file exists for
the pieces of libc the plugin cannot take for granted, alongside `fmod`, the `ctype`
table and the allocator. `tests/host_test.c` compares ours against glibc's over 28
inputs × 3 bases, endptr included.

### VERIFIED ON HARDWARE (25 Aug 2026)

The RetroAchievements profile shows:

> **Mega Man: Powered Up** — PlayStation Portable
> *Mega Man is rushing through Proto Eye's Stage | Normal | ❤️x2*

And the whole chain in the logs, with the heart arriving intact end to end:

```
[RA-PSP] rp: 5014-byte script parsed. Arena: 12872 used
          (pre-parse 31744 recovered, parse churn recovered), 227848/327680 overall
[RA-PSP] rp: Mega Man is rushing through Dr. Light's Lab | Normal | ❤️x2
[rp]         Mega Man is rushing through Dr. Light's Lab | Normal | ❤️x2   <- ra_notify
[api] ping game 3582 -> HTTP 200
```

**12872 bytes of arena, not 17968.** The real script spends less than the bench's
measurement because the whole `Lookup:Char` is shared; the pre-parse recovered
31744. Total 227848 of 327680: ~98 KB to spare.

### Previous status: implemented, untested on the console

All five steps are done:

| | where |
|---|---|
| the script comes out of the JSON into `<DISCID>.RP.TXT` | `ra_api_json_to_rp()`, and `tools/ra_fetch.py` for the PC route. **Byte for byte identical** against the real 226 KB JSON |
| `richpresence.c` vendored | 928 lines, zero new dependencies |
| `ra_rc_arena_mark()` / `rewind()` | `src/rc_shim.c`, used **only** at the two places in `src/rp.c` |
| evaluate and send through the mailbox | `src/rp.c` plus `src/main.c`'s loop, every `rp_interval_ms` and **only if the text changed** |
| `m=` in the ping | `ra_api_set_rich_presence()` + `session_call()` |
| a C `strtoul` | `src/rc_shim.c`, because the firmware's is not one |

One ordering detail the table does not show: the `.RP.TXT` is written **before** the
set's `.TXT`. The PSP side waits for the `.TXT` and loads both as soon as it sees it,
so its appearance has to mean "everything is ready"; the other way round there would
be a window in which you play with achievements and without presence.

What is missing is a run on the console. What to look for:

```
[RA-PSP] rp: NNNN-byte script parsed. Arena: 17968 used ...
[RA-PSP] rp: <the text>
[rp] <the text>                 <- ra_notify.log, i.e. it crossed
[api] ping game 3582 -> HTTP 200
```

and then the RetroAchievements profile, which is the only place where you can see
whether the `m=` did anything.

### What would also be needed, whichever option is taken

1. The set converter (`ra_api_json_to_set`, and `ra_fetch.py` for the PC route)
   writes the `RichPresencePatch` into `<DISCID>.RP.TXT`. Separate from the `.TXT`
   because it is 5 KB of script with newlines in it, and the set's format is one
   definition per line.
2. Vendor `richpresence.c` (928 lines, 41 `rc_*` functions, **zero** of them absent
   from what is already vendored).
3. `ra_rc_arena_mark()` / `ra_rc_arena_rewind()` in `src/rc_shim.c`, used at the two
   places above and **nowhere else** — a stray rewind somewhere in the code is
   exactly how this would turn into silent corruption.
4. The PSP side evaluates it every N seconds and sends the text through the mailbox
   (`RP <text>`).
5. The Vita side stores it and puts it in the ping as `m=`.

### How to reproduce the measurement

```
curl -o rp.txt <the RichPresencePatch from r=patch>
cc -std=c99 -DRA_RC_SHIM_NO_LIBC_NAMES -DRA_RC_ARENA_SIZE='(16*1024*1024)' \
   -Isrc -Iconfig -Ithird_party/rcheevos/{include,src,src/rcheevos} \
   -Dmalloc=ra_rc_alloc -Dcalloc=ra_rc_calloc -Drealloc=ra_rc_realloc \
   -Dfree=ra_rc_free_noop \
   rpsize.c richpresence.c <rcheevos' 8 .c files> src/rc_shim.c src/util.c
```

calling `rc_richpresence_size()` and then `rc_parse_richpresence()`, watching
`ra_rc_arena_used()` in between.

---

## 2. The banner lies when you already had the achievement — RESOLVED AND VERIFIED ON HARDWARE

### The problem

Without the unlock list, in a fresh session an achievement you already have **fires
again and raises a banner**. The server does not mind — it answers "User already has
this achievement awarded", which rcheevos treats as success — but the player sees a
celebration for something they already had.

### What was ruled out, and why

This document used to recommend **downloading the list from the PC** with
`ra_fetch.py`. It was ruled out by the user's decision: it goes stale the moment you
unlock something outside the plugin, and it forces you back to the PC every time.

### The measurement that changed the design

```
r=unlocks response:   body     77 bytes
                      headers ~830 bytes  (Cloudflare)
                      total   ~906 bytes
```

It is **the headers**, not the content. And the body comes after them, so a 16-byte
cap cannot reach it: you either read the whole thing or you do not read it.

But reading big **at startup** is measured as harmless: `login2` reads 1087 bytes
right there and the banners survive, in two different sessions. The reads that broke
the banners were all **with the game running** (the table in item 4).

### What was done

Request `r=unlocks` at startup, in the same thread and at the same moment as the
login, **for every installed set**. The "every" is not excess: at startup you do not
yet know what will be played — that arrives with the `HELLO`, and by then it is too
late to read big.

- `ra_api_fetch_unlocks(id)` / `ra_api_already_unlocked(id, achievement)`
  (`route-a/vita/ra_notify/src/ra_api.c`).
- `fetch_unlocks_for_all_sets()` walks `<ms>/RA`, reads the `game` line of each
  `<DISCID>.TXT` and asks for its unlocks.
- `handle_line()` filters: if you already had it, **no banner and no submission**.
- With no allocator (`-nostdlib`): 6 games × 200 achievements = 4800 bytes of bss.
  Both caps are reported in the log instead of overflowing.

The paths are covered in `tests/auth_test.c` (cases 19–25, 43 assertions: the
request's shape, the read cap, headers first, `unlocks=0`, both caps, the same game
twice, and all three failure modes). 11 of 12 mutations detected; the one that
survives is annotated in the test itself and is a defensive call, not a hole.

### What the hardware said (23 Aug 2026)

**The three big reads at startup break nothing.** That was the design's risk and it
is now closed:

```
[net] read 1089 bytes    login2
[net] read  936 bytes    unlocks 3582
[net] read  929 bytes    unlocks 18080     total 2954 over 3 transactions
...
[notify] send=0x00000000 "HELLO ULUS10091 RockmanRockman 3582"
[notify] send=0x00000000 "Unlocked: Ach! You Followed Me?!"
```

`send=0` in all of them, including those with the game already running at t≈180 s
and t≈300 s. This feeds item 4: it is not just that one big read at startup is
harmless, it is that **three in a row** are.

### And something else failed, which was the most common case of all

The achievement **raised a banner again** when the game was restarted. Not because
the filter was broken, but because the list is a **snapshot of the Vita's startup**:

```
the Vita boots     ->  the list is requested   (you do not have the achievement yet)
you play, the achievement fires, banner and submission     correct
you exit to the XMB and come back in
the game fires it again  ->  the snapshot is old  ->  REPEATED BANNER
```

And the filter was **empty in practice**. The log said "you already had 1
achievements", and querying the API that 1 was `101000001` *Warning: Unknown
Emulator* — which the PSP side does not even load (`SERVER WARNING ... not
loaded`), so it can never fire. In both games, the same.

**Fixed without networking:** `ra_api_remember_unlock()` records the unlock in the
same list when the server accepts it. Two sources: the snapshot covers earlier
sessions' achievements, the recording covers this session's.

A **failed** submission is not recorded, deliberately: the server does not have it,
it has to be retried, and the repeated banner is the signal that it is still not
registered. Recording it there would turn a network failure into a silently lost
unlock.

`unlocks=0` only switches off the **request**; the recording uses no network and
keeps working.

### Verified on hardware (23 Aug 2026)

Two launches of the game in the same Vita session, with the account at zero:

```
43  [notify] send=0x00000000 "Unlocked: Ach! You Followed Me?!"   run 1, banner
45  [api] awardachievement 172692 -> HTTP 200
47  [api] achievement 172692 recorded: it will not raise another banner this session
50  [notify] send=0x00000000 "HELLO ..."                          run 2
56  [api] achievement 172692 '...': you already had it, neither announced nor reported
```

And the PSP side **did** fire it again (`ACHIEVEMENT 172692` twice in `RA_PSP.LOG`),
so the filter had real work to do. The `banners left` counter stays at 496 from line
52 to the end of the session: not one was emitted.

And the other source — the server's **snapshot** — in a later Vita boot, with the
achievement already on the account:

```
 97  [api] game 3582: you already had 2 achievements; those will raise no banner
111  [api] achievement 172692 '...': you already had it, neither announced nor reported
113  [notify] t=180s alive, 2 lines in total, 498 banners left
```

The **2** is what discriminates: the previous run said 1 (only `101000001`), so the
list arrived populated from the server. And here the `awardachievement` **did not go
out**: it is the first time the filter prevented a network request and not just a
banner. The PSP side did fire it (`ACHIEVEMENT 172692` in `RA_PSP.LOG`), so there
was real work to filter.

Both sources of the list are now verified on hardware.

### A cosmetic oddity in the log

On the second launch it records `game 3582 is on RetroAchievements; a session will
be opened` and then only a `ping` comes out, not a `startsession`: the session
thread has been in its loop since the first launch. The presence is maintained
either way, so only the log line lies. Debatable whether a restarted game deserves a
fresh `startsession` — in RA that *starts* a playthrough — but it has not been
looked at.

---

## 3. Watches are not selected per game

### What is known

Sets are (`ms0:/RA/<DISCID>.TXT`), `watch` lines are not: they live in the config and
apply to whatever is in the drive.

**Measured:** booting Ridge Racer 2 with Mega Man's config, the four addresses were
still being watched. There is no `stage_id` or `health` there. In that run it was
harmless (`logged=0`: they stayed at zero and none carries the `notify` flag), but
with `notify` set you would see "health" banners while driving.

### Options

- A disc ID prefix on the line: `watch ULUS10091 0x... stage_id`.
- One watch file per game, like the sets.
- Leave it: they are an investigation tool, not part of normal use.

### Recommendation

**Leave it and make sure it is documented**, which is how it is. Watches exist to
discover a specific game's addresses; whoever uses them is investigating that game
and knows what they are doing. Achievements do not depend on them.

---

## 4. The read-limit contradiction

### What is known

Receiving from the network breaks `SceNotificationUtil` for the whole process
(`0x80106301`, with no recovery until reboot). The whole chain is in
[`docs/11`](11-networking.md). But the measurements **do not fit a single rule**:

| read | when | banners |
|---|---|---|
| 16 bytes | with the game running | intact |
| 256 bytes | with the game running | **dead** |
| 990 in 63 chunks of 16 | with the game running | **dead** |
| 8 × 16 bytes (128 accumulated) | with the game running | intact |
| **1087 in one go** | **at startup, no game** | **intact** |
| **2954 over 3 transactions** (1089+936+929) | **at startup, no game** | **intact** |

The last two break the "more than 256 in one transaction" rule. The only systematic
difference is **when**: the probes read with the game running, and the login and the
unlocks read at startup.

And the last one adds something: it is not that *one* big read at startup is
forgiven. It is **three in a row, 2954 bytes**, and the banners kept coming for the
rest of the session with the game running. Whatever breaks `SceNotificationUtil` is
not an accumulated quota.

### What is NOT known

Whether the interaction hypothesis is true. Against it are the first two runs, where
Spike C's POST broke the banners at startup — but there the exact moment was not
measured and the game takes 20-40 s to start, so that datum **does not
discriminate**.

Nor is it known **where the boundary is**: somewhere between "at startup" and "with
the game running" it stops being safe, and that has not been looked for.

### The test that would close it

A single boot with one big read **before** the mailbox delivers its first line and
another **after**, in the same run, with the heartbeat as witness.

### Recommendation

Do it if item 2 fails on hardware, or if full rich presence is wanted. Until it is
needed, the 16-byte cap during play is the configuration **measured working**, and
its cost is small and known.

Item 2 leans on that table's bottom-right cell — "at startup, no game, intact" — and
uses it **three times per boot** instead of once. If that cell turns out to be luck
rather than a rule, item 2 is the first thing to fall, and `unlocks=0` is the way
out.

---

## 5. Verification debts

| what | why it is still open |
|---|---|
| `character` / `selected_char_low` | there are no unlocked characters in the test save. Item 1's `Lookup:Character` would cover them in passing |
| `watch.c`'s bulk suppression | it is the only policy module with no host test. The others (notify, config, cheevos) have one |
| hardcore | it has never been tried, and we now know it **would do nothing yet**: with the client unrecognised, the server silently converts a hardcore unlock into softcore (`ClientSupportLevel::Unknown`). See [`docs/14`](14-client-recognition.md) |
| an unrecognised client | `ra_psp/0.1` is not in the server's `EmulatorUserAgent` table, hence the `101000001` warning achievement. It does not affect softcore. The requirements, the real-hardware precedents and the plan are in [`docs/14`](14-client-recognition.md) |
| `awardachievement` with bad credentials | only the success path has been seen. The 401 is known from Spike C, but not from `award` |

---

## 6. What this project does not do, and not by oversight

- **The target platform is Adrenaline on the PS Vita, not a PSP with ARK-4**
  (decided 25 Aug 2026). The PRX is still written against ARK-4 and nothing has been
  broken to close that door, but **the networking and the notices live entirely on
  the Vita side** — `ra_notify`, `ra_fetch`, `ra_adren`. On a bare PSP there is no
  Vita side: it would need its own network stack (`sceNetInet`/`sceHttp`) and its own
  OSD, which is half a second half of the project.

  **And that decision takes hardcore down with it**, because Adrenaline's save states
  are an automatic rejection and we do not control them
  ([`docs/14`](14-client-recognition.md) §3.B). That leaves **one live application**
  to RetroAchievements: getting the client recognised for softcore. That is not a
  loss: it is giving up chasing two things when one was blocked by design.

- ~~**It does not identify games by hash.**~~ **It does now.** The plugin computes
  `md5(PARAM.SFO ++ EBOOT.BIN)` the same way `rc_hash_psp()` does, resolves it with
  `r=gameid` and downloads the set itself. Verified on hardware with two games; the
  clash with item 4 was resolved by discovering that the read ceiling is **per
  process** ([`docs/13`](13-sets-without-a-pc.md)).
- **There are no leaderboards.** They have not even been looked at — and they are
  **mandatory** to be eligible for hardcore, just like rich presence. See
  [`docs/14`](14-client-recognition.md) §3.A.
- **It does not read response bodies with the game running.** Only at startup: the
  login and the already-earned unlocks. During play, decisions are made from the HTTP
  status code. See item 4.
- **It does not patch game binaries.** It never has, and that is a constraint of the
  brief, not a technical limitation.
