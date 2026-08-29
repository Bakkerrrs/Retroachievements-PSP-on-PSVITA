#!/usr/bin/env python3
"""
ra_fetch.py -- downloads a RetroAchievements set's real definitions and turns
them into a file the plugin can read from the memory stick.

    python3 tools/ra_fetch.py --game 3582 --out RA_PSP.CHEEVOS.TXT


WHY THIS TOOL IS NEEDED
=======================
RetroAchievements has TWO APIs, and only one is any use here. Checked against
the server, not assumed:

  Web API      https://retroachievements.org/API/API_GetGameExtended.php
               credential: username + Web API key (Settings -> Keys)
               MemAddr comes back MD5-HASHED. Useless for evaluation.
               Measured: Mega Man's 143 achievements return 32 hex characters.

  Connect API  https://retroachievements.org/dorequest.php?r=patch
               credential: username + CONNECT TOKEN
               MemAddr comes back as the real DEFINITION STRING.
               It is the one RetroArch, PPSSPP and any RA-capable emulator use
               -- visible in rcheevos/src/rapi/rc_api_runtime.c, where MemAddr
               is read with rc_json_get_required_string() into the `definition`
               field.

The Web API key does NOT work as a connect token: dorequest.php answers
401 invalid_credentials. They are different credentials.


WHERE THE CONNECT TOKEN COMES FROM
==================================
From the login2 endpoint, with a username and PASSWORD. The token is what
emulators store after the first login; the password is never used again.

Three ways to give it to this tool, in order of preference:

  1. If you already use RetroArch or another RA-capable emulator, the token is
     ALREADY in its configuration. In RetroArch it is `cheevos_token` in
     retroarch.cfg. Copy it:

         export RA_CONNECT_TOKEN=...

  2. Request a new one with your password, which is read from the terminal and
     neither stored nor written anywhere:

         python3 tools/ra_fetch.py --login

     It prints the token once. Save it in RA_CONNECT_TOKEN and the password is
     never needed again.

  3. RA_PASSWORD in the environment, if you are automating. Less advisable: it
     stays in the shell history.

NO credential is ever written into the repository. This tool only reads
environment variables and the terminal.
"""

import argparse
import getpass
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request

DOREQUEST = "https://retroachievements.org/dorequest.php"

# Cloudflare answers 403 to urllib's default User-Agent. An honest one of our own
# identifies where the requests come from.
UA = "ra_psp/0.1 (https://github.com/Bakkerrrs/Retroachievements-PSP)"

# rcheevos/include/rc_api_runtime.h:138
CATEGORY_CORE = 3
CATEGORY_UNOFFICIAL = 5


def post(params):
    data = urllib.parse.urlencode(params).encode()
    req = urllib.request.Request(
        DOREQUEST,
        data=data,
        headers={"User-Agent": UA,
                 "Content-Type": "application/x-www-form-urlencoded"},
    )
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return json.loads(r.read().decode("utf-8", "replace"))
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", "replace")
        try:
            return json.loads(body)
        except ValueError:
            return {"Success": False, "Error": f"HTTP {e.code}: {body[:200]}"}


def login(user, password):
    r = post({"r": "login2", "u": user, "p": password})
    if not r.get("Success"):
        sys.exit(f"login2 failed: {r.get('Error') or r}")
    return r["Token"]


def fetch_patch(user, token, game_id):
    r = post({"r": "patch", "u": user, "t": token, "g": game_id})
    if not r.get("Success"):
        sys.exit(f"patch failed: {r.get('Error') or r}\n"
                 "If it says invalid_credentials, the token is not the connect "
                 "one: the Web API key does not work here. See this file's "
                 "header.")
    return r["PatchData"]


