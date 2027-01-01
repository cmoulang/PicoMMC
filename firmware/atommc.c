// atommc.c - AtoMMC2 file and directory commands, run on core 0 (FatFs).
//
// PicoMMC's own implementation of the AtoMMC2 protocol. The behaviour
// (command codes, status values, buffer layouts) follows the AtoMMC2 ROM
// and, as a reference only, hoglet67/AtoMMC2Firmware; no code is taken
// from that firmware.
//
// SDDOS disk images are in sddos.c.
//
// Core 1 (regs.c) queues every slow command; atommc_poll() runs it and
// posts the status. Names arrive NUL-terminated in regs_buf; results that
// carry data are left in regs_buf for the ROM to read after INIT_READ.

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"

#include "atommc.h"
#include "ff.h"
#include "regs.h"
#include "sd_card.h"
#include "sddos.h"
#include "storage.h"

#define NUM_FILES       4       // 0 = *LOAD/*SAVE etc., 1-3 = random access
#define PATTERN_MAX     32

static FIL files[NUM_FILES];
static bool file_open[NUM_FILES];
static uint8_t file_attr[NUM_FILES];

static DIR dir;
static bool dir_open;
static char dir_pattern[PATTERN_MAX + 1];

static bool trace;
static uint32_t stat_jobs;
static uint32_t stat_errors;

static uint8_t complete(FRESULT fr)
{
    return STATUS_COMPLETE | ((unsigned)fr & ERROR_MASK);
}

// Copy the NUL-terminated name at regs_buf[offset] (always terminated).
static const char *buf_name(char *dst, size_t size, unsigned offset)
{
    size_t n = 0;
    while (offset + n < sizeof regs_buf && regs_buf[offset + n] &&
           n + 1 < size) {
        dst[n] = (char)regs_buf[offset + n];
        n++;
    }
    dst[n] = 0;
    return dst;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}

static uint32_t clip32(FSIZE_t v)
{
    return v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)v;
}

// '*' matches any run of characters, '?' any one; case is ignored, as FAT
// ignores it.
static bool wild_match(const char *pat, const char *s)
{
    const char *star = NULL, *resume = NULL;
    while (*s) {
        if (*pat == '*') {
            star = ++pat;
            resume = s;
        } else if (*pat && (*pat == '?' ||
                            toupper((unsigned char)*pat) ==
                            toupper((unsigned char)*s))) {
            pat++;
            s++;
        } else if (star) {
            pat = star;
            s = ++resume;
        } else {
            return false;
        }
    }
    while (*pat == '*')
        pat++;
    return !*pat;
}

// Directory ---------------------------------------------------------------

// The name is a directory, or a directory followed by a wildcard pattern
// ("MNU", "*.BAS", "GAMES/A*"). No pattern lists everything.
static uint8_t dir_open_cmd(void)
{
    char path[256];
    buf_name(path, sizeof path, 0);

    int wild = -1, slash = -1;
    for (int i = 0; path[i] && wild < 0; i++) {
        if (path[i] == '*' || path[i] == '?')
            wild = i;
        else if (path[i] == '/' || path[i] == '\\')
            slash = i;
    }
    if (wild < 0) {
        strcpy(dir_pattern, "*");
    } else {
        snprintf(dir_pattern, sizeof dir_pattern, "%s", path + slash + 1);
        if (slash > 0)
            path[slash] = 0;
        else if (slash == 0)
            path[1] = 0;            // pattern in the root: "/"
        else
            path[0] = 0;            // pattern in the current directory
    }

    if (dir_open)
        f_closedir(&dir);
    FRESULT fr = f_opendir(&dir, path);
    dir_open = fr == FR_OK;
    return dir_open ? STATUS_OK : complete(fr);
}

