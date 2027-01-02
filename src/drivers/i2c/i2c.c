/*==============================================================================
@file    i2c.c

@author  Daniel Zorychta

@brief   This driver support I2C peripherals.

@note    Copyright (C) 2026  Daniel Zorychta <daniel.zorychta@gmail.com>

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

// NOTE: 10-bit addressing mode is experimental and not tested!

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "i2c.h"
#include "i2c_ioctl.h"

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define ACCESS_TIMEOUT    30000
#define RECOVERY_PIN_NONE UINT8_MAX /* recovery pin not selected */

/*==============================================================================
  Local types, enums definitions
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void release_resources(u8_t major);
static int send_subaddress(I2C_dev_t *hdl, u32_t address, I2C_sub_addr_mode_t mode);
static int configure(I2C_dev_t *hdl, const I2C_config_t *config);
static int configure_str(I2C_dev_t *hdl, const char *str);

/*==============================================================================
  Local object definitions
==============================================================================*/
MODULE_NAME(I2C);

/// default peripheral configuration
static const I2C_config_t I2C_DEFAULT_CFG = {.address = 0x00,
        .addr_10bit = false,
        .sub_addr_mode = I2C_SUB_ADDR_MODE__DISABLED,
        .mode = I2C_MODE__MASTER};

/// main memory of module
I2C_mem_t *_I2C[_I2C_NUMBER_OF_PERIPHERALS];

