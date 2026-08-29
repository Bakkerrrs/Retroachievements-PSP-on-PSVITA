# Downloading the definitions without a PC

Before, playing something new meant going to the PC, finding the game on
RetroAchievements and running `tools/ra_fetch.py --game <id> --disc-id <DISCID>`.
**Not any more.** The console identifies the disc, asks for its definitions and
writes them itself; the price is one reboot the first time you play something new.

This is how, with what was measured at each step. `ra_fetch.py` still exists and is
still the format's specification: the test compares the console's output against
its own.

---

## The three steps, and which one is hard

```
1. which game is this disc?      disc hash -> r=gameid -> RA id
2. what are its achievements?    r=patch -> 226 KB of JSON
3. leave it in ms0:/RA/<DISCID>.TXT
```

**All three are done and verified on hardware.** Playing something new no longer
requires touching the PC: you put the game in, and by the second boot it has its
achievements.

---

## Step 1: identify the disc — DONE AND VERIFIED ON HARDWARE

RetroAchievements does not identify games by disc ID but by a hash. The algorithm
comes from the vendored commit of rcheevos (`f1417fbf`), function `rc_hash_psp()`
in `src/rhash/hash_disc.c`, read directly:

```
md5_init()
md5_append( PSP_GAME/PARAM.SFO,        whole )
md5_append( PSP_GAME/SYSDIR/EBOOT.BIN, whole )
md5_finish()  ->  32 hex, LOWERCASE
```

Both files whole, in that order, in the same MD5. No separator, no filename, and
**no sector padding**: `rc_hash_cd_file()` trims the last read to the exact size
(`if (size < num_read) num_read = size`), so what goes in is the file's bytes and
nothing else.

There is a cap, `MAX_BUFFER_SIZE = 64 MB` (`src/rhash/rc_hash_internal.h:26`), which
would truncate a larger file. A PSP EBOOT does not get close, but it is checked and
reported in the log — a hash that fails to match for that reason would be
indistinguishable from a wrongly computed one.

**Why this can be done on the console when it did not look like it could:**

- Both paths are readable from the PSP side. `src/game.c` **already opens**
  `disc0:/PSP_GAME/PARAM.SFO` as a fallback for the disc ID, and the plugin already
  records `disc0:/PSP_GAME/SYSDIR/EBOOT.BIN` as the `boot path`.
- `md5.c` is already vendored — it is the same one that signs unlocks on the Vita
  side. If the two hashes came from different code, a bug in one would not show up
  in the other.
- `rc_hash` is **not** vendored and does not need to be: it is 21 lines out of
  `hash_disc.c`'s 49 KB.

Implemented in `src/rahash.c`, with `disc_hash` in the config (on). Covered by
`test_disc_hash()` in `tests/host_test.c` against an MD5 computed with Python's
`hashlib` — not with the same `md5.c`, which if wrong would agree with itself. 7 of
7 mutations detected, including the one that matters: a missing SFO with the EBOOT
present has to **fail**, because carrying on would give a perfectly plausible hash
that identifies the wrong game.

### Verified on hardware (23 Aug 2026)

Two games in one boot, and the server returned both correctly:

```
[RA-PSP] hash: 4e7ff49beb64ecb8d59f8b4e881af6e8   ULUS10091  ->  {"GameID":3582}
[RA-PSP] hash: 4efd51ecc4a7cce255efcf6e0ff06d62   UCAS40119  ->  {"GameID":18080}
```

Two independent hits, with two different discs. One on its own could be
coincidence.

And the cost turned out to be negligible — the suspicion that reading the EBOOT
would be expensive was unfounded:

| | PARAM.SFO | EBOOT.BIN | time |
|---|---|---|---|
| Mega Man | 472 B | 3065472 B | 1039 ms |
| Ridge Racer 2 | 472 B | 2731296 B | 915 ms |

~1 s inside a ~11 s gap. There is no need to move it to a separate thread, which was
the escape hatch prepared in case it came out slow.

`r=gameid` returns 30 bytes (`{"Success":true,"GameID":3582}`), so that step does
not touch the large-read problem.

What this step does **not** cover: booting from a PBP on the memory stick. There RA
hashes the whole PBP (`rc_hash_whole_file`), which is a different algorithm.
`disc0:` does not have that structure and `ra_hash_disc()` returns 0 saying so.

