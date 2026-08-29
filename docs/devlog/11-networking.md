# Phase 6 — networking: both risks, settled before writing code

Phase 6 is reporting unlocks to RetroAchievements. It had two risks that could kill
it outright, and both are answered with measurements.

## Risk 1: TLS. **Settled: it is not needed.**

RetroAchievements sits behind Cloudflare, which requires modern TLS. Neither the PSP
(2004) nor the Vita (2011) has it: their certificate stores are expired and their TLS
is old. That is exactly where Vita applications that talk to present-day services
fail today.

But rcheevos defines the **non-SSL** host as a first-class constant
(`rc_api_common.c:14`):

```c
#define RETROACHIEVEMENTS_HOST_NONSSL "http://retroachievements.org"
```

So it is not a forgotten corner, it is a supported route. Checked with a **raw TCP
socket to port 80**, with no proxy in between:

```
HTTP/1.1 422 Unprocessable Entity
server: cloudflare
x-powered-by: PHP/8.4.15
x-ratelimit-limit: 180
x-handled-by: api
```

The 422 is because I sent a `HEAD` with no parameters: the server processed it. **It
does not redirect to HTTPS.** With a full POST the same call returns `200` and the
144 achievements, exactly as over HTTPS.

Without TLS there is no need for `SceSsl`, `SceHttp` or a certificate chain. What is
left is sockets and hand-written HTTP/1.1, two things that do not expire.

**The price, stated plainly:** the connect token would travel in the clear over the
local network. It is not the password — the token only works against RA's API and can
be invalidated — but it is the user's decision, not ours.

*(And there is a limit to respect: `x-ratelimit-limit: 180`.)*

## Risk 2: where the networking lives. **Settled: on the Vita.**

| | PSP | **Vita (SceShell)** |
|---|---|---|
| network stack | user-mode; the plugin is **kernel** | already up and in use |
| connectivity | depends on Adrenaline bridging WiFi — unverified | SceShell is online by definition |
| configuration | the user would have to create a PSP network profile | none |
| our code | would have to learn to do networking | **already runs there** |
| the unlocks | are here | **already arrive through the mailbox, measured** |

There is no contest. And it fits what is already built: the PSP → Vita channel exists
and is verified, and the unlocks already cross it.

It also reuses Spike A's finding: a taiHEN plugin **cannot statically import a
sysmodule**, so `ra_spike_a2` loads `SCE_SYSMODULE_NET` before starting `ra_notify` —
exactly the same trick already used with `SCE_SYSMODULE_NOTIFICATION_UTIL`.

## What is needed to report an unlock

From `rc_api_runtime.c`, the request is:

```
r=awardachievement  u=<user>  t=<token>  a=<id>  h=<0|1>  v=<signature>
```

and the signature is an **MD5 of the concatenation** of `id`, `user` and `hardcore` as
strings. It carries no secret: it is an integrity check, not authentication — the
token is what authenticates.

Practical consequence: MD5 is needed on the Vita side. That is ~150 well-known lines,
testable on the host, or rcheevos' can be vendored.

## Spike C: is there networking from SceShell?

Everything above depends on one thing that cannot be known from a PC: that a plugin
injected into SceShell can open a socket and reach the internet.

`route-a/vita/ra_notify/src/net.c` checks it, and **nothing it does touches the
account**: with no credentials, a deliberately invalid `r=ping` request that the
server is going to reject. What is being tested is **transport**, not
authentication.

It runs in **its own thread**, deliberately: DNS and `connect` can take seconds or
hang if SceShell has no network at that moment, and the notifier — which already
works and is verified — cannot be left waiting on a new piece.

What the log will say:

```
[net] ---- SPIKE C: reach retroachievements.org ----
[net] sceNetInit = 0
[net] resolver = 0
[net] HTTP status = 4xx
[net] response: HTTP/1.1 ...|{"Success":false,...}
[net] SPIKE C PASSED: there is networking from SceShell and the server answers
```

A `4xx` is **success** here: it means the request arrived and the server answered.
What is being measured is that it goes out and comes back, not that it is accepted.

## What comes next, and the line I do not cross alone

If Spike C passes, what is left is plumbing:

1. credentials (user + token) in a file on `ux0:`, never the password
   *(this changed later: the file accepts a user and a password and swaps it for the
   token on the first boot — see "User and password" below)*
