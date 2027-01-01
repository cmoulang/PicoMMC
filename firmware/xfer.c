// xfer.c - copy files between a PC and the SD card over the console UART.
// Used by tools/sdfile.py. Runs on core 0.
//
// Put ('u'): the PC sends "<path> <size>\n", the Pico answers "READY\n" or
// "ERR <reason>\n". Then the PC sends the data as lines of hex (up to 128
// digits); the Pico answers "." after each line has been written, so the
// UART's 32-byte receive FIFO never overflows. At the end: "OK <size>
// <crc32>\n". Any existing file is replaced.
//
// Get ('g'): the PC sends "<path>\n"; the Pico answers "SIZE <n>\n", hex
// lines of 64 bytes, then "END <crc32>\n".
//
// List ('l'): the PC sends "<path>\n"; the Pico answers one line per entry,
// "E <attr> <size> <yyyy-mm-dd> <hh:mm> <name>" (attr: FatFs attribute bits
// in hex, 10 = directory), then "END <files> <dirs>". Hidden and system
// entries are included; the PC decides what to show.
//
// Delete ('e'): the PC sends "<path>\n"; the Pico answers "OK" or
// "ERR <what> <code>". An empty directory can be deleted too. SDDOS images
// are closed first (they reopen when next used), so a mounted image is
// never deleted while open.
//
// Slow AtoMMC commands keep running (atommc_poll) while waiting for input.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"

#include "atommc.h"
#include "ff.h"
#include "health.h"
#include "sddos.h"
#include "xfer.h"

#define LINE_MAX        300
#define TIMEOUT_US      5000000

static uint8_t data[512];
static FIL f;                   // static: a FIL is ~560 bytes

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}

// Read one line (without the newline). False on timeout or overflow.
static bool read_line(char *buf, size_t size)
{
    size_t n = 0;
    uint64_t deadline = time_us_64() + TIMEOUT_US;
    while (time_us_64() < deadline) {
        int ch = getchar_timeout_us(100);
        if (ch < 0) {
            atommc_poll();
            health_feed();
            continue;
        }
        if (ch == '\r')
            continue;
        if (ch == '\n') {
            buf[n] = 0;
            return true;
        }
        if (n + 1 >= size)
            return false;
        buf[n++] = (char)ch;
        deadline = time_us_64() + TIMEOUT_US;
    }
    return false;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void xfer_put(void)
{
    char line[LINE_MAX];
    if (!read_line(line, sizeof line)) {
        printf("ERR no header\n");
        return;
    }
    char *space = strrchr(line, ' ');
    if (!space || space == line) {
        printf("ERR bad header\n");
        return;
    }
    *space = 0;
    const char *path = line;
    char *end;
    unsigned long size = strtoul(space + 1, &end, 10);
    if (*end) {
        printf("ERR bad size\n");
        return;
    }

    FRESULT fr = f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE);
    if (fr != FR_OK) {
        printf("ERR open %d\n", fr);
        return;
    }
    printf("READY\n");

    unsigned long done = 0;
    uint32_t crc = 0;
    const char *err = NULL;
    char hex[LINE_MAX];
    while (done < size && !err) {
        if (!read_line(hex, sizeof hex)) {
            err = "timeout";
            break;
        }
        size_t digits = strlen(hex);
        if (digits % 2 || digits / 2 > sizeof data || digits == 0) {
            err = "bad line";
            break;
        }
        size_t n = digits / 2;
        for (size_t i = 0; i < n; i++) {
            int hi = hex_digit(hex[2 * i]), lo = hex_digit(hex[2 * i + 1]);
            if (hi < 0 || lo < 0) {
                err = "bad hex";
                break;
            }
            data[i] = (uint8_t)(hi << 4 | lo);
        }
        if (err)
            break;
        if (done + n > size) {
            err = "too much data";
            break;
        }
        UINT w;
        if (f_write(&f, data, n, &w) != FR_OK || w != n) {
            err = "write failed";
            break;
        }
        crc = crc32_update(crc, data, n);
        done += n;
        printf(".\n");
    }
    fr = f_close(&f);
    if (!err && fr != FR_OK)
        err = "close failed";
    if (err) {
        f_unlink(path);
        printf("ERR %s after %lu bytes\n", err, done);
        return;
    }
    printf("OK %lu %08lX\n", done, (unsigned long)crc);
}

void xfer_list(void)
{
    char path[LINE_MAX];
    if (!read_line(path, sizeof path)) {
        printf("ERR no path\n");
        return;
    }
    static DIR dir;
    static FILINFO fno;             // static: LFN buffers make it ~600 bytes
    FRESULT fr = f_opendir(&dir, path[0] ? path : "/");
    if (fr != FR_OK) {
        printf("ERR open %d\n", fr);
        return;
    }
    unsigned files = 0, dirs = 0;
    while ((fr = f_readdir(&dir, &fno)) == FR_OK && fno.fname[0]) {
        printf("E %02X %llu %04u-%02u-%02u %02u:%02u %s\n", fno.fattrib,
               (unsigned long long)fno.fsize,
               1980u + (fno.fdate >> 9), (fno.fdate >> 5) & 15u,
               fno.fdate & 31u, fno.ftime >> 11, (fno.ftime >> 5) & 63u,
               fno.fname);
        if (fno.fattrib & AM_DIR)
            dirs++;
        else
            files++;
        health_feed();
    }
    f_closedir(&dir);
    if (fr != FR_OK)
        printf("ERR read %d\n", fr);
    else
        printf("END %u %u\n", files, dirs);
}

void xfer_delete(void)
{
    char path[LINE_MAX];
    if (!read_line(path, sizeof path) || !path[0]) {
        printf("ERR no path\n");
        return;
    }
    sddos_close_all();
    FRESULT fr = f_unlink(path);
    if (fr != FR_OK)
        printf("ERR delete %d\n", fr);
    else
        printf("OK\n");
}

void xfer_get(void)
{
    char path[LINE_MAX];
    if (!read_line(path, sizeof path)) {
        printf("ERR no path\n");
        return;
    }
    FRESULT fr = f_open(&f, path, FA_READ);
    if (fr != FR_OK) {
        printf("ERR open %d\n", fr);
        return;
    }
    printf("SIZE %lu\n", (unsigned long)f_size(&f));
    uint32_t crc = 0;
    UINT n;
    while ((fr = f_read(&f, data, 64, &n)) == FR_OK && n) {
        for (UINT i = 0; i < n; i++)
            printf("%02X", data[i]);
        printf("\n");
        health_feed();
        crc = crc32_update(crc, data, n);
    }
    f_close(&f);
    if (fr != FR_OK)
        printf("ERR read %d\n", fr);
    else
        printf("END %08lX\n", (unsigned long)crc);
}
