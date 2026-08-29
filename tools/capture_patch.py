#!/usr/bin/env python3
"""Captures the RAW response of dorequest.php?r=patch, as the console sees it.

What it is for
--------------
tests/httpbody_test.c tests the chunked HTTP body extractor. The hand-written
cases cover the boundaries, but the case that module exists to solve is a real
226 KB response in seven chunks, and that is not written by hand.

What is saved is the stream EXACTLY as it comes off the socket -- headers, chunk
sizes and all -- because that is precisely what the plugin will receive. A raw
socket is used and not requests/urllib on purpose: any HTTP library undoes the
chunking, which is the very thing under test.

    python3 tools/capture_patch.py --user YOU --token YOUR_TOKEN --game 3582 \\
            --out tests/patch_wire.bin

The file is NOT versioned: it is RetroAchievements data and weighs 226 KB. The
test skips that case, and says so, if it is missing.

The token is the CONNECT one, the same as in ra_psp_auth.txt, not a Web API key.
"""

import argparse
import socket
import sys
import urllib.parse

HOST = "retroachievements.org"


def capture(user, token, game, timeout=30, want_gzip=False):
    body = urllib.parse.urlencode({"r": "patch", "u": user, "t": token,
                                   "g": str(game)})
    # Byte for byte the same request ra_net_post() builds in net.c: same
    # User-Agent, same Connection: close. If this changes, what is being tested
    # changes.
    req = (
        "POST /dorequest.php HTTP/1.1\r\n"
        "Host: %s\r\n"
        "User-Agent: ra_psp/0.1\r\n"
        "Content-Type: application/x-www-form-urlencoded\r\n"
        "%s"
        "Connection: close\r\n"
        "Content-Length: %d\r\n"
        "\r\n"
        "%s" % (HOST, "Accept-Encoding: gzip\r\n" if want_gzip else "",
                len(body), body)
    )

    s = socket.create_connection((HOST, 80), timeout)
    try:
        s.sendall(req.encode("ascii"))
        out = b""
        while True:
            part = s.recv(65536)
            if not part:
                break
            out += part
    finally:
        s.close()
    return out


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--user", required=True)
    ap.add_argument("--token", required=True,
                    help="the CONNECT token (the one in ra_psp_auth.txt)")
    ap.add_argument("--game", required=True, type=int,
                    help="the game's RetroAchievements id")
    ap.add_argument("--out", required=True)
    # The real case in tests/inflate_test.c needs the SERVER's gzip, not one
    # compressed here: what is tested is that our inflate reads what really comes
    # off the wire.
    ap.add_argument("--gzip", action="store_true",
                    help="request Accept-Encoding: gzip")
    args = ap.parse_args()

    raw = capture(args.user, args.token, args.game, want_gzip=args.gzip)

    head, sep, rest = raw.partition(b"\r\n\r\n")
    if not sep:
        sys.exit("the response has no \\r\\n\\r\\n: it does not look like HTTP")

    status = head.split(b"\r\n", 1)[0].decode("latin-1")
    chunked = b"chunked" in head.lower()

    # A 401 or a tiny body would also be saved without complaint and then the
    # test would "pass" without testing anything. Better to fail here.
    if not status.startswith("HTTP/1.1 200"):
        sys.exit("the server answered %r. Check the username and token" % status)
    if not chunked:
        print("WARNING: this response is NOT chunked. The test's 226 KB case "
              "will stop covering the chunking.", file=sys.stderr)
    minimum = 3000 if args.gzip else 10000
    if len(rest) < minimum:
        sys.exit("the body is %d bytes, far too little for a set. "
                 "Check the game id" % len(rest))
    if args.gzip and b"content-encoding: gzip" not in head.lower():
        sys.exit("gzip was requested and the server did NOT use it: the case "
                 "would not test what it has to test")

    with open(args.out, "wb") as f:
        f.write(raw)

    print("%s: %d bytes (%d of headers, %d of chunked body)"
          % (args.out, len(raw), len(head) + 4, len(rest)))
    print("   %s, chunked=%s" % (status, chunked))


if __name__ == "__main__":
    main()