2. MD5
3. the mailbox starts carrying the achievement's **id** as well as the title
4. `r=awardachievement`

Step 4 **writes to the user's real account and is permanent**. It is not done without
them asking for it explicitly.


---

## Spike C's first run: a mistake of mine, not the platform's

```
[net] ---- SPIKE C: reach retroachievements.org ----
[net] sceNetInit = -2143223536
[net] the network stack did not come up; the spike ends here
```

`-2143223536` is `0x80410110`, and the header names it (`psp2common/net.h:33`):

```c
SCE_NET_ERROR_EBUSY = 0x80410110,
```

**EBUSY: the network stack was already up** — by SceShell, which is exactly what the
design predicted. So the platform did the right thing and the spike gave up for
nothing.

The mistake is mine, and of a specific kind. I had written:

```c
/* 0x80410103 = already initialised. */
if (res < 0 && (unsigned)res != 0x80410103u)
```

I **made that number up**. The header says `0x80410103` is `SCE_NET_ERROR_ESRCH`,
which has nothing to do with it. I put down a literal with a comment asserting its
meaning without checking — precisely what the project's brief forbids: *"do not invent
APIs; if a behaviour is not confirmed, look for evidence in the headers"*.

Fixed with the **named** constant, not a literal. And two more things come out of
this:

1. **Codes are logged in hexadecimal.** The log said `-2143223536`, and diagnosing it
   began with converting that by hand. A `0x80410110` can be looked up in the header
   directly.
2. **Tolerating EBUSY does not mean assuming the stack works.** We carry on and it is
   the socket and the resolver that say so, with their own codes. That is preferable
   to assuming EBUSY means what I think it means.

And something that did work: the spike **reported the exact number and stopped
dead**, without hanging the notifier, which carried on sending banners normally. That
made the diagnosis immediate — and it is the argument for logging raw codes instead
of "it failed".


---

# Spike C passed, and phase 6 assembled

```
[net] ra_net_init = 0
[net] stack ready (if sceNetInit gave EBUSY, SceShell already had it up)
[net] resolver = 0
[net] HTTP status = 401
[net] response: HTTP/1.1 401 Unauthorized||...||Server: cloudflare||...
[net] SPIKE C PASSED
```

A PS Vita, from inside SceShell, injected by taiHEN, resolved DNS, opened a socket to
port 80, sent a POST and **Cloudflare answered it**. The 401 is the success: `r=ping`
with no credentials, rejected with the same 102-byte JSON you see from a PC.

Phase 6's three unknowns are settled: **TLS is not needed**, the networking **lives on
the Vita**, and **SceShell can get out**.

## What was built on top

| piece | where |
|---|---|
| `awardachievement`'s MD5 signature | `third_party/rcheevos/src/rhash/md5.c`, vendored untouched |
| credentials and submission | `route-a/vita/ra_notify/src/ra_api.c` |
| the mailbox carries the **id** | `src/main.c`, line `UNLOCK <id> <title>` |
| parsing and reporting | `ra_notify/src/main.c`, `handle_line()` |

### The mailbox protocol, and why it changed

The mailbox used to carry `LOGRO: <title>` and the Vita side displayed it as is. Now
it carries:

```
UNLOCK 172692 Ach! You Followed Me?!
```

The **id** goes in because the Vita side needs it to report, and this is the only
channel between the two sides. The **title** still goes in because it is the banner's
text and the Vita side does not have the set: without it, it would have to download
all 144 definitions just to know what the achievement is called.

The `UNLOCK ` prefix distinguishes the line from the others — `HELLO`, the watch
notices — which are still shown verbatim. An old Vita side would show
`UNLOCK 172692 Ach! You Followed Me?!` as a banner: ugly, but not broken. **The two
sides go together.**

### Submission, and why the second lock was removed

`<ms>/RA/ra_psp_auth.txt` does not exist by default: without it nothing is reported.
For a while it also needed a hand-written `submit=1` line, and the example shipped it
commented out.

It was removed because **the lock was on twice**. For that file to do anything you
have to write a username and a password into it; that is already a deliberate act and
nobody ends up reporting by accident. Asking for a second confirmation on top added no
safety, it added friction — and friction in the wrong place gets ignored, not read.

