#!/usr/bin/env python3
"""Make the files for the Atom soak test, ready to copy to the card.

    python3 tools/mksoak.py OUTDIR

writes three files to OUTDIR:

    SOAKRUN      an EXEC file: on the Atom, BREAK then *EXEC SOAKRUN
    SOAK.DSK     a blank SDDOS disk image (as *FORMAT leaves it)
    BOOTDRV.CFG  mounts SOAK.DSK in drive 0 when SDDOS starts
                 (replaces any BOOTDRV.CFG on the card; *DOUT 0 clears it)

Copy them to the root of the card, for example:

    for f in SOAKRUN SOAK.DSK BOOTDRV.CFG; do
        python3 tools/sdfile.py /dev/ttyACM0 put OUTDIR/$f /$f; done

SOAKRUN types SDDOS, sets 4 MHz, types in the soak program and RUNs it.
Each pass writes a 4 KB pattern through the SDDOS image (*SAVE/*LOAD BLK)
and 256 bytes through an AtoMMC file (BPUT/BGET to SOAKW), checks both,
prints "PASS n ERRORS e" and writes e to #B406 (the console's `i` shows it).

Why SOAKRUN looks the way it does: the AtoMMC2 ROM's *EXEC fetches the
file 16 bytes at a time and takes each key from the interface's data
register as it is typed. A command that moves data through the interface
(SDDOS does) scrambles the rest of its block, so SDDOS's line must end
exactly on a 16-byte boundary: empty lines pad it. No other line touches
the interface until RUN, the last one. The ROM drops LFs, so lines end in
CR only. *FORMAT reads its Y/N straight from the keyboard, which EXEC
can't answer, hence the ready-made blank image; BOOTDRV.CFG avoids *DIN.
"""

import os
import sys

# Atom BASIC: ';' separates statements, PRINT items use ',', END needed.
SOAK = """\
10 N=0;E=0
20 FOR I=0 TO 4095; ?(#3000+I)=I*7+I/256+N; NEXT I
30 *SAVE BLK 3000 4000
40 FOR I=0 TO 4095 STEP 4; !(#3000+I)=0; NEXT I
50 *LOAD BLK
60 FOR I=0 TO 4095; IF ?(#3000+I)<>(I*7+I/256+N)&#FF E=E+1
70 NEXT I
80 F=FOUT"SOAKW"; FOR I=0 TO 255; BPUT F,I*3+N; NEXT I; SHUT F
90 F=FIN"SOAKW"; FOR I=0 TO 255; IF BGET F<>(I*3+N)&#FF E=E+1
100 NEXT I; SHUT F
110 N=N+1; ?#B406=E; PRINT "PASS ",N," ERRORS ",E
120 GOTO 20
130 END
"""

SPEED_4MHZ = "?#BFFE=#26"       # YARRB2 speed register (see PLAN.md)
IMAGE = "SOAK.DSK"
EXEC_BLOCK = 16                 # bytes the ROM's *EXEC fetches at a time


def exec_file():
    sddos = b"SDDOS\r"
    data = b"\r" * (EXEC_BLOCK - len(sddos)) + sddos
    lines = [SPEED_4MHZ, "NEW"] + SOAK.splitlines() + ["RUN"]
    data += b"".join(line.encode("ascii") + b"\r" for line in lines)
    assert data.index(b"SDDOS\r") + len(sddos) == EXEC_BLOCK
    assert b"\n" not in data
    return data


def blank_image():
    # Two catalogue sectors of spaces; file count 0 at $105 and 400 free
    # sectors (high byte first) at $106-$107, as SDDOS's *FORMAT writes.
    cat = bytearray(b" " * 512)
    cat[0x105] = 0
    cat[0x106], cat[0x107] = 400 >> 8, 400 & 0xFF
    return bytes(cat)


def bootdrv():
    # 4 entries of a 13-byte NUL-padded name + attribute byte (20 =
    # archive); FF = no image. Drive 0 = SOAK.DSK.
    entry = IMAGE.encode("ascii").ljust(13, b"\0") + b"\x20"
    return entry + b"\xff" * 14 * 3


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    for name, data in (("SOAKRUN", exec_file()), (IMAGE, blank_image()),
                       ("BOOTDRV.CFG", bootdrv())):
        with open(os.path.join(out, name), "wb") as f:
            f.write(data)
        print(f"{os.path.join(out, name)}: {len(data)} bytes")


if __name__ == "__main__":
    main()
