# Getting RetroAchievements to recognise this client

An investigation of the real requirements, against the documentation and the
**server's code**, not against what one assumes. Date: 24 Aug 2026.

The starting point is a line that appeared in the log of a real session:

```
[RA-PSP] cheevos: SERVER WARNING 101000001 'Warning: Unknown Emulator'
```

---

## 1. What exactly that warning is, and what it costs us today

It is not an error message: it is a **fake achievement injected into the `r=patch`
response**. It comes from `CreateWarningAchievementAction`, with the `MemAddr`
`"1=1.300."` — a trigger that satisfies itself and fires after 5 seconds — 0
points and badge `00000`. The plugin's reader already recognises and discards it,
which is why the converter's `144 achievements` becomes `143 registered` in the
plugin.

The chain that produces it, on the server:

1. `UserAgentService` parses the `User-Agent` into `client` + `clientVersion`.
2. It looks that `client` up in the **`EmulatorUserAgent`** model:
   `EmulatorUserAgent::with('emulator')->firstWhere('client', $data['client'])`.
3. **If there is no record, it returns `ClientSupportLevel::Unknown`.** There is no
   heuristic and no leeway: either you are in their table or you are unknown.
4. `GetAchievementSetsAction::injectClientSupportWarning()` puts the warning into
   the set.

And the consequence, which is the part that matters:

```php
// App\Enums\ClientSupportLevel
public function allowsHardcoreUnlocks(): bool
{
    return $this === self::Full || $this === self::Warned || $this === self::CasualPending;
}
```

```php
// App\Connect\Actions\AwardAchievementAction
if ($this->hardcore && !$this->clientSupportLevel->allowsHardcoreUnlocks()) {
    $this->hardcore = false;
}
```

`Unknown` is not among the three. The eight levels are `Full`, `Outdated`,
`Blocked`, `Unknown`, `Unsupported`, `Warned`, `CasualOnly`, `CasualPending`.

**Translated into what happens to us right now:**

- **Softcore works and will keep working.** Achievement 172692 was accepted and is
  on the account. `Unknown` blocks nothing in casual.
- **Hardcore would not give an error: it would silently become softcore.** That is
  the real danger — believing you are playing hardcore while accumulating casual.
  Today we send `hardcore=0`, so it does not affect us; the day it goes to 1, it
  will.
- `Blocked` would be the serious one (outright rejection) and **that is not our
  case**.

---

## 2. The good news: the category exists, and there are two precedents

The reasonable fear was that their allowlist is of *emulators* and that a plugin
running on the console would not fit anywhere. **It is not so.** In the table of
hardcore-compatible emulators there are two entries described as **"console
adapter"**, not as emulators:

| entry | system | what it is |
|---|---|---|
| **NES RA Adapter** | NES / Famicom | a real-hardware adapter |
| **RA2Snes** | SNES / Super Famicom / Satellaview / Sufami Turbo | a real-hardware adapter |

Both appear in the hardcore-compatible table with no notes or caveats. So **the
category does not have to be fought for**: real hardware is already recognised,
and even with hardcore. What has to be fought for are the requirements.

And a detail in our favour: **the PSP is already a supported system** (PPSSPP is
the official client), so the hashes, the sets and the Connect API flow are the
ones we are already using. There is no new system to register.

---

## 3. The requirements, one by one, against what we have

From *Hardcore Compliance Requirements*. I mark each with what is in the repo.

### A. RetroAchievements functionality

| requirement | status |
|---|---|
| The user must be able to see the achievement list **inside the client** | ❌ does not exist. Only the log and the banners |
| Triggers evaluate correctly, with `Measured` and `Trigger` | ⚠️ we evaluate with **real rcheevos** (not a reimplementation), 143/143 loaded and unlocks verified. `Measured`/`Trigger` unexercised |
| **Rich Presence works** | ❌ not implemented. And there is a measured problem: it does not fit in the arena, by 4 KB (`docs/12` §1) |
| **Leaderboards work** | ❌ not implemented at all |
| Offline unlocks are cached and synced when the network returns | ❌ today a network failure loses the submission; it is retried on re-entering the game because the banner reappears, but there is no persistent queue |
| Saving *hit counts* in the save state (strongly recommended) | ❌ n/a, we have no save states of our own |
| RAIntegration DLL (recommended, Windows only) | n/a |
| Standard save formats | n/a, we do not touch saves |