def escape_title(s, limit):
    """Collapses any whitespace -- tabs included, since they are the format's
    separator -- and trims to the banner's length. It is trimmed here and not on
    the console so that what ships is what you see."""
    s = " ".join((s or "").split())
    return s[:limit]


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", type=int, help="the game's RetroAchievements ID")
    ap.add_argument("--out", help="exact output file (overrides --disc-id)")
    ap.add_argument("--disc-id",
                    help="the PSP disc ID, e.g. ULUS10091. Writes "
                         "<dir>/<DISCID>.TXT, which is the name the plugin "
                         "composes by itself from the game it detects")
    ap.add_argument("--dir", default=".",
                    help="folder to write into when --disc-id is used")
    ap.add_argument("--login", action="store_true",
                    help="request a connect token and exit")
    ap.add_argument("--user", default=os.environ.get("RA_USER"))
    ap.add_argument("--unofficial", action="store_true",
                    help="include the unofficial achievements too")
    ap.add_argument("--max", type=int, default=256,
                    help="cap on achievements written (the plugin's RA_CHEEVO_MAX)")
    ap.add_argument("--title-len", type=int, default=39,
                    help="title truncation (RA_CHEEVO_TITLE_SIZE - 1)")
    ap.add_argument("--memaddr-len", type=int, default=8191,
                    help="maximum definition length (RA_CHEEVO_MEMADDR_MAX - 1)")
    ap.add_argument("--stats", action="store_true",
                    help="report sizes only, write nothing")
    args = ap.parse_args()

    if not args.user:
        sys.exit("no username: --user or RA_USER")

    if args.login:
        pw = os.environ.get("RA_PASSWORD") or getpass.getpass(
            f"RetroAchievements password for {args.user} (not stored): ")
        tok = login(args.user, pw)
        print("\nconnect token obtained. Save it and the password is never "
              "needed again:\n")
        print(f"    export RA_CONNECT_TOKEN={tok}\n")
        return

    token = os.environ.get("RA_CONNECT_TOKEN")
    if not token:
        sys.exit("no RA_CONNECT_TOKEN. Run this first:\n"
                 "    python3 tools/ra_fetch.py --login")
    if not args.game:
        sys.exit("no --game")

    patch = fetch_patch(args.user, token, args.game)
    achs = patch.get("Achievements") or []

    core = [a for a in achs if int(a.get("Flags", 0)) == CATEGORY_CORE]
    unof = [a for a in achs if int(a.get("Flags", 0)) == CATEGORY_UNOFFICIAL]
    chosen = core + (unof if args.unofficial else [])

    lens = sorted(len(a.get("MemAddr") or "") for a in chosen)
    total = sum(lens)
    print(f"game {args.game}: {patch.get('Title')}")
    print(f"  achievements: {len(core)} official, {len(unof)} unofficial")
    if lens:
        print(f"  shortest definition {lens[0]}, median {lens[len(lens)//2]}, "
              f"longest {lens[-1]} characters")
        print(f"  definitions total: {total} bytes")

    # What really decides whether the whole set fits on the console. The plugin
    # rejects definitions longer than RA_CHEEVO_MEMADDR_MAX-1, so it is worth
    # knowing BEFORE copying anything to the memory stick.
    too_long = [a for a in chosen if len(a.get("MemAddr") or "") > args.memaddr_len]
    if too_long:
        print(f"  WARNING: {len(too_long)} definitions exceed {args.memaddr_len} "
              f"characters and the plugin would reject them")

    if args.stats:
        return

    # --disc-id is the recommended route: the plugin opens
    # <cheevos_dir>/<DISCID>.TXT using the disc ID it ALREADY detects, so its
    # config needs no editing when changing games. --out still exists for writing
    # wherever you like.
    #
    # The disc ID -> RA game mapping is decided by WHOEVER RUNS THIS, and that is
    # deliberate: RetroAchievements identifies games by a hash of the executable,
    # not by the disc ID, so there is no way to deduce it from here without
    # hashing the ISO. Passing the disc ID by hand is explicit and visible in the
    # file's name.
    out = args.out
    if not out and args.disc_id:
        disc = args.disc_id.strip().upper()
        if not disc.isalnum():
            sys.exit(f"suspicious disc ID: {args.disc_id!r}. Something like "
                     "ULUS10091 is expected, with no spaces or slashes")
        out = os.path.join(args.dir, disc + ".TXT")
        print(f"  -> {out}   (the plugin opens it only if it detects {disc})")
    if not out:
        sys.exit("no --out and no --disc-id (or use --stats)")

    written = 0
    with open(out, "w", encoding="ascii", errors="replace") as f:
        f.write(f"# RetroAchievements definitions for game {args.game}\n")
        f.write(f"# {patch.get('Title')}\n")
        if args.disc_id:
            f.write(f"# PSP disc ID: {args.disc_id.strip().upper()}\n")
        f.write("#\n")
        f.write("# Generated by tools/ra_fetch.py from the Connect API\n")
        f.write("# (dorequest.php?r=patch). Do NOT edit by hand: it is regenerated.\n")
        f.write("#\n")
        f.write("# FORMAT: fields are TAB-separated, not space-separated:\n")
        f.write("#\n")
        f.write("#     cheevo <TAB> id <TAB> title <TAB> definition\n")
        f.write("#\n")
        f.write("# And that is not a whim. RetroAchievements definitions CONTAIN\n")
        f.write("# SPACES: the 16-bit read prefix serialises as '0x ' with a space,\n")
        f.write("# e.g. 'N:0x af680a=17036'. With space-separated fields, those\n")
        f.write("# definitions were cut in half. In this set that is 8 of 144.\n")
        f.write("# Checked: no definition and no title in the set contains a tab.\n")
        f.write("#\n")
        # RetroAchievements' numeric id, on a line the plugin parses. It is needed
        # for `startsession` and `ping`, which identify the game by THAT number
        # and not by the disc ID -- and the Vita side, which is what talks to the
        # server, has no other source.
        f.write("# The `game` line below is read by the plugin: startsession and\n")
        f.write("# ping identify the game by the RA id, not by the disc ID.\n")
        f.write(f"game\t{args.game}\t{patch.get('Title')}\n")
        f.write("\n")
        f.write(f"# {len(core)} official achievements in the set; here are the first\n")
        f.write(f"# {min(args.max, len(chosen))}, capped by the plugin's RA_CHEEVO_MAX.\n")
        f.write("\n")
        for a in chosen:
            if written >= args.max:
                break
            mem = a.get("MemAddr") or ""
            if not mem or len(mem) > args.memaddr_len:
                continue
            title = escape_title(a.get("Title"), args.title_len)
            if "\t" in mem or "\n" in mem or "\r" in mem:
                # It should not happen (checked on the Mega Man set), but if it
                # ever does we want to find out here and not on the console.
                print(f"  SKIPPED {a['ID']}: the definition contains a tab or a "
                      f"newline and would break the format")
                continue
            f.write(f"cheevo\t{a['ID']}\t{title}\t{mem}\n")
            written += 1

    print(f"\nwrote {written} achievements to {out}")
    if written < len(chosen):
        print(f"  ({len(chosen) - written} skipped: the --max cap or a definition "
              f"that is too long)")

    # ---------------------------------------------------- rich presence
    #
    # The script goes in `<same name>.RP.TXT`, separately, because it is ~5 KB
    # WITH NEWLINES IN IT and the set format is one definition per line. The
    # plugin looks for it there by itself: it derives the path from the set's by
    # swapping `.TXT` for `.RP.TXT`.
    #
    # utf-8 and not ascii: the Mega Man set uses a heart for lives, and this text
    # ends up PUBLISHED on the RetroAchievements profile. The console's path
    # (ra_api_json_to_rp) decodes the \uXXXX to UTF-8 for the same reason, and
    # both have to produce the same file.
    #
    # The \r are stripped: the PSP-side reader splits on '\n' and a dangling
    # '\r' would end up inside each line's last field.
    rp = patch.get("RichPresencePatch") or ""
    rp_out = out[:-4] + ".RP.TXT" if out.upper().endswith(".TXT") else out + ".RP.TXT"
    if rp.strip():
        with open(rp_out, "w", encoding="utf-8", newline="") as f:
            f.write(rp.replace("\r", ""))
        print(f"rich presence: {len(rp)} characters in {rp_out}")
    else:
        print("rich presence: this game ships no script (that is fine)")


if __name__ == "__main__":
    main()