// Next matching entry: name (<name> for a directory), NUL, attribute byte,
// size (4 bytes, little-endian). 8.3 names are used where they exist, as
// the PIC firmware (no long names) shows them.
static uint8_t dir_read_cmd(void)
{
    if (!dir_open)
        return complete(FR_INVALID_OBJECT);

    FILINFO fno;
    for (;;) {
        FRESULT fr = f_readdir(&dir, &fno);
        if (fr != FR_OK || !fno.fname[0])
            return complete(fr);    // 0x40 alone = end of directory

        const char *name = fno.altname[0] ? fno.altname : fno.fname;
        if (!wild_match(dir_pattern, name))
            continue;

        bool is_dir = fno.fattrib & AM_DIR;
        unsigned n = 0;
        if (is_dir)
            regs_buf[n++] = '<';
        for (const char *p = name; *p && n < 240; p++)
            regs_buf[n++] = *p;
        if (is_dir)
            regs_buf[n++] = '>';
        regs_buf[n++] = 0;
        regs_buf[n++] = fno.fattrib;
        put_le32(&regs_buf[n], clip32(fno.fsize));
        return STATUS_OK;
    }
}

static uint8_t rmdir_cmd(void)
{
    char name[256];
    FILINFO fno;
    buf_name(name, sizeof name, 0);
    FRESULT fr = f_stat(name, &fno);
    if (fr == FR_OK && !(fno.fattrib & AM_DIR))
        return complete(FR_NO_PATH);    // a file: *RMDIR must not delete it
    return complete(fr == FR_OK ? f_unlink(name) : fr);
}

static uint8_t rename_cmd(void)
{
    char from[256], to[256];
    buf_name(from, sizeof from, 0);
    unsigned second = strlen(from) + 1;
    if (second >= sizeof regs_buf)
        return complete(FR_INVALID_NAME);
    buf_name(to, sizeof to, second);
    return complete(f_rename(from, to));
}

// Files -------------------------------------------------------------------

static void close_file(unsigned n)
{
    if (file_open[n]) {
        f_close(&files[n]);
        file_open[n] = false;
    }
}

// File 0 is the fixed file used by *LOAD, *SAVE, *EXEC etc. A request for
// any other file opens the first free one of 1-3 and returns its number.
// The name is left in the buffer (*DELETE opens a file, then deletes it).
static uint8_t open_cmd(unsigned file, BYTE mode)
{
    char name[256];
    buf_name(name, sizeof name, 0);

    unsigned n = 0;
    if (file == 0) {
        close_file(0);
    } else {
        for (n = 1; n < NUM_FILES && file_open[n]; n++)
            ;
        if (n == NUM_FILES)
            return complete(FR_TOO_MANY_OPEN_FILES);
    }

    FILINFO fno;
    uint8_t attr = f_stat(name, &fno) == FR_OK ? fno.fattrib : AM_ARC;
    FRESULT fr = f_open(&files[n], name, mode);
    if (fr != FR_OK)
        return complete(fr);
    file_open[n] = true;
    file_attr[n] = attr;
    return n ? STATUS_COMPLETE | FILENUM_OFFSET | n : STATUS_COMPLETE;
}

// Size, first sector, position (4 bytes each, little-endian), attributes.
static uint8_t getinfo_cmd(unsigned n)
{
    if (!file_open[n])
        return complete(FR_INVALID_OBJECT);
    FIL *f = &files[n];
    FATFS *fs = f->obj.fs;
    uint32_t sector = f->obj.sclust >= 2
        ? (uint32_t)((f->obj.sclust - 2) * fs->csize + fs->database) : 0;
    put_le32(&regs_buf[0], clip32(f_size(f)));
    put_le32(&regs_buf[4], sector);
    put_le32(&regs_buf[8], clip32(f_tell(f)));
    regs_buf[12] = file_attr[n] & 0x3F;
    return STATUS_OK;
}

static uint8_t seek_cmd(unsigned n)
{
    if (!file_open[n])
        return complete(FR_INVALID_OBJECT);
    uint32_t pos = regs_buf[0] | regs_buf[1] << 8 | regs_buf[2] << 16 |
                   (uint32_t)regs_buf[3] << 24;
    return complete(f_lseek(&files[n], pos));
}

// Count from the latch, 0 = 256.
static uint8_t read_cmd(unsigned n, unsigned count)
{
    if (!file_open[n])
        return complete(FR_INVALID_OBJECT);
    UINT got;
    FRESULT fr = f_read(&files[n], regs_buf, count ? count : 256, &got);
    if (fr == FR_OK && n > 0 && got != (count ? count : 256))
        return STATUS_EOF;          // random-access files report EOF
    return complete(fr);
}

