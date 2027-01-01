// settings.c - settings kept across power-off in a littlefs filesystem at
// the top of the Pico's flash. Runs on core 0.
//
// Only the AtoMMC config byte (*CFG) so far. Core 1 answers CMD_SET_CFG_BYTE
// at once (it is a fast_cmd); settings_poll() notices the change and saves
// it, outside the Atom's timing.
//
// Flash writes stop XIP. That is safe while core 1 keeps running because
// the binary is copy_to_ram: nothing executes or reads from flash after
// boot. Core 1 is therefore not paused (multicore lockout would stop it
// answering the bus); only core 0's interrupts are off during each erase
// or program.

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/regs/addressmap.h"

#include "lfs.h"
#include "regs.h"
#include "settings.h"

#if !PICO_COPY_TO_RAM
#error "settings.c writes flash while core 1 runs: needs a copy_to_ram binary"
#endif

#define FS_BLOCKS       16                          // 64 KB
#define FS_SIZE         (FS_BLOCKS * FLASH_SECTOR_SIZE)
#define FS_OFFSET       (PICO_FLASH_SIZE_BYTES - FS_SIZE)
#define FS_READ_BASE    ((const uint8_t *)(XIP_NOCACHE_NOALLOC_BASE + FS_OFFSET))

#define SETTINGS_FILE   "settings"
#define SETTINGS_VER    1

typedef struct {
    uint8_t version;
    uint8_t cfg_byte;
} settings_t;

extern char __flash_binary_end;

static lfs_t lfs;
static bool fs_ok;
static uint8_t saved_cfg;
static uint32_t stat_saves;
static uint32_t stat_save_errors;

// Block device ------------------------------------------------------------

static int bd_read(const struct lfs_config *c, lfs_block_t block,
                   lfs_off_t off, void *buf, lfs_size_t size)
{
    // The uncached alias: no stale XIP cache lines after a program/erase.
    memcpy(buf, FS_READ_BASE + block * c->block_size + off, size);
    return LFS_ERR_OK;
}

static int bd_prog(const struct lfs_config *c, lfs_block_t block,
                   lfs_off_t off, const void *buf, lfs_size_t size)
{
    uint32_t ints = save_and_disable_interrupts();
    flash_range_program(FS_OFFSET + block * c->block_size + off, buf, size);
    restore_interrupts(ints);
    return LFS_ERR_OK;
}

static int bd_erase(const struct lfs_config *c, lfs_block_t block)
{
    uint32_t ints = save_and_disable_interrupts();
    flash_range_erase(FS_OFFSET + block * c->block_size, c->block_size);
    restore_interrupts(ints);
    return LFS_ERR_OK;
}

static int bd_sync(const struct lfs_config *c)
{
    (void)c;
    return LFS_ERR_OK;
}

static uint8_t read_buf[FLASH_PAGE_SIZE];
static uint8_t prog_buf[FLASH_PAGE_SIZE];
static uint8_t lookahead_buf[FS_BLOCKS / 8 < 8 ? 8 : FS_BLOCKS / 8];
static uint8_t file_buf[FLASH_PAGE_SIZE];

static const struct lfs_config lfs_cfg = {
    .read = bd_read,
    .prog = bd_prog,
    .erase = bd_erase,
    .sync = bd_sync,
    .read_size = 1,
    .prog_size = FLASH_PAGE_SIZE,
    .block_size = FLASH_SECTOR_SIZE,
    .block_count = FS_BLOCKS,
    .block_cycles = 500,
    .cache_size = FLASH_PAGE_SIZE,
    .lookahead_size = sizeof lookahead_buf,
    .read_buffer = read_buf,
    .prog_buffer = prog_buf,
    .lookahead_buffer = lookahead_buf,
};

static const struct lfs_file_config file_cfg = { .buffer = file_buf };

// -------------------------------------------------------------------------

static bool load(settings_t *s)
{
    lfs_file_t f;
    if (lfs_file_opencfg(&lfs, &f, SETTINGS_FILE, LFS_O_RDONLY, &file_cfg) < 0)
        return false;
    memset(s, 0, sizeof *s);
    lfs_ssize_t n = lfs_file_read(&lfs, &f, s, sizeof *s);
    lfs_file_close(&lfs, &f);
    return n >= 2 && s->version == SETTINGS_VER;
}

static bool save(const settings_t *s)
{
    lfs_file_t f;
    int err = lfs_file_opencfg(&lfs, &f, SETTINGS_FILE,
                               LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC,
                               &file_cfg);
    if (err < 0)
        return false;
    lfs_ssize_t n = lfs_file_write(&lfs, &f, s, sizeof *s);
    err = lfs_file_close(&lfs, &f);       // commits the new contents
    return n == (lfs_ssize_t)sizeof *s && err >= 0;
}

void settings_init(void)
{
    if ((uintptr_t)&__flash_binary_end - XIP_BASE > FS_OFFSET) {
        printf("settings: binary overlaps the settings area, not used\n");
        return;
    }

    int err = lfs_mount(&lfs, &lfs_cfg);
    if (err < 0) {
        // First boot (or corrupted): start an empty filesystem.
        printf("settings: formatting flash filesystem (%d)\n", err);
        err = lfs_format(&lfs, &lfs_cfg);
        if (err >= 0)
            err = lfs_mount(&lfs, &lfs_cfg);
    }
    if (err < 0) {
        printf("settings: flash filesystem failed (%d)\n", err);
        return;
    }
    fs_ok = true;

    settings_t s;
    if (load(&s)) {
        regs_set_cfg(s.cfg_byte);
        printf("settings: cfg %02X (from flash)\n", s.cfg_byte);
    } else {
        printf("settings: none saved, cfg %02X (default)\n", regs_cfg());
    }
    saved_cfg = regs_cfg();
}

void settings_poll(void)
{
    if (!fs_ok)
        return;
    uint8_t cfg = regs_cfg();
    if (cfg == saved_cfg)
        return;

    settings_t s = { .version = SETTINGS_VER, .cfg_byte = cfg };
    uint64_t t0 = time_us_64();
    if (save(&s)) {
        stat_saves++;
        printf("settings: cfg %02X saved (%llu ms)\n", cfg,
               (unsigned long long)((time_us_64() - t0) / 1000));
    } else {
        stat_save_errors++;
        printf("settings: saving cfg %02X failed\n", cfg);
    }
    saved_cfg = cfg;        // don't retry a failing save in a loop
}

void settings_print_status(void)
{
    if (!fs_ok) {
        printf("settings: no flash filesystem\n");
        return;
    }
    lfs_ssize_t used = lfs_fs_size(&lfs);
    printf("settings: cfg %02X saved, %lu saves, %lu failed, "
           "flash fs %ld of %d blocks used\n", saved_cfg,
           (unsigned long)stat_saves, (unsigned long)stat_save_errors,
           (long)used, FS_BLOCKS);
}
