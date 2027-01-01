// sddos.h - SDDOS disk images (AtoMMC2 commands 0x12, 0x40-0x47), core 0.
// Each function returns the status for REG_CMD.

#ifndef PICOMMC_SDDOS_H
#define PICOMMC_SDDOS_H

#include <stdbool.h>
#include <stdint.h>

void sddos_init(void);

uint8_t sddos_validate(void);               // CMD_VALID_IMG_NAMES
uint8_t sddos_mount(void);                  // CMD_FILE_OPEN_IMG (*DIN)
uint8_t sddos_unmount(unsigned drive);      // CMD_IMG_UNMOUNT (*DOUT)
uint8_t sddos_serialise(void);              // CMD_SER_IMG_INFO
uint8_t sddos_names(void);                  // CMD_GET_IMG_NAME
uint8_t sddos_sector(bool write);           // CMD_READ/WRITE_IMG_SEC

// Close the image files before the card is remounted.
void sddos_close_all(void);

void sddos_print_status(void);

#endif // PICOMMC_SDDOS_H
