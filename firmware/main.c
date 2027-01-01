// PicoMMC firmware - phase 0: board bring-up.
//
// Puts every pin in a safe state, then prints the Atom bus state over UART
// once a second. It never drives the Atom bus, so it's safe to run on the
// Atom. See PLAN.md.

#include <stdio.h>

#include "pico/stdlib.h"
#include "hardware/gpio.h"

#include "pins.h"

#define PIN_LED PICO_DEFAULT_LED_PIN    // GP25, on the Pico itself

// Edge counters, updated from the GPIO interrupt.
static volatile uint32_t b400_count;    // /B400 falling edges (accesses)
static volatile uint32_t reset_count;   // /RST falling edges

static void gpio_edge_callback(uint gpio, uint32_t events)
{
    if (!(events & GPIO_IRQ_EDGE_FALL))
        return;
    if (gpio == PIN_NB400)
        b400_count++;
    else if (gpio == PIN_NRST)
        reset_count++;
}

static void init_pins(void)
{
    // Atom bus: inputs only. U3 always drives A0-A3, 1MHZ, RNW, /RST and
    // /B400. U2 drives D0-D7 only during Atom writes to #B40x, so give the
    // data lines pull-downs to stop them floating the rest of the time.
    for (uint pin = PIN_BUS_BASE; pin < PIN_BUS_BASE + BUS_COUNT; pin++) {
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        if (pin >= PIN_DATA_BASE && pin < PIN_DATA_BASE + DATA_COUNT)
            gpio_pull_down(pin);
        else
            gpio_disable_pulls(pin);
    }

    // /IRQ: GP26 high would pull the Atom's /IRQ low, so hold it low.
    gpio_init(PIN_IRQ);
    gpio_put(PIN_IRQ, 0);
    gpio_set_dir(PIN_IRQ, GPIO_OUT);

    // SD card idle state for SPI mode: CS high (deselected), CLK low,
    // MOSI high. DAT0-DAT2 get pull-ups; this PCB revision has no
    // external pull-up resistors.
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

// Sample the 1MHZ line in a tight loop to check it's toggling.
// Reports the fraction of samples that were high and how many edges were
// seen. This is a sanity check, not a frequency measurement.
static void sample_1mhz(uint *high_pct, uint *edges)
{
    const uint samples = 20000;
    uint high = 0, changes = 0;
    bool last = gpio_get(PIN_1MHZ);

    for (uint i = 0; i < samples; i++) {
        bool now = gpio_get(PIN_1MHZ);
        high += now;
        changes += (now != last);
        last = now;
    }
    *high_pct = high * 100 / samples;
    *edges = changes;
}

int main(void)
{
    init_pins();
    stdio_init_all();

    gpio_set_irq_enabled_with_callback(PIN_NB400, GPIO_IRQ_EDGE_FALL, true,
                                       gpio_edge_callback);
    gpio_set_irq_enabled(PIN_NRST, GPIO_IRQ_EDGE_FALL, true);

    printf("\nPicoMMC phase 0 bring-up\n");
    printf("Bus is input-only; /IRQ held released.\n\n");

    bool led = false;
    while (true) {
        uint32_t g = gpio_get_all();
        uint high_pct, edges;
        sample_1mhz(&high_pct, &edges);

        printf("A=%X D=%02X RNW=%u /RST=%u /B400=%u | 1MHZ high %u%% edges %u"
               " | B400 accesses %lu resets %lu\n",
               (unsigned)BUS_ADDR(g), (unsigned)BUS_DATA(g),
               !!(g & BIT_RNW), !!(g & BIT_NRST), !!(g & BIT_NB400),
               high_pct, edges,
               (unsigned long)b400_count, (unsigned long)reset_count);

        led = !led;
        gpio_put(PIN_LED, led);
        sleep_ms(1000);
    }
}
