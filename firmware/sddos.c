// sddos.c - SDDOS disk images for the AtoMMC2 protocol, run on core 0.
//
// PicoMMC's own implementation; behaviour follows the SDDOS ROM
// (AtomFpga software/sdrom3) and, as a reference only, the AtoMMC2 PIC
// firmware. An image is a file of 256-byte sectors mounted in one of four
// drives with *DIN. The drive table is kept in BOOTDRV.CFG in the root of
// the card, in the PIC's format: per drive a 13-byte name (NUL padded) and
// an attribute byte, all 0xFF for an empty drive.
//
// Differences from the PIC firmware, on purpose:
//   - each drive has its own FIL (the PIC shares one with file 3);
//   - the image path is fixed when it is mounted, so a later *CWD does not
//     break it; BOOTDRV.CFG holds it relative to the root when it fits;
//   - BOOTDRV.CFG is always in the root, and written only when it changes;
//   - a read past the end of an image returns zeros, not stale data;
//   - a failed sector transfer reports the error but leaves the drive
//     mounted.

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "pico/stdlib.h"

#include "ff.h"
#include "regs.h"
#include "sddos.h"

#define NUM_DRIVES      4
#define SECTOR_SIZE     256
#define NAME_LEN        13          // BOOTDRV.CFG name field, with the NUL
#define BOOTDRV_PATH    "/BOOTDRV.CFG"

typedef struct {
    char name[NAME_LEN];            // as stored in BOOTDRV.CFG
    uint8_t attr;                   // IMG_NONE = empty
} bootdrv_entry_t;

typedef struct {
    bootdrv_entry_t entry;
    char path[256];                 // absolute path of the image
    FIL fil;
    bool open;                      // fil is open (reopened after a remount)
} drive_t;

static drive_t drives[NUM_DRIVES];
static bootdrv_entry_t saved[NUM_DRIVES];   // what BOOTDRV.CFG holds
static bool saved_valid;

static uint8_t complete(FRESULT fr)
{
    return STATUS_COMPLETE | ((unsigned)fr & ERROR_MASK);
}

static void set_empty(unsigned d)
{
    drive_t *dr = &drives[d];
    if (dr->open) {
        f_close(&dr->fil);
        dr->open = false;
    }
    memset(&dr->entry, 0xFF, sizeof dr->entry);
    dr->path[0] = 0;
    regs_set_img_attr(d, IMG_NONE);
}

static bool mounted(unsigned d)
{
    return drives[d].entry.attr != IMG_NONE;
}

// Open the drive's image if it isn't already (after *DIN or a remount).
static FRESULT ensure_open(unsigned d)
{
    drive_t *dr = &drives[d];
    if (dr->open)
        return FR_OK;
    BYTE mode = FA_READ | ((dr->entry.attr & AM_RDO) ? 0 : FA_WRITE);
    FRESULT fr = f_open(&dr->fil, dr->path, mode);
    dr->open = fr == FR_OK;
    return fr;
}

// Stat and open the image at dr->path, filling in its attributes.
static uint8_t try_mount(unsigned d)
{
    drive_t *dr = &drives[d];
    for (unsigned i = 0; i < NUM_DRIVES; i++) {
        if (i != d && mounted(i) && strcasecmp(drives[i].path, dr->path) == 0)
            return STATUS_COMPLETE | ERROR_ALREADY_MOUNT;
    }
    FILINFO fno;
    FRESULT fr = f_stat(dr->path, &fno);
    if (fr == FR_OK && (fno.fattrib & AM_DIR))
        fr = FR_NO_FILE;
    if (fr != FR_OK)
        return complete(fr);
    dr->entry.attr = fno.fattrib & 0x3F;
    fr = ensure_open(d);
    if (fr != FR_OK)
        return complete(fr);
    regs_set_img_attr(d, dr->entry.attr);
    return dr->entry.attr;          // success: the attributes, below 0x40
}

