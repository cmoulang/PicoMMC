// sniffer.c - bus sniffer, and the path by which core 1 sees every access.
//
// PIO (bus_sniff.pio) pushes one word per bus cycle with /B400 low. Core 1
// drains the FIFO, drops the spurious follow-on records, passes each access
// to the register model (regs.c), and queues it in a ring buffer. Core 0
// prints them:
//   - repeated identical accesses are collapsed into one line with a count;
//   - at most BURST_LINES lines are printed per burst, so the AtoMMC ROM's
//     ~14,000 accesses/s polling can't flood the 115200 baud UART;
//   - when the bus has been quiet for BURST_GAP_US, a summary of the whole
//     burst is printed: access counts per register and direction.

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/pio.h"
#include "hardware/sync.h"

#include "bus_sniff.pio.h"
#include "bus_sample.h"
#include "sniffer.h"
#include "regs.h"
#include "health.h"

#define RING_SIZE       8192            // records; power of two
#define RING_MASK       (RING_SIZE - 1)
#define BURST_GAP_US    100000          // quiet time that ends a burst
#define BURST_LINES     40              // detail lines printed per burst

static PIO sn_pio;
static uint sn_sm;

// Core 1 -> core 0 ring. Each record is the raw PIO word:
// bits 31-16 = sample before phi2 fell, bits 15-0 = last sample.
static uint32_t ring[RING_SIZE];
static volatile uint32_t ring_head;     // written by core 1
static volatile uint32_t ring_tail;     // written by core 0
static volatile uint32_t stat_dropped;  // ring full (core 1)
static volatile uint32_t stat_ignored;  // follow-on cycles (core 1)

static void __not_in_flash_func(core1_main)(void)
{
    while (true) {
        // Wait for the next access; the beats show core 0's watchdog
        // feeder that this core is alive (health.c).
        while (pio_sm_is_rx_fifo_empty(sn_pio, sn_sm)) {
            health_core1_beats++;
            if (health_hang_core1)
                for (;;)
                    ;               // watchdog test ('V')
        }
        uint32_t w = pio_sm_get_blocking(sn_pio, sn_sm);
        uint16_t s = w >> 16;   // sample taken while phi2 was high

        // Keep only cycles where /B400 was low during phi2 high.
        if ((s & S_NB400) || !(s & S_PHI2)) {
            stat_ignored++;
            continue;
        }

        // Register semantics first: a command's result must be ready
        // before the ROM reads it back.
        regs_on_access(s_addr(s), s & S_RNW, s_data(s));
        health_core1_beats++;   // also counts when the bus never idles

        uint32_t head = ring_head;
        if (head - ring_tail >= RING_SIZE) {
            stat_dropped++;
            continue;
        }
        ring[head & RING_MASK] = w;
        __dmb();
        ring_head = head + 1;
    }
}

// ---- core 0 side ----------------------------------------------------------

static bool verbose = false;   // 's' turns the access log on

// Current run of identical accesses being collapsed.
static bool run_active;
static uint16_t run_key;            // addr | rnw << 4 | data << 5
static uint32_t run_count;

// Current burst.
static bool burst_active;
static uint64_t burst_last_us;
static uint32_t burst_total;
static uint32_t burst_lines;
static uint32_t burst_count[16][2]; // [addr][rnw]
static uint8_t burst_last_data[16][2];
static uint32_t burst_write_edge;   // writes whose data changed at phi2 fall

// Totals since start / clear.
static uint32_t total_accesses;
static uint32_t total_resets;

static void print_run(void)
{
    if (!run_active)
        return;
    if (burst_lines < BURST_LINES && verbose) {
        unsigned addr = run_key & 0xF;
        unsigned rnw = (run_key >> 4) & 1;
        unsigned data = run_key >> 5;
        if (run_count > 1)
            printf("  %c B40%X %02X  x%lu\n", rnw ? 'R' : 'W', addr, data,
                   (unsigned long)run_count);
        else
            printf("  %c B40%X %02X\n", rnw ? 'R' : 'W', addr, data);
    } else if (burst_lines == BURST_LINES && verbose) {
        printf("  ... (more; summary at end of burst)\n");
    }
    burst_lines++;
    run_active = false;
}

