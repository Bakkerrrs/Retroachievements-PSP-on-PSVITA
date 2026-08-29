#!/usr/bin/env python3
"""Generates tests/setjson_test.c's oracle from an r=patch JSON.

It writes two files, neither of which is versioned:

    tests/patch_body.json      the JSON body, verbatim, with no HTTP headers
    tests/patch_expected.txt   the `cheevo` lines ra_fetch.py produces

The second is the oracle: setjson.c has to produce EXACTLY that. The rules are
imported from tools/ra_fetch.py rather than copied, so they cannot diverge
silently -- if someone changes the title trimming in the script, this oracle
changes with it and the C test says so.

    python3 tests/setjson_oracle.py                     # uses tests/patch_wire.bin
    python3 tests/setjson_oracle.py --json other.json
"""

import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import ra_fetch  # noqa: E402  -- the rules, not a copy of the rules

# The same caps setjson.h declares, which are in turn src/cheevos.h's.
TITLE_LEN = 39      # RA_CHEEVO_TITLE_SIZE - 1
MEMADDR_LEN = 8191  # RA_CHEEVO_MEMADDR_MAX - 1
MAX = 256           # RA_CHEEVO_MAX


def body_from(path):
    """Extracts the JSON body from a raw wire dump, or reads it verbatim."""
    raw = open(path, "rb").read()
    if raw[:5] == b"HTTP/":
        head, _, rest = raw.partition(b"\r\n\r\n")
        if b"chunked" in head.lower():
            # Undo the chunking, which is exactly what httpbody.c does on the
            # console. It is done separately here on purpose: reusing the same
            # code would let a chunking bug cancel itself out.
            out, i = b"", 0
            while True:
                fin = rest.index(b"\r\n", i)
                n = int(rest[i:fin].split(b";")[0], 16)
                if n == 0:
                    break
                out += rest[fin + 2:fin + 2 + n]
                i = fin + 2 + n + 2
            return out
        return rest
    return raw


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--json", default=os.path.join(HERE, "patch_wire.bin"),
                    help="a wire dump or a plain JSON file")
    args = ap.parse_args()

    if not os.path.exists(args.json):
        sys.exit("%s does not exist.\nGenerate it with:\n"
                 "    python3 tools/capture_patch.py --user U --token T "
                 "--game 3582 --out tests/patch_wire.bin" % args.json)

    body = body_from(args.json)
    patch = json.loads(body)["PatchData"]
    achs = patch.get("Achievements") or []

    with open(os.path.join(HERE, "patch_body.json"), "wb") as f:
        f.write(body)

    lines, skipped = [], 0
    for a in achs:
        if int(a.get("Flags", 0)) != ra_fetch.CATEGORY_CORE:
            skipped += 1
            continue
        mem = a.get("MemAddr") or ""
        if not mem or len(mem) > MEMADDR_LEN:
            skipped += 1
            continue
        if any(c in mem for c in "\t\n\r"):
            skipped += 1
            continue
        if len(lines) >= MAX:
            skipped += 1
            continue
        # The script's escape_title(), not a reimplementation of it.
        title = ra_fetch.escape_title(a.get("Title"), TITLE_LEN)
        lines.append("cheevo\t%d\t%s\t%s\n" % (a["ID"], title, mem))

    out_path = os.path.join(HERE, "patch_expected.txt")
    with open(out_path, "w", encoding="utf-8") as f:
        f.writelines(lines)

    # The game's id, so the test does not carry it hardcoded and works with any
    # set. With a 3582 in the code, testing with another game gave a failure that
    # was not a failure.
    with open(os.path.join(HERE, "patch_expected.id"), "w") as f:
        f.write("%d\n" % patch["ID"])

    print("game %s: %s" % (patch["ID"], patch.get("Title")))
    print("  %s: %d bytes of JSON" % ("patch_body.json", len(body)))
    print("  %s: %d lines, %d skipped" % (out_path, len(lines), skipped))


if __name__ == "__main__":
    main()
