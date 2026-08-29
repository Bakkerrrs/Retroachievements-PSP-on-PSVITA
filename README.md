# ra_psp — RetroAchievements for PSP games

[![build](../../actions/workflows/build.yml/badge.svg)](../../actions/workflows/build.yml)

Unlock RetroAchievements while playing PSP games on a PlayStation Vita running
Adrenaline. Achievements are evaluated on the console, banners are drawn natively
over the running game, and unlocks are reported to your RetroAchievements account.

No PC step. The console identifies the game itself, downloads its own achievement
definitions, and starts counting — in the same session you are already playing.

<!-- A screenshot of the profile page belongs here. -->

    Mega Man: Powered Up — PlayStation Portable
    Mega Man is rushing through Proto Eye's Stage | Normal | ❤️x2

## What works

Everything below is verified on hardware, not inferred.

| | |
|---|---|
| Achievement evaluation | The real `rcheevos` library runs inside the PSP kernel plugin. 143/143 definitions of *Mega Man: Powered Up* parse and evaluate |
| Unlock notifications | Native Vita banners drawn over the running game |
| Reporting to your account | `awardachievement`, with the same request shape `rcheevos` uses |
| Session and ping | `startsession` and `ping`, at the cadence `rc_client` uses (30 s, then 120 s) |
| Rich presence | The profile shows what you are doing right now, evaluated from the game's memory |
| Definitions without a PC | The console hashes the disc, resolves it with `r=gameid`, downloads `r=patch`, and loads it — no reboot, no PC |
| Already-earned filter | An achievement you already own does not fire a banner or a duplicate report |

## What does not work

| | |
|---|---|
| **Hardcore mode** | Not possible under Adrenaline: its save states are an automatic disqualification under [RetroAchievements' rules](docs/devlog/14-client-recognition.md), and a plugin cannot block them |
| **Leaderboards** | Not implemented |
| **Recognised client** | RetroAchievements does not know this client yet, so it injects a `Warning: Unknown Emulator` entry into every set. Softcore unlocks work normally; see [`docs/devlog/14`](docs/devlog/14-client-recognition.md) |
| **Bare PSP hardware** | The networking and notification half lives on the Vita side. On a PSP without a Vita around it, there is nothing to talk to |

## Requirements

- A PS Vita with **Adrenaline** and **taiHEN**
- A PSP game with a RetroAchievements set
- A RetroAchievements account

## Install

Short version; the full walkthrough with the reasoning behind each step is in
[`docs/install.md`](docs/install.md).

1. Copy `ra_psp.prx` to `ms0:/SEPLUGINS/` and register it in `game.txt`.
2. Copy the four `.suprx` modules to `ur0:tai/`, and add two lines to
   `ux0:tai/config.txt`.
3. Put your RetroAchievements user and password in
   `ux0:pspemu/RA/ra_psp_auth.txt` — the plugin exchanges them for an API token
   on first run and **rewrites the file without the password**.
4. Start the game.

Everything the project reads or writes lives in one folder,
`ux0:pspemu/RA/` — which is what the PSP side calls `ms0:/RA/`. See
[`docs/file-layout.md`](docs/file-layout.md).

## How it works

The PSP side cannot reach the network and the Vita side cannot read the game's
memory, so the two halves talk through a file on the memory stick.

```
    PSP side (kernel PRX)                  Vita side (taiHEN modules)
    ─────────────────────                  ──────────────────────────
    reads the game's RAM
    evaluates rcheevos triggers
    writes  UNLOCK / RP / NOSET  ──────▶   MAILBOX.TXT
                                              │
                                              ├─▶ ra_notify   banner + report
                                              └─▶ ra_fetch    downloads the set
```

Four Vita modules, and each one is where it is for a measured reason — including
one that exists only because network reads break the notification library in
whatever process performs them. [`docs/architecture.md`](docs/architecture.md)
explains the whole shape.

## Build

```bash
make            # both sides
make psp        # the PSP kernel plugin only  (needs PSPSDK)
make vita       # the four Vita modules only  (needs VitaSDK)
make test       # host tests, no console needed
```

`make dist` lays out a directory you can copy onto the memory stick as-is.

CI builds both sides on every push, which is what the badge above reports — so
"does this actually compile" is a question you do not have to take on trust.

## Documentation

| | |
|---|---|
| [`docs/install.md`](docs/install.md) | Step by step, both sides |
| [`docs/architecture.md`](docs/architecture.md) | The four modules, the mailbox, why each piece lives where it does |
| [`docs/configuration.md`](docs/configuration.md) | Every setting in `RA_PSP.TXT` |
| [`docs/file-layout.md`](docs/file-layout.md) | What each file on the memory stick is |
| [`docs/troubleshooting.md`](docs/troubleshooting.md) | Which log to read for which symptom |
| [`docs/devlog/`](docs/devlog/) | How this was built: every measurement, and every idea the hardware refuted |

The devlog is not marketing. It is the working record — including the
hypotheses that turned out to be wrong, kept because the reasoning that killed
them is the useful part.

## License

MIT — see [`LICENSE`](LICENSE).

`third_party/rcheevos/` is RetroAchievements' own evaluation library, also MIT,
with its licence copied unmodified in
[`third_party/rcheevos/LICENSE`](third_party/rcheevos/LICENSE). Which files were
vendored, from which commit, and why not the whole repository:
[`third_party/rcheevos/UPSTREAM.md`](third_party/rcheevos/UPSTREAM.md).