static void end_burst(void)
{
    print_run();
    if (!burst_active)
        return;
    burst_active = false;
    if (!verbose)
        return;
    printf("-- burst: %lu accesses", (unsigned long)burst_total);
    if (burst_write_edge)
        printf(", %lu writes with data changing at phi2 fall",
               (unsigned long)burst_write_edge);
    printf("\n");
    for (unsigned a = 0; a < 16; a++) {
        for (unsigned r = 0; r < 2; r++) {
            if (burst_count[a][r])
                printf("   %c B40%X  x%-7lu last %02X\n", r ? 'R' : 'W', a,
                       (unsigned long)burst_count[a][r],
                       burst_last_data[a][r]);
        }
    }
}

static void start_burst(void)
{
    burst_active = true;
    burst_total = 0;
    burst_lines = 0;
    burst_write_edge = 0;
    memset(burst_count, 0, sizeof burst_count);
    memset(burst_last_data, 0, sizeof burst_last_data);
    if (verbose) {
        uint64_t ms = time_us_64() / 1000;
        printf("-- burst start @%lu.%03lu s\n", (unsigned long)(ms / 1000),
               (unsigned long)(ms % 1000));
    }
}

static void handle_record(uint32_t w)
{
    uint16_t s = w >> 16;
    uint16_t last = w & 0xFFFF;
    unsigned addr = s_addr(s);
    unsigned rnw = !!(s & S_RNW);
    unsigned data = s_data(s);

    if (!burst_active)
        start_burst();

    total_accesses++;
    burst_total++;
    burst_count[addr][rnw]++;
    burst_last_data[addr][rnw] = data;
    if (!rnw && s_data(last) != data)
        burst_write_edge++;

    uint16_t key = addr | rnw << 4 | data << 5;
    if (run_active && key == run_key) {
        run_count++;
    } else {
        print_run();
        run_active = true;
        run_key = key;
        run_count = 1;
    }
}

void sniffer_poll(void)
{
    uint32_t head = ring_head;
    __dmb();
    uint32_t tail = ring_tail;

    if (head != tail) {
        // Bound the work per call so commands stay responsive.
        for (uint n = 0; n < 256 && tail != head; n++, tail++)
            handle_record(ring[tail & RING_MASK]);
        __dmb();
        ring_tail = tail;
        burst_last_us = time_us_64();
    } else if (burst_active && time_us_64() - burst_last_us > BURST_GAP_US) {
        end_burst();
    }
}

void sniffer_note_reset(void)
{
    total_resets++;
    end_burst();
    uint64_t ms = time_us_64() / 1000;
    printf("-- /RST (reset %lu) @%lu.%03lu s\n", (unsigned long)total_resets,
           (unsigned long)(ms / 1000), (unsigned long)(ms % 1000));
}

uint64_t sniffer_quiet_us(void)
{
    if (ring_head != ring_tail)
        return 0;
    return time_us_64() - burst_last_us;
}

void sniffer_set_verbose(bool on) { verbose = on; }
bool sniffer_verbose(void) { return verbose; }

void sniffer_print_status(void)
{
    printf("sniffer: %lu accesses, %lu resets, %lu dropped, %lu follow-on "
           "cycles ignored, logging %s\n",
           (unsigned long)total_accesses, (unsigned long)total_resets,
           (unsigned long)stat_dropped, (unsigned long)stat_ignored,
           verbose ? "on" : "off");
}

void sniffer_clear_stats(void)
{
    total_accesses = 0;
    total_resets = 0;
    stat_dropped = 0;
    stat_ignored = 0;
}

void sniffer_init(PIO pio)
{
    sn_pio = pio;
    sn_sm = pio_claim_unused_sm(pio, true);
    uint offset = pio_add_program(pio, &bus_sniff_program);

    pio_sm_config c = bus_sniff_program_get_default_config(offset);
    sm_config_set_in_pins(&c, PIN_BUS_BASE);
    sm_config_set_jmp_pin(&c, PIN_PHI2);
    sm_config_set_in_shift(&c, false, false, 32);   // shift left, no autopush
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    pio_sm_init(pio, sn_sm, offset, &c);
    pio_sm_set_enabled(pio, sn_sm, true);

    multicore_launch_core1(core1_main);
}