### B. What has to be forbidden in hardcore

| requirement | status |
|---|---|
| Cheats disabled (internal engines, GameShark/Game Genie, external files) | ❌ **we cannot.** Under ARK-4/Adrenaline other cheat plugins load separately and we do not control them |
| Rewind disabled | ✅ does not exist on a real PSP |
| Slowdown and frame advance disabled | ✅ they do not exist |
| **Loading save states ALWAYS blocked** | ❌ **the big problem.** Under Adrenaline they are provided by Adrenaline and we can neither detect nor prevent them |
| Rich Presence and Leaderboards cannot be turned off in hardcore | ❌ see A: they are not there |
| A "resume" must drop to casual | ❌ we do not see the PSP's or the Vita's standby/resume |
| Switching from casual to hardcore mid-session requires a full reset | ⚠️ implementable: the flag is read at startup and does not change hot |
| Memory editors, debuggers, TAS, input replay: forbidden | ⚠️ **we are a memory reader.** It is read-only and we never patch, but that has to be declared explicitly |

### C. Identity

The required format:

```
EmulatorName/v1.0.0 (OSName 10.0) core_name/v0.5.0
```

With a **numeric, incrementing** version, and semver **mandatory to be eligible for
hardcore**. `rc_client`'s guide says so without hedging: without a valid
`User-Agent`, *"the server will turn hardcore unlock requests into softcore"*.

Ours is `ra_psp/0.1`. It passes the server's `looksLikeVersion()`
(`^\d+(?:\.\d+)+`, minimum 3 characters), so **parsing is not the problem** — the
problem is that `ra_psp` is not in their table. But it is worth fixing before
applying, because that string is the one they would register:

```
ra_psp/0.2.0 (PSP 6.61; Adrenaline 7.2)
```

There is a discrepancy between their documentation (`v1.0.0`, with a `v`) and
their parser (which requires the segment to start with a digit). Without the `v`
it satisfies both readings. The exact form to register has to be confirmed with
them.

Also: if a client previously identified itself as something else, that has to be
**declared when applying**. Not our case, but worth saying up front.

### D. Age

> "The emulator, or the parent emulator it is forked from, must have been publicly
> available for at least **6 months** before it will be considered for hardcore
> compliance approval."

The repo is public, so this is a clock already running. It is the easiest
requirement and the one that cannot be accelerated.

### E. Defaults and UX

Hardcore by default is recommended, not required. If the default is casual,
enabling it must be **one tap away** and the hardcore state **visible in the UI
during play**. We have no UI: you edit a text file and restart the game. For
casual it does not matter; for hardcore it does not comply.

### F. Transparency and legality

Monetisation (none), licences for what is distributed, GPL/LGPL/MPL compliance and
an accessible privacy policy. **One concrete thing does matter here:** we
distribute rcheevos inside the PRX, so the licence and the upstream link have to be
published. That is half an hour of work and it avoids an automatic rejection.

### G. Automatic rejection

It only triggers if the client **allows** something (save states in hardcore,
rewind, cheats, switching to hardcore without a reset, a non-unique `User-Agent`,
an undeclared identity history, non-commercial cores with monetisation, a privacy
policy with holes). None of that applies **if we do not ask for hardcore**. If we
do, Adrenaline's save states are a direct auto-fail.

### H. Disciplinary precedent

"Afterplay" is permanently banned: it shipped a cheat tool reachable in hardcore
and was then modified to evade the suspension. Useful context for how much they
care about this point.

---

## 4. What this means for the plan

Two applications have to be separated, because they have different cost and
different timelines.

### Application 1: get recognised as a client (softcore)

