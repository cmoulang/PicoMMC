#!/usr/bin/env python3
"""Log the PicoMMC serial console to a file, timestamping each line.

    python3 tools/serlog.py /dev/ttyACM0 console.log

Uses only the standard library (no pyserial). Set the port to 115200 raw
first, e.g. `stty -F /dev/ttyACM0 115200 raw -echo`. Lines are stamped with
the local time at which they arrived. Ctrl-C to stop.
"""

import datetime
import os
import sys


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    fd = os.open(sys.argv[1], os.O_RDONLY | os.O_NOCTTY)
    pending = b""
    with open(sys.argv[2], "a", buffering=1) as out:
        while True:
            chunk = os.read(fd, 4096)
            if not chunk:
                continue
            pending += chunk
            *lines, pending = pending.split(b"\n")
            stamp = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
            for line in lines:
                text = line.decode("ascii", "replace").rstrip("\r")
                out.write(f"{stamp} {text}\n")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