/*==============================================================================
  Exported object definitions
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
API_MOD_INIT(I2C, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        int err = ENODEV;

        if (major >= _I2C_NUMBER_OF_PERIPHERALS) {
                return err;
        }

        /* creates basic module structures */
        if (_I2C[major] == NULL) {
                err = sys_zalloc(sizeof(I2C_mem_t), cast(void **, &_I2C[major]));
                if (err) {
                        goto finish;
                }

                err = sys_mutex_create(KMTX_TYPE_NORMAL, &_I2C[major]->lock_mtx);
                if (err) {
                        goto finish;
                }

                err = sys_queue_create(1, sizeof(u32_t), &_I2C[major]->event);
                if (err) {
                        goto finish;
                }

                err = _I2C_LLD__init(major);
                if (err) {
                        goto finish;
                }

                _I2C[major]->major = major;

                /* recovery pins not selected */
                _I2C[major]->recovery.SCL.port_idx = RECOVERY_PIN_NONE;
                _I2C[major]->recovery.SCL.pin_idx = RECOVERY_PIN_NONE;
                _I2C[major]->recovery.SDA.port_idx = RECOVERY_PIN_NONE;
                _I2C[major]->recovery.SDA.pin_idx = RECOVERY_PIN_NONE;
        }

        /* creates device structure */
        err = sys_zalloc(sizeof(I2C_dev_t), device_handle);
        if (!err) {
                I2C_dev_t *hdl = *device_handle;
                hdl->config = I2C_DEFAULT_CFG;
                hdl->major = major;
                hdl->minor = minor;

                if (!err && config) {
                        err = configure_str(hdl, config);
                }

                if (!err) {
                        drv_unlock(&hdl->lock_dev, true);

                        _I2C[major]->dev_cnt++;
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
API_MOD_RELEASE(I2C, void *device_handle)
{
        I2C_dev_t *hdl = device_handle;

        int err = drv_lock(&hdl->lock_dev);
        if (!err) {
                _I2C[hdl->major]->dev_cnt--;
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
 * @param[in ]           flags                  file operation flags (O_RDONLY, O_WRONLY, O_RDWR)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_OPEN(I2C, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        I2C_dev_t *hdl = device_handle;

        return drv_lock(&hdl->lock_dev);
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
API_MOD_CLOSE(I2C, void *device_handle, bool force)
{
        I2C_dev_t *hdl = device_handle;

        return drv_unlock(&hdl->lock_dev, force);
}

//==============================================================================
/**
 * @brief Write data to device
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
API_MOD_WRITE(I2C, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG1(mode);

        I2C_dev_t *hdl = device_handle;

        int err = sys_mutex_lock(_I2C[hdl->major]->lock_mtx, ACCESS_TIMEOUT);
        if (!err) {
                if (hdl->config.mode == I2C_MODE__SLAVE) {
                        err = _I2C_LLD__slave_transmit(hdl, src, count, wrcnt);

                } else {
                        err = _I2C_LLD__master_start(hdl);
                        if (err) {
                                dev_dbg(hdl, "start fail %d", err);
                                goto error;
                        }

                        err = _I2C_LLD__master_send_address(hdl, true, count);
                        if (err) {
                                dev_dbg(hdl, "address+wr fail", err);
                                goto error;
                        }

                        if (hdl->config.sub_addr_mode != I2C_SUB_ADDR_MODE__DISABLED) {
                                err = send_subaddress(hdl, *fpos, hdl->config.sub_addr_mode);
                                if (err) {
                                        dev_dbg(hdl, "subaddress fail %d", err);
                                        goto error;
                                }
                        }

                        err = _I2C_LLD__master_transmit(hdl, src, count, wrcnt, false);
                        if (err) {
                                dev_dbg(hdl, "transmit data error %d", err);
                        }

                error:
                        _I2C_LLD__master_stop(hdl);
                }

                sys_mutex_unlock(_I2C[hdl->major]->lock_mtx);
        }

        if (err) {
                dev_dbg(hdl, "write operation fail %d", err);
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
API_MOD_READ(I2C, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        I2C_dev_t *hdl = device_handle;

        int err = sys_mutex_lock(_I2C[hdl->major]->lock_mtx, ACCESS_TIMEOUT);
        if (!err) {
                if (hdl->config.mode == I2C_MODE__SLAVE) {
                        err = _I2C_LLD__slave_receive(hdl, dst, count, rdcnt);

                } else {
                        err = _I2C_LLD__master_start(hdl);
                        if (err) {
                                dev_dbg(hdl, "start fail %d", err);
                                goto error;
                        }

                        if (hdl->config.sub_addr_mode != I2C_SUB_ADDR_MODE__DISABLED) {
                                err = _I2C_LLD__master_send_address(hdl, true, count);
                                if (err) {
                                        dev_dbg(hdl, "address+wr send fail %d", err);
                                        goto error;
                                }

                                err = send_subaddress(hdl, *fpos, hdl->config.sub_addr_mode);
                                if (err) {
                                        dev_dbg(hdl, "subaddress send fail %d", err);
                                        goto error;
                                }

                                err = _I2C_LLD__master_repeat_start(hdl);
                                if (err) {
                                        dev_dbg(hdl, "repeat start fail %d", err);
                                        goto error;
                                }
                        }

                        err = _I2C_LLD__master_send_address(hdl, false, count);
                        if (err) {
                                dev_dbg(hdl, "address+rd send fail %d", err);
                                goto error;
                        }

                        err = _I2C_LLD__master_receive(hdl, dst, count, rdcnt);
                        if (err) {
                                dev_dbg(hdl, "receive data error %d", err);
                        }

                error:
                        _I2C_LLD__master_stop(hdl);
                }

                sys_mutex_unlock(_I2C[hdl->major]->lock_mtx);
        }

        if (err) {
                dev_dbg(hdl, "read operation fail %d", err);
        }

        return err;
}

//==============================================================================
/**
 * @brief IO control
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_IOCTL(I2C, void *device_handle, int request, void *arg)
{
        I2C_dev_t *hdl = device_handle;
        int err = EINVAL;

        if (arg) {
                switch (request) {
                case IOCTL_I2C__CONFIGURE:
                        err = configure(hdl, arg);
                        break;

                case IOCTL_I2C__SLAVE_WAIT_FOR_SELECTION: {
                        I2C_selection_t *event = arg;
                        err = sys_mutex_lock(_I2C[hdl->major]->lock_mtx, event->timeout_ms);
                        if (!err) {
                                err = _I2C_LLD__slave_wait_for_selection(hdl, event);
                                sys_mutex_unlock(_I2C[hdl->major]->lock_mtx);
                        }
                        break;
                }

                case IOCTL_I2C__CONFIGURE_STR:
                        err = configure_str(hdl, arg);
                        break;

                case IOCTL_I2C__CONFIGURE_RECOVERY:
                        err = sys_mutex_lock(_I2C[hdl->major]->lock_mtx, ACCESS_TIMEOUT);
                        if (!err) {
                                _I2C[hdl->major]->recovery = *cast(const I2C_recovery_t *, arg);
                                sys_mutex_unlock(_I2C[hdl->major]->lock_mtx);
                        }
                        break;

                default:
                        err = EBADRQC;
                        break;
                }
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
API_MOD_FLUSH(I2C, void *device_handle)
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
API_MOD_STAT(I2C, void *device_handle, struct vfs_dev_stat *device_stat)
{
        I2C_dev_t *hdl = device_handle;

        device_stat->st_size = 0;
        device_stat->st_major = hdl->major;
        device_stat->st_minor = hdl->minor;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function release all resource allocated during initialization phase
 *
 * @param  major         major device number
 */
//==============================================================================
static void release_resources(u8_t major)
{
        if (_I2C[major] && _I2C[major]->dev_cnt == 0) {
                if (_I2C[major]->lock_mtx) {
                        sys_mutex_destroy(_I2C[major]->lock_mtx);
                        _I2C[major]->lock_mtx = NULL;
                }

                if (_I2C[major]->event) {
                        sys_queue_destroy(_I2C[major]->event);
                        _I2C[major]->event = NULL;
                }

                if (_I2C[major]->initialized) {
                        _I2C_LLD__release(major);
                }

                sys_free(cast(void **, &_I2C[major]));
        }
}

//==============================================================================
/**
 * @brief  Function send subaddress to I2C device
 *
 * @param  hdl                  device handle
 * @param  address              subaddress
 * @param  mode                 size of subaddress
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int send_subaddress(I2C_dev_t *hdl, u32_t address, I2C_sub_addr_mode_t mode)
{
        int err = 0;
        u8_t n = 0;
        u8_t addr[4];

        if (mode >= I2C_SUB_ADDR_MODE__4_BYTES) {
                addr[n++] = address >> 24;
        }

        if (mode >= I2C_SUB_ADDR_MODE__3_BYTES) {
                addr[n++] = address >> 16;
        }

        if (mode >= I2C_SUB_ADDR_MODE__2_BYTES) {
                addr[n++] = address >> 8;
        }

        if (mode >= I2C_SUB_ADDR_MODE__1_BYTE) {
                addr[n++] = address & 0xFF;

                size_t wrcnt = 0;
                err = _I2C_LLD__master_transmit(hdl, addr, n, &wrcnt, true);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configure I2C device.
 *
 * @param  hdl                  device handle
 * @param  config               configuration
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure(I2C_dev_t *hdl, const I2C_config_t *config)
{
        int err = sys_mutex_lock(_I2C[hdl->major]->lock_mtx, ACCESS_TIMEOUT);
        if (!err) {
                hdl->config = *config;
                err = _I2C_LLD__slave_mode_setup(hdl);
                sys_mutex_unlock(_I2C[hdl->major]->lock_mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_I2C__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(I2C_dev_t *hdl, const char *str)
{
        int err = sys_mutex_lock(_I2C[hdl->major]->lock_mtx, ACCESS_TIMEOUT);
        if (!err) {
                /* recovery of the bus: keys not given keep current values */
                I2C_recovery_t *rec = &_I2C[hdl->major]->recovery;
                int enable = sys_opt_get_bool(str, "recovery", rec->enable);
                int pin[4] = {
                        sys_opt_get_int(str, "scl_port", rec->SCL.port_idx),
                        sys_opt_get_int(str, "scl_pin", rec->SCL.pin_idx),
                        sys_opt_get_int(str, "sda_port", rec->SDA.port_idx),
                        sys_opt_get_int(str, "sda_pin", rec->SDA.pin_idx),
                };

                for (size_t i = 0; i < ARRAY_SIZE(pin); i++) {
                        /* enabled recovery requires selected pins */
                        if ((pin[i] < 0) || (pin[i] > UINT8_MAX) || (enable && (pin[i] == RECOVERY_PIN_NONE))) {
                                err = EINVAL;
                        }
                }

                if (!err) {
                        rec->enable = enable;
                        rec->SCL.port_idx = pin[0];
                        rec->SCL.pin_idx = pin[1];
                        rec->SDA.port_idx = pin[2];
                        rec->SDA.pin_idx = pin[3];

                        hdl->config.addr_10bit = sys_opt_get_bool(str, "addr_10bit", false);
                        hdl->config.address = sys_opt_get_int(str, "address", 0);
                        hdl->config.mode = sys_opt_get_bool(str, "slave", false) ? I2C_MODE__SLAVE
                                                                                 : I2C_MODE__MASTER;
                        hdl->config.sub_addr_mode = sys_opt_get_int(str, "sub_addr_mode", 0);

                        err = _I2C_LLD__slave_mode_setup(hdl);
                }

                sys_mutex_unlock(_I2C[hdl->major]->lock_mtx);
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
