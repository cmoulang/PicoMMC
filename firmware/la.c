// la.c - the Pico as a logic analyser on the Atom bus.
//
// la_capture.pio samples GP2-GP17 every 2 PIO cycles (8 ns at 250 MHz with
// divider 1) into a DMA ring buffer until /B400 goes low, then takes
// LA_POST more samples and stops. The analysis measures the triggering
// access against phi2. All signals pass through the same RP2040 input
// synchronisers, so their timing relative to each other is preserved; the
// LVC245 buffers add a few ns of skew at most.

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/pio.h"

#include "la_capture.pio.h"
#include "bus_sample.h"
#include "la.h"
#include "health.h"

#define LA_WORDS        4096                    // 16 KB ring
#define LA_RING_BITS    14                      // log2(LA_WORDS * 4)
#define LA_SAMPLES      (LA_WORDS * 2)
#define LA_POST         (LA_SAMPLES * 3 / 4)    // samples after trigger; even

// The sampler runs continuously until the trigger, and RP2040 DMA has no
// endless mode (2^32 words lasts only ~69 s at 8 ns/sample). So two channels
// chain to each other, each doing a whole number of ring lengths: when one
// finishes, its write pointer has wrapped back to the ring start, exactly
// where the other one starts.
#define DMA_CHUNK       (LA_WORDS * 4096u)

static uint32_t la_buf[LA_WORDS] __attribute__((aligned(LA_WORDS * 4)));

static PIO la_pio;
static uint la_sm;
static uint la_offset;
static int la_dma[2];
static pio_sm_config la_cfg;

static uint la_div = 1;         // PIO clock divider
static uint64_t arm_time_us;
static bool armed;
static bool have_capture;
static uint cap_first_word;     // index of the oldest word in la_buf
static uint cap_samples;        // valid samples
static uint32_t cap_period_ps;  // sample period of the capture

_Static_assert(LA_POST % 2 == 0, "LA_POST must be even (2 samples/word)");
_Static_assert((1u << LA_RING_BITS) == LA_WORDS * 4, "ring size");
_Static_assert(DMA_CHUNK % LA_WORDS == 0, "DMA chunk must be whole rings");

static uint32_t period_ps(void)
{
    // 2 PIO cycles per sample.
    return (uint32_t)(2ull * la_div * 1000000000000ull / clock_get_hz(clk_sys));
}

static uint16_t sample(uint i)
{
    uint32_t w = la_buf[(cap_first_word + i / 2) % LA_WORDS];
    return (i & 1) ? (w & 0xFFFF) : (w >> 16);
}

void la_init(PIO pio)
{
    la_pio = pio;
    la_sm = pio_claim_unused_sm(pio, true);
    la_offset = pio_add_program(pio, &la_capture_program);
    la_dma[0] = dma_claim_unused_channel(true);
    la_dma[1] = dma_claim_unused_channel(true);

    la_cfg = la_capture_program_get_default_config(la_offset);
    sm_config_set_in_pins(&la_cfg, PIN_BUS_BASE);
    sm_config_set_jmp_pin(&la_cfg, PIN_NB400);
    sm_config_set_in_shift(&la_cfg, false, true, 32);  // left, autopush 32
}

// Stop both channels. Clear EN first: on RP2040, aborting a channel can
// trigger its chain target (erratum RP2040-E13).
static void stop_dma(void)
{
    for (int i = 0; i < 2; i++)
        hw_clear_bits(&dma_hw->ch[la_dma[i]].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    for (int i = 0; i < 2; i++)
        dma_channel_abort(la_dma[i]);
}

void la_arm(void)
{
    pio_sm_set_enabled(la_pio, la_sm, false);
    stop_dma();
    pio_interrupt_clear(la_pio, 0);
    memset(la_buf, 0, sizeof la_buf);

    sm_config_set_clkdiv_int_frac8(&la_cfg, la_div, 0);
    pio_sm_init(la_pio, la_sm, la_offset, &la_cfg);    // clears FIFOs, resets PC

    for (int i = 1; i >= 0; i--) {      // configure B, then start A
        dma_channel_config c = dma_channel_get_default_config(la_dma[i]);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, false);
        channel_config_set_write_increment(&c, true);
        channel_config_set_ring(&c, true, LA_RING_BITS);
        channel_config_set_dreq(&c, pio_get_dreq(la_pio, la_sm, false));
        channel_config_set_chain_to(&c, la_dma[i ^ 1]);
        dma_channel_configure(la_dma[i], &c, la_buf, &la_pio->rxf[la_sm],
                              dma_encode_transfer_count(DMA_CHUNK), i == 0);
    }

    // The program pulls the post-trigger count from the TX FIFO first. Once
    // it has, join the FIFOs: 8 RX entries of slack while the DMA channels
    // hand over. Joining clears the FIFOs, which only loses a few
    // pre-trigger samples.
    pio_sm_put(la_pio, la_sm, LA_POST - 1);
    pio_sm_set_enabled(la_pio, la_sm, true);
    while (!pio_sm_is_tx_fifo_empty(la_pio, la_sm))
        tight_loop_contents();
    hw_set_bits(&la_pio->sm[la_sm].shiftctrl, PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS);
    armed = true;
    arm_time_us = time_us_64();
    printf("LA armed: triggers on next /B400 low, %lu ns/sample, %u samples\n",
           (unsigned long)(period_ps() / 1000), LA_SAMPLES);
}

