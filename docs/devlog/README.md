# Devlog

The working record of how this was built. It is not documentation of the
finished thing — for that, start at [`docs/install.md`](../install.md) and
[`docs/architecture.md`](../architecture.md).

What is here is the reasoning: every measurement, and every idea the hardware
refuted. The wrong turns are kept on purpose, because the argument that killed
them is usually the useful part.

## In order

| | |
|---|---|
| [00 — Technical assessment](00-technical-assessment.md) | The six questions answered before writing any code: how a GAME PRX loads, why the plugin starts before the game, why kernel mode, how the running game is identified |
| [01 — The memory map](01-memory-map.md) | RAM partitions, segment mirrors, what the plugin will and will not read |
| [02 — Risks and experiments](02-risks-and-experiments.md) | R1 through R8, each with its evidence and the minimal experiment that settles it |
| [03 — Address mapping](03-address-mapping.md) | `psp = ra + 0x08000000`, established by reading PPSSPP's source. Risk R1b and how it was closed |
| [04 — Validating addresses](04-validating-addresses.md) | The three address conventions that get confused, and how to check one against PPSSPP |
| [05 — PSP games with a set](05-psp-games-with-sets.md) | 317 games with 20+ achievements, to pick something to validate against |
| [06 — A real data structure](06-ules00468-layout.md) | An entity pool read field by field on hardware, at 100 % coverage |
| [07 — R1b resolved](07-r1b-resolved.md) | 15 addresses from a real set, all reading what their note says. Phase 3 |
| [08 — R1c, the ambiguous ones](08-r1c-ambiguous-addresses.md) | The addresses that read zero, and how to tell "correct" from "dead" |
| [09 — rcheevos viability](09-rcheevos-viability.md) | Whether the real library fits in a kernel module with `-nostdlib`. Phase 4 |
| [10 — Real definitions](10-real-definitions.md) | Where the definitions come from, and how much arena 144 of them cost. Phase 5 |
| [11 — Networking](11-networking.md) | TLS, where the network lives, the first real unlock, and the read that breaks the banners. Phase 6 |
| [12 — Open items](12-open-items.md) | What is not there, what it would cost, and what has been measured about each |
| [13 — Sets without a PC](13-sets-without-a-pc.md) | The console hashing its own disc and downloading its own set |
| [14 — Client recognition](14-client-recognition.md) | What RetroAchievements requires to recognise a client, read against their server's code |

## Side by side with the numbered entries

| | |
|---|---|
| [Route A findings](vita-findings.md) | The Vita half, end to end: why an injected plugin cannot import a sysmodule, both spikes, and the per-process notification ceiling |
| [Spike A instructions](spike-a-instructions.md) | What was handed to the operator for the first console test, kept as an example of what a hardware run has to specify up front |
| [`configs/`](configs/) | The plugin configs each experiment ran with. They carry addresses, provenance and the log lines expected from specific hardware runs — not something you install |

## A note on the log lines quoted here

Where an entry quotes the log, the text matches what the code prints today. A few
lines that no longer exist are marked as such rather than silently updated: the
measurements they describe were real, and rewriting the evidence to match later
code would be the wrong kind of tidy.