What stands: `submit=0` leaves everything else the same (detected, shown on screen,
not reported), and the check lives **inside** `ra_api_award()`, not in the caller, so
no new path can skip it.

Three more decisions in the same direction:

- **The token is never printed in the log**, not even truncated. Logs get shared —
  this project has twenty shared logs behind it.
- **Softcore by default** (`hardcore=0`). Claiming too little is reversible; claiming
  too much is not. And the server does not recognise this client — it says so itself.
- **The server's response goes into the log whole, uninterpreted.** A JSON parser would
  be more code and less information: if RA rejects something, I want to see its exact
  text and not my summary of it.

### A user and a password, not a hand-pasted token

The initial design required a **connect token**: get it with
`tools/ra_fetch.py --login` from a PC and copy it into the file. That is the safest
option and the worst to use — nobody knows their token by heart.

Now the file accepts what the user **does** know:

```
user=Bakke
password=...
```

On the first boot the plugin does `r=login2&u=…&p=…`, takes the token out of the
response and **rewrites the file**, leaving `token=` where `password=` was. The
password exists on disk exactly until that moment.

That rewrite is what makes asking for a password acceptable. Without it the password
would stay on the memory card in plain text forever, and that would be worse than
demanding the token up front. Three details that are not accidental:

- **It happens after a successful login, never before.** If it rewrote first and the
  login failed, a typo would leave the user with neither password nor token. Measured
  in the test's case 4.
- **If the write fails, the log shouts about it.** The plugin carries on with the
  token in memory, but the password would still be in the file and keeping quiet about
  that is the worst thing to do there.
- **The token wins if both are present.** There is no reason to send a password over
  the network when a working token is already there.

**The price, stated without decoration:** the connection is plain HTTP, so on that
first boot the password goes over the network in plain text. A password opens the
whole account; a token only opens the API and can be invalidated. The token route is
still there and the example explains it; anyone who does not trust their network
should use it.

`dist/ra_psp_auth.txt.EXAMPLE` documents all five settings: `user`, `password`,
`token`, `submit`, `hardcore`.

### The example file broke the reader, and that is how it was found

Writing the example turned up a real bug in `ra_api_load_auth()`: it did **a single
511-byte `sceIoRead`** and parsed that. With a four-line file it worked. With the
example — 4.9 KB, explanation at the top and the settings at the bottom — **not one
setting was read**, and it gave no error: the plugin just stayed quiet, which is
indistinguishable from "you have not switched it on yet".

The same pass exposed a second, identical case in `rewrite_auth()`: the header it
generates is ~485 bytes and the buffer was 512, so the file would have come out cut
off right at the `token=` line — and the next boot would have had neither password
**nor** token.

Both are the same way of failing: **truncating in silence**. Fixed like this:

- reading **in 256-byte chunks**, assembling lines by hand, with support for comments
  (`#`, `;`), blank lines, a last line with no newline and whitespace trimming around
  the `=`;
- a line that is not `key=value` **is reported** instead of ignored;
- `rewrite_auth()` **checks that it fitted** and, if not, does not touch the file —
  with the password still inside, the next boot at least works again.

**`tests/auth_test.c`** compiles `ra_api.c` — the *Vita*'s module — with the host
compiler against the substitute headers in `tests/vitastub/`. `sceIo*` become real
files and `ra_net_post` a canned response, so the complete cycle (read → login →
rewrite → re-read) is exercised **with no console, no network and no account**:

```
make -C tests auth-run
```

Case 1 reads `dist/ra_psp_auth.txt.EXAMPLE` **from disk**, not a copy: breaking the
example breaks the test. Mutations checked — all four are detected:

| mutation | failures |
|---|---|
| go back to the single-read reader | 10 |
| remove the whitespace trimming | 3 |
| put `rewrite_auth()` back to 512 bytes | 4 |
| rewrite even when the login fails | 1 |

### `-lgcc`, again

Adding the login broke the link:

