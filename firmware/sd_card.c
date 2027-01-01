// sd_card.c - SD/MMC card in SPI mode over PIO.
//
// The card's pins don't fit the RP2040's hardware SPI, so sd_spi.pio does
// the bit-level SPI. This file is the SD protocol on top, following the
// usual SPI-mode sequence (as in ChaN's generic MMC/SDC driver):
//   CMD0 -> idle; CMD8 -> SDv2?; ACMD41 until ready; CMD58 -> block
//   addressing?; otherwise SDv1 (ACMD41) or MMC (CMD1), with CMD16 = 512.
//
// SPI clock: 400 kHz for initialisation, then 12.5 MHz. 25 MHz isn't used:
// the RP2040 samples MISO through a 2-cycle input synchroniser, which at
// 25 MHz leaves too little of the card's 14 ns output delay window.
//
// Runs on core 0 only; not reentrant.

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"

#include "sd_spi.pio.h"
#include "pins.h"
#include "sd_card.h"

#define SPI_INIT_HZ     400000
#define SPI_FAST_HZ     12500000

// SD commands (ACMDs have bit 7 set: sent after CMD55).
#define CMD0    0       // GO_IDLE_STATE
#define CMD1    1       // SEND_OP_COND (MMC)
#define CMD8    8       // SEND_IF_COND
#define CMD9    9       // SEND_CSD
#define CMD12   12      // STOP_TRANSMISSION
#define CMD16   16      // SET_BLOCKLEN
#define CMD17   17      // READ_SINGLE_BLOCK
#define CMD18   18      // READ_MULTIPLE_BLOCK
#define CMD24   24      // WRITE_BLOCK
#define CMD25   25      // WRITE_MULTIPLE_BLOCK
#define CMD55   55      // APP_CMD
#define CMD58   58      // READ_OCR
#define ACMD23  (0x80 | 23)     // SET_WR_BLK_ERASE_COUNT
#define ACMD41  (0x80 | 41)     // SD_SEND_OP_COND

#define TOKEN_START         0xFE    // single block read/write, multi read
#define TOKEN_START_MULTI_W 0xFC    // multi block write
#define TOKEN_STOP_MULTI_W  0xFD

static PIO sd_pio;
static uint sd_sm;
static uint8_t card_type;
static uint32_t spi_hz;

static void set_hz(uint32_t hz)
{
    // 4 PIO cycles per SPI bit; divider in 1/256ths.
    uint32_t sys = clock_get_hz(clk_sys);
    uint32_t div256 = (uint32_t)(((uint64_t)sys * 256 + 4ull * hz - 1) / (4ull * hz));
    if (div256 < 256)
        div256 = 256;
    pio_sm_set_clkdiv_int_frac8(sd_pio, sd_sm, div256 >> 8, div256 & 0xFF);
    pio_sm_clkdiv_restart(sd_pio, sd_sm);
    spi_hz = (uint32_t)((uint64_t)sys * 256 / (4ull * div256));
}

static uint8_t xfer(uint8_t out)
{
    // An 8-bit write puts the byte in all four byte lanes, so the top byte,
    // which is shifted out first, is `out`.
    io_rw_8 *txf = (io_rw_8 *)&sd_pio->txf[sd_sm];
    while (pio_sm_is_tx_fifo_full(sd_pio, sd_sm))
        tight_loop_contents();
    *txf = out;
    while (pio_sm_is_rx_fifo_empty(sd_pio, sd_sm))
        tight_loop_contents();
    return (uint8_t)sd_pio->rxf[sd_sm];
}

static bool wait_ready(uint32_t timeout_ms)
{
    absolute_time_t end = make_timeout_time_ms(timeout_ms);
    do {
        if (xfer(0xFF) == 0xFF)
            return true;
    } while (!time_reached(end));
    return false;
}

static void deselect(void)
{
    gpio_put(PIN_SD_CS, 1);
    xfer(0xFF);     // one more clock so the card releases MISO
}

static bool select(void)
{
    gpio_put(PIN_SD_CS, 0);
    xfer(0xFF);
    if (wait_ready(500))
        return true;
    deselect();
    return false;
}

