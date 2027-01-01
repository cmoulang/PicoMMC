# PicoMMC

Prototype PCB that connects a Raspberry Pi Pico (RP2040) to an Acorn Atom via
its PL8 connector, with an SD card. The repo holds the hardware (KiCad 5.1)
and the firmware in `firmware/` (see `firmware/PLAN.md`, `firmware/README.md`).

## Files
- `PicoMMC.sch`, `PicoMMC.kicad_pcb`: the current design and the source of
  truth. Pico = U1, data '245 = U2, address/control '245 = U3, SD adapter
  module = J4, IRQ FET = Q1 (2N7000, TO-92).
- `PicoMMC.net`: an **older/different variant**. Pico = U2, a microSD socket
  (J3), 10K pull-ups on DAT1/DAT2, a UART header on GP0/GP1 (J1) and an SWD
  header (J2). Don't take reference designators from it. Its GPIO
  assignments otherwise match the PCB.
- `PicoMMC` (no extension): a legacy-format netlist that matches the PCB.
- `*.gbr`, `*.drl`, `PicoMMC.zip`: generated fab outputs; don't hand-edit.
- `*-bak`, `*.dsn`, `*.ses`, `*.rules`: KiCad and Freerouting byproducts.
- `RPi_Pico.lib`, `RPi_Pico.pretty/`: local symbol and footprint libraries.
  Pico footprint pads 1-40 are the Pico's physical pins; 41-43 are SWD.
- `firmware/pins.h`: GPIO map. Keep it in step with the PCB.

When pulling nets from `PicoMMC.kicad_pcb`, each pad's `(net ...)` is on
the line after its `(pad ...)` line.

## Hardware facts firmware depends on
- **The 6502 may run at 1, 2 or 4 MHz; all bus timing must work at 4 MHz**
  (~100-150 ns from /B400 valid to read data needed).
- The PL8 `1MHZ` line (GP6) **is the 6502's phi2**, whatever the CPU speed;
  the name comes from the stock 1 MHz Atom. Writes latch at phi2 falling.
- Speed is set by the Atom's YARRB2 board via a write to #BFFE, at any time.
  Bus handling must be speed-independent (no per-speed configuration).
- The Atom bus is on **GP2-GP17**, one contiguous block: A0-A3, 1MHZ, RNW,
  D0-D7, /RST, /B400. One PIO `in pins, 16` or one `gpio_get_all()` reads
  all of it.
- U3 is always enabled and passes Atom -> Pico only.
- U2 (data): DIR = RNW, /OE = /B400. Drive GP8-GP15 **only** while RNW is
  high and /B400 is low; otherwise the Pico fights the buffer.
- /IRQ: set GP26 **high** to pull the Atom's /IRQ low (via Q1).
- SD pins (CMD GP18, DAT0-3 GP19-22, CLK GP27) don't line up with the
  RP2040 hardware SPI pins, so the card needs PIO SPI or PIO SDIO.
  DAT0-3 are consecutive; CLK = DAT0 + 8.
- Power: the Atom's 5V goes straight to VBUS with no diode, so a USB cable
  plugged in while the Pico sits on the Atom connects the two 5V supplies.
  3V3 OUT powers the '245s and the SD card.
- Free GPIOs: GP0/GP1 (used for the debug probe UART), GP28.

## Firmware
- Build: see `firmware/README.md` (toolchain is the Pico VS Code
  extension's, in `~/.pico-sdk`). Build must stay warning-free (`-Wall -Wextra`).
- stdio is UART only, never USB. The binary is `copy_to_ram`.
- Builds for the Pico (RP2040, `build/`) and the Pico 2 (RP2350,
  `build-pico2/`, `-DPICO_BOARD=pico2`). Keep both warning-free. Use
  `#if PICO_RP2350` for chip differences (`PICO_RP2350` is undefined on
  RP2040 builds). Both tested on the Atom; the Pico 2 has the larger
  4 MHz read margin (48-64 ns vs 32-48 ns).
- No logic analyser: timing is checked with the Pico itself (PLAN.md).
- The Atom ROM is AtoMMC2 V3.02E, **PIC build** (timed delays, no
  STATUS_REG handshake). Register/command definitions: hoglet67/AtoMMC2
  `atmmc2def.asm`. Reads are served by PIO1 + DMA from `regs_table`;
  fast commands and the data buffer run on core 1 (`regs.c`) and must
  finish before the ROM reads back (~25 us at 4 MHz for fast commands, a
  #B402 read every 10 us in block transfers). Slow commands are handed to
  core 0 (`atommc.c`).
- AtoMMC2 protocol: PicoMMC's own implementation. hoglet67/AtoMMC2Firmware
  is CC BY-NC-SA: use it as a behaviour reference only, never copy code.
- SD card: PIO SPI (`sd_spi.pio`, `sd_card.c`) + FatFs R0.16 vendored in
  `firmware/lib/fatfs` (only `ffconf.h` changed; changes listed at its top).
  FatFs runs on core 0 only (not reentrant). Core 0 stack is 4 KB, the
  maximum (scratch bank).
- Watchdog (`health.c`, 3 s): core 0 feeds it only while core 1's
  heartbeat moves. Long core 0 work must call `health_feed()`. Flash with
  the watchdog off first (README flash command).
- Flash: the top 64 KB (offset 0x1F0000) holds a littlefs settings
  filesystem (`settings.c`, `lib/littlefs`); keep the binary below it.
  Flash writes rely on copy_to_ram: core 1 keeps running (no multicore
  lockout) and must never execute or read from flash.
- 4 MHz read margin is only 32-48 ns: don't lengthen the responder's
  read path (`bus_respond.pio`) without re-running the margin test.
