// storage.c - SD card + FatFs: mount, report, list (phase 3).

#include <stdio.h>

#include "pico/stdlib.h"

#include "ff.h"
#include "sd_card.h"
#include "storage.h"

static FATFS fatfs;
static bool mounted;

static const char *fr_name(FRESULT fr)
{
    static const char *const names[] = {
        "OK", "DISK_ERR", "INT_ERR", "NOT_READY", "NO_FILE", "NO_PATH",
        "INVALID_NAME", "DENIED", "EXIST", "INVALID_OBJECT",
        "WRITE_PROTECTED", "INVALID_DRIVE", "NOT_ENABLED", "NO_FILESYSTEM",
        "MKFS_ABORTED", "TIMEOUT", "LOCKED", "NOT_ENOUGH_CORE",
        "TOO_MANY_OPEN_FILES", "INVALID_PARAMETER",
    };
    return (unsigned)fr < count_of(names) ? names[fr] : "?";
}

static const char *card_name(uint8_t type)
{
    if (type & SD_CT_MMC)
        return "MMC";
    if (type & SD_CT_BLOCK)
        return "SDHC/SDXC";
    if (type & SD_CT_SD2)
        return "SD v2";
    if (type & SD_CT_SD1)
        return "SD v1";
    return "none";
}

static const char *fs_name(BYTE type)
{
    switch (type) {
    case FS_FAT12: return "FAT12";
    case FS_FAT16: return "FAT16";
    case FS_FAT32: return "FAT32";
    case FS_EXFAT: return "exFAT";
    default:       return "?";
    }
}

void storage_init(PIO pio)
{
    sd_init_hw(pio);
}

bool storage_mounted(void)
{
    return mounted;
}

bool storage_mount(bool verbose)
{
    if (mounted) {
        f_unmount("");
        mounted = false;
    }

    uint64_t t0 = time_us_64();
    FRESULT fr = f_mount(&fatfs, "", 1);    // 1 = mount now (inits the card)
    uint32_t ms = (uint32_t)((time_us_64() - t0) / 1000);

    uint8_t type = sd_card_type();
    if (!type) {
        printf("SD: no card (%s)\n", fr_name(fr));
        return false;
    }
    if (fr != FR_OK) {
        printf("SD: %s, mount failed: %s\n", card_name(type), fr_name(fr));
        return false;
    }
    mounted = true;
    if (!verbose)
        return true;
    uint32_t sectors = sd_sector_count();
    printf("SD: %s, %lu MB, SPI %lu kHz\n", card_name(type),
           (unsigned long)(sectors / 2048), (unsigned long)(sd_spi_hz() / 1000));
    printf("SD: %s, cluster %lu bytes, mounted in %lu ms\n",
           fs_name(fatfs.fs_type), (unsigned long)fatfs.csize * 512,
           (unsigned long)ms);
    return true;
}

void storage_list(const char *path)
{
    if (!mounted) {
        printf("SD: not mounted\n");
        return;
    }

    DIR dir;
    FILINFO fno;
    FRESULT fr = f_opendir(&dir, path);
    if (fr != FR_OK) {
        printf("SD: opendir %s failed: %s\n", path, fr_name(fr));
        return;
    }

    unsigned files = 0, dirs = 0;
    printf("Directory of %s\n", path);
    while ((fr = f_readdir(&dir, &fno)) == FR_OK && fno.fname[0]) {
        if (fno.fattrib & (AM_HID | AM_SYS))
            continue;
        if (fno.fattrib & AM_DIR) {
            printf("  %12s  %s/\n", "<DIR>", fno.fname);
            dirs++;
        } else {
            printf("  %12llu  %s\n", (unsigned long long)fno.fsize, fno.fname);
            files++;
        }
    }
    f_closedir(&dir);
    if (fr != FR_OK)
        printf("SD: readdir failed: %s\n", fr_name(fr));
    printf("%u files, %u directories\n", files, dirs);
}

static uint8_t test_buf[16384];

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, UINT n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}

static void print_small_file(const char *path)
{
    FIL f;
    UINT n;
    if (f_open(&f, path, FA_READ) != FR_OK) {
        printf("%s: not found\n", path);
        return;
    }
    FRESULT fr = f_read(&f, test_buf, 256, &n);
    f_close(&f);
    if (fr != FR_OK) {
        printf("%s: read failed: %s\n", path, fr_name(fr));
        return;
    }
    printf("%s (%u bytes):\n", path, n);
    for (UINT i = 0; i < n; i += 16) {
        printf("  %04X ", i);
        for (UINT j = i; j < i + 16; j++)
            printf(j < n ? " %02X" : "   ", test_buf[j]);
        printf("  ");
        for (UINT j = i; j < i + 16 && j < n; j++)
            putchar(test_buf[j] >= 32 && test_buf[j] < 127 ? test_buf[j] : '.');
        printf("\n");
    }
}

