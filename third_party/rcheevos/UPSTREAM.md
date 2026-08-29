# Vendored rcheevos

Origin: <https://github.com/RetroAchievements/rcheevos>
Commit: `f1417fbf2236936e8334533628b2948dfa4a46d0`
Licence: MIT, in `LICENSE` (copied unmodified from the original repository).

## What is here, and what is not

**Only the evaluation core.** Ten files:

```
src/rcheevos/trigger.c    condset.c    condition.c   operand.c
                memref.c  value.c      alloc.c       format.c
                richpresence.c
src/rc_util.c
src/rhash/md5.c           md5.h
```

`richpresence.c` (928 lines) was added for the profile's presence, and it
brought no new dependency: it uses 41 `rc_*` functions and all 41 were already
here. From libc only `memcpy`, `memset`, `strlen`, `strncmp`, `isspace` and
`snprintf`, all exported by `SysclibForKernel`.

**And it carries a condition tied to THIS commit.** The arena rewind `src/rp.c`
performs after `rc_parse_richpresence()` is correct because not one live byte of
rcheevos is left above the buffer it is handed. That is not an API guarantee, it
is a measured property of this version's parser:

```
make -C tests churn DEFS=<set>.TXT RP=<script>.rp
```

If the commit above is changed, **that measurement has to be redone before
trusting the rewind again**. If it stopped coming out at zero, `src/rp.c` would
be throwing away live memory inside a kernel module.

`md5.c` was added for phase 6: the `awardachievement` signature is an MD5 of
`id + user + hardcore`. It is the public-domain implementation by
L. Peter Deutsch that rcheevos already ships, self-contained (only `<stddef.h>`
and `<string.h>`), and it is used by **the Vita side**, not the PSP PRX. Writing
an MD5 by hand when upstream already ships a tested one would have been free and
worse.

Deliberately **NOT** here: `rc_client.c`, `rc_runtime.c`, `runtime_progress.c`,
`rc_compat.c`, `rapi/`, `rhash/` and `rc_libretro.c`. Those are the convenience
and networking layer, and they drag in `pthread_mutex_*`, `md5_*` and `gmtime`,
which do not exist in a PSP kernel module built with `-nostdlib`. Without them
the core fits in 30 KB and needs no threads.

`rc_validate.c` is not here either: it is a validator for set definitions, it
takes no part in evaluation, and on top of that it does not compile with
psp-gcc 15.2.0 because of a type error of its own (`incompatible pointer type`
in `rc_validate_get_comparison`).

The headers in `include/` are complete except for `rc_client*.h`, `rc_hash.h`,
`rc_api_*.h` and `module.modulemap`, which correspond to what is not compiled.

## No patches

**Not one line of rcheevos is modified.** Everything needed to make it work here
lives outside, in `src/rc_shim.c`:

| gap | how it is filled |
|---|---|
| double-precision soft-float, `__udivdi3` | `-lgcc`, which the toolchain already ships |
| `__assert_func` | `-DNDEBUG` |
| `_ctype_` | table built in `rc_shim.c`, checked against `<ctype.h>` |
| `malloc`/`calloc`/`realloc`/`free` | bump arena in `rc_shim.c` |
| `fmod` | implemented in `rc_shim.c` |

Having no patches is what makes updating cheap: copy the nine files from a newer
commit and rebuild.

## How it is built

Its own rules in `src/Makefile` (`RC_CFLAGS`), kept apart from the plugin's: no
`-Wall -Wextra`, because warnings from third-party code are not our debt and
would bury the ones that are.

## The measurement

Everything above comes from
[`docs/devlog/09-rcheevos-viability.md`](../../docs/devlog/09-rcheevos-viability.md),
which includes the commands to reproduce it.
