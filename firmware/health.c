// health.c - watchdog and error counters.
//
// The RP2040/RP2350 watchdog reboots the Pico if it isn't fed for WATCHDOG_MS.
// Core 0 feeds it from its main loop (and from the SD layer, for long file
// operations), but only while core 1 is alive: core 1 bumps
// health_core1_beats as it waits for and handles bus accesses, so a hung
// core 1 (the bus would stop answering) also ends in a reboot.
//
// A reboot takes well under a second, then the ROM needs a BREAK: any
// command in flight when the Pico stopped is lost.

#include <stdio.h>

#include "pico/stdlib.h"
#include "hardware/watchdog.h"

#include "health.h"

#define WATCHDOG_MS         3000
#define SCRATCH_MAGIC       0x504D4D43u     // "PMMC"

volatile uint32_t health_core1_beats;
volatile bool health_hang_core1;

static uint32_t last_beats;
static bool enabled;
static uint32_t watchdog_reboots;
static uint32_t sd_errors;

void health_init(void)
{
    // scratch[0..1] survive a watchdog reboot (the SDK uses 4-7). The
    // watchdog's REASON register also survives a debugger reset
    // (SYSRESETREQ resets only the processors), so once the watchdog has
    // fired, every later debugger reset looks the same until power-off:
    // nothing in the watchdog registers tells them apart.
    if (watchdog_enable_caused_reboot() &&
        watchdog_hw->scratch[1] == SCRATCH_MAGIC) {
        watchdog_reboots = watchdog_hw->scratch[0] + 1;
        printf("health: *** restarted by the watchdog, or by the debugger "
               "after one (%lu since power-on)\n",
               (unsigned long)watchdog_reboots);
    }
    watchdog_hw->scratch[0] = watchdog_reboots;
    watchdog_hw->scratch[1] = SCRATCH_MAGIC;
}

void health_start(void)
{
    last_beats = health_core1_beats;
    watchdog_enable(WATCHDOG_MS, true);     // paused while the debugger halts
    enabled = true;
}

void health_feed(void)
{
    if (!enabled)
        return;
    uint32_t beats = health_core1_beats;
    if (beats == last_beats)
        return;             // core 1 hasn't run since the last feed
    last_beats = beats;
    watchdog_update();
}

void health_note_sd_error(void)
{
    sd_errors++;
}

void health_hang_test(bool core1)
{
    printf("health: hanging core %d on purpose; the watchdog should restart "
           "the Pico in %d s\n", core1 ? 1 : 0, WATCHDOG_MS / 1000);
    if (core1) {
        health_hang_core1 = true;
        return;             // core 0 carries on feeding, but core 1 is stuck
    }
    for (;;)
        tight_loop_contents();
}

void health_print_status(void)
{
    printf("health: watchdog %s (%d ms), %lu watchdog (or debugger) restarts, "
           "%lu SD transfer failures\n", enabled ? "on" : "off", WATCHDOG_MS,
           (unsigned long)watchdog_reboots, (unsigned long)sd_errors);
}
