# PicoMMC firmware

AtoMMC-compatible firmware for the PicoMMC board (Raspberry Pi Pico on an
Acorn Atom). See `PLAN.md` for the roadmap; `pins.h` has the GPIO map.

Current state: **phase 0 bring-up**. It never drives the Atom bus. It prints
the bus state and counts /B400 accesses and resets, once a second, over
UART.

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

## Expected output (phase 0)
```
A=3 D=00 RNW=1 /RST=1 /B400=1 | 1MHZ high 50% edges 412 | B400 accesses 0 resets 0
```
- `/RST=1` and `/B400=1` when idle; `resets` goes up when you press BREAK.
- `1MHZ` should be roughly 50% high with many edges. 0 edges means the
  clock isn't arriving.
- `?#B400` or `?#B400=1` in Atom BASIC should raise `B400 accesses`.
