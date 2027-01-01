// pins.h - Raspberry Pi Pico GPIO assignments for the PicoMMC board
// (Pico <-> Acorn Atom PL8 interface with SD card).
//
// Taken from PicoMMC.sch / PicoMMC.kicad_pcb.
//
// Atom bus signals pass through SN74LVC245 buffers:
//   U3 (address/control): always enabled, Atom -> Pico only.
//   U2 (data):            DIR = RNW, /OE = /B400.
//                         RNW high (Atom read)  -> Pico drives D0-D7.
//                         RNW low  (Atom write) -> Atom drives D0-D7.
// Only drive GP8-GP15 while RNW is high and /B400 is low, or the Pico
// fights the buffer.

#ifndef PICOMMC_PINS_H
#define PICOMMC_PINS_H

// ---------------------------------------------------------------------------
// Atom bus (GP2-GP17 is one contiguous 16-bit block)
// ---------------------------------------------------------------------------
#define PIN_A0          2   // Pico pin 4  -> PL8-14
#define PIN_A1          3   // Pico pin 5  -> PL8-12
#define PIN_A2          4   // Pico pin 6  -> PL8-16
#define PIN_A3          5   // Pico pin 7  -> PL8-15
#define PIN_1MHZ        6   // Pico pin 9  -> PL8-17: the 6502's phi2
                            // (1, 2 or 4 MHz; the name is from the stock Atom)
#define PIN_RNW         7   // Pico pin 10 -> PL8-18 (high = Atom read)
#define PIN_D0          8   // Pico pin 11 -> PL8-8
#define PIN_D1          9   // Pico pin 12 -> PL8-5
#define PIN_D2          10  // Pico pin 14 -> PL8-6
#define PIN_D3          11  // Pico pin 15 -> PL8-7
#define PIN_D4          12  // Pico pin 16 -> PL8-3
#define PIN_D5          13  // Pico pin 17 -> PL8-2
#define PIN_D6          14  // Pico pin 19 -> PL8-1
#define PIN_D7          15  // Pico pin 20 -> PL8-13
#define PIN_NRST        16  // Pico pin 21 -> PL8-20 (active low)
#define PIN_NB400       17  // Pico pin 22 -> PL8-4  (active low, #B400-#B40F)

// Atom IRQ: GP26 drives the 2N7000 gate; set it HIGH to pull /IRQ low.
#define PIN_IRQ         26  // Pico pin 31 -> Q1 -> PL8-19

#define PIN_PHI2        PIN_1MHZ

// Groups (base pin + count), handy for PIO in/out pins
#define PIN_ADDR_BASE   PIN_A0
#define ADDR_COUNT      4
#define PIN_DATA_BASE   PIN_D0
#define DATA_COUNT      8
#define PIN_BUS_BASE    PIN_A0      // A0..NB400
#define BUS_COUNT       16

// Masks and shifts for gpio_get_all() / gpio_put_masked()
#define ADDR_SHIFT      PIN_A0
#define ADDR_MASK       (0xFu  << ADDR_SHIFT)
#define DATA_SHIFT      PIN_D0
#define DATA_MASK       (0xFFu << DATA_SHIFT)
#define BUS_MASK        (0xFFFFu << PIN_BUS_BASE)

#define BIT_1MHZ        (1u << PIN_1MHZ)
#define BIT_PHI2        BIT_1MHZ
#define BIT_RNW         (1u << PIN_RNW)
#define BIT_NRST        (1u << PIN_NRST)
#define BIT_NB400       (1u << PIN_NB400)
#define BIT_IRQ         (1u << PIN_IRQ)

#define BUS_ADDR(g)     (((g) & ADDR_MASK) >> ADDR_SHIFT)
#define BUS_DATA(g)     (((g) & DATA_MASK) >> DATA_SHIFT)

// ---------------------------------------------------------------------------
// SD card (J4 SD adapter module)
//
// These pins do NOT line up with the RP2040 hardware SPI pins (CLK on GP27
// is SPI1 TX, CMD on GP18 is SPI0 SCK), so the card needs PIO SPI or PIO SDIO.
// DAT0-DAT3 are consecutive (GP19-GP22), as 4-bit PIO SDIO needs;
// CLK is DAT0 + 8.
// ---------------------------------------------------------------------------
#define PIN_SD_CMD      18  // Pico pin 24 (SPI mode: MOSI)
#define PIN_SD_DAT0     19  // Pico pin 25 (SPI mode: MISO)
#define PIN_SD_DAT1     20  // Pico pin 26
#define PIN_SD_DAT2     21  // Pico pin 27
#define PIN_SD_DAT3     22  // Pico pin 29 (SPI mode: CS)
#define PIN_SD_CLK      27  // Pico pin 32

// SPI-mode aliases
#define PIN_SD_MOSI     PIN_SD_CMD
#define PIN_SD_MISO     PIN_SD_DAT0
#define PIN_SD_CS       PIN_SD_DAT3
#define PIN_SD_SCK      PIN_SD_CLK

// ---------------------------------------------------------------------------
// Not connected on the PCB: GP0, GP1, GP28 (the PicoMMC.net variant uses
// GP0/GP1 for a UART header on J1).
// ---------------------------------------------------------------------------

#endif // PICOMMC_PINS_H