It removes the `Unknown Emulator` warning and puts us in their table. **It requires
nothing from the hardcore list.** What is needed:

1. Fix the `User-Agent` to a three-part semver with the platform in it.
2. Publish rcheevos' licence and upstream link (requirement F).
3. Write to **RAdmin** with the dossier: what it is, where it runs, what it
   implements, and an honest list of what it **cannot** guarantee.

This is reachable now, and it is what fixes the problem we have today.

### Application 2: hardcore — SHELVED (25 Aug 2026)

With the real PSP taken out of the plan ([`docs/12`](12-open-items.md) §6), this
application has no path: Adrenaline's save states are an automatic rejection and we
do not control them. It goes back on the table if ARK-4 is ever picked up again, or
if an "Adrenaline for RA" ever happens. What follows is kept because the analysis
stays valid for the day that does.

#### The analysis, for when it applies

**It is not reachable today, and not for lack of work.** Two blockers are design,
not effort:

- **Adrenaline's save states.** We do not control them and they are an auto-fail.
  On a real PSP with ARK-4 they do not exist, so *this application only makes sense
  for a real PSP*, not for Adrenaline. That splits the product in two, and it has
  to be decided before writing to them.
- **The CFW's cheat plugins.** Same problem: they load separately and we do not see
  them. Detecting *something* is plausible (we already dump the user module list);
  preventing it is not.

And two are real but bounded work: **leaderboards** (not started) and **rich
presence** (blocked by 4 KB of arena, `docs/12` §1). Both are mandatory in
hardcore.

**Recommendation:** go for application 1 now and mention hardcore as a future
intention **for a real PSP**, declaring both blockers up front. Asking for hardcore
today with Adrenaline's save states on the table is asking for a rejection with our
name on it, and the "Afterplay" precedent shows these things leave a mark.

---

## 5. What has to be fixed in the repo, in order

1. **`User-Agent` to a three-part semver**, with the platform. Three places in
   `net.c` and one in `ra_api.c` (`app_enc(..., "ra_psp/0.1")`, which is the one
   that goes in the POST body). Cheap, and it has to be done before writing to
   them.
2. **Licences and upstream links** for rcheevos, visible in the repo
   (requirement F).
3. **A persistent unlock queue** (requirement A). It is the only item on the
   hardcore list that also fixes a real defect today: if the network fails, the
   submission is lost and is only recovered if the banner fires again.
4. ~~**Rich presence**~~ — **DONE and verified on the profile** (25 Aug 2026). The
   "4 KB of arena" that blocked it was not a real limit: 85 % of the cost was dead
   memory and it is recovered by rewinding. It costs 12872 bytes. See
   [`docs/12`](12-open-items.md) §1.
5. **Leaderboards**: not started, and mandatory to be eligible for hardcore.

---

## Sources

- [Hardcore Compliance Requirements](https://docs.retroachievements.org/general/hardcore-compliance-requirements.html)
- [Emulator Support](https://docs.retroachievements.org/general/emulator-support-and-issues.html) — where "NES RA Adapter" and "RA2Snes" appear as *console adapter*
- [rc_client integration](https://github.com/RetroAchievements/rcheevos/wiki/rc_client-integration) — the `User-Agent` and the hardcore-to-softcore conversion
- [Standalone Support](https://docs.retroachievements.org/general/standalone-support.html) — **not our route**: it is about PC games with built-in support, not about clients
- The server's code, [RAWeb](https://github.com/RetroAchievements/RAWeb):
  `app/Platform/Services/UserAgentService.php`, `app/Enums/ClientSupportLevel.php`,
  `app/Connect/Actions/AwardAchievementAction.php`,
  `app/Connect/Actions/CreateWarningAchievementAction.php`,
  `app/Connect/Actions/GetAchievementSetsAction.php`

`retroachievements.org` (forums, announcements) returns 403 behind Cloudflare, so
the forum announcements about the hardcore restriction for unknown emulators could
not be read directly; what is claimed above is taken from the documentation and
the code, which is the more reliable source anyway.
