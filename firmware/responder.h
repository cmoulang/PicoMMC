// responder.h - PIO + DMA read responder for #B400-#B40F (phase 2).

#ifndef PICOMMC_RESPONDER_H
#define PICOMMC_RESPONDER_H

#include <stdint.h>
#include "hardware/pio.h"

// Start answering Atom reads on `pio` from `table` (16 x uint32_t, 64-byte
// aligned; the low 8 bits of each entry are driven onto D0-D7).
void responder_init(PIO pio, volatile uint32_t *table);

// Margin test: when /B400 is checked after phi2 falls, in PIO cycles minus 3.
// Default 15 = 72 ns at 250 MHz; maximum 31 = +64 ns. Never less than the
// default (the check must come after RNW is valid) and never more than the
// maximum: if the drive started after phi2 fell, the PIO would wait for the
// next cycle's phi2 and drive through it, possibly during an Atom write.
#define RESPONDER_DELAY_DEFAULT 15
#define RESPONDER_DELAY_MAX     31
void responder_set_delay(uint value);
uint responder_delay(void);
uint responder_delay_ns(void);

#endif // PICOMMC_RESPONDER_H
