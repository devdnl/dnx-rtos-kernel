/*==============================================================================
File    spi.c

Author  Daniel Zorychta

Brief   SPI driver.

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
#include "spi.h"
#include "spi_ioctl.h"
#include "gpio_ddi.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define DEV_LOCK_TIMEOUT _WAIT_FOREVER_MS

/*==============================================================================
  Local object types
==============================================================================*/
MODULE_NAME(SPI);

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void release_resources(u8_t major);
static void slave_select(struct SPI_slave *hdl);
static void slave_deselect(struct SPI_slave *hdl);
static int bus_lock(struct SPI_slave *hdl, bool *RAW_mode);
static int configure_str(struct SPI_slave *hdl, const char *str);

/*==============================================================================
  Local objects
==============================================================================*/
/* default SPI config */
static const SPI_config_t SPI_DEFAULT_CFG = {
        .clk_divider = _SPI_DEFAULT_CFG_CLK_DIVIDER,
        .mode = _SPI_DEFAULT_CFG_MODE,
        .msb_first = _SPI_DEFAULT_CFG_MSB_FIRST,
        .CS_port_idx = 255, // CS deactivated
        .CS_pin_idx = 255,  // CS deactivated
        .CS_reverse = false,
};

/* pointers to memory of specified device */
struct SPI *_SPI[_NUMBER_OF_SPI_PERIPHERALS];

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Initialize device
 *
 * @param[out]          **device_handle        device allocated memory
 * @param[in ]            major                major device number
 * @param[in ]            minor                minor device number
 * @param[in ]            config               configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_INIT(SPI, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        UNUSED_ARG1(minor);

        int err = ENXIO;

        if (major >= _NUMBER_OF_SPI_PERIPHERALS) {
                return err;
        }

        /* initialize SPI peripheral */
        if (_SPI[major] == NULL) {
                err = sys_zalloc(sizeof(struct SPI), cast(void **, &_SPI[major]));
                if (err) {
                        goto finish;
                }

                err = sys_semaphore_create(1, 0, &_SPI[major]->wait_irq_sem);
                if (err) {
                        goto finish;
                }

                err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &_SPI[major]->periph_protect_mtx);
                if (err) {
                        goto finish;
                }

                err = _SPI_LLD__turn_on(major);
                if (err) {
                        goto finish;
                }
        }

        /* create SPI slave instance */
        err = sys_zalloc(sizeof(struct SPI_slave), device_handle);
        if (!err) {
                struct SPI_slave *hdl = *device_handle;
                hdl->config = SPI_DEFAULT_CFG;
                hdl->major = major;
                hdl->minor = minor;

                drv_unlock(&hdl->lock, true);

                _SPI[major]->slave_count++;

                if (config) {
                        err = configure_str(hdl, config);
                        if (err) {
                                _SPI[major]->slave_count--;
                                sys_free(device_handle);
                        }
                }
        }

finish:
        if (err) {
                release_resources(major);
        }

        return err;
}

