// responder.c - PIO + DMA read responder for #B400-#B40F.
//
// bus_respond.pio pushes the address of the table entry for each Atom read.
// DMA channel A moves it into channel B's READ_ADDR trigger register; B then
// copies that entry into the PIO's TX FIFO and chains back to A, which
// reloads its count of 1 and waits for the next read. No CPU is involved, so
// the response time is fixed: core 1 only updates the table.

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"

#include "bus_respond.pio.h"
#include "pins.h"
#include "responder.h"

static PIO rs_pio;
static uint rs_sm;
static uint rs_offset;
static uint rs_delay = RESPONDER_DELAY_DEFAULT;

void responder_init(PIO pio, volatile uint32_t *table)
{
    rs_pio = pio;
    rs_sm = pio_claim_unused_sm(pio, true);
    rs_offset = pio_add_program(pio, &bus_respond_program);

    // D0-D7 to this PIO, as inputs until a read. Fast edges help the 4 MHz
    // budget; the pull-downs stay on for when nothing drives them.
    for (uint pin = PIN_DATA_BASE; pin < PIN_DATA_BASE + DATA_COUNT; pin++) {
        pio_gpio_init(pio, pin);
        gpio_set_slew_rate(pin, GPIO_SLEW_RATE_FAST);
        gpio_set_drive_strength(pin, GPIO_DRIVE_STRENGTH_8MA);
    }
    pio_sm_set_consecutive_pindirs(pio, rs_sm, PIN_DATA_BASE, DATA_COUNT, false);

    pio_sm_config c = bus_respond_program_get_default_config(rs_offset);
    sm_config_set_in_pins(&c, PIN_BUS_BASE);
    sm_config_set_out_pins(&c, PIN_DATA_BASE, DATA_COUNT);
    sm_config_set_jmp_pin(&c, PIN_NB400);
    sm_config_set_in_shift(&c, false, false, 32);   // left, no autopush
    sm_config_set_out_shift(&c, true, false, 32);   // right, no autopull
    pio_sm_init(pio, rs_sm, rs_offset, &c);

    // y = table address >> 6
    pio_sm_put(pio, rs_sm, (uint32_t)table >> 6);
    pio_sm_exec(pio, rs_sm, pio_encode_pull(false, true));
    pio_sm_exec(pio, rs_sm, pio_encode_mov(pio_y, pio_osr));

    int ch_a = dma_claim_unused_channel(true);
    int ch_b = dma_claim_unused_channel(true);

    dma_channel_config ca = dma_channel_get_default_config(ch_a);
    channel_config_set_transfer_data_size(&ca, DMA_SIZE_32);
    channel_config_set_read_increment(&ca, false);
    channel_config_set_write_increment(&ca, false);
    channel_config_set_dreq(&ca, pio_get_dreq(pio, rs_sm, false));
    dma_channel_configure(ch_a, &ca, &dma_hw->ch[ch_b].al3_read_addr_trig,
                          &pio->rxf[rs_sm], 1, false);

    dma_channel_config cb = dma_channel_get_default_config(ch_b);
    channel_config_set_transfer_data_size(&cb, DMA_SIZE_32);
    channel_config_set_read_increment(&cb, false);
    channel_config_set_write_increment(&cb, false);
    channel_config_set_chain_to(&cb, ch_a);
    dma_channel_configure(ch_b, &cb, &pio->txf[rs_sm], table, 1, false);

    dma_channel_start(ch_a);
    pio_sm_set_enabled(pio, rs_sm, true);
}

void responder_set_delay(uint value)
{
    if (value < RESPONDER_DELAY_DEFAULT)
        value = RESPONDER_DELAY_DEFAULT;
    if (value > RESPONDER_DELAY_MAX)
        value = RESPONDER_DELAY_MAX;
    rs_delay = value;
    rs_pio->instr_mem[rs_offset + bus_respond_offset_delay_set] =
        pio_encode_set(pio_x, value);
}

uint responder_delay(void) { return rs_delay; }

uint responder_delay_ns(void)
{
    // set + (x+1) loop iterations + the jmp pin check
    return (uint)((rs_delay + 3) * 1000000000ull / clock_get_hz(clk_sys));
}
