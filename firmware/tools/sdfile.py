#!/usr/bin/env python3
"""Copy files to and from the PicoMMC's SD card over the console UART.

    python3 tools/sdfile.py /dev/ttyACM0 put LOCALFILE /CARD/PATH
    python3 tools/sdfile.py /dev/ttyACM0 get /CARD/PATH LOCALFILE
    python3 tools/sdfile.py /dev/ttyACM0 ls [-a] [/CARD/DIR]
    python3 tools/sdfile.py /dev/ttyACM0 rm /CARD/PATH [/CARD/PATH ...]

ls lists a directory (default the root), directories first, then files,
each group sorted by name; -a also shows hidden and system entries.
rm deletes files or empty directories, with no undo and no prompt.

Nothing else may be reading the port at the same time (stop serlog.py
first). Uses only the standard library. A put replaces any existing file;
both directions check a CRC32.
"""

import os
import sys
import termios
import time
import zlib

CHUNK = 64          # bytes per hex line (the firmware takes up to 256)
TIMEOUT = 10.0


# FatFs result codes, for the Pico's "ERR <what> <code>" answers.
FRESULT = {1: "disk error", 2: "internal error", 3: "card not ready",
           4: "no such file", 5: "no such path", 6: "invalid name",
           7: "access denied", 8: "already exists", 9: "invalid object",
           10: "write protected", 11: "invalid drive", 12: "not mounted",
           13: "no filesystem", 18: "too many open files"}


def explain(answer):
    """'ERR open 5' -> 'ERR open 5 (no such path)'."""
    code = answer.split()[-1]
    if code.isdigit() and int(code) in FRESULT:
        return f"{answer} ({FRESULT[int(code)]})"
    return answer


class Port:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0                                    # iflag: raw
        attrs[1] = 0                                    # oflag: raw
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0                                    # lflag: raw
        attrs[4] = attrs[5] = termios.B115200
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 1                     # 0.1 s read timeout
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        self.pending = b""

    def write(self, data):
        os.write(self.fd, data)

    def drain(self):
        time.sleep(0.3)
        while os.read(self.fd, 4096):
            pass
        self.pending = b""

    def line(self, timeout=TIMEOUT):
        deadline = time.time() + timeout
        while b"\n" not in self.pending:
            if time.time() > deadline:
                raise TimeoutError("no answer from the Pico")
            self.pending += os.read(self.fd, 4096)
        line, self.pending = self.pending.split(b"\n", 1)
        return line.decode("ascii", "replace").strip()

    def reply(self, prefixes, timeout=TIMEOUT):
        """The next line starting with one of prefixes (skips log lines)."""
        while True:
            line = self.line(timeout)
            if line.startswith(prefixes):
                return line


def put(port, local, remote):
    data = open(local, "rb").read()
    port.drain()
    port.write(b"u")
    time.sleep(0.05)
    port.write(f"{remote} {len(data)}\n".encode())
    answer = port.reply(("READY", "ERR"))
    if answer != "READY":
        sys.exit(f"put failed: {explain(answer)}")
    for i in range(0, len(data), CHUNK):
        port.write(data[i:i + CHUNK].hex().upper().encode() + b"\n")
        answer = port.reply((".", "ERR"))
        if answer != ".":
            sys.exit(f"put failed: {answer}")
    answer = port.reply(("OK", "ERR"))
    want = f"OK {len(data)} {zlib.crc32(data):08X}"
    if answer != want:
        sys.exit(f"put failed: got '{answer}', expected '{want}'")
    print(f"{local} -> {remote}: {len(data)} bytes, CRC32 {zlib.crc32(data):08X}")


def get(port, remote, local):
    port.drain()
    port.write(b"g")
    time.sleep(0.05)
    port.write(f"{remote}\n".encode())
    answer = port.reply(("SIZE", "ERR"))
    if not answer.startswith("SIZE"):
        sys.exit(f"get failed: {explain(answer)}")
    size = int(answer.split()[1])
    data = bytearray()
    while True:
        line = port.line()
        if line.startswith("END"):
            break
        if line.startswith("ERR"):
            sys.exit(f"get failed: {line}")
        try:
            data += bytes.fromhex(line)
        except ValueError:
            continue                    # a log line from the firmware
    crc = f"{zlib.crc32(data):08X}"
    if len(data) != size or line != f"END {crc}":
        sys.exit(f"get failed: {len(data)} of {size} bytes, '{line}' vs CRC {crc}")
    open(local, "wb").write(data)
    print(f"{remote} -> {local}: {size} bytes, CRC32 {crc}")


AM_HID, AM_SYS, AM_DIR = 0x02, 0x04, 0x10


def ls(port, remote, show_all):
    port.drain()
    port.write(b"l")
    time.sleep(0.05)
    port.write(f"{remote}\n".encode())
    entries = []
    while True:
        line = port.reply(("E ", "END", "ERR"))
        if line.startswith("ERR"):
            sys.exit(f"ls failed: {explain(line)}")
        if line.startswith("END"):
            break
        parts = line.split(" ", 5)
        if len(parts) != 6:
            continue
        _, attr, size, date, hhmm, name = parts
        entries.append((int(attr, 16), int(size), date, hhmm, name))
    hidden = 0
    shown = []
    for e in entries:
        if e[0] & (AM_HID | AM_SYS) and not show_all:
            hidden += 1
        else:
            shown.append(e)
    shown.sort(key=lambda e: (not e[0] & AM_DIR, e[4].upper()))
    files = dirs = total = 0
    print(f"Directory of {remote}")
    for attr, size, date, hhmm, name in shown:
        stamp = f"{date} {hhmm}" if not date.startswith("1980-00") else " " * 16
        if attr & AM_DIR:
            print(f"  {stamp}  {'<DIR>':>10}  {name}/")
            dirs += 1
        else:
            print(f"  {stamp}  {size:>10,}  {name}")
            files += 1
            total += size
    summary = f"{files} files ({total:,} bytes), {dirs} directories"
    if hidden:
        summary += f", {hidden} hidden (-a to show)"
    print(summary)


def rm(port, remote):
    port.drain()
    port.write(b"e")
    time.sleep(0.05)
    port.write(f"{remote}\n".encode())
    answer = port.reply(("OK", "ERR"))
    if answer != "OK":
        sys.exit(f"rm {remote} failed: {explain(answer)}")
    print(f"deleted {remote}")


def main():
    args = sys.argv[1:]
    if len(args) >= 3 and args[1] == "rm":
        port = Port(args[0])
        for remote in args[2:]:
            rm(port, remote)
        return
    if len(args) >= 2 and args[1] == "ls":
        show_all = "-a" in args[2:]
        rest = [a for a in args[2:] if a != "-a"]
        if len(rest) > 1:
            sys.exit(__doc__)
        ls(Port(args[0]), rest[0] if rest else "/", show_all)
        return
    if len(sys.argv) != 5 or sys.argv[2] not in ("put", "get"):
        sys.exit(__doc__)
    port = Port(sys.argv[1])
    if sys.argv[2] == "put":
        put(port, sys.argv[3], sys.argv[4])
    else:
        get(port, sys.argv[3], sys.argv[4])


if __name__ == "__main__":
    main()