//==============================================================================
/**
 * @brief Release device
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_RELEASE(SPI, void *device_handle)
{
        struct SPI_slave *hdl = device_handle;

        int err = drv_lock(&hdl->lock);
        if (!err) {
                _SPI[hdl->major]->slave_count--;
                release_resources(hdl->major);
                sys_free(&device_handle);
        }

        return err;
}

//==============================================================================
/**
 * @brief Open device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           flags                  file operation flags (O_RDONLY, O_WRONLY,
 * O_RDWR)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_OPEN(SPI, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        struct SPI_slave *hdl = device_handle;

        return drv_lock(&hdl->lock);
}

//==============================================================================
/**
 * @brief Close device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           force                  device force close (true)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_CLOSE(SPI, void *device_handle, bool force)
{
        struct SPI_slave *hdl = device_handle;

        return drv_unlock(&hdl->lock, force);
}

//==============================================================================
/**
 * @brief Write data to device. Function does not check that current task is
 *        allowed to write. This is filtered by the open() function. This design
 *        helps to handle other modules that uses directly files to transfer
 *        data. This allows modules to access file from other tasks
 *        (application tasks that not opened SPI file).
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]          *src                    data source
 * @param[in ]           count                  number of bytes to write
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *wrcnt                  number of written bytes
 * @param[in ]           mode                   write mode
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_WRITE(SPI, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        struct SPI_slave *hdl = device_handle;

        bool RAW_mode = false;
        int err = bus_lock(hdl, &RAW_mode);
        if (!err) {
                if (not RAW_mode) {
                        slave_deselect(hdl);
                        _SPI_LLD__apply_config(hdl);
                        slave_select(hdl);
                }

                err = _SPI_LLD__transceive(hdl, src, NULL, count);
                if (!err) {
                        *wrcnt = count;
                }

                if (not RAW_mode) {
                        slave_deselect(hdl);
                }

                sys_mutex_unlock(_SPI[hdl->major]->periph_protect_mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief Read data from device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *dst                    data destination
 * @param[in ]           count                  number of bytes to read
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *rdcnt                  number of read bytes
 * @param[in ]           mode                   read mode
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_READ(SPI, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        struct SPI_slave *hdl = device_handle;

        bool RAW_mode = false;
        int err = bus_lock(hdl, &RAW_mode);
        if (!err) {
                if (not RAW_mode) {
                        slave_deselect(hdl);
                        _SPI_LLD__apply_config(hdl);
                        slave_select(hdl);
                }

                err = _SPI_LLD__transceive(hdl, NULL, dst, count);
                if (!err) {
                        *rdcnt = count;
                }

                if (not RAW_mode) {
                        slave_deselect(hdl);
                }

                sys_mutex_unlock(_SPI[hdl->major]->periph_protect_mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief IO control.  Function does not check that current task is
 *        allowed to write. This is filtered by the open() function. This design
 *        helps to handle other modules that uses directly files to transfer
 *        data. This allows modules to access file from other tasks
 *        (application tasks that not opened SPI file).
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_IOCTL(SPI, void *device_handle, int request, void *arg)
{
        struct SPI_slave *hdl = device_handle;
        int err = EIO;

        switch (request) {
        case IOCTL_SPI__SET_CONFIGURATION:
                if (arg) {
                        hdl->config = *cast(SPI_config_t *, arg);
                        slave_deselect(hdl);
                        err = ESUCC;
                } else {
                        err = EINVAL;
                }
                break;

        case IOCTL_SPI__CONFIGURE_STR:
                err = configure_str(hdl, arg);
                break;

        case IOCTL_SPI__GET_CONFIGURATION:
                if (arg) {
                        *cast(SPI_config_t *, arg) = hdl->config;
                        err = ESUCC;
                } else {
                        err = EINVAL;
                }
                break;

        case IOCTL_SPI__SELECT:
                err = sys_mutex_lock(_SPI[hdl->major]->periph_protect_mtx, DEV_LOCK_TIMEOUT);
                if (!err) {
                        err = drv_lock(&_SPI[hdl->major]->RAW_mode);
                        if (!err) {
                                _SPI_LLD__apply_config(hdl);
                                slave_deselect(hdl);
                                slave_select(hdl);
                        }

                        sys_mutex_unlock(_SPI[hdl->major]->periph_protect_mtx);
                } else {
                        err = EBUSY;
                }
                break;

        case IOCTL_SPI__DESELECT:
                err = sys_mutex_lock(_SPI[hdl->major]->periph_protect_mtx, DEV_LOCK_TIMEOUT);
                if (!err) {
                        err = drv_unlock(&_SPI[hdl->major]->RAW_mode, false);
                        if (!err) {
                                slave_deselect(hdl);
                                _SPI_LLD__halt(hdl->major);
                        }

                        sys_mutex_unlock(_SPI[hdl->major]->periph_protect_mtx);
                } else {
                        err = EBUSY;
                }
                break;

        case IOCTL_SPI__TRANSCEIVE:
                if (not arg) {
                        err = EINVAL;
                        break;
                }

                SPI_transceive_t *tr = arg;
                if (not tr->count) {
                        err = EINVAL;
                        break;
                }

                bool RAW_mode = false;
                err = bus_lock(hdl, &RAW_mode);
                if (!err) {
                        if (not RAW_mode) {
                                slave_deselect(hdl);
                                _SPI_LLD__apply_config(hdl);
                                slave_select(hdl);
                        }

                        for (SPI_transceive_t *t = tr; !err && t && t->count; t = t->next) {

                                if (not RAW_mode) {
                                        slave_select(hdl);
                                }

                                err = _SPI_LLD__transceive(hdl, t->tx_buffer, t->rx_buffer, t->count);

                                if (not RAW_mode && t->separated) {
                                        slave_deselect(hdl);
                                }
                        }

                        if (not RAW_mode) {
                                slave_deselect(hdl);
                        }

                        sys_mutex_unlock(_SPI[hdl->major]->periph_protect_mtx);
                }
                break;

        case IOCTL_SPI__TRANSMIT_NO_SELECT:
                if (arg) {
                        const u8_t *byte = arg;

                        err = sys_mutex_lock(_SPI[hdl->major]->periph_protect_mtx, DEV_LOCK_TIMEOUT);
                        if (!err) {
                                slave_deselect(hdl);
                                _SPI_LLD__apply_config(hdl);
                                err = _SPI_LLD__transceive(hdl, byte, NULL, 1);
                                sys_mutex_unlock(_SPI[hdl->major]->periph_protect_mtx);
                        } else {
                                err = EBUSY;
                        }
                } else {
                        err = EINVAL;
                }
                break;

        default:
                err = EBADRQC;
                break;
        }

        return err;
}

//==============================================================================
/**
 * @brief Flush device
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_FLUSH(SPI, void *device_handle)
{
        UNUSED_ARG1(device_handle);

        return ESUCC;
}

//==============================================================================
/**
 * @brief Device information
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *device_stat            device status
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_STAT(SPI, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);

        device_stat->st_size = 0;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Release allocated resources
 * @param  major        SPI major number
 * @return None
 */
