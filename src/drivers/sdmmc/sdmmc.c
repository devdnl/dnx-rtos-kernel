/*==============================================================================
File    sdmmc.c

Author  Daniel Zorychta

Brief   SD/MMC Card Driver (common part).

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

#pragma GCC optimize("O3")

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "sdmmc.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define MTX_TIMEOUT 25000

/* transfer attempts, the card is initialized again after REINIT_ATTEMPT */
#define TRANSFER_ATTEMPTS 5
#define REINIT_ATTEMPT    3

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int config_from_str(SDMMC_config_t *cfg, const char *str);
static int configure(SDMMC_t *hdl, const SDMMC_config_t *config);
static int card_initialize(SDMMC_t *hdl);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(SDMMC);

/*==============================================================================
  Exported object
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Initialize device.
 *
 * @param[out]          **device_handle        device allocated memory
 * @param[in ]            major                major device number
 * @param[in ]            minor                minor device number
 * @param[in ]            config               configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_INIT(SDMMC, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        if (minor != 0) {
                return ENODEV;
        }

        int err = sys_zalloc(sizeof(SDMMC_t), device_handle);
        if (err) {
                return err;
        }

        SDMMC_t *hdl = *device_handle;
        hdl->major = major;
        hdl->minor = minor;

        err = config_from_str(&hdl->config, config);
        if (!err) {
                err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &hdl->mtx);
        }

        if (!err) {
                err = _SDMMC_LLD__init(hdl);
                if (!err) {
                        err = _SDMMC_LLD__configure_str(hdl, config);
                        if (!err) {
                                err = card_initialize(hdl);
                        }

                        if (!err) {
                                return ESUCC;
                        }

                        _SDMMC_LLD__release(hdl);
                }

                sys_mutex_destroy(hdl->mtx);
        }

        sys_free(device_handle);

        return err;
}

//==============================================================================
/**
 * @brief Release device.
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_RELEASE(SDMMC, void *device_handle)
{
        SDMMC_t *hdl = device_handle;
        kmtx_t *mtx = hdl->mtx;

        int err = sys_mutex_lock(mtx, MTX_TIMEOUT);
        if (!err) {
                hdl->mtx = NULL;
                sys_sleep_ms(MTX_TIMEOUT + 500);

                _SDMMC_LLD__release(hdl);

                sys_mutex_unlock(mtx);
                sys_mutex_destroy(mtx);
                sys_free(&device_handle);
        }

        return err;
}

//==============================================================================
/**
 * @brief Open device.
 *
 * @param[in ] device_handle     device allocated memory
 * @param[in ] flags             file operation flags (O_RDONLY, O_WRONLY, O_RDWR)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_OPEN(SDMMC, void *device_handle, u32_t flags)
{
        UNUSED_ARG2(device_handle, flags);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Close device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           force                  device force close (true)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_CLOSE(SDMMC, void *device_handle, bool force)
{
        UNUSED_ARG2(device_handle, force);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Write data to device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]          *src                    data source
 * @param[in ]           count                  number of bytes to write
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *wrcnt                  number of written bytes
 * @param[in ]           mode                   write mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_WRITE(SDMMC, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG1(mode);

        SDMMC_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mtx, MTX_TIMEOUT);
        if (err) {
                return err;
        }

        u32_t block_address = *fpos / SDMMC_BLOCK_SIZE;
        u32_t blocks = count / SDMMC_BLOCK_SIZE;

        for (int i = 0; i < TRANSFER_ATTEMPTS; i++) {

                err = _SDMMC_LLD__wait_ready(hdl);
                if (err) {
                        dev_dbg(hdl, "card busy at write transfer");

                        if (i >= REINIT_ATTEMPT) {
                                card_initialize(hdl);
                        }

                        continue;
                }

                err = _SDMMC_LLD__write(hdl, src, block_address, blocks);
                if (!err) {
                        *wrcnt += count;
                        break;

                } else {
                        dev_dbg(hdl, "write error %d at block %u", err, block_address);

                        if (i >= REINIT_ATTEMPT) {
                                card_initialize(hdl);
                        }
                }
        }

        sys_mutex_unlock(hdl->mtx);

        return err;
}

//==============================================================================
/**
 * @brief Read data from device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *dst                    data destination
 * @param[in ]           count                  number of bytes to read
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *rdcnt                  number of read bytes
 * @param[in ]           mode                   read mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_READ(SDMMC, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        SDMMC_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mtx, MTX_TIMEOUT);
        if (err) {
                return err;
        }

        u32_t block_address = *fpos / SDMMC_BLOCK_SIZE;
        u32_t blocks = count / SDMMC_BLOCK_SIZE;

        for (int i = 0; i < TRANSFER_ATTEMPTS; i++) {

                err = _SDMMC_LLD__wait_ready(hdl);
                if (err) {
                        dev_dbg(hdl, "card busy at read transfer");

                        if (i >= REINIT_ATTEMPT) {
                                card_initialize(hdl);
                        }

                        continue;
                }

                err = _SDMMC_LLD__read(hdl, dst, block_address, blocks);
                if (!err) {
                        *rdcnt += count;
                        break;

                } else {
                        dev_dbg(hdl, "read error %d at block %u", err, block_address);

                        if (i >= REINIT_ATTEMPT) {
                                card_initialize(hdl);
                        }
                }
        }

        sys_mutex_unlock(hdl->mtx);

        return err;
}

//==============================================================================
/**
 * @brief IO control.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_IOCTL(SDMMC, void *device_handle, int request, void *arg)
{
        SDMMC_t *hdl = device_handle;

        int err = EBADRQC;

        switch (request) {
        case IOCTL_SDMMC__CONFIGURE:
                err = arg ? configure(hdl, arg) : EINVAL;
                break;

        case IOCTL_SDMMC__CONFIGURE_STR: {
                SDMMC_config_t cfg;
                err = arg ? config_from_str(&cfg, arg) : EINVAL;
                if (!err) {
                        err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
                        if (!err) {
                                err = _SDMMC_LLD__configure_str(hdl, arg);
                                if (!err) {
                                        err = configure(hdl, &cfg);
                                }

                                sys_mutex_unlock(hdl->mtx);
                        }
                }
                break;
        }

        case IOCTL_SDMMC__INITIALIZE_CARD:
                err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
                if (!err) {
                        err = card_initialize(hdl);
                        sys_mutex_unlock(hdl->mtx);
                }
                break;

        default:
                return EBADRQC;
        }

        return err;
}

//==============================================================================
/**
 * @brief Flush device.
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_FLUSH(SDMMC, void *device_handle)
{
        UNUSED_ARG1(device_handle);

        return ESUCC;
}

//==============================================================================
/**
 * @brief Device information.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *device_stat            device status
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_STAT(SDMMC, void *device_handle, struct vfs_dev_stat *device_stat)
{
        SDMMC_t *hdl = device_handle;

        device_stat->st_size = hdl->card_size;
        device_stat->st_blksize = SDMMC_BLOCK_SIZE;

        /* data buffer requirements (bounce buffers are used by the kernel) */
        _SDMMC_LLD__stat(hdl, device_stat);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function converts configuration string to configuration
 *         (section "Configuration string" of sdmmc_ioctl.h).
 *
 * @param  cfg          configuration (output)
 * @param  str          configuration string (NULL: default configuration)
 *
 * @return One of errno value.
 */
