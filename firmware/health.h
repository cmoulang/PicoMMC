// health.h - watchdog (both cores) and error counters.

#ifndef PICOMMC_HEALTH_H
#define PICOMMC_HEALTH_H

#include <stdbool.h>
#include <stdint.h>

// Bumped by core 1 while it runs; core 0 feeds the watchdog only if it moves.
extern volatile uint32_t health_core1_beats;
// Test hook: core 1 stops in its idle loop when set ('V').
extern volatile bool health_hang_core1;

void health_init(void);     // early: report a watchdog restart
void health_start(void);    // after start-up: enable the watchdog
void health_feed(void);     // core 0: main loop and long operations

void health_note_sd_error(void);
void health_hang_test(bool core1);
void health_print_status(void);

#endif // PICOMMC_HEALTH_H
