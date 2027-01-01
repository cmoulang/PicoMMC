# PicoMMC firmware plan

## Goal (confirmed)
Make the Pico act as an **AtoMMC-compatible** interface at #B400-#B40F, so
the Atom's existing AtoMMC ROM and software work unchanged with files on the
SD card. The AVR firmware (hoglet67/AtoMMC2 on GitHub) is open source; port
its command handler rather than rewrite it.

**It must work with the 6502 at 1 MHz, 2 MHz and 4 MHz.** 4 MHz is the
design case; every timing decision is checked against it.

The speed is set by the Atom's **YARRB2** board: a write to **#BFFE**,
at any time while running. So:
- The firmware can't be told the speed and must not depend on it: bus
  handling has to work at any of the three speeds without reconfiguring,
  including when the speed changes in the middle of an AtoMMC command.
- The Pico can't see the #BFFE write (it only gets A0-A3 and /B400), but it
  can measure the phi2 period directly if it ever needs to know the speed.

YARRB2 #BFFE speed bits (from the YARRB2 user manual, confirmed by
measuring phi2 on 2027-01-01):

| Bit 5 | Bit 6 | CPU clock |
|---|---|---|
| 1 | x | 4 MHz (bit 6 ignored) |
| 0 | 1 | 2 MHz |
| 0 | 0 | 1 MHz |

The other bits hold other YARRB2 settings; on this Atom #BFFE currently
reads `6`, so keep those bits when switching speed:

| Speed | Command | Measured phi2 |
|---|---|---|
| 1 MHz | `?#BFFE=#6` | 1.00 MHz |
| 2 MHz | `?#BFFE=#46` | 1.98 MHz |
| 4 MHz | `?#BFFE=#26` | 3.90 MHz |

(An earlier, wrong register table used bits 0-1 for speed. The phase 1
timing captures are still valid: each one measured phi2 directly.)

## The hard part: read timing
On an Atom read of #B40x, the Pico has to see /B400 and RNW go active, decode
A0-A3, and drive D0-D7 before phi2 falls, in time to meet the CPU's data
setup time.

| CPU clock | Cycle | phi2 high | Rough budget, /B400 valid -> data needed |
|---|---|---|---|
| 1 MHz | 1000 ns | ~500 ns | ~400 ns |
| 2 MHz | 500 ns | ~250 ns | ~250 ns |
| 4 MHz | 250 ns | ~125 ns | **~100-150 ns** |

The budget is an estimate; it loses the Atom's address decode delay, two
LVC245 delays (~5-7 ns each) and the RP2040's 2-cycle input synchroniser.
Phase 1 measures it. At 4 MHz it's about 15 RP2040 clocks at 125 MHz, or
30 at 250 MHz.

Consequences:
- **Run the RP2040 overclocked** (250 MHz, or more if stable) from the start.
- **The PL8 `1MHZ` line is the 6502's phi2** (named for the stock 1 MHz
  Atom; it runs at 2 or 4 MHz with the CPU). Use it as the bus clock:
  a #B40x cycle is /B400 low while phi2 is high.
- **Reads:** drive D0-D7 as early as possible in the cycle, as soon as
  /B400 is low and RNW is high, not waiting for phi2 to rise; the data
  must be stable before phi2 falls.
- **Writes:** the 6502 latches nothing; we latch D0-D7 at phi2 falling.
  Data hold after phi2 falls is short (~10 ns on a 65C02), shorter than
  the RP2040's input synchroniser delay plus the LVC245 delays. So sample
  D0-D7 continuously while phi2 is high and keep the last sample taken
  before phi2 is seen to fall, rather than sampling after the edge.
- **Release the data lines** as soon as /B400 rises; at 4 MHz the next
  cycle starts 250 ns later. (U2 stops driving the Atom bus itself when
  /B400 rises, so this is about the Pico side only.)

Architecture:

- **PIO** watches the bus and drives the data lines (GP2-GP17 can be read in
  one instruction; see `pins.h`).
- **Core 1** runs a tight loop with no interrupts. It takes the register
  address from the PIO, looks up the value in a 16-byte register table, and
  hands it back.
- **If that's too slow at 4 MHz:** let DMA do the table lookup with no CPU
  involved, or keep the data pins always driven with the value for the
  register currently addressed, so a read only has to wait for U2 to
  enable.
- **Core 0** runs the SD card, FatFs and the AtoMMC commands. It talks to
  core 1 through the register table and a command flag.

## Phase 1 timing results (on the Atom, 2027-01-01)
Measured with the Pico's own logic analyser (8 ns resolution) on writes to
#B400:

