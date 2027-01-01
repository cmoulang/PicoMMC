# PicoMMC firmware

AtoMMC-compatible firmware for the PicoMMC board (Raspberry Pi Pico on an
Acorn Atom). See `PLAN.md` for the roadmap; `pins.h` has the GPIO map.

Current state: **phase 6**, hardening done. With the AtoMMC2 ROM the
Atom can use the SD card: `*CAT`, `*LOAD`/`*SAVE`, `*RUN`, `*CWD`,
`*MKDIR`/`*RMDIR`, `*REN`, `*DELETE`, `*INFO`, random-access files and the
SHIFT+BREAK menu, at 1, 2 and 4 MHz. SDDOS disk images work with the SDDOS
ROM (type `SDDOS`, then `*DIN`, `*DCAT`, ...). A watchdog covers both
cores; a pulled or swapped card is detected on the next access. The
RP2040 runs at 250 MHz; the phase 1 sniffer and logic analyser still run.

## Hardware setup
- Debug probe SWD to the Pico's 3-pin debug header (SWCLK, GND, SWDIO).
- Debug probe UART to GP0 (Pico pin 1, TX) and GP1 (pin 2, RX), plus GND.
  115200 baud.
- Don't connect any probe power pin. The Pico is powered from the Atom.
- **Never plug USB into the Pico while it's on the Atom.** The Atom's 5V
  feeds VBUS directly, with no diode.

## Build
Uses the toolchain installed by the Raspberry Pi Pico VS Code extension in
`~/.pico-sdk`. In VS Code, open this `firmware/` folder and use the
extension's Compile task. From a shell:

```sh
export PICO_SDK_PATH=$HOME/.pico-sdk/sdk/2.3.1
export PATH=$HOME/.pico-sdk/toolchain/15_2_Rel1/bin:$HOME/.pico-sdk/cmake/v4.3.4/bin:$HOME/.pico-sdk/ninja/v1.13.2:$PATH
cmake -S . -B build -G Ninja
ninja -C build
```

Output: `build/picommc.elf` (and `.uf2`, `.bin`).

For a **Pico 2** (RP2350, same pinout), build in a second directory:

```sh
cmake -S . -B build-pico2 -G Ninja -DPICO_BOARD=pico2
ninja -C build-pico2
```

Output: `build-pico2/picommc.elf`; the firmware is the same. In VS Code, pick the board with the extension's "Switch Board" command.
Tested on the Atom: loopback at 1, 2 and 4 MHz with 0 errors, and a
4 MHz read margin of 48-64 ns, better than the Pico's 32-48 ns (PLAN.md).

## Flash over SWD
```sh
OCD=$HOME/.pico-sdk/openocd/0.12.0+dev
$OCD/openocd -s $OCD/scripts -f interface/cmsis-dap.cfg -f target/rp2040.cfg \
    -c "adapter speed 5000; init; reset halt; mww 0x40058000 0; program build/picommc.elf verify reset exit"
```

For a Pico 2, use `target/rp2350.cfg`, `build-pico2/picommc.elf` and
`mww 0x400d8000 0` (the RP2350's watchdog is at a different address).

The `mww` turns the watchdog off first: OpenOCD's reset restarts
only the processors, and the watchdog would otherwise keep counting while
the flash is programmed (3 s limit). After a watchdog restart, later
debugger resets also report one until power-off (see `health.c`).

Or use the VS Code "Flash" task, or the "Pico Debug (Cortex-Debug)" launch
configuration to debug. Both turn the watchdog off first, at the right
address for whichever chip OpenOCD finds.

## Serial console
```sh
picocom -b 115200 /dev/ttyACM0
```
The probe's UART is normally `/dev/ttyACM0`; check `ls /dev/ttyACM*`.

## Console commands
| Key | Action |
|---|---|
| `h` | help |
| `i` | status: clock, sniffer, register model, responder, analyser |
| `c` | clear counters |
| `s` | sniffer logging on/off (off at boot) |
| `t` | arm the logic analyser: triggers on the next /B400 low |
| `T` | auto mode: one capture per burst of accesses |
| `q` | cancel capture / auto mode |
| `r` | analyser sample period: 8, 16, 32, 64 ns |
| `x` | dump the last capture (run-length encoded) |
| `d` | margin test: responder reads 16 ns later (up to +64 ns) |
| `D` | responder timing back to default |
| `a` | AtoMMC command trace on/off: each slow command, its status and time |
| `u` / `g` / `l` / `e` | put / get / list / delete (used by `tools/sdfile.py`) |
| `W` / `V` | watchdog test: hang core 0 / core 1; the Pico restarts in ~3 s |
| `m` | (re)mount the SD card and list the root directory |
| `f` | SD read test: dump `/BOOTDRV.CFG` and `/MENU`, time + CRC32 the largest root file |
| `w` | SD write test: write, verify and delete `/PICOMMC.TST` (about 1 MB) |

Files can be listed and copied to and from the card over the debug probe's UART,
without taking it out (stop `serlog.py` first; only one program can read
the port):

    python3 tools/sdfile.py /dev/ttyACM0 put GAME.DSK /GAME.DSK
    python3 tools/sdfile.py /dev/ttyACM0 get /BOOTDRV.CFG bootdrv.cfg
    python3 tools/sdfile.py /dev/ttyACM0 ls /SID     # directory listing
    python3 tools/sdfile.py /dev/ttyACM0 ls -a        # root, hidden files too
    python3 tools/sdfile.py /dev/ttyACM0 rm /OLD /OLD2  # delete, no undo
    python3 tools/atmbasic.py prog.txt PROG      # BASIC listing -> Atom file

**Soak test:** `tools/mksoak.py OUTDIR` makes `SOAKRUN`, `SOAK.DSK` and
`BOOTDRV.CFG`; copy them to the card's root with `sdfile.py put`. On the
Atom (SDDOS ROM fitted), BREAK, then `*EXEC SOAKRUN`: it starts SDDOS,
sets 4 MHz, types in the soak program and runs it, printing
`PASS n ERRORS e` every ~25 s. It replaces `BOOTDRV.CFG` (drive 0 =
`SOAK.DSK`); `*DOUT 0` clears that. Details in the script's header.

`*CFG` settings are saved in a littlefs filesystem in the top 64 KB of
the Pico's flash (`settings.c`) and survive power-off; `i` shows them.

The sniffer prints each #B40x access (`W B400 55`, `R B400 00 x123` for
repeats), at most 40 lines per burst, then a per-register summary when the
bus goes quiet. After each capture the analyser prints the phi2 frequency
and the timing of the triggering access against phi2.

## Tools
- `tools/serlog.py PORT FILE`: log the console with a timestamp per line.
- `tools/la2vcd.py LOG OUT.vcd`: turn the last `x` dump in a console log
  into a VCD file for PulseView or GTKWave.

## Atom-side tests
- Set the CPU speed with the YARRB2: `?#BFFE=#6` (1 MHz), `#46` (2 MHz),
  `#26` (4 MHz). Bits 5/6 select the speed; the others are other YARRB2
  settings (currently `6` on this Atom).
- `*HELP`, `*CFG`, `*CFG NN` exercise the register interface.
- `#B407` is a loopback register (`?#B407=N`, `P.?#B407`); `#B406` takes a
  test program's result (shown by `i`). Both are PicoMMC-only.
- BREAK runs the AtoMMC2 heartbeat probe; without working firmware it
  polls forever, and CTRL+BREAK skips it.
