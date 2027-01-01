// sd_card.h - SD/MMC card in SPI mode over PIO (phase 3).

#ifndef PICOMMC_SD_CARD_H
#define PICOMMC_SD_CARD_H

#include <stdbool.h>
#include <stdint.h>
#include "hardware/pio.h"

// Card type flags.
#define SD_CT_MMC       0x01
#define SD_CT_SD1       0x02
#define SD_CT_SD2       0x04
#define SD_CT_BLOCK     0x08    // block addressing (SDHC/SDXC)

void sd_init_hw(PIO pio);

// Initialise the card. Returns the SD_CT_* flags, or 0 if no card answers.
uint8_t sd_card_init(void);
uint8_t sd_card_type(void);

// Forget the card after a failed transfer: it must be initialised again
// (FatFs does that on its next call, and re-reads the filesystem).
void sd_card_invalidate(void);

// The card type as the AtoMMC ROM expects it: 0 none, 1 MMC, 2 SD, 4 SDHC.
uint8_t sd_atommc_card_type(void);

// 512-byte sectors. Return true on success.
bool sd_read_sectors(uint8_t *buf, uint32_t sector, uint32_t count);
bool sd_write_sectors(const uint8_t *buf, uint32_t sector, uint32_t count);
bool sd_sync(void);

// Sector count from the CSD, or 0 if unknown.
uint32_t sd_sector_count(void);

// SPI clock in Hz after initialisation.
uint32_t sd_spi_hz(void);

#endif // PICOMMC_SD_CARD_H