void storage_read_test(void)
{
    if (!mounted) {
        printf("SD: not mounted\n");
        return;
    }
    print_small_file("/BOOTDRV.CFG");
    print_small_file("/MENU");      // Atom BASIC: should contain readable text

    // Find the largest file in the root.
    DIR dir;
    FILINFO fno;
    char name[FF_MAX_LFN + 2] = "";     // "/" + name
    FSIZE_t best = 0;
    if (f_opendir(&dir, "/") == FR_OK) {
        while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
            if (!(fno.fattrib & AM_DIR) && fno.fsize > best) {
                best = fno.fsize;
                snprintf(name, sizeof name, "/%s", fno.fname);
            }
        }
        f_closedir(&dir);
    }
    if (!best) {
        printf("no files to read\n");
        return;
    }

    FIL f;
    FRESULT fr = f_open(&f, name, FA_READ);
    if (fr != FR_OK) {
        printf("%s: open failed: %s\n", name, fr_name(fr));
        return;
    }
    printf("reading %s (%llu bytes)...\n", name, (unsigned long long)best);
    uint64_t t0 = time_us_64();
    uint64_t total = 0;
    uint32_t crc = 0;
    UINT n;
    while ((fr = f_read(&f, test_buf, sizeof test_buf, &n)) == FR_OK && n) {
        crc = crc32_update(crc, test_buf, n);
        total += n;
    }
    uint64_t us = time_us_64() - t0;
    f_close(&f);
    if (fr != FR_OK)
        printf("read failed after %llu bytes: %s\n",
               (unsigned long long)total, fr_name(fr));
    printf("read %llu bytes in %llu ms: %llu KB/s, CRC32 %08lX\n",
           (unsigned long long)total, (unsigned long long)(us / 1000),
           (unsigned long long)(us ? total * 1000000 / us / 1024 : 0),
           (unsigned long)crc);
}

// Test pattern: a function of the byte offset, so misplaced sectors show up
// as well as corrupted bytes.
static void fill_pattern(uint8_t *buf, uint32_t offset, UINT n)
{
    for (UINT i = 0; i < n; i++) {
        uint32_t x = (offset + i) * 0x9E3779B1u;
        buf[i] = (uint8_t)((x >> 24) ^ ((offset + i) >> 9));
    }
}

#define WT_PATH     "/PICOMMC.TST"
#define WT_BULK     (1024u * 1024u)     // multi-sector writes
#define WT_TAIL     1000u               // partial-sector write at the end

void storage_write_test(void)
{
    if (!mounted) {
        printf("SD: not mounted\n");
        return;
    }

    FIL f;
    UINT n;
    FRESULT fr = f_open(&f, WT_PATH, FA_CREATE_ALWAYS | FA_WRITE);
    if (fr != FR_OK) {
        printf("%s: create failed: %s\n", WT_PATH, fr_name(fr));
        return;
    }

    const uint32_t total = WT_BULK + WT_TAIL;
    printf("writing %s (%lu bytes)...\n", WT_PATH, (unsigned long)total);
    uint64_t t0 = time_us_64();
    uint32_t done = 0;
    while (done < total && fr == FR_OK) {
        UINT chunk = total - done > sizeof test_buf ? sizeof test_buf
                                                    : total - done;
        if (done < WT_BULK && done + chunk > WT_BULK)
            chunk = WT_BULK - done;             // tail as its own write
        fill_pattern(test_buf, done, chunk);
        fr = f_write(&f, test_buf, chunk, &n);
        if (fr == FR_OK && n != chunk)
            fr = FR_DENIED;                     // disk full
        done += n;
    }
    FRESULT fr_close = f_close(&f);             // flushes and syncs
    uint64_t write_us = time_us_64() - t0;
    if (fr != FR_OK || fr_close != FR_OK) {
        printf("write failed after %lu bytes: %s / close %s\n",
               (unsigned long)done, fr_name(fr), fr_name(fr_close));
        f_unlink(WT_PATH);
        return;
    }
    printf("wrote %lu bytes in %llu ms: %llu KB/s\n", (unsigned long)done,
           (unsigned long long)(write_us / 1000),
           (unsigned long long)((uint64_t)done * 1000000 / write_us / 1024));

    FILINFO fno;
    if (f_stat(WT_PATH, &fno) != FR_OK || fno.fsize != total)
        printf("size check FAILED: directory says %llu bytes\n",
               (unsigned long long)fno.fsize);

    // Read back and compare.
    fr = f_open(&f, WT_PATH, FA_READ);
    if (fr != FR_OK) {
        printf("%s: reopen failed: %s\n", WT_PATH, fr_name(fr));
        return;
    }
    static uint8_t expect[1024];
    uint32_t checked = 0, bad = 0, first_bad = 0;
    t0 = time_us_64();
    while ((fr = f_read(&f, test_buf, sizeof test_buf, &n)) == FR_OK && n) {
        for (UINT i = 0; i < n; i += sizeof expect) {
            UINT m = n - i < sizeof expect ? n - i : sizeof expect;
            fill_pattern(expect, checked + i, m);
            for (UINT j = 0; j < m; j++) {
                if (test_buf[i + j] != expect[j]) {
                    if (!bad)
                        first_bad = checked + i + j;
                    bad++;
                }
            }
        }
        checked += n;
    }
    uint64_t read_us = time_us_64() - t0;
    f_close(&f);
    if (fr != FR_OK)
        printf("read back failed after %lu bytes: %s\n",
               (unsigned long)checked, fr_name(fr));
    printf("read back %lu bytes in %llu ms: %lu bad bytes",
           (unsigned long)checked, (unsigned long long)(read_us / 1000),
           (unsigned long)bad);
    if (bad)
        printf(" (first at offset %lu)", (unsigned long)first_bad);
    printf("\n");

    fr = f_unlink(WT_PATH);
    bool gone = f_stat(WT_PATH, &fno) == FR_NO_FILE;
    printf("deleted %s: %s%s\n", WT_PATH, fr_name(fr),
           gone ? "" : " (but it is still there!)");
    printf("write test %s\n",
           (!bad && checked == total && fr == FR_OK && gone) ? "PASSED"
                                                             : "FAILED");
}
