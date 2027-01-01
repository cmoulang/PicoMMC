// la.h - the Pico as a logic analyser on the Atom bus (phase 1).

#ifndef PICOMMC_LA_H
#define PICOMMC_LA_H

#include <stdbool.h>
#include "hardware/pio.h"

void la_init(PIO pio);

// Arm a capture that triggers on the next /B400 low.
void la_arm(void);
void la_cancel(void);
bool la_armed(void);

// Call from the main loop; when an armed capture completes, prints the
// timing analysis and returns true.
bool la_poll(void);

// Cycle the sample period through 8, 16, 32, 64 ns (at 250 MHz).
void la_next_rate(void);
void la_print_rate(void);

// Print the last capture run-length encoded, for tools/la2vcd.py.
void la_dump(void);

#endif // PICOMMC_LA_H
