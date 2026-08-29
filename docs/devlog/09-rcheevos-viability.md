# Phase 4 — rcheevos inside a PSP kernel module

**Answer: yes. The project does not have to be split into two modules.**

Measured, not assumed. Everything below can be reproduced with the commands at
the end.

## Why this had to be asked before writing anything

`ra_psp.prx` is a **kernel** module linked with `-nostdlib`. There is no newlib:
all `SysclibForKernel` exports is `memcpy`, `memset`, `strlen`, `strcmp`,
`strncmp`, `memcmp`, `memmove`, `snprintf` and `strtoul`.

rcheevos is an ordinary C library that includes `<stdlib.h>`, `<math.h>`,
`<ctype.h>`, `<assert.h>` and `<stdio.h>`. If it needed more libc than there is,
the consequence was not "add an `#include`": it was **splitting the project into
a kernel module that reads memory and a user module that evaluates**, with a
channel between the two. That is a redesign, and it is better known up front than
halfway through.

## The experiment

Clone rcheevos, compile it with the plugin's real flags, and look at which
symbols are left unresolved.

**16 of the core's 17 files compile** with `psp-gcc` without touching anything.
The one that fails is `rc_validate.c` — a validator for set definitions, which
takes no part in evaluation — and it fails because of a type error of theirs
(`incompatible pointer type` in `rc_validate_get_comparison`), not because of
anything PSP-related.

### First attempt: the whole core

Unresolved: soft-float, `malloc`, `fmod`, `_ctype_`, `__assert_func`,
`__udivdi3`, **`pthread_mutex_*`**, **`md5_*`** and **`gmtime`**.

The last three groups looked ominous, but they come from specific places:

| symbol | file | what for |
|---|---|---|
| `pthread_mutex_*` | `rc_compat.c` | the multithreading compatibility layer |
| `md5_*` | `runtime.c`, `runtime_progress.c` | serialising progress (save states) |
| `gmtime` | `rc_compat.c` | date formatting |

None of the three is needed in order to **evaluate**. They belong to the
convenience layer.

### Second attempt: the evaluation core only

`trigger.c`, `condset.c`, `condition.c`, `operand.c`, `memref.c`, `value.c`,
`alloc.c`, `format.c`, `rc_util.c`, with `-DNDEBUG`.

Unresolved, the complete list:

```
__adddf3 __ashldi3 __divdf3 __eqdf2 __extendsfdf2 __fixunsdfsi __floatdidf
__floatsidf __floatunsidf __muldf3 __subdf3 __truncdfsf2      <- soft-float
_ctype_                                                        <- the ctype table
calloc free malloc realloc                                     <- the allocator
fmod                                                           <- libm
```

Four groups. And the first, which is the longest, **costs nothing**:

```
/usr/local/pspdev/lib/gcc/psp/15.2.0/libgcc.a   contains __adddf3, __muldf3, __udivdi3
```

It is right there; `-lgcc` was simply missing from the link. `-nostdlib` removes
libgcc too, and that is a configuration oversight, not a platform limitation.

`__assert_func` disappears with `-DNDEBUG`.

### Third attempt: link it for real

With `-lgcc` and a minimal shim (arena, `fmod`, ctype table), linked against
`libpspkernel` with the PRX linkfile:

```
link OK, 0 unresolved symbols
text 30112   data 4   bss 65540 (the shim's pool)
```

**30 KB of code.** The whole plugin weighs 35,666 bytes today, so rcheevos more
than doubles it — and it does not matter: the kernel partition is 3 MB
(`0x08000000-0x082FFFFF`, read on hardware), so this is 1 % of it.

## Linking is not the same as working

The link only says no symbol is missing. To check that it **evaluates**, a host
test with a definition hand-written in RetroAchievements' MemAddr syntax, using
**addresses we verified on this console**:

```c
const char *memaddr = "0xH00ae7676=1_0xH00af67f4=3";
/*                     stage_id == 1        player_status == 3
 *                     (Cut Man New Style)  (Dead)              */
```

```
rc_trigger_size = 256 bytes
stage=1  status=1  -> 0   (0 expected)
stage=1  status=3  -> 1   (1 expected)     <- fires
stage=34 status=3  -> 0   (0 expected)     <- and only in the right stage
```

rcheevos parses the definition, evaluates it against our `peek` and fires where it
should. The callback's signature matches exactly the one `ra_mem_read()` already
had:

```c
uint32_t (*rc_peek_t)(uint32_t address, uint32_t num_bytes, void *ud);
```

A note about address spaces: rcheevos works in **RA addresses**, so the
`psp = ra + 0x08000000` conversion goes inside our peek. That leaves `ra_map.c`
exactly where it belongs and forces no change to rcheevos.

## What the shim actually has to be

The test's shim was there to measure the link, not to be used. Three things have
to be done properly:

1. **`_ctype_`** — I zeroed it, and **that would break the parser**: `isdigit()`
   would always return false and no definition would parse. In the host test it
   worked because there is a real ctype there. The correct table is needed, 257
   bytes. *This is exactly the class of bug a successful link hides.*
2. **The allocator** — rcheevos allocates at **parse** time, not per frame, so a
   bump arena with no real freeing fits well and does not fragment. But the size
   has to be **measured**: a two-condition trigger took 256 bytes, and the Mega
   Man set has 143 achievements. Picking 64 KB because it sounds right is the
   class of number that blows up on hardware three weeks later.
3. **`fmod`** — only the modulo operator in definitions uses it. The test's
   version casts to `long` and breaks on large values.

## What is still unknown

