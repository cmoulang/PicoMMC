// storage.h - SD card + FatFs (phase 3).

#ifndef PICOMMC_STORAGE_H
#define PICOMMC_STORAGE_H

#include <stdbool.h>
#include "hardware/pio.h"

void storage_init(PIO pio);

// (Re)initialise the card and mount the filesystem. Failures are always
// printed; card and filesystem details only if verbose. Returns true if
// mounted. Once the Atom may have files open, use atommc_mount() instead.
bool storage_mount(bool verbose);
bool storage_mounted(void);

// Print a directory listing ("/" for the root).
void storage_list(const char *path);

// Print /BOOTDRV.CFG and the start of /MENU, then read the largest file in the root directory,
// reporting the time, throughput and CRC32.
void storage_read_test(void);

// Write /PICOMMC.TST (1 MB in 16 KB chunks, then a 1000-byte partial
// sector), read it back and compare, then delete it.
void storage_write_test(void);

#endif // PICOMMC_STORAGE_H
