// regs.h - the AtoMMC register interface at #B400-#B40F, as seen by the
// AtoMMC2 ROM (PIC build: no STATUS_REG handshake, fixed delays).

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

// Commands written to REG_CMD.
#define CMD_GET_CARD_TYPE   0x80
#define CMD_GET_FW_VER      0xE0
#define CMD_GET_BL_VER      0xE1
#define CMD_GET_CFG_BYTE    0xF0
#define CMD_SET_CFG_BYTE    0xF1
#define CMD_GET_HEARTBEAT   0xFE

// Status codes read back from REG_CMD.
#define STATUS_OK           0x3F
#define STATUS_COMPLETE     0x40
#define STATUS_BUSY         0x80
#define ERROR_NO_DATA       0x08

#define FW_VERSION          0x01    // shown by *HELP as "0.1"
#define CFG_DEFAULT         0x40    // SHIFT+BREAK runs the menu

// Read-value table: the responder drives regs_table[addr] on a read.
extern volatile uint32_t regs_table[16];

void regs_init(void);

// Called on core 1 for every Atom access to #B40x, after the cycle ends.
void regs_on_access(unsigned addr, bool rnw, unsigned data);

// Called on core 0 when the Atom is reset.
void regs_reset(void);

// Card type for CMD_GET_CARD_TYPE: 0 none, 1 MMC, 2 SD, 4 SDHC.
void regs_set_card_type(uint8_t type);

void regs_print_status(void);
void regs_clear_stats(void);

#endif // PICOMMC_REGS_H