| | 1 MHz | 2 MHz | 4 MHz |
|---|---|---|---|
| phi2 measured | 1.00 MHz, high 504 ns | 1.98 MHz, high 253 ns | 3.95 MHz, high 129 ns |
| phi2 fall -> /B400 fall | 64 ns | 64 ns | 64 ns |
| /B400 fall -> phi2 rise | 432 ns | 184 ns | 56 ns |
| **/B400 fall -> phi2 fall (read budget)** | 936 ns | 432 ns | **184 ns** |
| phi2 fall -> /B400 rise | 48 ns | 56 ns | 56 ns |
| write data valid after phi2 rise | +32 ns | +32 ns | +40 ns |

- /B400 is a plain address decode, **not qualified by phi2**: low 64 ns into
  the cycle, high ~50 ns after phi2 falls. Back-to-back #B40x cycles keep it
  low, so cycles must be delimited by phi2 edges.
- 4 MHz read budget is 184 ns raw, ~160 ns after 65C02 data setup and the
  LVC245 delay: ~40 cycles at 250 MHz.
- Write data is valid from phi2 rise + 40 ns until at least /B400 rise
  (phi2 fall + 48 ns): sampling just before phi2 falls has ample margin.
- Address and RNW become valid 32-40 ns after phi2 falls, at all three
  speeds, **before /B400 falls** (64 ns; the Atom's decode takes ~25 ns),
  and stay stable through phi2 high. So at the moment /B400 falls, the PIO
  already knows the register and the direction.
- Reads of #B400 are seen by the sniffer at all three speeds. (No read
  capture: the analyser triggers on any access; a read-only trigger would
  need a trigger state machine driving a spare pin such as GP28.)
- /RST: one clean debounced reset per BREAK (2 ms low, 20 ms high).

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

### 1. Bus sniffer (read-only, safe) - **done**, results above
- PIO program that captures every #B40x access (address, RNW, data) and
  prints it.
- With no logic analyser, the Pico is the logic analyser: a second PIO
  program samples all of GP2-GP17 at a fixed rate (e.g. 50 MHz, 20 ns per
  sample) into a DMA buffer, triggered on /B400 going low. Dump the buffer
  over UART and draw it as a timing diagram on the PC. This shows where
  phi2, RNW, address and data change relative to /B400.
- Proves the pin map and buffer directions, and shows where in the phi2
  cycle each signal becomes valid. The Pico drives nothing yet, so a
  mistake can't cause bus contention.
- Check with `?#B400=n` writes and `?#B400` reads from Atom BASIC.
- **Capture at 1, 2 and 4 MHz** (switch with `?#BFFE=#6`, `#46` or `#26`
  between captures, no reset needed). Check the speed with the phi2
  frequency the capture measures. Measure, at each speed: /B400 low time,
  when address and RNW are valid relative to /B400, when write data is
  valid and for how long, relative to phi2 (the `1MHZ` line).
  This sets the real read budget and the write sample point.

### 2. Bus slave - **done** (2027-01-01)

Built as: PIO1 responder (`bus_respond.pio`, `responder.c`) checks /B400
72 ns after each phi2 fall, fetches the value from a 16-entry table via two
chained DMA channels (no CPU), drives D0-D7 and releases them when phi2
falls. Core 1 runs the register model (`regs.c`) on every access, fed by
the phase 1 sniffer. Implemented: heartbeat, card type (0 = N/A), firmware
version 0.1, bootloader version, config byte get/set (RAM only), loopback
register #B407, report register #B406.

Results on the Atom:
- BREAK completes at once; `*HELP` and `*CFG` / `*CFG 5A` work.
- Loopback of all 256 values at #B407: 0 errors at 1, 2 and 4 MHz.
- **4 MHz margin: 32-48 ns.** With the drive delayed by +32 ns: 0 errors;
  +48 ns: 1-4 errors per 256 reads; +64 ns: nearly all wrong. Meets the
  30 ns target, only just. If more is needed: react to the /B400 falling
  edge directly for isolated accesses (up to 8 ns), bypass the input
  synchronisers on the bus pins (8 ns), or raise the sys clock (~300 MHz).
- Unimplemented commands seen so far (answered `48`, complete + no data):
  `21` INIT_WRITE, `11` FILE_OPEN_READ, `00` DIR_OPEN - phase 5.

Original plan:
- PIO latches writes with the last sample before phi2 falls and, for
  reads, drives the data lines then releases
  them as soon as /B400 goes high.
- Core 1 service loop with a 16-byte register table. Prove it with a
  loopback register: write a value, read the same value back.
