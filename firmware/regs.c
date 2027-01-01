// regs.c - AtoMMC register semantics (phase 2 subset).
//
// Runs on core 1, once per Atom access, after the cycle has ended. The
// responder serves reads straight from regs_table, so a command's result
// must be in regs_table[REG_CMD] before the ROM reads it back. The PIC build
// of the ROM allows ~100 CPU cycles for fast_cmd (25 us at 4 MHz) and polls
// bit 7 (busy) for slow_cmd; everything here completes in well under 1 us.
//
// Implemented so far: heartbeat, card type (from the SD card, phase 3),
// firmware/bootloader version, config byte get/set (RAM only), a loopback
// register at #B407 and a report register at #B406.

#include <stdio.h>

#include "pico/stdlib.h"

#include "regs.h"

volatile uint32_t regs_table[16] __attribute__((aligned(64)));

static uint8_t latch;
static uint8_t cfg_byte = CFG_DEFAULT;
static bool heartbeat_55;           // next heartbeat answers 0x55
static volatile uint8_t card_type;  // set by core 0 after mounting

static volatile uint32_t report_count;
static volatile uint8_t report_value;
static volatile uint8_t report_max;

static volatile uint32_t stat_commands;
static volatile uint32_t stat_unknown;
static volatile uint8_t last_unknown;

static void __not_in_flash_func(set_result)(uint8_t value)
{
    regs_table[REG_CMD] = value;
}

static void __not_in_flash_func(do_command)(uint8_t cmd)
{
    stat_commands++;
    switch (cmd) {
    case CMD_GET_HEARTBEAT:
        // The ROM waits for 0xAA then 0x55 on consecutive heartbeats.
        set_result(heartbeat_55 ? 0x55 : 0xAA);
        heartbeat_55 = !heartbeat_55;
        break;
    case CMD_GET_CARD_TYPE:
        set_result(card_type);
        break;
    case CMD_GET_FW_VER:
        set_result(FW_VERSION);
        break;
    case CMD_GET_BL_VER:
        set_result(0x00);
        break;
    case CMD_GET_CFG_BYTE:
        set_result(cfg_byte);
        break;
    case CMD_SET_CFG_BYTE:
        cfg_byte = latch;
        set_result(STATUS_OK);
        break;
    default:
        stat_unknown++;
        last_unknown = cmd;
        set_result(STATUS_COMPLETE | ERROR_NO_DATA);
        break;
    }
}

void __not_in_flash_func(regs_on_access)(unsigned addr, bool rnw, unsigned data)
{
    if (rnw)
        return;     // no read side effects yet (READ_DATA streaming: phase 5)

    switch (addr) {
    case REG_CMD:
        do_command(data);
        break;
    case REG_LATCH:
        latch = data;
        break;
    case REG_TEST:
        regs_table[REG_TEST] = data;
        break;
    case REG_REPORT:
        report_value = data;
        if (data > report_max)
            report_max = data;
        report_count++;
        break;
    default:
        break;
    }
}

void regs_set_card_type(uint8_t type)
{
    card_type = type;
}

void regs_reset(void)
{
    heartbeat_55 = false;
    regs_table[REG_CMD] = 0;
}

void regs_init(void)
{
    for (unsigned i = 0; i < 16; i++)
        regs_table[i] = 0;
    regs_reset();
}

void regs_print_status(void)
{
    printf("regs: %lu commands, %lu unknown (last %02X), cfg %02X, "
           "#B407 = %02X\n",
           (unsigned long)stat_commands, (unsigned long)stat_unknown,
           last_unknown, cfg_byte, (unsigned)(regs_table[REG_TEST] & 0xFF));
    printf("report (#B406): last %u, max %u, %lu writes\n", report_value,
           report_max, (unsigned long)report_count);
}

void regs_clear_stats(void)
{
    stat_commands = 0;
    stat_unknown = 0;
    report_count = 0;
    report_max = 0;
}
