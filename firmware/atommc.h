// atommc.h - AtoMMC2 file and directory commands, run on core 0.

#ifndef PICOMMC_ATOMMC_H
#define PICOMMC_ATOMMC_H

#include <stdbool.h>

void atommc_init(void);

// Run the pending slow command, if any. Call often from the core 0 loop.
void atommc_poll(void);

// Close any open files, (re)mount the card and return to the current
// directory. Use this rather than storage_mount() once the Atom may have
// files open.
bool atommc_mount(bool verbose);

// The Atom was reset (/RST, i.e. BREAK): close everything and go back to
// the root directory, as a real AtoMMC2 does.
void atommc_reset(void);

// Print every slow command and its status on the console.
void atommc_set_trace(bool on);
bool atommc_trace(void);

void atommc_print_status(void);
void atommc_clear_stats(void);

#endif // PICOMMC_ATOMMC_H