static void save_bootdrv(void)
{
    bootdrv_entry_t now[NUM_DRIVES];
    for (unsigned d = 0; d < NUM_DRIVES; d++)
        now[d] = drives[d].entry;
    if (saved_valid && memcmp(now, saved, sizeof now) == 0)
        return;

    FIL f;
    UINT n = 0;
    FRESULT fr = f_open(&f, BOOTDRV_PATH, FA_OPEN_ALWAYS | FA_WRITE);
    if (fr == FR_OK) {
        fr = f_write(&f, now, sizeof now, &n);
        if (fr == FR_OK)
            fr = f_truncate(&f);
        FRESULT fr2 = f_close(&f);
        if (fr == FR_OK)
            fr = fr2;
    }
    if (fr == FR_OK && n == sizeof now) {
        memcpy(saved, now, sizeof now);
        saved_valid = true;
    } else {
        printf("sddos: writing %s failed (%d)\n", BOOTDRV_PATH, fr);
    }
}

// The path for a BOOTDRV.CFG name: relative to the root.
static void bootdrv_path(char *path, size_t size, const char *name)
{
    snprintf(path, size, "%s%s", name[0] == '/' ? "" : "/", name);
}

// Commands -----------------------------------------------------------------

// CMD_VALID_IMG_NAMES, sent by SDDOS when it starts (each BREAK): load the
// drive table from BOOTDRV.CFG and keep the drives whose image can be
// opened.
uint8_t sddos_validate(void)
{
    bootdrv_entry_t file[NUM_DRIVES];
    memset(file, 0xFF, sizeof file);
    FIL f;
    UINT n = 0;
    if (f_open(&f, BOOTDRV_PATH, FA_READ) == FR_OK) {
        if (f_read(&f, file, sizeof file, &n) != FR_OK || n != sizeof file)
            memset(file, 0xFF, sizeof file);
        f_close(&f);
        memcpy(saved, file, sizeof saved);
        saved_valid = n == sizeof file;
    } else {
        saved_valid = false;
    }

    for (unsigned d = 0; d < NUM_DRIVES; d++) {
        drive_t *dr = &drives[d];
        bootdrv_entry_t *e = &file[d];
        e->name[NAME_LEN - 1] = 0;
        if (e->attr == IMG_NONE || !e->name[0]) {
            set_empty(d);
            continue;
        }
        // Still the same image: keep its path (it may not be in the root).
        bool same = mounted(d) &&
                    memcmp(dr->entry.name, e->name, NAME_LEN) == 0;
        if (!same) {
            set_empty(d);
            memcpy(dr->entry.name, e->name, NAME_LEN);
            bootdrv_path(dr->path, sizeof dr->path, e->name);
        }
        if (try_mount(d) >= STATUS_COMPLETE)
            set_empty(d);
    }
    save_bootdrv();
    return STATUS_OK;
}

// CMD_FILE_OPEN_IMG (*DIN): buf[0] = drive, then the image name.
uint8_t sddos_mount(void)
{
    unsigned d = regs_buf[0] & 3;
    char name[256];
    size_t n = 0;
    while (1 + n < sizeof regs_buf && regs_buf[1 + n] && n + 1 < sizeof name) {
        name[n] = (char)regs_buf[1 + n];
        n++;
    }
    name[n] = 0;

    set_empty(d);
    drive_t *dr = &drives[d];

    // Absolute path now, so a later *CWD doesn't move the image.
    int len;
    if (name[0] == '/') {
        len = snprintf(dr->path, sizeof dr->path, "%s", name);
    } else {
        char cwd[256];
        if (f_getcwd(cwd, sizeof cwd) != FR_OK)
            strcpy(cwd, "/");
        size_t cl = strlen(cwd);
        len = snprintf(dr->path, sizeof dr->path, "%s%s%s", cwd,
                       cl && cwd[cl - 1] == '/' ? "" : "/", name);
    }
    if (len < 0 || (size_t)len >= sizeof dr->path) {
        set_empty(d);
        save_bootdrv();
        return complete(FR_INVALID_NAME);
    }

    // BOOTDRV.CFG name: relative to the root if it fits, else as typed
    // (which only finds it again after a power-off if it is in the root).
    const char *stored = strlen(dr->path + 1) < NAME_LEN ? dr->path + 1 : name;
    size_t sl = strlen(stored);
    memset(dr->entry.name, 0, NAME_LEN);
    memcpy(dr->entry.name, stored, sl < NAME_LEN - 1 ? sl : NAME_LEN - 1);

    uint8_t status = try_mount(d);
    if (status >= STATUS_COMPLETE)
        set_empty(d);
    save_bootdrv();
    return status;
}