static uint8_t write_cmd(unsigned n, unsigned count)
{
    if (!file_open[n])
        return complete(FR_INVALID_OBJECT);
    UINT put;
    FRESULT fr = f_write(&files[n], regs_buf, count ? count : 256, &put);
    if (fr == FR_OK && put != (count ? count : 256))
        fr = FR_DENIED;             // disk full
    return complete(fr);
}

// Card --------------------------------------------------------------------

void atommc_init(void)
{
    sddos_init();
}

// Flush and close everything the Atom had open.
static void close_all(void)
{
    for (unsigned n = 0; n < NUM_FILES; n++)
        close_file(n);
    sddos_close_all();
    if (dir_open) {
        f_closedir(&dir);
        dir_open = false;
    }
}

// On a real AtoMMC2 the Atom's reset also resets the PIC, so BREAK puts
// the current directory back to the root (checked on a real board). The
// ROM's CARD_TYPE that follows then remounts at the root.
void atommc_reset(void)
{
    close_all();
    if (storage_mounted())
        f_chdir("/");
}

bool atommc_mount(bool verbose)
{
    // Flush anything still open, keep the current directory if possible.
    close_all();
    char cwd[256] = "";
    if (storage_mounted() && f_getcwd(cwd, sizeof cwd) != FR_OK)
        cwd[0] = 0;

    bool ok = storage_mount(verbose);
    if (ok && cwd[0] && strcmp(cwd, "/") != 0)
        f_chdir(cwd);
    return ok;
}

// The ROM asks for the card type at every BREAK (and in *HELP). As on the
// PIC, this re-initialises the card, so a swapped card is picked up.
static uint8_t card_type_cmd(void)
{
    atommc_mount(trace);
    return sd_atommc_card_type();
}

// -------------------------------------------------------------------------

static uint8_t run_job(const regs_job_t *job, const char **what)
{
    unsigned n = job->file;
    switch (job->cmd) {
    case CMD_DIR_OPEN:        *what = "DIR_OPEN";   return dir_open_cmd();
    case CMD_DIR_READ:        *what = "DIR_READ";   return dir_read_cmd();
    case CMD_DIR_CWD: {
        char name[256];
        *what = "CWD";
        return complete(f_chdir(buf_name(name, sizeof name, 0)));
    }
    case CMD_DIR_MKDIR: {
        char name[256];
        *what = "MKDIR";
        return complete(f_mkdir(buf_name(name, sizeof name, 0)));
    }
    case CMD_DIR_RMDIR:       *what = "RMDIR";      return rmdir_cmd();
    case CMD_RENAME:          *what = "RENAME";     return rename_cmd();
    case CMD_FILE_CLOSE: {
        *what = "CLOSE";
        if (!file_open[n])
            return complete(FR_INVALID_OBJECT);
        FRESULT fr = f_close(&files[n]);
        file_open[n] = false;
        return complete(fr);
    }
    case CMD_FILE_OPEN_READ:
        *what = "OPEN_READ";
        return open_cmd(n, FA_OPEN_EXISTING | FA_READ);
    case CMD_FILE_OPEN_WRITE:
        *what = "OPEN_WRITE";
        return open_cmd(n, FA_CREATE_NEW | FA_WRITE);
    case CMD_FILE_OPEN_RAF:
        *what = "OPEN_RAF";
        return open_cmd(n, FA_OPEN_ALWAYS | FA_READ | FA_WRITE);
    case CMD_FILE_DELETE: {
        char name[256];
        *what = "DELETE";
        return complete(f_unlink(buf_name(name, sizeof name, 0)));
    }
    case CMD_FILE_GETINFO:    *what = "GETINFO";    return getinfo_cmd(n);
    case CMD_FILE_SEEK:       *what = "SEEK";       return seek_cmd(n);
    case CMD_READ_BYTES:      *what = "READ";       return read_cmd(n, job->latch);
    case CMD_WRITE_BYTES:     *what = "WRITE";      return write_cmd(n, job->latch);
    case CMD_GET_CARD_TYPE:   *what = "CARD_TYPE";  return card_type_cmd();
    case CMD_FILE_OPEN_IMG:   *what = "IMG_MOUNT";  return sddos_mount();
    case CMD_GET_IMG_NAME:    *what = "IMG_NAMES";  return sddos_names();
    case CMD_READ_IMG_SEC:    *what = "IMG_READ";   return sddos_sector(false);
    case CMD_WRITE_IMG_SEC:   *what = "IMG_WRITE";  return sddos_sector(true);
    case CMD_SER_IMG_INFO:    *what = "IMG_SAVE";   return sddos_serialise();
    case CMD_VALID_IMG_NAMES: *what = "IMG_VALID";  return sddos_validate();
    case CMD_IMG_UNMOUNT:
        *what = "IMG_UNMOUNT";
        return sddos_unmount(job->latch);
    default:
        // EXEC_PACKET (PIC EEPROM access), GETCWD etc.
        *what = "unsupported";
        return complete(FR_NOT_ENABLED);
    }
}

