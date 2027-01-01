#!/usr/bin/env python3
"""Turn an Atom BASIC listing (text) into an AtoMMC file with an ATM header.

    python3 tools/atmbasic.py LISTING.txt OUTFILE [ATOMNAME]

Atom BASIC keeps program text untokenised at #2900: a 0D, then per line
the line number (high byte, low byte), the text after the number and a 0D,
then FF. The ATM header is the name (16 bytes, NUL padded), load address,
exec address and length, little-endian; load #2900, exec #C2B2 (BASIC), as
the Atom writes them. LOAD "ATOMNAME" on the Atom reads it back.
"""

import re
import struct
import sys


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2]
    name = (sys.argv[3] if len(sys.argv) == 4 else out.split("/")[-1]).upper()
    if len(name) > 16:
        sys.exit("name is longer than 16 characters")

    body = bytearray(b"\x0d")
    last = -1
    for n, raw in enumerate(open(src, encoding="ascii"), 1):
        line = raw.rstrip("\r\n")
        if not line.strip():
            continue
        m = re.match(r"\s*(\d+)(.*)$", line)
        if not m:
            sys.exit(f"line {n}: no line number")
        num = int(m.group(1))
        if not last < num <= 32767:
            sys.exit(f"line {n}: line numbers must rise, 1-32767")
        last = num
        body += struct.pack(">H", num) + m.group(2).encode("ascii") + b"\x0d"
    body += b"\xff"

    header = name.encode("ascii").ljust(16, b"\0")
    header += struct.pack("<HHH", 0x2900, 0xC2B2, len(body))
    open(out, "wb").write(header + body)
    print(f"{out}: {name}, {len(body)} bytes of BASIC at #2900")


if __name__ == "__main__":
    main()