// CMD_IMG_UNMOUNT (*DOUT): latch = drive.
uint8_t sddos_unmount(unsigned drive)
{
    set_empty(drive & 3);
    save_bootdrv();
    return STATUS_OK;
}

uint8_t sddos_serialise(void)
{
    save_bootdrv();
    return STATUS_OK;
}

// CMD_GET_IMG_NAME: for each drive its name (empty if none), NUL ended.
uint8_t sddos_names(void)
{
    unsigned n = 0;
    for (unsigned d = 0; d < NUM_DRIVES; d++) {
        if (mounted(d)) {
            for (unsigned i = 0; i < NAME_LEN - 1 && drives[d].entry.name[i]; i++)
                regs_buf[n++] = drives[d].entry.name[i];
        }
        regs_buf[n++] = 0;
    }
    return STATUS_OK;
}

// CMD_READ_IMG_SEC / CMD_WRITE_IMG_SEC: the drive and sector were set by
// CMD_LOAD_PARAM; the data is the whole 256-byte buffer.
uint8_t sddos_sector(bool write)
{
    uint8_t d;
    uint32_t sector;
    regs_img_param(&d, &sector);
    if (!mounted(d))
        return STATUS_COMPLETE | ERROR_INVALID_DRIVE;
    if (write && (drives[d].entry.attr & AM_RDO))
        return STATUS_COMPLETE | ERROR_READ_ONLY;

    FRESULT fr = ensure_open(d);
    FIL *f = &drives[d].fil;
    if (fr == FR_OK)
        fr = f_lseek(f, (FSIZE_t)sector * SECTOR_SIZE);
    if (fr == FR_INVALID_OBJECT) {
        // FatFs remounted the card (after an error or a swap): reopen.
        drives[d].open = false;
        fr = ensure_open(d);
        if (fr == FR_OK)
            fr = f_lseek(f, (FSIZE_t)sector * SECTOR_SIZE);
    }
    if (fr != FR_OK)
        return complete(fr);

    UINT n;
    if (write) {
        fr = f_write(f, regs_buf, SECTOR_SIZE, &n);
        if (fr == FR_OK && n != SECTOR_SIZE)
            fr = FR_DENIED;             // disk full
        if (fr == FR_OK)
            fr = f_sync(f);
    } else {
        fr = f_read(f, regs_buf, SECTOR_SIZE, &n);
        if (fr == FR_OK && n < SECTOR_SIZE)
            memset(regs_buf + n, 0, SECTOR_SIZE - n);
    }
    return fr == FR_OK ? STATUS_OK : complete(fr);
}

// Before the card is remounted: every FIL becomes invalid. Writes are
// already synced; the images reopen on next use.
void sddos_close_all(void)
{
    for (unsigned d = 0; d < NUM_DRIVES; d++) {
        if (drives[d].open) {
            f_close(&drives[d].fil);
            drives[d].open = false;
        }
    }
}

void sddos_init(void)
{
    for (unsigned d = 0; d < NUM_DRIVES; d++)
        set_empty(d);
}

void sddos_print_status(void)
{
    printf("sddos:");
    for (unsigned d = 0; d < NUM_DRIVES; d++) {
        if (mounted(d))
            printf(" %u=%s%s", d, drives[d].path,
                   (drives[d].entry.attr & AM_RDO) ? " (ro)" : "");
        else
            printf(" %u=-", d);
    }
    printf("\n");
}
