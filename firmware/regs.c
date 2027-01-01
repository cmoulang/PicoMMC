// regs.c - AtoMMC register front end, run on core 1.
//
// Called once per Atom access to #B40x, after the cycle has ended. The
// responder serves reads straight from regs_table, so anything the ROM
// reads back must be there in time:
//   - fast_cmd reads CMD_REG ~100 CPU cycles after the write (25 us at
//     4 MHz): heartbeat, versions, config byte and port B are answered here.
//   - read_block reads READ_DATA_REG every 41 CPU cycles (10 us at 4 MHz):
//     each read loads the next buffer byte into the table.
//   - INIT_READ/INIT_WRITE are followed only by a short delay, so they are
//     handled here too.
//   - STATUS_REG (#B404) shows "busy" while a slow command runs (regs.h).
//   - The SDDOS ROM reads a sector with a 15-cycle loop (a #B402 read every
//     3.75 us at 4 MHz), and sends LOAD_PARAM and GET_IMG_STATUS as fast
//     commands.
// Every other command is sent with slow_cmd (the ROM polls until bit 7
// clears): it is set to STATUS_BUSY and handed to core 0 (atommc.c).

#include <stdio.h>

#include "pico/stdlib.h"
#include "hardware/sync.h"

#include "regs.h"

volatile uint32_t regs_table[16] __attribute__((aligned(64)));
uint8_t regs_buf[256];

static uint8_t buf_index;           // next READ_DATA / WRITE_DATA position
static uint8_t latch;
static volatile uint8_t cfg_byte = CFG_DEFAULT;
static uint8_t port_ddr = 0xFF;     // emulated PIC port B (no pins)
static uint8_t port_val;
static bool heartbeat_55;           // next heartbeat answers 0x55
static volatile uint8_t img_drive;  // SDDOS CMD_LOAD_PARAM
static volatile uint32_t img_sector;
static volatile uint8_t img_attr[4] = { IMG_NONE, IMG_NONE, IMG_NONE, IMG_NONE };

// Job hand-over. Core 1 writes the job fields, then job_seq; core 0 reads
// job_seq, the fields, and job_seq again to be sure they belong together.
static volatile uint32_t cmd_seq;   // bumped for every command
static volatile uint32_t job_seq;   // cmd_seq of the latest slow command
static volatile uint8_t job_cmd, job_file, job_latch;
static uint32_t job_taken;          // core 0 only

static volatile uint32_t report_count;
static volatile uint8_t report_value;
static volatile uint8_t report_max;

static volatile uint32_t stat_commands;
static volatile uint32_t stat_jobs;
static volatile uint32_t stat_reads;
static volatile uint32_t stat_writes;

static inline void set_result(uint8_t value)
{
    regs_table[REG_CMD] = value;
    regs_table[REG_STATUS] = STATUS_REG_IDLE;
}

static void __not_in_flash_func(queue_job)(uint8_t cmd, uint8_t file)
{
    regs_table[REG_CMD] = STATUS_BUSY;
    regs_table[REG_STATUS] = STATUS_REG_IDLE | MMC_MCU_BUSY;
    job_cmd = cmd;
    job_file = file;
    job_latch = latch;
    __dmb();
    job_seq = cmd_seq;
    stat_jobs++;
}

