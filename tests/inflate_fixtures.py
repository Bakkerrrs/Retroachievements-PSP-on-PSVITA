#!/usr/bin/env python3
"""Generates the fixtures for tests/inflate_test.c.

Each case is two files in tests/fixtures/: `<name>.gz` with the compressed data
and `<name>.raw` with what it has to produce. The oracle is zlib, i.e. an
implementation independent of ours: if both were wrong, they would not agree.

The cases are chosen to cover what RA's real response does NOT have:

    stored          incompressible data, which zlib emits as uncompressed blocks
    fixed           short input, which usually comes out with fixed Huffman
    repeated        a repeated pattern, which generates references with dist < len
                    (the copy overlaps itself; a memcpy would give something else)
    big             more than 32 KB, which crosses the window several times
    random          genuinely incompressible, from os.urandom with a fixed seed

And `patch_real`, which is the server's real gzip: ~20800 bytes that have to
produce ~225900. That one comes from tests/patch_wire_gz.bin, so it has to have
been captured first with `tools/capture_patch.py --gzip`.

    python3 tests/inflate_fixtures.py
"""

import argparse
import gzip
import os
import random
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
FIX = os.path.join(HERE, "fixtures")


def write_case(name, raw, level=9):
    """Compresses with zlib and saves the .gz/.raw pair."""
    gz = gzip.compress(raw, level, mtime=0)
    with open(os.path.join(FIX, name + ".gz"), "wb") as f:
        f.write(gz)
    with open(os.path.join(FIX, name + ".raw"), "wb") as f:
        f.write(raw)
    # Sanity check: zlib reading itself back. If this failed, the case would be
    # badly generated and the test would blame our inflate.
    assert gzip.decompress(gz) == raw, name
    print("  %-14s %8d -> %7d bytes" % (name, len(raw), len(gz)))
    return gz


class Bits:
    """A DEFLATE-style bit writer: least significant bit first.

    It is needed to hand-build INVALID streams that zlib would never produce,
    and which are exactly the ones the inflater has to reject.
    """

    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, val, nbits):
        for i in range(nbits):
            self.acc |= ((val >> i) & 1) << self.n
            self.n += 1
            if self.n == 8:
                self.out.append(self.acc)
                self.acc = 0
                self.n = 0

    def align(self):
        if self.n:
            self.out.append(self.acc)
            self.acc = 0
            self.n = 0

    def bytes_(self, b):
        self.align()
        self.out += b

    def done(self):
        self.align()
        return bytes(self.out)


GZ_HEAD = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03"


def write_bad(name, data, why):
    with open(os.path.join(FIX, name + ".bad"), "wb") as f:
        f.write(data)
    print("  %-18s %s" % (name, why))


def bad_streams():
    """Streams that HAVE to fail. Each closes a hole a mutation found: without
    them the check could be removed and the tests still passed."""
    print("\ninvalid streams, hand-built:")

    # Bad magic but method = 8. The obvious case ("not gzip at all") passed for
    # the wrong reason: its third byte was not 8 either, so the method check
    # rejected it and not the magic check.
    write_bad("magic", b"AB\x08\x00\x00\x00\x00\x00\x00\x03" + b"\x00" * 8,
              "magic != 1f8b but method = 8")

    # A raw block with a bad LEN complement. It is the only protection against
    # reading a corrupt length as if it were good.
    b = Bits()
    b.put(1, 1)            # BFINAL
    b.put(0, 2)            # BTYPE = 00, crudo
    b.bytes_(bytes([4, 0, 0xFF, 0xFF]))   # LEN=4, bad NLEN (should be fb ff)
    b.bytes_(b"abcd")
    write_bad("nlen", GZ_HEAD + b.done(), "LEN and its complement disagree")

    # An OVERSUBSCRIBED length alphabet: four codes of length 1, and there is
    # only room for two.
    #
    # MIND what this case proves and what it does not. Removing the `left < 0`
    # check inside build() does NOT change the result: all three call sites
    # already reject any negative return, and no overflow is possible because the
    # symbol arrays are sized to the alphabet's maximum. What this case shows is
    # that an impossible alphabet is REJECTED, which is what matters; the check
    # inside is defensive.
    b = Bits()
    b.put(1, 1)            # BFINAL
    b.put(2, 2)            # BTYPE = 10, dynamic
    b.put(0, 5)            # HLIT  -> 257
    b.put(0, 5)            # HDIST -> 1
    b.put(0, 4)            # HCLEN -> 4 lengths
    for _ in range(4):
        b.put(1, 3)        # all four of length 1: impossible
    write_bad("oversubscribed", GZ_HEAD + b.done(),
              "four codes of length 1 (would overflow `sym`)")