**Where the definitions come from.** It was noted earlier that RA's API returns
the `MemAddr` field as an MD5 hash, not as definition text. If that is confirmed,
phase 5 needs another way to obtain definitions, and it has to be found before
depending on it. **It does not affect phase 4**, because the definitions there are
written by hand — like the one above.

## Reproducing it

```sh
git clone --depth 1 https://github.com/RetroAchievements/rcheevos.git
export PSPDEV=/usr/local/pspdev PATH=$PSPDEV/bin:$PATH
F="-I rcheevos/include -I rcheevos/src -I rcheevos/src/rcheevos \
   -Os -G0 -std=c99 -fno-pic -mno-check-zero-division -DNDEBUG -c"
for b in trigger condset condition operand memref value alloc format; do
  psp-gcc $F -o $b.o rcheevos/src/rcheevos/$b.c
done
psp-gcc $F -o rc_util.o rcheevos/src/rc_util.c
psp-nm -u *.o | awk '/^ *U/{print $2}' | sort -u
```


---

# Run on hardware

Run of 23 Aug, Mega Man: Powered Up, with
`docs/devlog/configs/achievements.txt`.

```
[RA-PSP] cheevo 1 'Enter Cut Man': active (144 bytes)
[RA-PSP] cheevo 2 'Die on Cut Man': active (208 bytes)
[RA-PSP] cheevo 3 'Take a hit': active (192 bytes)
[RA-PSP] cheevos: 3 active of 3, arena 1824/196608 bytes
...
[RA-PSP] ACHIEVEMENT 1 unlocked: Enter Cut Man
[RA-PSP] ACHIEVEMENT 3 unlocked: Take a hit
[RA-PSP] ACHIEVEMENT 2 unlocked: Die on Cut Man
```

(The per-achievement `active (N bytes)` line was dropped later, when full sets of
144 made one line per achievement flood the log. The summary line stayed.)

`MAILBOX.TXT` holds exactly three `UNLOCK` lines, the Vita side consumed all
three with 0 partial reads, and all three banners appeared on screen.

What the run confirms, point by point:

| property | evidence |
|---|---|
| All three definitions parse on the console | 144 / 208 / 192 bytes, `3 active of 3` |
| Nothing unlocks at startup | `cheevos=0/3` in the t=30 s heartbeat, with the game already at the menu |
| Each one fires where it should | `ACHIEVEMENT 1` right after `stage_id 0x22 -> 0x01`; `ACHIEVEMENT 3` after `health 0x1C -> 0x1A`; `ACHIEVEMENT 2` after `health 2->0` + `player_status 1->3` |
| None repeats | three lines in the log, three in the mailbox, and the game ran 4 s longer after the last one |
| `Take a hit` does not fire on a refill | `health 0 -> 28` at t=44015 produced nothing (health goes **up**) |

rcheevos' `WAITING` state works on hardware: on entering the game, `stage_id` was
0 and `health` was 0, and nothing fired until the conditions became genuinely
true.

## The number that matters for phase 5

`arena 1824/196608 bytes` for three simple definitions. That figure called for a
scaling measurement, and the measurement produced something that has to be solved
before phase 5:

| achievements | conditions each | arena | bytes/achievement | fits in 192 KB? |
|---|---|---|---|---|
| 10 | 5 | 15,680 | 1,568 | yes |
| 50 | 5 | 78,400 | 1,568 | yes |
| 100 | 5 | 156,800 | 1,568 | yes |
| 143 | 5 | — | ~1,570 | **no: it runs out at number 125** |

**1568 bytes per achievement, and it scales linearly.** There is no memref sharing
between triggers: each independent `rc_parse_trigger` allocates its own. The Mega
Man set's 143 definitions **do not fit** in 192 KB.

It does not bite today, because `RA_CHEEVO_MAX` is 32 achievements (~50 KB). For
the whole set there are two ways out and the choice belongs to phase 5: grow the
arena, or share memrefs between triggers the way `rc_runtime` does — which is
precisely one of the conveniences we left out.

## The bug the measurement exposed, and it was a serious one

While measuring the scaling, the program **segfaulted**. It was not the measuring
program's fault.

```
no. 13: parsing with 21520 bytes free...
no. 14: parsing with  8032 bytes free...
Segmentation fault
```

**`rc_parse_trigger` does not check the return of its own `malloc`s.** With 8 KB
free, the trigger buffer's allocation went through — my check accepted it — and
the parse blew up *afterwards*, allocating memrefs internally.

On the host that is a segfault. Here we run in **kernel mode**: there is no
segfault, the console goes off.

The previous version of `cheevos.c` only checked the trigger's buffer, so it was
vulnerable to exactly this. The fix is to demand headroom **before** parsing, and
the headroom comes from measuring real consumption against the declared size:

| conditions | `rc_trigger_size` | arena consumed | ratio |
|---|---|---|---|
| 1 | 184 | 440 | 2.39x |
| 5 | 472 | 984 | 2.08x |
| 20 | 1,552 | 4,368 | 2.81x |
| 40 | 2,992 | 8,368 | 2.80x |
| 150 | 10,912 | 33,184 | 3.04x |

It climbs and settles around 3x. `RA_CHEEVO_ARENA_FACTOR` is **6**, twice the
worst case observed, with a 4 KB floor. When the price of being wrong is the
console, you pay for the margin.

There is a host test that exhausts the arena and checks that it refuses to parse;
removing the guard makes it fail. What that test does **not** demonstrate is that
the guard prevents the crash — on the host rcheevos uses the host's `malloc`, so
the arena is not in its way. That it prevents it comes from the ratio
measurement.

Worth pointing out how it turned up: no test and no review found it. It turned up
because I wanted to put a number on memory consumption and the program fell over.
The hardware run had gone perfectly and this bug was there all the same, waiting
for a config with more achievements or longer definitions.