- Measure the timing margin without a logic analyser:
  - Add a configurable delay in the PIO read path before driving D0-D7.
    Increase it until loopback reads start failing; the largest delay that
    still passes is the margin. Aim for at least 30 ns to spare **at
    4 MHz**; run the test at all three speeds, and while switching speed
    via #BFFE during a long loopback run.
  - Timestamp /B400 falling and "data driven" inside the firmware and log
    the worst case.
  - If the margin is tight, move to the DMA lookup or always-driven data,
    or raise the RP2040 clock further.
- /RST (GP16) resets the register state, debounced: treat it as asserted
  only after it has been low for a few microseconds.

### 3. SD card - **done** (2027-01-01)

Built as: `sd_spi.pio` (SPI mode 0 on CMD/DAT0/CLK, CS on GP22 by GPIO,
PIO0), `sd_card.c` (SD protocol: MMC, SDv1, SDv2, SDHC/SDXC; single and
multi-block read/write), `diskio.c` + FatFs R0.16 in `lib/fatfs`
(LFN, exFAT, relative paths), `storage.c` (mount, list, read and write
tests).
Mounted at boot; the card type goes to the register model, so `*HELP`
shows it. SPI at 12.5 MHz (25 MHz would leave too little of the card's
output-delay window after the RP2040's input synchroniser).

Results with the 15 GB SDHC AtoMMC card (FAT32, 32 KB clusters):
- Mounts in 124 ms; root directory lists correctly (50 files, 62 dirs).
- `/MENU` reads correctly: a valid .ATM header (load/exec #2800, length
  #092F + 22-byte header = the directory size) and readable contents.
- 11.85 MB file read at 1,062 KB/s; same CRC32 on repeated reads.
- Atom loopback at #B407 kept running during mount and the read test.
- Write test (`w`, card backed up first): 1 MB in 16 KB chunks (multi-
  sector CMD25) plus a 1000-byte tail (partial sector, CMD24) written at
  1,178 KB/s, read back with 0 bad bytes, deleted; after a fresh remount
  the root is unchanged (50 files, 62 dirs).

Original plan:
- PIO SPI on CMD/DAT0/DAT3/CLK. 4-bit SDIO isn't needed: SPI is already much
  faster than the Atom can use.
- ChaN's FatFs on top. Test by listing the card's root directory over the
  UART.

### 4. IRQ
- GP26 high pulls /IRQ low. Add only if the AtoMMC protocol or your own
  features need it. Default it low at boot.

### 4. IRQ - skipped for now
Not needed by the #E000 ROM build; revisit only for "IRQ on reset" (#A000
build) or our own features.

### 5. AtoMMC protocol - **done** (2027-01-01)
PicoMMC's own implementation. hoglet67/AtoMMC2Firmware (v2.13, CC BY-NC-SA)
and the older AtomFpga copy (v2.10, Apache 2.0) were used as a reference
for behaviour only; no code is taken from them.

Split by deadline:
- Core 1 (`regs.c`), per access: the 256-byte data buffer (each #B402 read
  loads the next byte: the ROM's `read_block` reads every 41 CPU cycles,
  10 us at 4 MHz; each #B403 write appends), INIT_READ/INIT_WRITE, and the
  fast_cmd commands (heartbeat, versions, config byte, port B).
- Everything else is slow_cmd: core 1 sets 80 (busy) and hands it to core 0
  (`atommc.c`, FatFs), which posts the status. A sequence number drops a
  late status if the Atom has sent another command since (e.g. a reset).
- File numbers: file commands carry one in bits 6-5, data commands in bits
  3-2; file 0 is the fixed *LOAD/*SAVE file, opens of 1-3 take the first
  free slot (random-access files).
- `*CAT` shows 8.3 names (as the PIC, which has no long names); wildcard
  matching ignores case. *RMDIR refuses files (the reference deletes them).
- CMD_GET_CARD_TYPE (every BREAK, *HELP) flushes/closes open files and
  remounts the card (~25 ms), keeping the current directory.
- F/W version reports 2.D (the protocol level).
- `*CFG` is saved across power-off (see "Settings" below).
- Not implemented: EXEC_PACKET (PIC EEPROM access) and GETCWD (not in the
  reference either): they return "NOT ENABLED".

Results on the Atom (AtoMMC2 V3.02E), 15 GB SDHC card:
- 1 MHz: `*HELP` (F/W 2.D, card SDHC), `*CAT` (~440 entries), `*CAT MNU`
  (correct NO PATH), SHIFT+BREAK runs the card's menu (MENU, SPLASH1,
  CWD MNUB, MENU1, MENU2, SORT0). 256-byte block: ~12 ms, almost all the
  Atom's reads; the Pico's part is 0.01-0.7 ms.
- 4 MHz: menu, `*CWD /`, `*CAT`, BASIC `SAVE`/`LOAD`/`LIST`/`RUN`,
  `*INFO`, `*REN`, `*DELETE`, `*MKDIR`, `*RMDIR` all correct.
- ~40 BREAKs, some 0.2 s apart: every one re-mounted and reported SDHC.

### SDDOS disk images - **done** (2027-01-01)
`sddos.c`: commands 0x12 (*DIN) and 0x40-0x47, for the SDDOS v3 ROM
(AtomFpga `software/sdrom3`; the user's is in YARRB bank 0 at #A000 and is
started by typing `SDDOS`, no asterisk). Images are files of 256-byte
sectors; the drive table is in `/BOOTDRV.CFG` in the PIC's format (4 x
13-byte name + attribute byte, FF = empty).
- Core 1 answers LOAD_PARAM (captures drive + sector from the buffer) and
  GET_IMG_STATUS: SDDOS sends both as fast commands. SDDOS reads a sector
  with a 15-cycle loop, a #B402 read every 3.75 us at 4 MHz.
- On purpose unlike the PIC: a FIL per drive (the PIC shares file 3's);
  image paths fixed at *DIN (a later *CWD doesn't break them), stored
  relative to the root in BOOTDRV.CFG when they fit 12 characters;
  BOOTDRV.CFG always in the root and written only on change; reads past
  the end of an image give zeros; an I/O error leaves the drive mounted.
- Tested at 1 and 4 MHz: `*DCAT`, `*DIN`, `*DDISKS`, `*FORMAT`, BASIC
  SAVE/LOAD/RUN into the image, BREAK keeps the drive, `*DOUT` clears
  BOOTDRV.CFG back to FF. At 4 MHz a 4 KB block (16 sectors) saved, cleared,
  loaded and compared: 0 errors. The image, fetched with sdfile.py, holds
  the catalogue and data where expected.

### Console file transfer
`xfer.c` + `tools/sdfile.py`: put/get files on the card over the debug
UART (hex lines, one ack per line, CRC32 check), without taking the card
out. `tools/atmbasic.py` turns a BASIC listing into an ATM file (program
text at #2900: 0D, then number-high, number-low, text, 0D per line, then
FF; checked against a program SDDOS saved).

### Settings in flash - **done** (2027-01-01)
`settings.c`: littlefs v2.11.3 (vendored unmodified in `lib/littlefs`,
BSD-3) in the top 64 KB of flash (16 x 4 KB blocks, offset 0x1F0000).
Core 1 answers `*CFG NN` at once; core 0 notices the change and saves it.
Flash writes stop XIP, which is safe with core 1 still running because the
binary is copy_to_ram (a build without it fails with `#error`); core 1 is
not paused (multicore lockout would stop it answering the bus), only core
0's interrupts are off during each erase/program.
- First boot formats the area (littlefs logs "Corrupted dir pair" once).
- Tested: `*CFG 41`, Atom powered off and on, the Pico loaded 41 from
  flash at boot; `*CFG 40` restored. Saves took under 1 ms (an occasional
  one erases a sector, ~50 ms, on core 0 only).

### 6. Hardening - **done** (2027-01-01)
- Card removed/swapped (`diskio.c`): a failed transfer is retried once,
  then the card is marked uninitialised, so FatFs re-initialises it and
  re-reads the filesystem on its next call (no card-detect pin; this also
  stops the old card's FAT being written to a new one). SDDOS drives reopen
  their image after such a remount. Tested: card pulled at the prompt,
  `*CAT` gave DISK FAULT (41) at once, no hang; card back, the next `*CAT`
  worked (re-init 124 ms); BREAK, `*HELP` fine.
- Reset mid-command: BREAKs at random during the soak; each one re-mounted
  cleanly and the soak then ran with 0 errors. A status arriving after a
  reset is dropped (sequence number, regs.c).
- Watchdog (`health.c`): 3 s, fed by core 0 only while core 1's heartbeat
  moves, so a hang of either core restarts the Pico. Tested with `W`
  (core 0) and `V` (core 1): restart after ~3.3 s, reported at boot. The
  watchdog REASON register survives debugger (SYSRESETREQ) resets, so after
  one watchdog restart later debugger resets report one too, until
  power-off. The flash command turns the watchdog off first (README).
- Soak (`SOAK`, BASIC, 4 MHz, SDDOS + AtoMMC random-access files at once):
  per pass a 4 KB pattern through the SDDOS image and 256 bytes by
  BPUT/BGET (512 slow commands), all checked. 58 passes in ~24 min:
  0 data errors, 31,916 slow commands, 698,000 bus accesses, 0 dropped,
  0 SD transfer failures.
- Fixed on the way: the AtoMMC error counter counted file-handle opens
  (61-63) as errors; only 41-5F are.
- Build and flashing steps are in the README.

### After phase 6: STATUS_REG (#B404) (2027-01-01)
The Bad Apple demo (`SID/BADAPPL`, machine code, works on a real PIC
AtoMMC) exited to the prompt after its first 256-byte read. Its player
picks PIC or AVR handling by reading #B404 once: 0 means AVR. A PIC returns
its output latch there (in practice never 0); PicoMMC returned 0, so the
player took the AVR handshake path, read the command register while it
still said busy (80) and gave up. #B404 now follows the AVR/CPLD layout:
data ready (04) always set, busy (01) while a slow command runs. It is
never 0, so such programs take the PIC path as on a real board, and
AVR-style code gets correct busy bits. Tested: the demo plays at 1 MHz
(1,118 block reads from MOVIE0 in 18.8 s, all OK) and at 4 MHz.

The AtoMMC trace also copies command names before posting the status
(the ROM can already be writing the next name).

### After phase 6: BREAK returns to the root directory (2027-01-01)
On a real AtoMMC2, BREAK puts the current directory back to `/` (checked
on the user's board: the Atom's reset evidently resets the PIC too; the
ROM itself sends no CWD, only CARD_TYPE). PicoMMC kept the directory.
Now, when /RST goes low, `atommc_reset()` (core 0) closes any open files
and directory listing and changes to `/`; the ROM's CARD_TYPE then
remounts there. Tested: `*CWD SID`, BREAK, `*CAT` lists the root.

### Pico 2 (RP2350) (2027-01-01)
The same firmware builds for a Pico 2 (`build-pico2/`, README). On the
Atom: boots at 250 MHz, card mounts, littlefs settings formatted on first
boot. Loopback of all 256 values at #B407: 0 errors at 1, 2 and 4 MHz.
**4 MHz margin: 48-64 ns** (Pico: 32-48 ns): with the drive delayed by
+48 ns, 0 errors in 18 passes of 256 reads; +64 ns: nearly all wrong.
Soak (`SOAK`, 4 MHz, SDDOS + random-access files): a first short run of
5 passes had 0 data errors, and BREAK mid-pass recovered each time. The
long run, started with `*EXEC SOAKRUN` (`tools/mksoak.py`), ran 68 minutes
(19:19-20:27): 176 passes, 0 data errors (#B406 max 0), 96,870 slow
commands with 0 errors, 2,118,528 bus accesses with 0 dropped, 0 resets,
0 SD transfer failures, 0 watchdog restarts.
The data pin pull-downs were removed for both chips (RP2350-E9; nothing
reads D0-D7 while they float).

## Target
- Atom ROM: **AtoMMC2 V3.02E**, the #E000 build. Source: hoglet67/AtoMMC2
  on GitHub (the 6502 ROM; `atmmc2def.asm` has the registers and commands).
- It is the **PIC build**: no STATUS_REG (#B404) handshake. `fast_cmd`
  writes CMD_REG, waits ~100 CPU cycles (25 us at 4 MHz), reads CMD_REG.
  `slow_cmd` polls CMD_REG until bit 7 (busy) clears. Data-register reads
  come back to back (~10 CPU cycles apart), so read side effects must be
  done within ~2.5 us at 4 MHz.
- Reset sequence: heartbeat `FE` until it reads `AA` then `55`; card type
  `80` (slow); config byte `F0`. The firmware must answer these or the ROM
  polls forever after BREAK.

## Phase 0 findings (on the Atom, 2027-01-01)
- 1MHZ, A0-A3, RNW, /B400 and /RST all reach the Pico correctly.
- `?#B400=#55` counts as exactly one /B400 access: /B400 is clean.
- On BREAK the AtoMMC2 ROM **polls forever** while the interface doesn't
  answer: it writes #FE to #B400 and reads #B400, in a loop (one access
  every ~69 us at 1 MHz). It reads #00, because nothing drives the data
  lines and U2 passes the Pico's pull-downs through. CTRL+BREAK skips the
  probe and gives the normal prompt. (The 45,056-access "burst" seen in
  phase 0 was just how long until CTRL+BREAK.) The firmware must answer
  this #FE probe correctly; take the expected response from the AtoMMC2
  source (phase 5, but needed as soon as phase 2 drives the bus).
- /RST is noisy: one BREAK gave 25-69 falling edges (likely a slow edge
  through the LVC245, which has no input hysteresis). Firmware must
  debounce /RST.
