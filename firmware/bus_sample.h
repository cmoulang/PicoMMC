// bus_sample.h - layout of a 16-bit Atom bus sample (GP2-GP17) as captured
// by the PIO programs with in_base = PIN_BUS_BASE.

#ifndef PICOMMC_BUS_SAMPLE_H
#define PICOMMC_BUS_SAMPLE_H

#include <stdint.h>
#include "pins.h"

#define S_BIT(pin)      (1u << ((pin) - PIN_BUS_BASE))

#define S_PHI2          S_BIT(PIN_PHI2)
#define S_RNW           S_BIT(PIN_RNW)
#define S_NRST          S_BIT(PIN_NRST)
#define S_NB400         S_BIT(PIN_NB400)

static inline unsigned s_addr(uint16_t s)
{
    return (s >> (PIN_A0 - PIN_BUS_BASE)) & 0xF;
}

static inline unsigned s_data(uint16_t s)
{
    return (s >> (PIN_D0 - PIN_BUS_BASE)) & 0xFF;
}

// The .pio files hard-code these pin indexes relative to in_base.
_Static_assert(PIN_A0 - PIN_BUS_BASE == 0, "A0 index");
_Static_assert(PIN_PHI2 - PIN_BUS_BASE == 4, "PHI2 index");
_Static_assert(PIN_RNW - PIN_BUS_BASE == 5, "RNW index");
_Static_assert(PIN_D0 - PIN_BUS_BASE == 6, "D0 index");
_Static_assert(PIN_NRST - PIN_BUS_BASE == 14, "/RST index");
_Static_assert(PIN_NB400 - PIN_BUS_BASE == 15, "/B400 index");

#endif // PICOMMC_BUS_SAMPLE_H