---

## Step 2: download the definitions — DONE AND VERIFIED ON HARDWARE

### Measured against the server

```
                       body      on the wire (gzip)   headers
Mega Man (3582)        225885            20848            774
Ridge Racer 2 (18080)   83071             8910            774
```

`transfer-encoding: chunked`, and **the server does support gzip**.

Of those 226 KB, what we use is **30458**: `ID` + `MemAddr` + `Title`. 87 % are
fields that get thrown away (`Description`, `BadgeURL`, `Author`, `Created`,
`Rarity`…). Less cannot be asked for: the API gives what it gives.

### Against what is verified

| read | when | banners |
|---|---|---|
| 16 bytes | with the game running | intact |
| 256 bytes | with the game running | **dead** |
| 2954 over 3 transactions | at startup | intact |
| **225884** | with the game running | **lost, and it does not matter** |

226 KB is **76×** the largest verified read. It was unknown territory; it is not any
more (see below).

### The chunking, which was not in the plan

Measured with a request **identical to the plugin's** — same User-Agent, same
`Connection: close`:

```
HTTP/1.1 200 OK
connection: close
transfer-encoding: chunked

807e\r\n{"Success":true,"PatchData":{...   ...}\r\n0\r\n\r\n
```

`Connection: close` does **not** prevent chunking. That invalidates the assumption
`ra_net_post` was written under ("the end of the body is the socket closing and
there is no need to interpret Content-Length or chunked"). For a short JSON it makes
no difference — the chunking is a single chunk and the keys are found anyway — but
for 226 KB in seven chunks it does: the `807e\r\n`s would end up embedded in the
JSON.

Hence `httpbody.c`, which undoes the chunking over the stream. It is a Vita-side
module with **no VitaSDK header at all**, deliberately: what breaks a state machine
like this is a `\r\n\r\n` or a chunk size split across two reads, and that does not
reproduce by playing. `tests/httpbody_test.c` feeds it the real 226 KB response in
four different splits — all at once, byte by byte, 1460 (one MTU) and 4096 — and all
four produce exactly 225885 bytes of clean JSON.

And it found a design bug of mine along the way: if the headers do not fit in the
buffer, the one that can end up outside is precisely `Transfer-Encoding`, and then
the body would be treated as unchunked and the file would come out corrupt **while
looking correct**. That response is now rejected outright.

### And there is a way out that costs nothing

**A session with no set has nothing to announce.** With no set there are no
achievements loaded, so there are no banners to lose. The cost of breaking
notifications in the session that downloads is **zero**.

So:

```
the game starts and there is no set for its disc ID
  -> banner "RA: no set for ULUS10091, looking for it..."   (BEFORE touching the network)
  -> the PSP side computes the hash and sends it through the mailbox
  -> the Vita side: r=gameid  -> RA id
  -> the Vita side: r=patch   -> writes ms0:/RA/<DISCID>.TXT
  -> the log says what happened. You reboot the Vita and that is that.
```

The warning banner goes **before** the network, because afterwards it may not come
out. And it does not need to: on the next boot the set is there and everything works
as it does today.

That turns an unsolved problem into a known, bounded and explainable cost: **one
reboot, the first time you play something new**.

### What is implemented

```
PSP side     no set -> NOSET <disc id> <hash>       (after computing the hash)
Vita side    NOSET -> warning banner                BEFORE touching the network
             r=gameid  m=<hash>       -> RA id
             r=patch   g=<id>         -> <RA>/<DISCID>.JSON
```

- `ra_api_resolve_game()` / `ra_api_download_patch()` in `ra_api.c`. `r=gameid` goes
  **without credentials**, as rcheevos does
  (`rc_api_init_resolve_hash_request`): it is a public hash-to-game lookup.
  `r=patch` does carry them, because without a token the server answers 401.
- `ra_net_post_to_file()` in `net.c`: no response buffer, the body goes to the file
  as it arrives, with `httpbody.c` undoing the chunking.
- **Once per session.** If it fails it is not retried in a loop: that would be
  226 KB over and over with the game running. The next boot tries again.
- **There is no half-good file.** A truncated cut, unreadable chunking or a full card
  all return 0 with the reason in the log. An incomplete set loads halfway and that
  cannot be seen from inside.

Covered by `tests/auth_test.c` cases 28–29 (the shape of both requests, that
`r=gameid` carries no token, that an unknown hash gives 0 and not an invented id,
that with no credentials the network is not touched) and by
`tests/httpbody_test.c` for the chunking.

### Verified on hardware (23 Aug 2026): 226 KB can indeed be received

With the set moved out of the folder, Mega Man:

```
[RA-PSP] set: no definitions for ULUS10091. Requested from the Vita side through the mailbox
[notify] send=0x00000000 "RA: downloading this game's achievements, hold on..."
[net] read 883 bytes                            <- r=gameid
[set] ULUS10091 is game 3582 on RetroAchievements
[net] download: HTTP 200, wrote 225884 bytes, chunked=yes, complete=yes
[set] READY. The JSON is at ux0:pspemu/RA/ULUS10091.JSON
```

**And the file is correct, checked by content and not by size.** `json.load()`
parses it, it carries all 144 achievements and the 5274 bytes of rich presence.
Compared byte for byte against what the server sends now, they differ by **6 bytes**
and all six are inside the `Created`/`Modified` of the synthetic *Warning: Unknown
Emulator* achievement, which the server fills with the time it generates it.
Everything else is identical.

That is stronger than a size that adds up: the chunking was undone without leaving a
single `807e` inside the JSON.

Both banners came out (`send=0x00000000` on both), because both go before the
download. Whatever happens to notifications afterwards no longer matters: with no
set there are no achievements to announce.

---

## Step 3: turn the JSON into definitions — DONE AND VERIFIED ON HARDWARE

`setjson.c`, a small but genuine JSON scanner. And it needs to be one: **searching
the file for `"Title":"` does not work.** In the Mega Man set `Title` appears 387
times and only 144 of them belong to achievements — the rest are the game's name and
the leaderboards'. You have to know which object you are in, which means counting
braces; and counting braces forces you to respect strings, because the definitions
contain `{`, `}` and `[`.

### The oracle

`tools/ra_fetch.py` already does this conversion in Python and is the format's de
facto specification. So the test does not compare against something hand-written: it
compares the C parser's output with the script's **over the same JSON**.

```
Mega Man (3582)        144 achievements    IDENTICAL byte for byte
Ridge Racer 2 (18080)   89 achievements    IDENTICAL byte for byte  (56 unofficial left out)
```

Over three different splits — all at once, byte by byte and 2048 — and against a
**real** run of `ra_fetch.py`, not just against its rules re-imported. A set
downloaded on the console and one downloaded on the PC are the same file.

### What the tests found, and the console did not

- **`"Points":5,"Flags":3` read `Flags = 53`.** The digit accumulator was only reset
  in a branch the keys' `:` never reached. With that, the real set's 144 achievements
  were all discarded as "unofficial".
- **A trailing space in the title.** `" ".join(s.split())` does not leave one, so the
  output was not identical. It forces noting the space as pending and writing it only
  if something follows.
- **JSON escapes were not being decoded.** `json.loads()` does decode them, so a
  title with a `\"` would have come out differently on the console and on the PC.
- **A marker that looked like an achievement got through** if the array was not
  checked to be `Achievements`. A mutation said so; the test had no bait for it.

14 mutations tried, 14 detected. Four of them survived the first attempt and each one
pointed at a real hole in the test, not a false positive.

### The file layer

`ra_api_json_to_set()` reads the JSON **twice**: the first pass only to get the
game's id and title, which go in the header **before** the definitions — the plugin's
reader looks for the `game` line in the first 2 KB. Writing it at the end would have
saved a read and broken game detection. Reading 226 KB twice off a card is cheap;
changing the format to avoid it is not.

The `.JSON` is **left** on the card: it is 226 KB already downloaded, and keeping it
allows re-converting without asking again if the format or the achievement cap ever
changes.

### Verified on hardware (24 Aug 2026)

The complete path, in one boot, with the RA folder empty except for the mailbox:

```
[RA-PSP] set: no definitions for ULUS10091. Requested from the Vita side
[notify] send=0x00000000 "RA: downloading this game's achievements, hold on..."
[net] read 884 bytes                                        <- r=gameid
[set] ULUS10091 is game 3582 on RetroAchievements
[net] download: HTTP 200, wrote 225884 bytes, complete=yes
[set] converted: game 3582, 144 achievements; skipped 0 and 0
[set] READY: .../RA/ULUS10091.TXT written. REBOOT THE VITA
```

**The file the console wrote is IDENTICAL byte for byte to the one `ra_fetch.py`
produces on the PC** — all 144 `cheevo` lines and the `game` line. The PC is no
longer needed.

And the next boot confirms it from the other side:

```
[RA-PSP] cheevos: ULUS10091.TXT -> 143 registered, 0 rejected, 0 over-long lines
[RA-PSP] cheevos: 143 active of 143, arena 214976/327680 bytes
```

`214976` is the same exact number as with the PC's set: the same memory footprint.

### Where the download goes: three modules, and why

> **This section is SUPERSEDED.** The design it describes — `a2` downloading the set
> during SceShell's startup, before loading the notification sysmodule — required
> knowing what to download before starting, and at startup that is only known from
> the previous session: which is to say it required a reboot, which is exactly what
> had to be removed. It is kept because the measurements and the reasoning about
> imports still hold, and because the current design is the same trick in another
> process. See "Removing the reboot" below.

Receiving from the network breaks `SceNotificationUtil`, and the ceiling is low.
Everything measured:

| bytes | when | banners |
|---|---|---|
| 128 (8×16) | in-game | intact |
| 256 | in-game | **dead** |
| 2954 (3 tx) | at startup | intact |
| **20842 (gzip)** | **at startup** | **dead** |
| 225884 | at startup | **dead** |
| 225884 | in-game | **dead** |

A set is 21 KB even compressed, so **the download crosses the ceiling every time**.
Two iterations were spent choosing which session went mute:

- download in-game → the session with no set goes mute (nothing to announce). 1
  reboot.
- download at startup → the next one goes mute, the one you actually play. 2
  reboots. Worse.

**The way out is a different question: what if the sysmodule is loaded AFTERWARDS?**

What is measured is that *reloading* it after breaking it does not help. That is not
the same as loading it for the first time with the reads already done. And in the
SceShell instance that matters, **we** are the ones who load it — the log says so:
`sceSysmoduleLoadModule(NOTIFICATION_UTIL) = 0x00000000`, i.e. it was not there.

So the order becomes:

```
ra_spike_a2   1. sceSysmoduleLoadModule(NET)
              2. load ra_fetch.suprx       -> downloads the set and does NOT return until done
              3. sceSysmoduleLoadModule(NOTIFICATION_UTIL)     <- afterwards
              4. load ra_notify.suprx
```

**And three modules are needed, not two.** The natural thing would be for `a2` to do
the downloading, and it cannot: `a2` *is* loaded by taiHEN, and a taiHEN plugin
cannot statically import a sysmodule that is not already in the process — Spike A's
finding. The separation of imports is the proof that the design holds up:

| module | imports | can run |
|---|---|---|
| `ra_spike_a2` | none | taiHEN loads it |
| `ra_fetch` | `SceNet` | **before** the notification sysmodule |
| `ra_notify` | `SceNet` + `SceNotificationUtil` | only afterwards |

`ra_fetch` shares its sources with `ra_notify` without copying them, does its work
blocking in `module_start` — so `a2` does not carry on until it finishes — and `a2`
unloads it as soon as it returns, taking its buffers with it, the inflate's 32 KB
window included.

`ra_notify` only **records** in `<ms>/RA/PENDING.TXT`, which touches no network: the
session where the missing set is discovered keeps its banners intact.

**This was UNVERIFIED.** It was a bet with a reasonable basis, not a measured fact,
and the log settles it in one boot: if `ra_notify`'s banners come out with
`send=0x00000000` after `ra_fetch` has downloaded 21 KB, the bet was good. If they
come out with `0x80106301`, the order does not matter and it is back to downloading
in-game, which is the state that does work.

### The prediction that came true to the digit

```
[net] download: HTTP 200, wrote 225884 bytes
[notify] send=0x80106301 "RA: achievements downloaded. Reboot the Vita"
[notify] send=0x80106301 "HELLO ULUS10091 RockmanRockman 3582"
```

The notifications died **right after** the 226 KB. The two banners that were seen are
the ones that go before touching the network — which is why the warning to the user
goes where it goes: it was the only window available.

That closes the design's last doubt. The download session loses its notifications and
**it does not matter**, because there was no achievement to announce: the PSP side's
heartbeat said `cheevos=0/0`.

### gzip: what it would buy and what it would not

Measured: the server **does** support gzip, and the response drops from 225885 to
**20848 bytes** on the wire (8910 for Ridge Racer). It is a `1f 8b 08` with raw
DEFLATE behind it, with no extras in the header.

**What it does NOT buy:** saving the banners with the game running. 20848 bytes is
81× the threshold measured in-game (between 128 and 256). What worked for that was
moving the download to startup, not compressing.

**What it would buy:** safety on the one read that is still a leap in the dark. At
startup, 2954 bytes over three transactions are verified and now 225884 in one go
too (see above) — but that is **one** console and **one** measurement. gzip would
leave that read at 21 KB, 7× what is verified instead of 76×.

**What it costs:** there is no user-mode decompressor. `ksceGzipDecompress` exists
(`psp2kern/kernel/utils.h`) but it is **kernel**-mode, and `ra_notify.suprx` is a
user module inside SceShell; there is no `SceDeflt` stub in VitaSDK. So it would be
about 400 hand-written lines of `inflate`, with dynamic Huffman and a 32 KB window,
in a `-nostdlib` module.

It is very testable — I have the real 20848 bytes and I know they have to produce
225885 byte for byte — but it is delicate code, bought to gain margin on something
that already works. Noted, not done.

---

## Removing the reboot: who downloads and who waits

The reboot **was not imposed by the Vita, it was imposed by the PSP side**. The
plugin loaded the set once, when the game started; if it was not there, it sent
`NOSET` and carried on as though the game had no achievements. When the download
finished — seconds later, with the game still on its loading screen — the file was
already on the card and nobody cared, because the decision had been made.

Two changes, and they are independent.

### 1. The PSP side waits for the file (this removes the reboot, and it is safe)

`wait_and_load_set()` in `src/main.c`. The hash moved **ahead** of the `HELLO`,
because everything that depends on the set has to come after the wait: the `HELLO`
carries the RetroAchievements id, which comes from the set's `game` line.

```
load the set  ->  hash  ->  NOSET  ->  WAIT  ->  load  ->  HELLO  ->  parse_all
```

The timings leave plenty of room: the `NOSET` goes out around t=1.2 s and the game's
first memory change does not arrive until t=14 s. And **waiting freezes nothing**:
this is the monitor thread, at priority 0x40, below the game's threads (~0x20). The
game runs the same; the only thing delayed is memory watching, which without
definitions had nothing to watch. Hence the default deadline of 120 s
(`set_wait_ms`): waiting too long costs nothing, waiting too little costs a whole
session.

For "the file exists" to mean "the file is complete", the Vita side writes to
`<set>.PART` and **renames at the end**. Without that, the PSP could open it with 30
achievements of 143 written and keep those 30 for the whole session, with nothing in
any log to explain it. It is covered in `tests/auth_test.c` case 30: a failed
conversion leaves no `.PART`, does not create the good name, and does not destroy the
set that was already working.

### 2. The download moves into the Adrenaline process (this is the bet)

With only the above, there is still a mute session: the download crosses the ceiling
every time, and if `ra_notify` does it, SceShell eats it — and SceShell is where the
notifications live. No reboot, but that playthrough runs without banners.

**What had never been tried is downloading from ANOTHER process.** Every measurement
in the table is of SceShell receiving. If the damage is local to the process that
receives, then downloading the set from the Adrenaline process means SceShell never
notices and there is neither a mute session nor a reboot.

That is why `ra_fetch` changes both place and shape:

| before | now |
|---|---|
| in SceShell, loaded by `ra_spike_a2` | in Adrenaline, loaded by `ra_adren` (`*PSPEMUCFW`) |
| read `PENDING.TXT` from the previous session | watches the mailbox live |
| blocked in `module_start` | a thread, alive while you play |
| required a reboot | arrives in time for the session in progress |

And `ra_adren` is needed for the same reason `a2` was: `ra_adren` **is** loaded by
taiHEN, so it cannot import `SceNet` statically; it loads the sysmodule and then
starts `ra_fetch`, which does import it.

**The hash stays on the PSP side, and that is not laziness.** Adrenaline mounts the
ISO, so the PSP reads `PSP_GAME/PARAM.SFO` and `PSP_GAME/SYSDIR/EBOOT.BIN` —
precisely the two files in RA's algorithm. From the Vita an ISO is an opaque file:
you would have to implement ISO9660 by hand, and with `.cso` decompression on top, to
arrive at the same hash that is already verified against two games.

### VERIFIED ON HARDWARE (24 Aug 2026): the damage is per process

All three doubts were settled in one playthrough, and all three in our favour.

```
ra_adren.log   [adren] thread up, pid=0x000927A1
               [adren] sceSysmoduleLoadModule(NET) = 0x00000000        <- 1
ra_fetch.log   [net] read 884 bytes
               [net] download: HTTP 200, wrote 20827 bytes, gzip=yes, complete=yes
               [set] inflated: 225878 bytes
               [set] READY: ux0:pspemu/RA/ULUS10091.TXT written
ra_notify.log  [notify] thread up, pid=0x00011979                      <- another process
               [notify] send=0x00000000 "RA: achievements downloaded, they count now"   <- 2
               [notify] send=0x00000000 "HELLO ULUS10091 RockmanRockman 3582"
               [notify] send=0x00000000 "Unlocked: Ach! You Followed Me?!"
               [api]    awardachievement 172692 -> HTTP 200
```

1. **`NET` does load under `*PSPEMUCFW`**: `0x00000000`. `NOTIFICATION_UTIL` still
   gives `0x8002D0F3` in that process — that is the library, not the mechanism.
2. **The damage is LOCAL TO THE PROCESS THAT RECEIVES.** One process downloaded
   20827 bytes and another kept notifying with `send=0x00000000`, the achievement's
   banner with the game running included. Every measurement in the table above was of
   SceShell receiving; none said anything about another process, and that was the way
   out.
3. **Adrenaline never noticed**: the game carried on, the achievement fired at
   t=146 s and the server accepted it.

Three iterations were spent trying *not to break it* (gzip, moving the download to
startup) or *to repair it* (reloading the sysmodule, `BgAppInitialize`,
`CleanHistory` — all three failed). The way out was to break it **in a process that
does not use it**.

And in passing: `set: ms0:/RA/ULUS10091.TXT appeared after 16000 ms`, out of a
120000 ms deadline. The hash cost 1023 ms and the whole download 16 s.

### The fallback, which is no longer needed but stays

`ra_notify` keeps the fallback path: on seeing a `NOSET` it waits 45 s for
`ra_fetch` to leave the file, and if it does not appear **it downloads it itself**,
warning on screen *before* starting — afterwards there is no way to warn. That leaves
two possible outcomes and neither is the old one:

| | achievements | banners | reboot |
|---|---|---|---|
| `ra_fetch` downloads it | yes | **yes** | no |
| fallback from SceShell | yes | no, until reboot | **no** |

The banner `RA: achievements downloaded, they count now` is the visible proof: it
comes out *after* another process has downloaded 21 KB. If it appears, the damage is
local to the process.

---

## Step 3: writing the set

The format already exists and the reader already exists. `tools/ra_fetch.py` is the
specification: `game` and `cheevo` lines, tabs as the separator, titles trimmed to
the banner's length. Reimplementing it writing from the Vita side is mechanical
work.

One detail that is not: `escape_title()` collapses spaces **and tabs**, because the
tab is the separator. A title with a tab in it would break the file.

---

## The order

1. ~~**The hash**~~ — done and verified against `r=gameid` with two games.
2. ~~**Passing the hash to the Vita side and resolving `r=gameid` there.**~~ —
   written.
3. ~~**`r=patch` to disc**~~ — done and verified: 225884 bytes written, valid JSON,
   with no chunking inside it.
4. ~~**The parse into `<DISCID>.TXT`**~~ — done and verified: the file the console
   writes is identical to the PC's.
5. ~~**gzip**~~ — done, and **refuted as a solution**: 20842 bytes at startup kill
   the banners too. It serves as margin (7× what is verified instead of 76×), not as
   a fix.
6. ~~**Removing the reboot**~~ — the PSP side waits for the file. Done, and it depends
   on no bet.
7. ~~**Removing the mute session**~~ — downloading from the Adrenaline process. Done
   and **verified on hardware**: the notification damage is local to the process that
   receives.

All seven closed. The console identifies the game itself, downloads its definitions
and reports the achievement with no PC, no reboot and without losing a single banner.

Each step is one boot and leaves something verifiable in the log. None depends on the
next one working.
