#!/usr/bin/env python3
"""Convert a PicoMMC logic-analyser dump to a VCD file.

The firmware's 'x' command prints the last capture between "LA BEGIN" and
"LA END" lines, run-length encoded as "<hex sample> <count>". Save the serial
console to a file (e.g. picocom --logfile console.log), then:

    python3 tools/la2vcd.py console.log capture.vcd

If the log holds several dumps, the last one is used. Open the .vcd in
PulseView or GTKWave.
"""

import re
import sys

# Bit positions in a 16-bit sample (GP2-GP17; see bus_sample.h).
SIGNALS = [
    # name, first bit, width, VCD id
    ("A", 0, 4, "a"),
    ("PHI2", 4, 1, "p"),
    ("RNW", 5, 1, "w"),
    ("D", 6, 8, "d"),
    ("nRST", 14, 1, "r"),
    ("nB400", 15, 1, "b"),
]


def read_last_dump(path):
    dump, period_ps, current = None, None, None
    with open(path, errors="replace") as f:
        for line in f:
            line = line.strip()
            m = re.match(r"LA BEGIN period_ps=(\d+)", line)
            if m:
                current, period = [], int(m.group(1))
                continue
            if current is None:
                continue
            if line == "LA END":
                dump, period_ps, current = current, period, None
                continue
            m = re.fullmatch(r"([0-9A-Fa-f]{4}) (\d+)", line)
            if m:
                current.append((int(m.group(1), 16), int(m.group(2))))
    if dump is None:
        sys.exit(f"{path}: no complete LA BEGIN ... LA END dump found")
    return dump, period_ps


def field(value, bit, width):
    return (value >> bit) & ((1 << width) - 1)


def fmt(value, width, ident):
    if width == 1:
        return f"{value}{ident}"
    return f"b{value:0{width}b} {ident}"


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    runs, period_ps = read_last_dump(sys.argv[1])

    with open(sys.argv[2], "w") as out:
        out.write("$timescale 1ps $end\n$scope module atom $end\n")
        for name, _, width, ident in SIGNALS:
            out.write(f"$var wire {width} {ident} {name} $end\n")
        out.write("$upscope $end\n$enddefinitions $end\n")

        t, prev = 0, None
        for value, count in runs:
            changes = [
                fmt(field(value, bit, width), width, ident)
                for _, bit, width, ident in SIGNALS
                if prev is None or field(value, bit, width) != field(prev, bit, width)
            ]
            if changes:
                out.write(f"#{t}\n" + "\n".join(changes) + "\n")
            prev = value
            t += count * period_ps
        out.write(f"#{t}\n")

    samples = sum(c for _, c in runs)
    print(f"{samples} samples at {period_ps / 1000:g} ns -> {sys.argv[2]}")


if __name__ == "__main__":
    main()