//==============================================================================
static void release_resources(u8_t major)
{
        if (_SPI[major] && _SPI[major]->slave_count == 0) {
                if (_SPI[major]->wait_irq_sem) {
                        sys_semaphore_destroy(_SPI[major]->wait_irq_sem);
                        _SPI[major]->wait_irq_sem = NULL;
                }

                if (_SPI[major]->periph_protect_mtx) {
                        sys_mutex_destroy(_SPI[major]->periph_protect_mtx);
                        _SPI[major]->periph_protect_mtx = NULL;
                }

                _SPI_LLD__turn_off(major);

                sys_free(cast(void **, &_SPI[major]));
        }
}

//==============================================================================
/**
 * @brief  Lock peripheral for transfer of device. When other device uses the
 *         bus in RAW mode (IOCTL_SPI__SELECT), the function waits for its end.
 *         The RAW mode is checked with locked peripheral: other device cannot
 *         select its slave between the check and the transfer.
 *
 * @param  hdl          device handle
 * @param  RAW_mode     true: device is the owner of RAW mode (slave is selected),
 *                      false: device selects its slave for the transfer
 *
 * @return One of errno value (errno.h), peripheral is locked on success.
 */
//==============================================================================
static int bus_lock(struct SPI_slave *hdl, bool *RAW_mode)
{
        clock_t tref = sys_get_uptime_ms();

        for (;;) {
                int err = sys_mutex_lock(_SPI[hdl->major]->periph_protect_mtx, DEV_LOCK_TIMEOUT);
                if (err) {
                        return EBUSY;
                }

                if (not drv_is_locked(&_SPI[hdl->major]->RAW_mode)) {
                        *RAW_mode = false;
                        return ESUCC;
                }

                if (drv_check_access(&_SPI[hdl->major]->RAW_mode) == ESUCC) {
                        *RAW_mode = true;
                        return ESUCC;
                }

                sys_mutex_unlock(_SPI[hdl->major]->periph_protect_mtx);

                if (sys_is_time_expired(tref, DEV_LOCK_TIMEOUT)) {
                        return ETIME;
                }

                sys_sleep_ms(10);
        }
}

//==============================================================================
/**
 * @brief Function select slave device
 *
 * @param hdl           SPI slave
 */
//==============================================================================
static void slave_select(struct SPI_slave *hdl)
{
        (hdl->config.CS_reverse == true) ? _GPIO_DDI_set_pin(hdl->config.CS_port_idx, hdl->config.CS_pin_idx)
                                         : _GPIO_DDI_clear_pin(hdl->config.CS_port_idx, hdl->config.CS_pin_idx);
}

//==============================================================================
/**
 * @brief Function deselect current slave device
 *
 * @param hdl           SPI slave
 */
//==============================================================================
static void slave_deselect(struct SPI_slave *hdl)
{
        (hdl->config.CS_reverse == true) ? _GPIO_DDI_clear_pin(hdl->config.CS_port_idx, hdl->config.CS_pin_idx)
                                         : _GPIO_DDI_set_pin(hdl->config.CS_port_idx, hdl->config.CS_pin_idx);
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_SPI__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(struct SPI_slave *hdl, const char *str)
{
        int err = EINVAL;

        if (str) {
                SPI_config_t cfg = hdl->config;
                cfg.mode = sys_opt_get_int(str, "mode", cfg.mode);
                cfg.msb_first = sys_opt_get_bool(str, "msb_first", cfg.msb_first);
                cfg.CS_port_idx = sys_opt_get_int(str, "cs_port", cfg.CS_port_idx);
                cfg.CS_pin_idx = sys_opt_get_int(str, "cs_pin", cfg.CS_pin_idx);
                cfg.CS_reverse = sys_opt_get_bool(str, "cs_reverse", cfg.CS_reverse);

                /* value is a real divider: 2, 4, 8 .. 256 */
                int div = sys_opt_get_int(str, "clk_divider", 2 << cfg.clk_divider);
                bool div_ok = (div >= 2) && (div <= 256) && ((div & (div - 1)) == 0);

                if (!div_ok) {
                        dev_dbg(hdl, "clk_divider=%d: allowed are 2, 4, 8, 16, 32, 64, 128, 256", div);
                        err = EINVAL;
                } else if (cfg.mode > SPI_MODE__3) {
                        err = EINVAL;
                } else {
                        cfg.clk_divider = __builtin_ctz(div) - 1;
                        hdl->config = cfg;
                        slave_deselect(hdl);
                        err = ESUCC;
                }
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