void la_cancel(void)
{
    if (!armed)
        return;
    pio_sm_set_enabled(la_pio, la_sm, false);
    stop_dma();
    armed = false;
    printf("LA cancelled\n");
}

bool la_armed(void) { return armed; }

void la_next_rate(void)
{
    la_div = (la_div >= 8) ? 1 : la_div * 2;
    la_print_rate();
}

void la_print_rate(void)
{
    uint32_t ps = period_ps();
    printf("LA sample period %lu ns, window %lu us\n",
           (unsigned long)(ps / 1000),
           (unsigned long)((uint64_t)ps * LA_SAMPLES / 1000000));
}

// ---- analysis -------------------------------------------------------------

static void print_ns(const char *label, int samples)
{
    int32_t ns = (int32_t)((int64_t)samples * cap_period_ps / 1000);
    printf("  %-34s %5ld ns\n", label, (long)ns);
}

static int find_fwd(uint from, uint16_t mask, bool level)
{
    for (uint i = from; i < cap_samples; i++)
        if (!!(sample(i) & mask) == level)
            return (int)i;
    return -1;
}

static int find_back(int from, uint16_t mask, bool level)
{
    for (int i = from; i >= 0; i--)
        if (!!(sample(i) & mask) == level)
            return i;
    return -1;
}

// Index of the first sample at or after `from` where `mask` goes to `level`
// (i.e. the previous sample was the other level).
static int find_edge_fwd(uint from, uint16_t mask, bool level)
{
    for (uint i = from ? from : 1; i < cap_samples; i++)
        if (!!(sample(i) & mask) == level && !!(sample(i - 1) & mask) != level)
            return (int)i;
    return -1;
}

static int find_edge_back(int from, uint16_t mask, bool level)
{
    for (int i = from; i >= 1; i--)
        if (!!(sample(i) & mask) == level && !!(sample(i - 1) & mask) != level)
            return i;
    return -1;
}

