/*==============================================================================
File    sdmmc_lld.c

Author  Daniel Zorychta

Brief   SD/MMC Card Driver: low level driver of simulator (card is a host disk).

        Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

        This program is free software; you can redistribute it and/or modify
        it under the terms of the GNU General Public License version 2 as
        published by the Free Software Foundation.

        The dnx RTOS is distributed in the hope that it will be useful,
        but WITHOUT ANY WARRANTY; without even the implied warranty of
        MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
        GNU General Public License for more details.

        Programs using the kernel by system calls are not covered by the license,
        drivers and file systems of drvset partition: exception, see the license
        file: LICENSES/LicenseRef-dnx-RTOS.txt.

==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "../sdmmc.h"
#include "posix/host/host.h"

/*==============================================================================
  Local macros
==============================================================================*/
/* card is the host disk selected by key host_disk (simulator option --disk) */
#define NO_DISK -1

/*==============================================================================
  Local object types
==============================================================================*/
/** data of low level driver */
typedef struct {
        int disk;       /*!< host disk number (NO_DISK: card not inserted) */
        bool card;      /*!< card initialized (host disk open) */
        bool read_only; /*!< read only file */
} lld_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(SDMMC);

static const u8_t BUS_WIDE_BITS[] = {
        [SDMMC_BUS_WIDE__1BIT] = 1,
        [SDMMC_BUS_WIDE__4BIT] = 4,
        [SDMMC_BUS_WIDE__8BIT] = 8,
};

/*==============================================================================
  Exported object
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Initialize controller of instance.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__init(SDMMC_t *hdl)
{
        lld_t *lld;
        int err = sys_zalloc(sizeof(*lld), cast(void **, &lld));
        if (!err) {
                lld->disk = NO_DISK;
                hdl->lld = lld;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Set keys of configuration string specific for low level driver:
 *         host_disk (card is not inserted if not given).
 *
 * @param  hdl          device handle
 * @param  str          configuration string
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__configure_str(SDMMC_t *hdl, const char *str)
{
        lld_t *lld = hdl->lld;

        int disk = sys_opt_get_int(str, "host_disk", NO_DISK);
        if ((disk < NO_DISK) or (disk >= _HOST_DISK_COUNT)) {
                return EINVAL;
        }

        if (disk != lld->disk) {
                _SDMMC_LLD__card_deinit(hdl);
                lld->disk = disk;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Release controller of instance.
 *
 * @param  hdl          device handle
 */
//==============================================================================
void _SDMMC_LLD__release(SDMMC_t *hdl)
{
        _SDMMC_LLD__card_deinit(hdl);
        sys_free(&hdl->lld);
}

//==============================================================================
/**
 * @brief  Card deinitialization.
 *
 * @param  hdl          device handle
 */
//==============================================================================
void _SDMMC_LLD__card_deinit(SDMMC_t *hdl)
{
        lld_t *lld = hdl->lld;

        if (lld->card) {
                _host_disk_close(lld->disk);
                lld->card = false;
        }
}

//==============================================================================
/**
 * @brief  Card initialization (host disk is the card).
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__card_init(SDMMC_t *hdl)
{
        lld_t *lld = hdl->lld;

        _SDMMC_LLD__card_deinit(hdl);

        u64_t size = 0;
        bool read_only = false;

        if (lld->disk == NO_DISK) {
                dev_dbg(hdl, "card not inserted (no host_disk in configuration)");
                return ENODEV;
        }

        if (_host_disk_open(lld->disk, &size, &read_only) != 0) {
                dev_dbg(hdl, "card not inserted (host disk %d not connected by --disk or used)", lld->disk);
                return ENODEV;
        }

        if ((size == 0) or (size % SDMMC_BLOCK_SIZE)) {
                dev_dbg(hdl, "card size is not a multiple of %u bytes", SDMMC_BLOCK_SIZE);
                _host_disk_close(lld->disk);
                return EIO;
        }

        lld->card = true;
        lld->read_only = read_only;
        hdl->card_size = size;

        dev_dbg(hdl, "using %s in simulated mode, %u-bit bus",
                hdl->config.device_type == SDMMC_DEVICE_TYPE__SD ? "SD" : "MMC", BUS_WIDE_BITS[hdl->config.bus_wide]);

        dev_dbg(hdl, "%u %u-byte logical blocks%s", cast(u32_t, size / SDMMC_BLOCK_SIZE), SDMMC_BLOCK_SIZE,
                read_only ? " (read only)" : "");

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Wait for card to be ready.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__wait_ready(SDMMC_t *hdl)
{
        lld_t *lld = hdl->lld;
        return lld->card ? ESUCC : ENODEV;
}

//==============================================================================
/**
 * @brief  Read blocks.
 *
 * @param  hdl                  device handle
 * @param  dst                  destination buffer
 * @param  block                block address
 * @param  blocks               number of blocks
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__read(SDMMC_t *hdl, u8_t *dst, u32_t block, u32_t blocks)
{
        lld_t *lld = hdl->lld;

        if (!lld->card) {
                return ENODEV;
        }

        u64_t offset = cast(u64_t, block) * SDMMC_BLOCK_SIZE;
        size_t len = cast(size_t, blocks) * SDMMC_BLOCK_SIZE;

        if ((offset + len) > hdl->card_size) {
                return ESPIPE;
        }

        return (_host_disk_read(lld->disk, offset, dst, len) == cast(int, len)) ? ESUCC : EIO;
}

//==============================================================================
/**
 * @brief  Write blocks.
 *
 * @param  hdl                  device handle
 * @param  src                  source buffer
 * @param  block                block address
 * @param  blocks               number of blocks
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _SDMMC_LLD__write(SDMMC_t *hdl, const u8_t *src, u32_t block, u32_t blocks)
{
        lld_t *lld = hdl->lld;

        if (!lld->card) {
                return ENODEV;
        }

        if (lld->read_only) {
                return EROFS;
        }

        u64_t offset = cast(u64_t, block) * SDMMC_BLOCK_SIZE;
        size_t len = cast(size_t, blocks) * SDMMC_BLOCK_SIZE;

        if ((offset + len) > hdl->card_size) {
                return ESPIPE;
        }

        return (_host_disk_write(lld->disk, offset, src, len) == cast(int, len)) ? ESUCC : EIO;
}

//==============================================================================
/**
 * @brief  Data buffer requirements (none in simulator).
 *
 * @param  hdl                  device handle
 * @param  stat                 device status
 */
//==============================================================================
void _SDMMC_LLD__stat(SDMMC_t *hdl, struct vfs_dev_stat *stat)
{
        UNUSED_ARG2(hdl, stat);
}

/*==============================================================================
  End of file
==============================================================================*/
