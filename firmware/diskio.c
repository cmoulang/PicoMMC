// diskio.c - FatFs disk interface for the PicoMMC SD card (one drive).
//
// A failed transfer is retried once. If it fails again the card is marked
// uninitialised, so disk_status() reports STA_NOINIT and FatFs initialises
// the card and re-reads the filesystem on its next call. There is no
// card-detect pin: this is how a removed or swapped card is noticed, and it
// stops FatFs writing the old card's FAT onto a new one. Open files become
// invalid (FR_INVALID_OBJECT); the failed call itself returns FR_DISK_ERR.

#include "ff.h"
#include "diskio.h"

#include "health.h"
#include "sd_card.h"

DSTATUS disk_initialize(BYTE pdrv)
{
    if (pdrv)
        return STA_NOINIT;
    return sd_card_init() ? 0 : STA_NOINIT;
}

DSTATUS disk_status(BYTE pdrv)
{
    if (pdrv)
        return STA_NOINIT;
    return sd_card_type() ? 0 : STA_NOINIT;
}

static DRESULT failed(void)
{
    sd_card_invalidate();
    health_note_sd_error();
    return RES_ERROR;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv || !sd_card_type())
        return RES_NOTRDY;
    health_feed();      // a big FAT scan can take seconds of reads
    if (sd_read_sectors(buff, (uint32_t)sector, count) ||
        sd_read_sectors(buff, (uint32_t)sector, count))
        return RES_OK;
    return failed();
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv || !sd_card_type())
        return RES_NOTRDY;
    health_feed();
    if (sd_write_sectors(buff, (uint32_t)sector, count) ||
        sd_write_sectors(buff, (uint32_t)sector, count))
        return RES_OK;
    return failed();
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv || !sd_card_type())
        return RES_NOTRDY;

    switch (cmd) {
    case CTRL_SYNC:
        return sd_sync() ? RES_OK : failed();
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = sd_sector_count();
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = 512;
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buff = 1;
        return RES_OK;
    default:
        return RES_PARERR;
    }
}