// Send a command; returns the R1 response (bit 7 set = no response).
static uint8_t send_cmd(uint8_t cmd, uint32_t arg)
{
    if (cmd & 0x80) {
        cmd &= 0x7F;
        uint8_t r = send_cmd(CMD55, 0);
        if (r > 1)
            return r;
    }

    if (cmd != CMD12) {
        deselect();
        if (!select())
            return 0xFF;
    }

    xfer(0x40 | cmd);
    xfer(arg >> 24);
    xfer(arg >> 16);
    xfer(arg >> 8);
    xfer(arg);
    // Only CMD0 and CMD8 need a valid CRC in SPI mode.
    xfer(cmd == CMD0 ? 0x95 : cmd == CMD8 ? 0x87 : 0x01);

    if (cmd == CMD12)
        xfer(0xFF);     // skip the stuff byte

    uint8_t r;
    int n = 10;
    do {
        r = xfer(0xFF);
    } while ((r & 0x80) && --n);
    return r;
}

static bool rcvr_block(uint8_t *buf, uint n)
{
    absolute_time_t end = make_timeout_time_ms(200);
    uint8_t token;
    do {
        token = xfer(0xFF);
    } while (token == 0xFF && !time_reached(end));
    if (token != TOKEN_START)
        return false;
    for (uint i = 0; i < n; i++)
        buf[i] = xfer(0xFF);
    xfer(0xFF);     // CRC, ignored
    xfer(0xFF);
    return true;
}

static bool xmit_block(const uint8_t *buf, uint8_t token)
{
    if (!wait_ready(500))
        return false;
    xfer(token);
    if (token == TOKEN_STOP_MULTI_W)
        return true;
    for (uint i = 0; i < 512; i++)
        xfer(buf[i]);
    xfer(0xFF);     // dummy CRC
    xfer(0xFF);
    return (xfer(0xFF) & 0x1F) == 0x05;     // data accepted
}

void sd_init_hw(PIO pio)
{
    sd_pio = pio;
    sd_sm = pio_claim_unused_sm(pio, true);
    uint offset = pio_add_program(pio, &sd_spi_program);

    uint32_t out_mask = (1u << PIN_SD_MOSI) | (1u << PIN_SD_SCK);
    pio_sm_set_pins_with_mask(pio, sd_sm, 1u << PIN_SD_MOSI, out_mask);
    pio_sm_set_pindirs_with_mask(pio, sd_sm, out_mask, out_mask);
    pio_gpio_init(pio, PIN_SD_MOSI);
    pio_gpio_init(pio, PIN_SD_SCK);
    gpio_pull_up(PIN_SD_MISO);

    pio_sm_config c = sd_spi_program_get_default_config(offset);
    sm_config_set_out_pins(&c, PIN_SD_MOSI, 1);
    sm_config_set_in_pins(&c, PIN_SD_MISO);
    sm_config_set_sideset_pins(&c, PIN_SD_SCK);
    sm_config_set_out_shift(&c, false, true, 8);    // MSB first, autopull
    sm_config_set_in_shift(&c, false, true, 8);     // MSB first, autopush
    pio_sm_init(pio, sd_sm, offset, &c);
    set_hz(SPI_INIT_HZ);
    pio_sm_set_enabled(pio, sd_sm, true);

    gpio_put(PIN_SD_CS, 1);
}

