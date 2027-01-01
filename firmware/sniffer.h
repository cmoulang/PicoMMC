// sniffer.h - phase 1 bus sniffer: logs every Atom access to #B400-#B40F.

#ifndef PICOMMC_SNIFFER_H
#define PICOMMC_SNIFFER_H

#include <stdbool.h>
#include <stdint.h>
#include "hardware/pio.h"

// Load the PIO program on `pio` and start core 1 draining it.
void sniffer_init(PIO pio);

// Call often from the core 0 main loop: prints accesses and burst summaries.
void sniffer_poll(void);

// Note a (debounced) Atom reset in the access log.
void sniffer_note_reset(void);

// Microseconds since the last #B40x access was seen.
uint64_t sniffer_quiet_us(void);

void sniffer_set_verbose(bool on);
bool sniffer_verbose(void);
void sniffer_print_status(void);
void sniffer_clear_stats(void);

#endif // PICOMMC_SNIFFER_H
