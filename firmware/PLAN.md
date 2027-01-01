# PicoMMC firmware plan

## Goal (confirmed)
Make the Pico act as an **AtoMMC-compatible** interface at #B400-#B40F, so
the Atom's existing AtoMMC ROM and software work unchanged with files on the
SD card. The AVR firmware (hoglet67/AtoMMC2 on GitHub) is open source; port
its command handler rather than rewrite it.

## The hard part: read timing
On an Atom read of #B40x, the Pico has to see /B400 and RNW go active, decode
A0-A3, and drive D0-D7 before phi2 falls: roughly 200-300 ns at 1 MHz.
That's too fast for code on the main core, so:

- **PIO** watches the bus and drives the data lines (GP2-GP17 can be read in
  one instruction; see `pins.h`).
- **Core 1** runs a tight loop with no interrupts. It takes the register
  address from the PIO, looks up the value in a 16-byte register table, and
  hands it back.
- **Fallback if that's too slow:** let DMA do the table lookup with no CPU
  involved.
- **Core 0** runs the SD card, FatFs and the AtoMMC commands. It talks to
  core 1 through the register table and a command flag.

## Phases

### 0. Project skeleton
- **Done.** `firmware/` with pico-sdk 2.3.1 and CMake, `pins.h` moved in,
  bring-up `main.c` that prints the bus state over UART. See `README.md`.
- Debug probe (no logic analyser available):
  - SWD to the Pico's 3-pin debug header, for flashing and GDB via OpenOCD.
  - Probe UART to GP0/GP1 (Pico pins 1-2, free on the PCB) for stdio.
  - Connect probe GND to board GND; don't connect any probe power pin.
- **Don't plug USB into the Pico while the board is on the Atom.** VBUS has
  no diode, so the PC's 5V and the Atom's 5V would be connected. The probe
  carries no 5V, so flashing over SWD with the Atom powered is safe.

### 1. Bus sniffer (read-only, safe)
- PIO program that captures every #B40x access (address, RNW, data) and
  prints it.
- With no logic analyser, the Pico is the logic analyser: a second PIO
  program samples all of GP2-GP17 at a fixed rate (e.g. 50 MHz, 20 ns per
  sample) into a DMA buffer, triggered on /B400 going low. Dump the buffer
  over UART and draw it as a timing diagram on the PC. This shows where
  phi2, RNW, address and data change relative to /B400.
- Proves the pin map and buffer directions, and shows whether the 1MHZ line
  is phi2 and which edge to sample on. The Pico drives nothing yet, so a
  mistake can't cause bus contention.
- Check with `?#B400=n` writes and `?#B400` reads from Atom BASIC.

### 2. Bus slave
- PIO latches writes on phi2 falling and, for reads, drives the data lines
  then releases them as soon as /B400 goes high.
- Core 1 service loop with a 16-byte register table. Prove it with a
  loopback register: write a value, read the same value back.
- Measure the timing margin without a logic analyser:
  - Add a configurable delay in the PIO read path before driving D0-D7.
    Increase it until loopback reads start failing; the largest delay that
    still passes is the margin. Aim for at least 100 ns to spare.
  - Timestamp /B400 falling and "data driven" inside the firmware and log
    the worst case.
  - If the margin is tight, move to the DMA lookup or overclock the RP2040
    (up to ~250 MHz is usually fine).
- /RST (GP16) resets the register state.

### 3. SD card
- PIO SPI on CMD/DAT0/DAT3/CLK. 4-bit SDIO isn't needed: SPI is already much
  faster than the Atom can use.
- ChaN's FatFs on top. Test by listing the card's root directory over the
  UART.

### 4. IRQ
- GP26 high pulls /IRQ low. Add only if the AtoMMC protocol or your own
  features need it. Default it low at boot.

### 5. AtoMMC protocol
- Port the AtoMMC2 command handler: command, status and data registers,
  file open/read/write/close, directory listing, config byte.
- Core 0 runs a command when the Atom writes the command register, and sets
  the status when it's done.
- Test with the standard AtoMMC ROM: `*CAT`, `*LOAD`, `*SAVE`, `*RUN`.

### 6. Hardening
- Card removed or swapped while running, a reset mid-command, a watchdog,
  and a long soak test that loads and saves many files.
- Document the build and flashing steps in the README.

## Open questions
1. Which AtoMMC ROM version is on the Atom? Register layouts differ slightly
   between versions.