void atommc_poll(void)
{
    regs_job_t job;
    if (!regs_job_take(&job))
        return;

    const char *what = "?";
    uint8_t img_drive;
    uint32_t img_sector;
    regs_img_param(&img_drive, &img_sector);  // before the ROM sends the next
    // Names for the trace, copied while the buffer is still ours: once the
    // status is posted the ROM may already be sending the next name.
    char in_name[40] = "", out_name[40] = "";
    bool has_name = false;
    switch (job.cmd) {
    case CMD_DIR_OPEN: case CMD_DIR_CWD: case CMD_DIR_MKDIR:
    case CMD_DIR_RMDIR: case CMD_RENAME: case CMD_FILE_OPEN_READ:
    case CMD_FILE_OPEN_WRITE: case CMD_FILE_OPEN_RAF: case CMD_FILE_DELETE:
        if (trace)
            buf_name(in_name, sizeof in_name, 0);
        has_name = true;
        break;
    case CMD_FILE_OPEN_IMG:
        if (trace)
            buf_name(in_name, sizeof in_name, 1);
        break;
    default:
        break;
    }
    uint64_t t0 = trace ? time_us_64() : 0;
    uint8_t status = run_job(&job, &what);
    if (trace && job.cmd == CMD_DIR_READ)
        buf_name(out_name, sizeof out_name, 0);
    regs_job_done(&job, status);

    stat_jobs++;
    // 0x41-0x5F are errors; 0x60 is EOF, 0x61-0x63 file handles; a card
    // type (0-4) and SDDOS mount attributes are below 0x40.
    if (status > STATUS_COMPLETE && status < STATUS_EOF)
        stat_errors++;

    if (trace) {
        printf("atommc: %02X %-11s file %u latch %02X -> %02X (%llu us)",
               job.cmd, what, job.file, job.latch, status,
               (unsigned long long)(time_us_64() - t0));
        if (has_name)
            printf(" \"%s\"", in_name);
        else if (job.cmd == CMD_DIR_READ && status == STATUS_OK)
            printf(" \"%s\"", out_name);
        else if (job.cmd == CMD_FILE_OPEN_IMG)
            printf(" \"%s\"", in_name);
        else if (job.cmd == CMD_READ_IMG_SEC || job.cmd == CMD_WRITE_IMG_SEC)
            printf(" drive %u sector %lu", img_drive,
                   (unsigned long)img_sector);
        printf("\n");
    }
}

void atommc_set_trace(bool on) { trace = on; }
bool atommc_trace(void) { return trace; }

void atommc_print_status(void)
{
    unsigned open = 0;
    for (unsigned n = 0; n < NUM_FILES; n++)
        open += file_open[n];
    printf("atommc: %lu slow commands, %lu errors, %u files open, trace %s\n",
           (unsigned long)stat_jobs, (unsigned long)stat_errors, open,
           trace ? "on" : "off");
    sddos_print_status();
}

void atommc_clear_stats(void)
{
    stat_jobs = 0;
    stat_errors = 0;
}
