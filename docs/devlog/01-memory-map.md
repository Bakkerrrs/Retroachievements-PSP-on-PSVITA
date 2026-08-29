# The PSP memory map, as far as user-mode games are concerned

Everything here has a provenance. Anything that is an assumption is marked as
one.

## Main RAM partitions

| Partition | ID | Base (cached) | Size | Contents |
|---|---|---|---|---|
| Kernel | 1 | `0x08000000` | 4 MB | kernel modules, `ra_psp.prx` among them |
| User | 2 | `0x08800000` | 24 MB | the game's EBOOT plus everything the game allocates |

Provenance — `ARK-4/common/include/ark.h`:

```c
#define USER_BASE 0x08800000       // user partition (p2)
#define KERNEL_BASE 0x88000000     // kernel partition (p1)
#define GAME_TEXT (USER_BASE + 0x4000)  // game's main elf load address
#define USER_SIZE (24 * 1024 * 1024)
#define KERNEL_SIZE (4 * 1024 * 1024)
#define EXTRA_RAM 0x8A000000       // extra RAM (on 2k+ or vita)
#define EXTRA_RAM_SIZE (32 * 1024 * 1024)
#define MAX_HIGH_MEMSIZE 55        // max ram that can be given to user
```

and `ARK-4/common/include/sdk.h`:

```c
#define GAME_MEMORY_START 0x08800000
#define GAME_MEMORY_SIZE  0x1800000
```

**The plugin does NOT take these values as truth.** It queries
`sceKernelQueryMemoryPartitionInfo(2, &info)` at runtime and only falls back to
the literals if the query fails. The reason: on the PSP-2000 and later, ARK-4's
*highmem* setting can grow the user partition beyond 24 MB
(`sctrlGetInitPARAM("MEMSIZE", ...)` in `plugin.c:600`), and hardcoding the size
would break exactly the models we care about.

## Other regions

| Region | Address | Size | Notes |
|---|---|---|---|
| VRAM | `0x04000000` | 2 MB | framebuffer and textures; does not show up in the partition query |
| Scratchpad | `0x00010000` | 16 KB | fast per-core memory. **Not read**: its contents only mean anything in the context of the thread using it |
| Extra RAM | `0x0A000000` | 32 MB | PSP-2000+ only; normally reserved for the kernel/CFW unless highmem is on. **Not verified on hardware by this project** |

## Segment mirrors (aliasing)

The same physical memory is visible through several windows:

```
0x08800000   user,   cached        <- the view the game itself uses
0x48800000   user,   uncached
0x88800000   kernel, cached
0xA8800000   kernel, uncached
```

`src/memory.h` collapses them with:

```c
#define RA_MEM_NORMALIZE(a) ((u32)(a) & 0x1FFFFFFFu)
```

which is MIPS' standard segment masking. Reads are **always issued through the
cached view**, the same one the game's code uses; that way we observe its writes
with no extra synchronisation (see risk R4).

Note: `pspsdk/src/sdk/fixup.c:98` contains an independent use of this same
masking to build MIPS jumps (`(u32)addr & 0x03FFFFFF`), which confirms the
segment convention.

## Careful: ARK-4 uses the start of the user partition

`ARK-4/common/include/ark.h`:

```c
#define ARK_CONFIG 0x08800010  // ARK Runtime configuration backup address
```

The first bytes of the user partition hold ARK's runtime configuration. The
plugin is read-only, so there is no risk of corrupting it, but it is worth
knowing when interpreting values read there.

## What the plugin considers "game memory"

`src/memory.c` builds the region table like this:

- `user` — from the partition query, `game_visible = 1`
- `vram` — `0x04000000` + 2 MB, `game_visible = 1`
- `kernel` — from the partition query, `game_visible = 0`

`ra_mem_valid()` rejects, by default, any read outside a `game_visible` region.
The config file's `allow_nongame` option turns that off, but it is meant for
debugging only: we are in kernel mode.