```
ra_api.c:(.text+0x1150): undefined reference to `__aeabi_uidivmod'
```

That is ARM's software integer division, which lives in libgcc, and the module links
with `-nostdlib`. **It is not a platform limitation:** it is exactly the same
oversight the PSP side had already resolved in `src/Makefile`, where `-lgcc` supplies
the soft-float and `__udivdi3`. On MIPS the symbol is called `__udivdi3`; on ARM,
`__aeabi_uidivmod`. One `gcc` in `target_link_libraries` and done.

### The unlock request, verified against rcheevos

It is the project's only request that **writes** to the account, and it cannot be
rehearsed against the server without really writing. So it was verified against the
rcheevos code of the vendored commit, read rather than remembered
(`rc_api_runtime.c:628` and `rc_api_common.c:1352`):

| | rcheevos | us |
|---|---|---|
| parameters | `r` `u` `t` `a` `h` `v` | the same, in the same order |
| `m` (the game's hash) | optional, only if there is a hash | omitted |
| `o` (seconds since the unlock) | optional | omitted |
| signature | `MD5(id + user + hardcore)` | the same |

`o` matters because **it changes the signature's formula** (it adds the id again and
the seconds). By omitting it, the branch that applies is the simple one. Cases 10 and
11 of `tests/auth_test.c` compare the signature against an MD5 computed with Python's
`hashlib`, not with the same `md5.c` the code uses: if both were wrong, they would
agree.

And a detail that would have read as a failure: rcheevos treats **"User already has
this achievement awarded"** as *success* (`rc_api_runtime.c:706`, their own comment:
*"not really an error, the achievement is unlocked, just not by the current call"*).
In hardcore the text is different — "User already has hardcore and regular
achievements awarded" — which is why the comparison is over the first 16 characters.
It will happen as soon as an already-completed stage is replayed, and without this the
log would say "rejected" for the most benign case there is.

---

# The first real unlock

```
[RA-PSP] ACHIEVEMENT 172692 unlocked: Ach! You Followed Me?!    <- PSP side
UNLOCK 172692 Ach! You Followed Me?!                            <- mailbox
[api] awardachievement 172692 -> HTTP 200                       <- Vita side
```

Verified **against the account**, not against the log, with `r=unlocks`:

```
h=0 (softcore): Success=True  unlocked=[172692, 101000001]
h=1 (hardcore): Success=True  unlocked=[]
```

A PSP from 2004 read its own RAM, rcheevos evaluated a real definition inside a kernel
module, the id crossed to the Vita through a file, and SceShell wrote it to
RetroAchievements over plain HTTP. **The complete chain works.** (The other id,
`101000001`, is the "Warning: Unknown Emulator" the server itself injects.) In
hardcore, zero — correct: we send `h=0`.

The answer to the question that had been open from the start: the server **accepts** an
unlock from a client it does not recognise. It neither rejects it nor marks it
visibly.

## And in the same run, a reading bug

The response's log came out like this:

```
[api] response: {"report_to":"cf-nel","success_fraction":0.0,"max_age":604800}
Cache-Control: must-revalidate, no-transform, private
X-Powered-By: PHP/8.4.15
...
```

That is not the body: those are the **headers**. The code looked for the response's
first `{`, and Cloudflare's `Nel:` header **is itself a JSON object**. So it found a
header and logged from there.

Practical consequence: the unlock worked and the log gave no way to know it. Three
fixes:

- **`ra_net_body()`** looks for the `CRLF CRLF` that separates headers from body, which
  is HTTP's rule, instead of guessing by a character. It lives `static inline` in
  `net.h` so the host test exercises *that* function and not a copy.
- **An `ACCEPTED` or `REJECTED` line.** Before, an accepted unlock was distinguishable
  from a rejected one only by what *did not* appear in the log — and that cannot be
  seen while reading it.
- **The buffer goes from 768 to 2560 bytes**, and `ra_net_post()` warns if it fills it.

On that last one, a correction to something I wrongly took for granted: it is **not
demonstrated** that the 768-byte buffer cut the body that time. Reconstructed, those
headers take 605 bytes and the body ~100, so they fitted. The log trims the line to 400
characters and the real size was never measured. What is true is that the margin was
under 100 bytes and that one more Cloudflare header would have broken it silently. The
*demonstrated* bug of that run is the `{` one.

Cases 13 and 14 of `tests/auth_test.c` reproduce the response with the headers in
front. Three mutations checked, all three detected.

### What is still unchecked

`sceNotificationUtilSendNotification` returned **`0x80106301`** on both of this run's
banners, when in every earlier run it returned `0` all six times. The header only names
`SCE_NOTIFICATIONUTIL_ERROR_INTERNAL = 0x80106300` (`psp2/notificationutil.h:25`);
**the `...01` is undocumented and no meaning is attributed to it here**. The run's first
notification (the startup one, before touching the network) did return `0`, which points
at something that changes between that moment and the later sends — loading
`SCE_SYSMODULE_NET` is the obvious candidate, but that is an unmeasured conjecture.

What is missing is the datum only visible by looking at the console: **whether the
banners appeared on screen or not**. Without that there is no telling whether it is a
cosmetic code or a regression that takes the whole visible half down with it.

The possibilities, and none can be ruled out from here:

1. it is accepted and the achievement appears on the profile
2. it is rejected for an unrecognised client
3. it is accepted but marked somehow

Finding out requires sending a real one, and that is irreversible.


---

# The banner failure: `sceNetRecv` breaks `SceNotificationUtil`

With phase 6 working — two achievements accepted by the server — an effect turned up
that nothing in the documentation anticipates:

> **Receiving more than ~256 bytes in a single network transaction leaves
> `sceNotificationUtilSendNotification` returning `0x80106301` for the whole process,
> and it does not recover until the console is rebooted.**

The banners are the project's visible half, so it took nine hardware boots to bound it.
It is worth writing down **how**, because the method is more reusable than the finding.

## How it was bounded

The instrument was a **heartbeat**: a banner every 20 s that depends on nothing else.
It turns "the banners do not come out" into "the banners stopped coming out *between
these two instants*", and that allows bisection.

| hypothesis | how it was tested | result |
|---|---|---|
| `sceNetInit` | probe before and after | **ruled out** — and on top of that it returned `EBUSY`: it did nothing |
| Adrenaline in the foreground | `RA_NO_NET` in both modules, while playing | **refuted** — all three banners visible with the game running |
| loading `SCE_SYSMODULE_NET` | `a2` loads it, the module touches no network | **innocent** — 13 heartbeats, the HELLO and the achievement |
| connecting / sending | transactions A and B | **innocent** |
| **receiving** | transaction C, 990 bytes | **guilty** |

And then, narrowing down which part of receiving:

| read | heartbeats |
|---|---|
| 1 byte | intact |
| 16 bytes | intact |
| 256 bytes (without reaching EOF) | **dead** |
| 990 bytes in 63 chunks of 16 | **dead** |
| 8 transactions × 16 bytes (128 accumulated) | intact |

Hence the three conclusions that matter: **it is the total per transaction**, not the
size per call and not reaching the end of the stream; the ceiling is **between 16 and
256 bytes**; and it is **per transaction, not cumulative**.

## There is no repair

`psp2/notificationutil.h` has exactly three functions, and all three were tried:

```
IsLoaded(NOTIFICATION_UTIL) = 0            the sysmodule is STILL loaded
reload the sysmodule        = 0x00000000   no effect
BgAppInitialize             = 0x00000000   no effect
CleanHistory                = 0xFB37E97E   no effect
```

That the sysmodule is still loaded rules out an unload: the broken state is inside the
library. And there is no fourth function to try. **`0xFB37E97E` does not have the shape
of a Sony error code (`0x8xxxxxxx`) and no meaning is attributed to it here.**

## The fix: do not break it

- **`awardachievement` reads 16 bytes** (`RA_NET_READ_STATUS`). That is enough for the
  status line — `HTTP/1.1 200 OK` is 15 characters.
- **`login2` reads the whole response** (`RA_NET_READ_ALL`) because the token is in the
  body, behind ~600 bytes of Cloudflare headers. It costs the banners **of that
  session**, happens **exactly once** — after that the token is in the file — and the
  log warns before doing it. Anyone who does not want to lose even that session puts the
  token in by hand and never comes through here.
- **The cap is applied inside `ra_net_post`**, not in the caller: asking for too much
  does not give an error, it gives a console with no notifications, and that is not left
  to anyone's judgement.
- **Spike C was retired.** It did a test POST on every boot and read the whole response,
  which is to say it broke the banners *every time* to re-demonstrate something already
  demonstrated.

### What it costs, stated plainly

We lose the ability to tell `{"Success":true}` from `{"Success":false}`, and the
server's error text. It matters less than it looks:

1. `ra_api_award()`'s return value **is consumed by nobody** (`main.c` ignores it): the
   real cost is detail in the log, not behaviour. The unlock is sent either way.
2. RA uses HTTP codes for the serious cases — Spike C got a `401` for sending a request
   with no credentials.
3. The two `200`s that can no longer be told apart are "accepted" and "you already had
   it", and **both are success** (rcheevos treats the second as success explicitly).

### The remaining doubt, turned into a measurement

The cap is per transaction up to **128 accumulated bytes**, which is as far as it was
measured. A cumulative cap between 129 and 256 is **not ruled out**. Rather than spend
another boot, `ra_net_post` now logs the session's running total on every request: if
the banners ever die after several unlocks, the number will be in the log and will say
what it happened at.

## What this episode teaches about method

- **An instrument that does not depend on what you are measuring is worth more than ten
  theories.** The heartbeat turned a binary failure into a time series.
- **A probe can silently invalidate itself.** Spacing `connect` and `send` 50 s apart
  killed the connection and the `recv` brought back 0 bytes: the run came out "clean"
  and meant nothing. The probe now shouts when it receives zero.
- **Two conditions at once are not a hypothesis.** The first two rounds of staged probes
  came out clean because they were run *without the game started*, which is exactly the
  condition in which the failure does not reproduce.
- **Verify the edit, not just that you wrote it.** Three boots were lost to changes I
  believed were in place and were not: two cmake `-D`s in a single shell word, and a
  setter whose edit died with a half-finished script. The compiler could not warn
  because the code stayed valid.
- **A mutation harness has to check that it compiles.** A mutation that does not compile
  leaves the previous binary running and looks "undetected".


---

# Phase 6, working end to end. And a contradiction I am not going to paper over

Three achievements in a sixteen-minute session, all three with a banner on screen and
all three written to the account:

```
[net] read 1087 bytes (session total: 1087)   <- login2, the WHOLE response
[notify] send=0x00000000 "HELLO ULUS10091 RockmanRockman"
[net] read 16 bytes (session total: 1103)
[notify] send=0x00000000 "Unlocked: Ach! You Followed Me?!"     -> HTTP 200
[net] read 16 bytes (session total: 1119)
[notify] send=0x00000000 "Unlocked: I Will Finish This!"        -> HTTP 200
[net] read 16 bytes (session total: 1135)
[notify] send=0x00000000 "Unlocked: Electrifying!"              -> HTTP 200
```

It is the first time the project's two halves coexist: the banners come out and the
unlocks are reported, several in a row, in the same session.

## What this run closes

**The cap is not cumulative.** 1135 bytes read across the session and all four banners
at `send=0`. That was the doubt left open, the one I had handed to the counter; the
counter answered it without spending another test boot, which is exactly what it was
there for.

## What this run breaks

**A single 1087-byte read broke nothing.** And in the probes, a single read of **256**
did break things. Both cannot be true under the rule I wrote, so **the rule is
incomplete.**

I do not have an explanation that fits all the data. What I do see is a systematic
difference between the two groups of measurements:

| | when it read | result |
|---|---|---|
| probes (16 · 256 · 768 · 990 bytes) | **with the game already running** (the probe waited for the mailbox's first line) | >16 bytes broke it |
| this run's login2 (1087 bytes) | **at startup**, before the game wrote anything | did not break it |

So the remaining candidate is an **interaction**: reading a lot breaks the notifications
only if it is done while the game is running. And that does not contradict the control
that refuted "Adrenaline in the foreground", because that one touched no network at all:
it refuted *the foreground on its own*, not *the foreground combined with a large read*.

Against that hypothesis is that the first two production runs broke the banners with
Spike C's POST, which ran at startup. But there the exact moment was not measured: the
game takes between twenty and forty seconds to start and the POST fell right in that
window, so it could have been on either side. **That datum does not discriminate, and
that is why I use it neither for nor against.**

## Why the fix stays as it is

I could try to recover the JSON body by leaning on the new hypothesis — read everything,
but only before the game starts — and I am not going to with what is available. The
16-byte limit is the configuration that **is measured working**, three times in the same
session, and its cost is small and known. The new hypothesis rests on a difference
between two groups of runs, which is a great deal less than a measurement.

It is written down for whoever wants to close it: the test is a single boot with one
large read **after** the mailbox delivers its first line and another **before**, in the
same run, with the heartbeat as witness.
