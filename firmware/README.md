# PicoMMC firmware

AtoMMC-compatible firmware for the PicoMMC board (Raspberry Pi Pico on an
Acorn Atom). See `PLAN.md` for the roadmap; `pins.h` has the GPIO map.

Current state: **phase 1**, bus sniffer and logic analyser. It never
drives the Atom bus. The RP2040 runs at 250 MHz.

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

## Flash over SWD
```sh
OCD=$HOME/.pico-sdk/openocd/0.12.0+dev
$OCD/openocd -s $OCD/scripts -f interface/cmsis-dap.cfg -f target/rp2040.cfg \
    -c "adapter speed 5000; program build/picommc.elf verify reset exit"
```

Or use the VS Code "Flash" task, or the "Pico Debug (Cortex-Debug)" launch
configuration to debug.

## Serial console
```sh
picocom -b 115200 /dev/ttyACM0
```
The probe's UART is normally `/dev/ttyACM0`; check `ls /dev/ttyACM*`.

## Console commands
| Key | Action |
|---|---|
| `h` | help |
| `i` | status: clock, sniffer counters, analyser rate |
| `c` | clear counters |
| `s` | sniffer logging on/off |
| `t` | arm the logic analyser: triggers on the next /B400 low |
| `T` | auto mode: one capture per burst of accesses |
| `q` | cancel capture / auto mode |
| `r` | analyser sample period: 8, 16, 32, 64 ns |
| `x` | dump the last capture (run-length encoded) |

The sniffer prints each #B40x access (`W B400 55`, `R B400 00 x123` for
repeats), at most 40 lines per burst, then a per-register summary when the
bus goes quiet. After each capture the analyser prints the phi2 frequency
and the timing of the triggering access against phi2.

## Tools
- `tools/serlog.py PORT FILE`: log the console with a timestamp per line.
- `tools/la2vcd.py LOG OUT.vcd`: turn the last `x` dump in a console log
  into a VCD file for PulseView or GTKWave.

## Atom-side tests
- Set the CPU speed with the YARRB2: `?#BFFE=0` (1 MHz), `1` (2 MHz),
  `2` (4 MHz).
- `?#B400=#55` writes, `P.?#B400` reads.
- BREAK makes the AtoMMC2 ROM poll #B400 forever (write #FE, read status)
  until the interface answers; use CTRL+BREAK to skip it.