static void __not_in_flash_func(do_command)(uint8_t cmd)
{
    cmd_seq++;
    stat_commands++;

    uint8_t file = 0;
    if ((cmd & 0x98) == 0x10) {         // file group: number in bits 6-5
        file = (cmd >> 5) & 3;
        cmd &= 0x9F;
    } else if ((cmd & 0xF0) == 0x20) {  // data group: number in bits 3-2
        file = (cmd >> 2) & 3;
        cmd &= 0xF3;
    }

    switch (cmd) {
    case CMD_INIT_READ:
        buf_index = 0;
        regs_table[REG_READ_DATA] = regs_buf[0];
        set_result(STATUS_OK);
        break;
    case CMD_INIT_WRITE:
        buf_index = 0;
        set_result(STATUS_OK);
        break;
    case CMD_GET_HEARTBEAT:
        // The ROM waits for 0xAA then 0x55 on consecutive heartbeats.
        set_result(heartbeat_55 ? 0x55 : 0xAA);
        heartbeat_55 = !heartbeat_55;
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
    case CMD_GET_PORT_DDR:
        set_result(port_ddr);
        break;
    case CMD_SET_PORT_DDR:
        port_ddr = latch;
        set_result(STATUS_OK);
        break;
    case CMD_READ_PORT:
        set_result(port_val);
        break;
    case CMD_WRITE_PORT:
        port_val = latch;
        set_result(STATUS_OK);
        break;
    case CMD_READ_AUX:
        set_result(0x00);
        break;
    case CMD_LOAD_PARAM:
        // buf[0] = drive, buf[1-4] = sector (little-endian). Captured now:
        // a write then refills the buffer with the sector data.
        img_drive = regs_buf[0] & 3;
        img_sector = regs_buf[1] | regs_buf[2] << 8 | regs_buf[3] << 16 |
                     (uint32_t)regs_buf[4] << 24;
        set_result(STATUS_OK);
        break;
    case CMD_GET_IMG_STATUS:
        set_result(img_attr[latch & 3]);
        break;
    default:
        queue_job(cmd, file);
        break;
    }
}

void __not_in_flash_func(regs_on_access)(unsigned addr, bool rnw, unsigned data)
{
    if (rnw) {
        if (addr == REG_READ_DATA) {
            // The value just read was regs_buf[buf_index]; load the next.
            buf_index++;
            regs_table[REG_READ_DATA] = regs_buf[buf_index];
            stat_reads++;
        }
        return;
    }

    switch (addr) {
    case REG_CMD:
        do_command(data);
        break;
    case REG_LATCH:
        latch = data;
        regs_table[REG_LATCH] = data;
        break;
    case REG_WRITE_DATA:
        regs_buf[buf_index++] = data;
        stat_writes++;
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

bool regs_job_take(regs_job_t *job)
{
    uint32_t seq;
    do {
        seq = job_seq;
        if (seq == job_taken)
            return false;
        __dmb();
        job->cmd = job_cmd;
        job->file = job_file;
        job->latch = job_latch;
        __dmb();
    } while (seq != job_seq);
    job->seq = seq;
    job_taken = seq;
    return true;
}

void regs_job_done(const regs_job_t *job, uint8_t status)
{
    __dmb();                    // buffer writes land before the status
    if (cmd_seq == job->seq)
        set_result(status);
}

void regs_img_param(uint8_t *drive, uint32_t *sector)
{
    *drive = img_drive;
    *sector = img_sector;
}

void regs_set_img_attr(unsigned drive, uint8_t attr)
{
    img_attr[drive & 3] = attr;
}

uint8_t regs_cfg(void)
{
    return cfg_byte;
}

void regs_set_cfg(uint8_t cfg)
{
    cfg_byte = cfg;
}

void regs_reset(void)
{
    heartbeat_55 = false;
    regs_table[REG_CMD] = 0;
    regs_table[REG_STATUS] = STATUS_REG_IDLE;
}

void regs_init(void)
{
    for (unsigned i = 0; i < 16; i++)
        regs_table[i] = 0;
    regs_reset();
}

void regs_print_status(void)
{
    printf("regs: %lu commands (%lu slow), %lu data reads, %lu data writes, "
           "cfg %02X, #B407 = %02X\n",
           (unsigned long)stat_commands, (unsigned long)stat_jobs,
           (unsigned long)stat_reads, (unsigned long)stat_writes, cfg_byte,
           (unsigned)(regs_table[REG_TEST] & 0xFF));
    printf("report (#B406): last %u, max %u, %lu writes\n", report_value,
           report_max, (unsigned long)report_count);
}

void regs_clear_stats(void)
{
    stat_commands = 0;
    stat_jobs = 0;
    stat_reads = 0;
    stat_writes = 0;
    report_count = 0;
    report_max = 0;
}