def body_from_wire(path):
    """Extracts the JSON body from a wire dump, undoing the chunking."""
    raw = open(path, "rb").read()
    head, _, rest = raw.partition(b"\r\n\r\n")
    if not _:
        return raw
    if b"chunked" not in head.lower():
        return rest
    out, i = b"", 0
    while True:
        fin = rest.index(b"\r\n", i)
        n = int(rest[i:fin].split(b";")[0], 16)
        if n == 0:
            break
        out += rest[fin + 2:fin + 2 + n]
        i = fin + 2 + n + 2
    return out


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--wire", default=os.path.join(HERE, "patch_wire.bin"),
                    help="wire dump of r=patch WITHOUT compression")
    ap.add_argument("--wire-gz", default=os.path.join(HERE, "patch_wire_gz.bin"),
                    help="wire dump of r=patch WITH Accept-Encoding: gzip")
    args = ap.parse_args()

    os.makedirs(FIX, exist_ok=True)
    print("cases generated with zlib:")

    write_case("empty", b"")
    write_case("hello", b"hola mundo\n")

    # Fixed-seed random: reproducible, and incompressible enough that zlib gains
    # nothing and emits STORED blocks.
    rnd = random.Random(1234)
    noise = bytes(rnd.randrange(256) for _ in range(5000))
    write_case("stored", noise, level=0)      # level 0 = nothing compressed
    write_case("random", noise)

    write_case("fixed", b"abcabcabc")

    # dist < len: the reference overlaps what it is writing. It is the case where
    # a block copy would give a different result from the correct one.
    write_case("repeated", b"ab" * 3000)

    # More than 32 KB to cross the window several times, with content that
    # compresses but not trivially.
    big = b"".join(b"line %06d of padding with some repeated text\n" % i
                   for i in range(3000))
    write_case("big", big)

    write_case("json", (b'{"Success":true,"PatchData":{"ID":3582,"Achievements":['
                     + b'{"ID":1,"MemAddr":"0xH1=1","Title":"x"},' * 200
                     + b']}}'))

    # SEVERAL BLOCKS. Level 0 with more than 65535 bytes forces zlib to emit
    # several STORED blocks in a row, and that covers two things a single block
    # cannot: that the BFINAL bit is respected (with one block, ignoring it gives
    # the same result) and that no loose bits are left in the buffer after a raw
    # block. Both corresponding mutations survived without this case.
    write_case("multiblock", noise * 40, level=0)

    # With a file name inside (the FNAME flag). Without this case the code that
    # skips it could be removed and the tests still passed.
    import io
    buf = io.BytesIO()
    with gzip.GzipFile(filename="something_named.json", mode="wb",
                       fileobj=buf, mtime=0) as f:
        f.write(b"with a name inside the header\n")
    with open(os.path.join(FIX, "named.gz"), "wb") as f:
        f.write(buf.getvalue())
    with open(os.path.join(FIX, "named.raw"), "wb") as f:
        f.write(b"with a name inside the header\n")
    print("  %-14s (FNAME flag in the header)" % "named")

    bad_streams()

    print("\nthe real case, from the server's response:")

    # The .gz has to be the SERVER's gzip, not one made here with zlib: what is
    # tested is that our inflate reads what really comes off the wire.
    # Compressing it ourselves would prove we can read zlib, which is not the
    # question.
    if not os.path.exists(args.wire_gz):
        print("WARNING: no %s, so the REAL case is not generated." % args.wire_gz)
        print("Generate it with:")
        print("  python3 tools/capture_patch.py --gzip --user U --token T "
              "--game 3582 --out tests/patch_wire_gz.bin")
        return
    compressed = body_from_wire(args.wire_gz)
    if compressed[:2] != b"\x1f\x8b":
        sys.exit("%s does not start with 1f8b: it is not gzip" % args.wire_gz)

    # The expected output comes from inflating THAT SAME capture with zlib, not
    # from the uncompressed capture.
    #
    # And that is not laziness: the two captures are two different requests, and
    # the synthetic 'Warning: Unknown Emulator' achievement carries a
    # Created/Modified with the time the server generates it. So they differ by a
    # few bytes by design, and comparing them made the generator fail over
    # something that is not a failure. That already happened.
    #
    # The oracle is still independent: zlib inflates, our code has to produce the
    # same.
    expected = gzip.decompress(compressed)
    if not expected.startswith(b'{"Success"'):
        sys.exit("what was inflated does not look like the r=patch response")

    with open(os.path.join(FIX, "patch_real.gz"), "wb") as f:
        f.write(compressed)
    with open(os.path.join(FIX, "patch_real.raw"), "wb") as f:
        f.write(expected)
    print("  %-14s %8d -> %7d bytes  (the SERVER's gzip)"
          % ("patch_real", len(expected), len(compressed)))


if __name__ == "__main__":
    main()
