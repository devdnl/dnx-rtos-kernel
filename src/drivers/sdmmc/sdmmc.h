/*==============================================================================
File    sdmmc.h

Author  Daniel Zorychta

Brief   SD/MMC Card Driver: common part and interface of low level drivers.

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

/*
 * Common part (sdmmc.c) implements the driver interface, configuration,
 * locking and error recovery. Low level driver (<arch>/sdmmc_lld.c) controls
 * the controller and the card on block level. Low level drivers:
 *   stm32fx: STM32F4/F7/H7 (ST HAL),
 *   posix:   simulator, card is the host disk selected by key host_disk.
 */

#ifndef _SDMMC_H_
#define _SDMMC_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "sdmmc_ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define SDMMC_BLOCK_SIZE 512

/*==============================================================================
  Exported object types
==============================================================================*/
/** driver instance (common part) */
typedef struct {
        u8_t major;            /*!< controller number */
        u8_t minor;            /*!< always 0 */
        kmtx_t *mtx;           /*!< access mutex */
        u64_t card_size;       /*!< card size in bytes (set by low level driver) */
        SDMMC_config_t config; /*!< configuration (validated by common part) */
        void *lld;             /*!< data of low level driver */
} SDMMC_t;

/*==============================================================================
  Exported functions (low level driver)
==============================================================================*/
/**
 * Initialize controller of instance (hdl->major). Return ENODEV if controller
 * does not exist.
 */
extern int _SDMMC_LLD__init(SDMMC_t *hdl);

/**
 * Set keys of configuration string specific for the low level driver (all
 * keys, not given: default value). Return EINVAL for incorrect value (nothing
 * is changed). Card is initialized later by _SDMMC_LLD__card_init().
 */
extern int _SDMMC_LLD__configure_str(SDMMC_t *hdl, const char *str);

/** Release controller of instance (card is deinitialized). */
extern void _SDMMC_LLD__release(SDMMC_t *hdl);

/**
 * Initialize card with configuration hdl->config (also again: card is
 * deinitialized first). Set hdl->card_size.
 */
extern int _SDMMC_LLD__card_init(SDMMC_t *hdl);

/** Deinitialize card (interface of current device type hdl->config.device_type). */
extern void _SDMMC_LLD__card_deinit(SDMMC_t *hdl);

/** Wait for card ready to transfer. */
extern int _SDMMC_LLD__wait_ready(SDMMC_t *hdl);

/** Read blocks (buffer meets requirements of _SDMMC_LLD__stat()). */
extern int _SDMMC_LLD__read(SDMMC_t *hdl, u8_t *dst, u32_t block, u32_t blocks);

/** Write blocks (buffer meets requirements of _SDMMC_LLD__stat()). */
extern int _SDMMC_LLD__write(SDMMC_t *hdl, const u8_t *src, u32_t block, u32_t blocks);

/** Set data buffer requirements (st_rdbufalign, st_wrbufalign, st_bufdma, st_bufregions). */
extern void _SDMMC_LLD__stat(SDMMC_t *hdl, struct vfs_dev_stat *stat);

#ifdef __cplusplus
}
#endif

#endif /* _SDMMC_H_ */
/*==============================================================================
  End of file
==============================================================================*/
