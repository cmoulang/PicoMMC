// PicoMMC firmware - phase 5: AtoMMC2 protocol.
//
// Answers Atom reads of #B400-#B40F (responder.c, PIO1 + DMA) from a table
// that core 1 maintains from every access (sniffer.c -> regs.c). Core 1
// handles the fast commands and the data buffer; slow commands (files and
// directories) run on core 0 (atommc.c) with FatFs and the SD card
// (storage.c, sd_card.c, PIO0), including SDDOS disk images (sddos.c). *CFG is saved in a littlefs filesystem at
// the top of flash (settings.c). #B406/#B407 are PicoMMC test registers.
// The phase 1 sniffer and logic analyser still run on PIO0. See PLAN.md.
//
// UART commands (115200 baud on GP0/GP1):
//   h  help           i  status           c  clear counters
//   s  sniffer log on/off (off at boot)
//   a  AtoMMC command trace on/off
//   t  arm logic analyser (triggers on next /B400 low)
//   T  auto mode: re-arm after each capture once the bus has been quiet
//      for AUTO_QUIET_US (one capture per burst); 'x' dumps the last one
//   q  cancel armed capture / auto mode
//   r  next sample rate   x  dump last capture (for tools/la2vcd.py)
//   d  margin test: responder /B400 check 4 cycles (16 ns) later
//   D  responder timing back to default
//   m  (re)mount the SD card and list its root directory
//   f  SD read test: print BOOTDRV.CFG and MENU, time + CRC32 the largest
//      root file
//   w  SD write test: write, verify and delete /PICOMMC.TST
//   u  g  put / get a file on the card (used by tools/sdfile.py)
//   W  V  watchdog test: hang core 0 / core 1 (the Pico restarts in 3 s)

#include <stdio.h>

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/vreg.h"

#include "pins.h"
#include "sniffer.h"
#include "la.h"
#include "regs.h"
#include "responder.h"
#include "storage.h"
#include "atommc.h"
#include "settings.h"
#include "xfer.h"
#include "health.h"

#define SYS_CLOCK_KHZ       250000  // 4 MHz Atom bus needs the headroom
#define AUTO_QUIET_US       200000  // LA auto mode: bus idle time before re-arm
#define RESET_LOW_US        2000    // /RST must stay low this long to count
#define RESET_HIGH_US       20000   // ...and high this long before the next

#define PIN_LED PICO_DEFAULT_LED_PIN

static bool la_auto;
static bool la_auto_pending;        // captured; waiting for a quiet bus
static volatile bool nrst_fell;
static volatile uint64_t nrst_fell_us;

static void gpio_callback(uint gpio, uint32_t events)
{
    if (gpio != PIN_NRST || !(events & GPIO_IRQ_EDGE_FALL))
        return;
    if (!nrst_fell) {
        nrst_fell_us = time_us_64();
        nrst_fell = true;
    }
}

// /RST is noisy: dozens of edges per BREAK, on press and on release, through
// the LVC245. A reset counts only if /RST is still low RESET_LOW_US after a
// falling edge; then /RST must be steadily high for RESET_HIGH_US before
// another reset can count.
static void poll_reset(void)
{
    static bool in_reset;
    static uint64_t high_since;
    uint64_t now = time_us_64();

    if (in_reset) {
        if (!gpio_get(PIN_NRST)) {
            high_since = 0;
        } else if (!high_since) {
            high_since = now;
        } else if (now - high_since >= RESET_HIGH_US) {
            in_reset = false;
            nrst_fell = false;
        }
    } else if (nrst_fell && now - nrst_fell_us >= RESET_LOW_US) {
        nrst_fell = false;
        if (!gpio_get(PIN_NRST)) {
            in_reset = true;
            high_since = 0;
            regs_reset();
            atommc_reset();
            sniffer_note_reset();
        }
    }
}

static void init_pins(void)
{
    // Atom bus: inputs only. PIO reads them without changing their function.
    for (uint pin = PIN_BUS_BASE; pin < PIN_BUS_BASE + BUS_COUNT; pin++) {
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        if (pin >= PIN_DATA_BASE && pin < PIN_DATA_BASE + DATA_COUNT)
            gpio_pull_down(pin);
        else
            gpio_disable_pulls(pin);
    }

    // /IRQ released (GP26 high would pull it low).
    gpio_init(PIN_IRQ);
    gpio_put(PIN_IRQ, 0);
    gpio_set_dir(PIN_IRQ, GPIO_OUT);

    // SD card idle: CS high, CLK low, MOSI high, pull-ups on DAT0-2.
    gpio_init(PIN_SD_CS);
    gpio_put(PIN_SD_CS, 1);
    gpio_set_dir(PIN_SD_CS, GPIO_OUT);
    gpio_init(PIN_SD_SCK);
    gpio_put(PIN_SD_SCK, 0);
    gpio_set_dir(PIN_SD_SCK, GPIO_OUT);
    gpio_init(PIN_SD_MOSI);
    gpio_put(PIN_SD_MOSI, 1);
    gpio_set_dir(PIN_SD_MOSI, GPIO_OUT);
    const uint sd_inputs[] = { PIN_SD_DAT0, PIN_SD_DAT1, PIN_SD_DAT2 };
    for (uint i = 0; i < count_of(sd_inputs); i++) {
        gpio_init(sd_inputs[i]);
        gpio_set_dir(sd_inputs[i], GPIO_IN);
        gpio_pull_up(sd_inputs[i]);
    }

    gpio_init(PIN_LED);
    gpio_set_dir(PIN_LED, GPIO_OUT);
}