//==============================================================================
static int config_from_str(SDMMC_config_t *cfg, const char *str)
{
        static const char *const TYPE[] = {"sd", "mmc"};
        static const char *const EDGE[] = {"rising", "falling"};
        static const char *const BUS[] = {"1", "4", "8"};
        static const char *const SPEED[] = {"default", "auto", "high", "mmc_ddr", "sd_ultra"};

        int type = sys_opt_get_enum(str, "device_type", TYPE, ARRAY_SIZE(TYPE), SDMMC_DEVICE_TYPE__SD);
        int edge = sys_opt_get_enum(str, "clock_edge", EDGE, ARRAY_SIZE(EDGE), SDMMC_CLOCK_EDGE__RISING);
        int bus = sys_opt_get_enum(str, "bus_wide", BUS, ARRAY_SIZE(BUS), SDMMC_BUS_WIDE__1BIT);
        int speed = sys_opt_get_enum(str, "speed_mode", SPEED, ARRAY_SIZE(SPEED), SDMMC_SPEED_MODE__DEFAULT);

        if ((type < 0) || (edge < 0) || (bus < 0) || (speed < 0)) {
                return EINVAL;
        }

        cfg->device_type = type;
        cfg->clock_edge = edge;
        cfg->bus_wide = bus;
        cfg->speed_mode = speed;
        cfg->card_timeout = sys_opt_get_int(str, "card_timeout", 500);
        cfg->clock_div = sys_opt_get_int(str, "clock_div", 1);
        cfg->clock_power_save = sys_opt_get_bool(str, "clock_power_save", false);
        cfg->hardware_flow_ctrl = sys_opt_get_bool(str, "hw_flow_ctrl", false);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function sets new configuration and initializes card again.
 *
 * @param  hdl          device handle
 * @param  config       configuration
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int configure(SDMMC_t *hdl, const SDMMC_config_t *config)
{
        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                if (config->device_type != hdl->config.device_type) {
                        _SDMMC_LLD__card_deinit(hdl);
                }

                hdl->config = *config;
                err = card_initialize(hdl);

                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Card initialization: validation of configuration and initialization
 *         by low level driver.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int card_initialize(SDMMC_t *hdl)
{
        if (hdl->config.device_type > SDMMC_DEVICE_TYPE__MMC) {
                dev_dbg(hdl, "device type out of range!");
                return EINVAL;
        }

        if (hdl->config.clock_edge > SDMMC_CLOCK_EDGE__FALLING) {
                dev_dbg(hdl, "clock edge out of range!");
                return EINVAL;
        }

        if (hdl->config.bus_wide > SDMMC_BUS_WIDE__8BIT) {
                dev_dbg(hdl, "bus wide out of range!");
                return EINVAL;
        }

        if (hdl->config.speed_mode > SDMMC_SPEED_MODE__SD_ULTRA) {
                dev_dbg(hdl, "speed mode out of range!");
                return EINVAL;
        }

        if ((hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) and
                (hdl->config.speed_mode == SDMMC_SPEED_MODE__MMC_DDR)) {
                dev_dbg(hdl, "DDR is not supported in SD mode!");
                return EINVAL;
        }

        if ((hdl->config.device_type == SDMMC_DEVICE_TYPE__MMC) and
                (hdl->config.speed_mode == SDMMC_SPEED_MODE__SD_ULTRA)) {
                dev_dbg(hdl, "ultra speed is not supported in MMC mode!");
                return EINVAL;
        }

        if ((hdl->config.device_type == SDMMC_DEVICE_TYPE__SD) and (hdl->config.bus_wide > SDMMC_BUS_WIDE__4BIT)) {
                dev_dbg(hdl, "set SD bus to 4 bits!");
                hdl->config.bus_wide = SDMMC_BUS_WIDE__4BIT;
        }

        if (hdl->config.clock_div == 0) {
                dev_dbg(hdl, "set clock divider to 1.");
                hdl->config.clock_div = 1;
        }

        if (hdl->config.clock_div > 256) {
                dev_dbg(hdl, "limited clock divider to 256.");
                hdl->config.clock_div = 256;
        }

        return _SDMMC_LLD__card_init(hdl);
}

/*==============================================================================
  End of file
==============================================================================*/
