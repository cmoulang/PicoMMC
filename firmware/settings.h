// settings.h - settings kept across power-off (littlefs in the Pico's
// flash, top 64 KB). Core 0 only.

#ifndef PICOMMC_SETTINGS_H
#define PICOMMC_SETTINGS_H

// Mount (formatting on first use) and apply the saved settings. Call after
// regs_init() and before the Atom can read them.
void settings_init(void);

// Save any setting the Atom has changed. Call from the core 0 loop.
void settings_poll(void);

void settings_print_status(void);

#endif // PICOMMC_SETTINGS_H