static void print_help(void)
{
    printf("commands: h help, i status, c clear, s sniffer log on/off,\n"
           "          a AtoMMC command trace on/off,\n"
           "          t arm LA (next /B400), T auto (one capture per burst),\n"
           "          q cancel, r LA rate, x dump LA,\n"
           "          d responder delay +16 ns, D default delay,\n"
           "          m mount SD and list root, f SD read test,\n"
           "          w SD write test (creates and deletes /PICOMMC.TST),\n"
           "          u/g/l put/get a file, list a directory (tools/sdfile.py),\n"
           "          W/V watchdog test: hang core 0/core 1\n");
}

static void handle_command(int ch)
{
    switch (ch) {
    case 'h': case '?':
        print_help();
        break;
    case 'i':
        printf("sys clock %lu MHz\n",
               (unsigned long)(clock_get_hz(clk_sys) / 1000000));
        sniffer_print_status();
        regs_print_status();
        atommc_print_status();
        settings_print_status();
        health_print_status();
        printf("responder: /B400 checked %u ns after phi2 falls (set x %u)\n",
               responder_delay_ns(), responder_delay());
        la_print_rate();
        break;
    case 'c':
        sniffer_clear_stats();
        regs_clear_stats();
        atommc_clear_stats();
        printf("counters cleared\n");
        break;
    case 's':
        sniffer_set_verbose(!sniffer_verbose());
        printf("sniffer log %s\n", sniffer_verbose() ? "on" : "off");
        break;
    case 'a':
        atommc_set_trace(!atommc_trace());
        printf("AtoMMC trace %s\n", atommc_trace() ? "on" : "off");
        break;
    case 't':
        la_auto = false;
        la_arm();
        break;
    case 'T':
        la_auto = true;
        printf("LA auto mode on\n");
        la_arm();
        break;
    case 'q':
        la_auto = false;
        la_auto_pending = false;
        la_cancel();
        break;
    case 'r':
        la_next_rate();
        break;
    case 'x':
        la_dump();
        break;
    case 'f':
        storage_read_test();
        break;
    case 'w':
        storage_write_test();
        break;
    case 'W':
    case 'V':
        health_hang_test(ch == 'V');
        break;
    case 'u':
        xfer_put();
        break;
    case 'g':
        xfer_get();
        break;
    case 'l':
        xfer_list();
        break;
    case 'm':
        if (atommc_mount(true))
            storage_list("/");
        break;
    case 'd':
    case 'D':
        responder_set_delay(ch == 'd' ? responder_delay() + 4
                                      : RESPONDER_DELAY_DEFAULT);
        printf("responder: /B400 checked %u ns after phi2 falls\n",
               responder_delay_ns());
        break;
    default:
        break;
    }
}

int main(void)
{
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    busy_wait_us(1000);
    set_sys_clock_khz(SYS_CLOCK_KHZ, true);

    init_pins();
    stdio_init_all();

    gpio_set_irq_enabled_with_callback(PIN_NRST, GPIO_IRQ_EDGE_FALL, true,
                                       gpio_callback);

    printf("\nPicoMMC phase 6: AtoMMC2 protocol, %lu MHz\n",
           (unsigned long)(clock_get_hz(clk_sys) / 1000000));
    print_help();
    health_init();

    regs_init();
    settings_init();        // saved *CFG, before the Atom can read it
    sniffer_init(pio0);     // starts core 1, which runs the register model
    la_init(pio0);
    responder_init(pio1, regs_table);

    storage_init(pio0);
    atommc_init();
    atommc_mount(true);
    health_start();         // watchdog from here on

    uint64_t led_next = 0;
    bool led = false;
    while (true) {
        int ch = getchar_timeout_us(0);
        if (ch >= 0)
            handle_command(ch);

        health_feed();
        atommc_poll();
        poll_reset();
        sniffer_poll();
        atommc_poll();
        settings_poll();
        if (la_poll() && la_auto)
            la_auto_pending = true;
        if (la_auto_pending && sniffer_quiet_us() >= AUTO_QUIET_US) {
            la_auto_pending = false;
            if (la_auto)
                la_arm();
        }

        uint64_t now = time_us_64();
        if (now >= led_next) {
            led = !led;
            gpio_put(PIN_LED, led);
            led_next = now + (la_armed() ? 100000 : 500000);
        }
    }
}