static void analyse(void)
{
    // phi2 frequency and high time over the whole capture.
    int first_rise = -1, last_rise = -1, rises = 0;
    uint32_t high_total = 0, highs = 0;
    for (uint i = 1; i < cap_samples; i++) {
        bool p = sample(i) & S_PHI2, q = sample(i - 1) & S_PHI2;
        if (p && !q) {
            if (first_rise < 0)
                first_rise = (int)i;
            last_rise = (int)i;
            rises++;
            int f = find_edge_fwd(i, S_PHI2, false);
            if (f > 0) {
                high_total += (uint32_t)(f - (int)i);
                highs++;
            }
        }
    }

    printf("\n== LA capture: %u samples at %lu ns\n", cap_samples,
           (unsigned long)(cap_period_ps / 1000));
    if (rises < 2) {
        printf("  phi2 not toggling in capture\n");
        return;
    }
    uint32_t period_x1000 = (uint32_t)((uint64_t)(last_rise - first_rise) *
                                       cap_period_ps / (rises - 1));  // ps
    printf("  phi2: %lu.%02lu MHz, period %lu ns, high %lu ns (avg of %d)\n",
           (unsigned long)(1000000 / period_x1000),
           (unsigned long)((100000000 / period_x1000) % 100),
           (unsigned long)(period_x1000 / 1000),
           (unsigned long)((uint64_t)high_total * cap_period_ps / highs / 1000),
           rises - 1);

    // The trigger: first /B400 low sample in the post-trigger region.
    uint search = cap_samples > LA_POST + 4 ? cap_samples - LA_POST - 4 : 0;
    int t = find_fwd(search, S_NB400, false);
    if (t < 0) {
        printf("  no /B400 access found\n");
        return;
    }

    // phi2 high period of the triggering cycle.
    int r = (sample(t) & S_PHI2) ? find_edge_back(t, S_PHI2, true)
                                 : find_edge_fwd(t, S_PHI2, true);
    int f = r > 0 ? find_edge_fwd(r, S_PHI2, false) : -1;
    int fprev = r > 0 ? find_edge_back(r, S_PHI2, false) : -1;
    int u = find_fwd(t, S_NB400, true);
    if (cap_samples < LA_SAMPLES)
        printf("  (triggered early: %u pre-trigger samples)\n",
               cap_samples - LA_POST);
    if (r < 0 || f < 0) {
        printf("  triggering cycle not fully captured\n");
        return;
    }

    uint16_t s = sample(f - 1);     // last sample with phi2 high
    bool rnw = s & S_RNW;
    printf("  trigger: %s B40%X, data %02X at phi2 fall\n",
           rnw ? "read" : "write", s_addr(s), s_data(s));
    if (fprev >= 0)
        print_ns("cycle start (phi2 fall) -> /B400 fall", t - fprev);
    print_ns("/B400 fall -> phi2 rise", r - t);
    print_ns("/B400 fall -> phi2 fall", f - t);
    if (u >= 0)
        print_ns("phi2 fall -> /B400 rise", u - f);

    // Address and RNW stability across the phi2 high period.
    int a_change = -1;
    for (int i = r; i < f; i++)
        if ((sample(i) & 0x2F) != (s & 0x2F))   // A0-A3 and RNW
            a_change = i;
    if (a_change >= 0)
        print_ns("addr/RNW last change after phi2 rise", a_change - r);

    if (!rnw) {
        unsigned d = s_data(s);
        int st = f - 1;
        while (st > 0 && s_data(sample(st - 1)) == d)
            st--;
        int end = f;
        while (end < (int)cap_samples && s_data(sample(end)) == d)
            end++;
        print_ns("write data stable from phi2 rise +", st - r);
        print_ns("write data held after phi2 fall", end - f);
    }

    // Other accesses in the capture.
    int accesses = 0;
    for (int i = find_edge_fwd(1, S_NB400, false); i > 0;
         i = find_edge_fwd((uint)i + 1, S_NB400, false))
        accesses++;
    if (find_back((int)cap_samples - 1, S_NRST, false) >= 0)
        printf("  note: /RST was low during the capture\n");
    printf("  /B400 falling edges in capture: %d\n", accesses);
    printf("  ('x' dumps the capture for tools/la2vcd.py)\n");
}

bool la_poll(void)
{
    if (!armed || !pio_interrupt_get(la_pio, 0))
        return false;

    busy_wait_us(2);    // let DMA drain the last FIFO words
    pio_sm_set_enabled(la_pio, la_sm, false);

    // The next write position is the oldest word in the ring. If neither
    // channel is busy we're at a handover, where both point at the start.
    uint32_t wa = (uint32_t)la_buf;
    for (int i = 0; i < 2; i++)
        if (dma_channel_is_busy(la_dma[i]))
            wa = dma_channel_hw_addr(la_dma[i])->write_addr;
    uint32_t left0 = dma_channel_hw_addr(la_dma[0])->transfer_count;
    stop_dma();
    armed = false;

    cap_period_ps = period_ps();
    if ((time_us_64() - arm_time_us) * 1000000 <
        (uint64_t)cap_period_ps * DMA_CHUNK) {
        // Still in the first chunk: only channel 0 has written, from the
        // ring start. If it hasn't filled the ring yet, use what it wrote.
        uint32_t words = DMA_CHUNK - left0;
        cap_first_word = words >= LA_WORDS ? words % LA_WORDS : 0;
        cap_samples = (words >= LA_WORDS ? LA_WORDS : words) * 2;
    } else {
        cap_first_word = ((wa - (uint32_t)la_buf) / 4) % LA_WORDS;
        cap_samples = LA_SAMPLES;
    }
    have_capture = true;
    analyse();
    return true;
}

void la_dump(void)
{
    if (!have_capture) {
        printf("no capture\n");
        return;
    }
    printf("LA BEGIN period_ps=%lu samples=%u\n",
           (unsigned long)cap_period_ps, cap_samples);
    uint i = 0;
    while (i < cap_samples) {
        uint16_t v = sample(i);
        uint n = 1;
        while (i + n < cap_samples && sample(i + n) == v)
            n++;
        printf("%04X %u\n", v, n);
        i += n;
        health_feed();
    }
    printf("LA END\n");
}