uint8_t sd_card_init(void)
{
    uint8_t type = 0;
    uint8_t ocr[4];

    card_type = 0;
    set_hz(SPI_INIT_HZ);
    gpio_put(PIN_SD_CS, 1);
    for (int i = 0; i < 10; i++)    // >= 74 clocks with CS high
        xfer(0xFF);

    if (send_cmd(CMD0, 0) == 1) {
        absolute_time_t end = make_timeout_time_ms(1000);
        if (send_cmd(CMD8, 0x1AA) == 1) {
            for (int i = 0; i < 4; i++)
                ocr[i] = xfer(0xFF);
            if (ocr[2] == 0x01 && ocr[3] == 0xAA) {     // 2.7-3.6 V accepted
                while (!time_reached(end) && send_cmd(ACMD41, 1u << 30))
                    ;
                if (!time_reached(end) && send_cmd(CMD58, 0) == 0) {
                    for (int i = 0; i < 4; i++)
                        ocr[i] = xfer(0xFF);
                    type = (ocr[0] & 0x40) ? SD_CT_SD2 | SD_CT_BLOCK
                                           : SD_CT_SD2;
                }
            }
        } else {
            uint8_t cmd;
            if (send_cmd(ACMD41, 0) <= 1) {
                type = SD_CT_SD1;
                cmd = ACMD41;
            } else {
                type = SD_CT_MMC;
                cmd = CMD1;
            }
            while (!time_reached(end) && send_cmd(cmd, 0))
                ;
            if (time_reached(end) || send_cmd(CMD16, 512) != 0)
                type = 0;
        }
    }
    deselect();

    card_type = type;
    if (type)
        set_hz(SPI_FAST_HZ);
    return type;
}

uint8_t sd_card_type(void) { return card_type; }

void sd_card_invalidate(void) { card_type = 0; }

uint8_t sd_atommc_card_type(void)
{
    if (!card_type)
        return 0;
    if (card_type & SD_CT_MMC)
        return 1;
    if (card_type & SD_CT_BLOCK)
        return 4;
    return 2;
}

bool sd_read_sectors(uint8_t *buf, uint32_t sector, uint32_t count)
{
    if (!card_type || !count)
        return false;
    if (!(card_type & SD_CT_BLOCK))
        sector *= 512;

    if (count == 1) {
        if (send_cmd(CMD17, sector) == 0 && rcvr_block(buf, 512))
            count = 0;
    } else if (send_cmd(CMD18, sector) == 0) {
        do {
            if (!rcvr_block(buf, 512))
                break;
            buf += 512;
        } while (--count);
        send_cmd(CMD12, 0);
    }
    deselect();
    return count == 0;
}

bool sd_write_sectors(const uint8_t *buf, uint32_t sector, uint32_t count)
{
    if (!card_type || !count)
        return false;
    if (!(card_type & SD_CT_BLOCK))
        sector *= 512;

    if (count == 1) {
        if (send_cmd(CMD24, sector) == 0 && xmit_block(buf, TOKEN_START))
            count = 0;
    } else {
        if (card_type & (SD_CT_SD1 | SD_CT_SD2))
            send_cmd(ACMD23, count);    // pre-erase hint
        if (send_cmd(CMD25, sector) == 0) {
            do {
                if (!xmit_block(buf, TOKEN_START_MULTI_W))
                    break;
                buf += 512;
            } while (--count);
            if (!xmit_block(NULL, TOKEN_STOP_MULTI_W))
                count = 1;
        }
    }
    deselect();
    return count == 0;
}

bool sd_sync(void)
{
    if (!card_type)
        return false;
    bool ok = select();
    deselect();
    return ok;
}

uint32_t sd_sector_count(void)
{
    uint8_t csd[16];
    uint32_t sectors = 0;

    if (!card_type)
        return 0;
    if (send_cmd(CMD9, 0) == 0 && rcvr_block(csd, 16)) {
        if ((csd[0] >> 6) == 1) {       // CSD v2 (SDHC/SDXC)
            uint32_t csize = csd[9] + ((uint32_t)csd[8] << 8) +
                             ((uint32_t)(csd[7] & 0x3F) << 16) + 1;
            sectors = csize << 10;
        } else {                        // CSD v1 (SDv1, MMC)
            uint n = (csd[5] & 15) + ((csd[10] & 128) >> 7) +
                     ((csd[9] & 3) << 1) + 2;
            uint32_t csize = (csd[8] >> 6) + ((uint32_t)csd[7] << 2) +
                             ((uint32_t)(csd[6] & 3) << 10) + 1;
            sectors = csize << (n - 9);
        }
    }
    deselect();
    return sectors;
}

uint32_t sd_spi_hz(void) { return spi_hz; }
