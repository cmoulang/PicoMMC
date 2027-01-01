// regs.h - the AtoMMC register interface at #B400-#B40F, as seen by the
// AtoMMC2 ROM (PIC build: no STATUS_REG handshake, fixed delays).
//
// Core 1 (regs.c) sees every access and handles everything that must be
// immediate. Slow commands are queued for core 0 (atommc.c), which runs
// FatFs and posts the status with regs_job_done().

#ifndef PICOMMC_REGS_H
#define PICOMMC_REGS_H

#include <stdbool.h>
#include <stdint.h>

// Register offsets from #B400 (AtoMMC2 atmmc2def.asm).
#define REG_CMD             0x0
#define REG_LATCH           0x1
#define REG_READ_DATA       0x2
#define REG_WRITE_DATA      0x3
#define REG_STATUS          0x4
#define REG_REPORT          0x6     // PicoMMC only: Atom test programs report here
#define REG_TEST            0x7     // PicoMMC only: loopback test register

// Commands written to REG_CMD. File commands (0x10-0x17) carry a file
// number in bits 6-5, data commands (0x20-0x23) in bits 3-2; the values
// below have those bits clear.
#define CMD_DIR_OPEN        0x00
#define CMD_DIR_READ        0x01
#define CMD_DIR_CWD         0x02
#define CMD_DIR_MKDIR       0x04
#define CMD_DIR_RMDIR       0x05
#define CMD_RENAME          0x08
#define CMD_FILE_CLOSE      0x10
#define CMD_FILE_OPEN_READ  0x11
#define CMD_FILE_OPEN_WRITE 0x13
#define CMD_FILE_DELETE     0x14
#define CMD_FILE_GETINFO    0x15
#define CMD_FILE_SEEK       0x16
#define CMD_FILE_OPEN_RAF   0x17
#define CMD_INIT_READ       0x20
#define CMD_INIT_WRITE      0x21
#define CMD_READ_BYTES      0x22
#define CMD_WRITE_BYTES     0x23
#define CMD_FILE_OPEN_IMG   0x12    // SDDOS: mount image (drive in buf[0])
#define CMD_LOAD_PARAM      0x40    // SDDOS: drive + 256-byte sector number
#define CMD_GET_IMG_STATUS  0x41    // SDDOS: drive attributes (latch = drive)
#define CMD_GET_IMG_NAME    0x42
#define CMD_READ_IMG_SEC    0x43
#define CMD_WRITE_IMG_SEC   0x44
#define CMD_SER_IMG_INFO    0x45
#define CMD_VALID_IMG_NAMES 0x46
#define CMD_IMG_UNMOUNT     0x47    // latch = drive
#define CMD_GET_CARD_TYPE   0x80
#define CMD_GET_PORT_DDR    0xA0
#define CMD_SET_PORT_DDR    0xA1
#define CMD_READ_PORT       0xA2
#define CMD_WRITE_PORT      0xA3
#define CMD_GET_FW_VER      0xE0
#define CMD_GET_BL_VER      0xE1
#define CMD_GET_CFG_BYTE    0xF0
#define CMD_SET_CFG_BYTE    0xF1
#define CMD_READ_AUX        0xFD
#define CMD_GET_HEARTBEAT   0xFE

// Status codes read back from REG_CMD.
#define STATUS_OK           0x3F    // done, data in the buffer
#define STATUS_COMPLETE     0x40    // done; low 6 bits = FatFs error code
#define STATUS_EOF          0x60    // random-access read hit end of file
#define STATUS_BUSY         0x80
#define ERROR_MASK          0x3F
#define FILENUM_OFFSET      0x20    // open of file 1-3 returns 0x40|0x20|n
#define ERROR_INVALID_DRIVE 0x09    // SDDOS: "NO DISK"
#define ERROR_READ_ONLY     0x0A    // SDDOS: image is read-only
#define ERROR_ALREADY_MOUNT 0x0A    // SDDOS: image is in another drive
#define IMG_NONE            0xFF    // SDDOS drive attribute: nothing mounted

// STATUS_REG (#B404), in the AVR/CPLD board's layout. The PIC build of
// the ROM never reads it, but programs do: some pick PIC or AVR handling
// by whether it reads 0 (a PIC returns its output latch, in practice never
// 0). "Data ready" is always set, as core 1 always has the next byte ready
// in time; "busy" is set while a slow command runs on core 0.
#define MMC_MCU_BUSY        0x01
#define MMC_MCU_READ        0x02    // Atom write not yet taken (never set)
#define MMC_MCU_WROTE       0x04    // data ready for the Atom (always set)
#define STATUS_REG_IDLE     MMC_MCU_WROTE

// AtoMMC2 PIC firmware 2.13 is the protocol level implemented (it added
// MKDIR, RMDIR and RENAME); *HELP shows this.
#define FW_VERSION          0x2D
#define CFG_DEFAULT         0x40    // SHIFT+BREAK runs the menu; saved by settings.c

// Read-value table: the responder drives regs_table[addr] on a read.
extern volatile uint32_t regs_table[16];

// The 256-byte data buffer behind READ_DATA/WRITE_DATA. Core 0 may use it
// only while it owns a job (between regs_job_take and regs_job_done).
extern uint8_t regs_buf[256];

typedef struct {
    uint32_t seq;       // pass back to regs_job_done
    uint8_t cmd;        // file number bits removed
    uint8_t file;       // 0-3
    uint8_t latch;      // LATCH_REG value when the command was written
} regs_job_t;

void regs_init(void);

// Called on core 1 for every Atom access to #B40x, after the cycle ends.
void regs_on_access(unsigned addr, bool rnw, unsigned data);

// Core 0: fetch the pending slow command, if any.
bool regs_job_take(regs_job_t *job);
// Core 0: post the status for a job (dropped if the Atom has sent another
// command since, e.g. after a reset).
void regs_job_done(const regs_job_t *job, uint8_t status);

// SDDOS: core 1 answers CMD_LOAD_PARAM and CMD_GET_IMG_STATUS (both
// fast_cmd). Core 0 reads the parameters for the next sector transfer, and
// keeps the drive attributes (IMG_NONE or the image's FAT attributes) here.
void regs_img_param(uint8_t *drive, uint32_t *sector);
void regs_set_img_attr(unsigned drive, uint8_t attr);

// The config byte (*CFG): read by core 0 to save it, set at boot from the
// saved copy (settings.c).
uint8_t regs_cfg(void);
void regs_set_cfg(uint8_t cfg);

// Called on core 0 when the Atom is reset.
void regs_reset(void);

void regs_print_status(void);
void regs_clear_stats(void);

#endif // PICOMMC_REGS_H
