/*==============================================================================
File     crc.c

Author   Daniel Zorychta

Brief    CRC driver of the POSIX simulator. The CRC unit is calculated by the
         program, the result is the same as the result of the CRC unit of
         stm32f7 and stm32h7 (32-bit data and polynomial, no reflection).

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
#include "../crc_ioctl.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define DEFAULT_POLYNOMIAL    0x04C11DB7
#define DEFAULT_INITIAL_VALUE 0xFFFFFFFF

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        dev_lock_t file_lock;
        u32_t polynomial;
        u32_t initial_value;
        u32_t crc;
} CRC_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static u32_t calculate(u32_t crc, u32_t polynomial, u32_t data, size_t bits);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(CRC);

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
API_MOD_INIT(CRC, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        UNUSED_ARG1(config);

        if ((major != 0) or (minor != 0)) {
                return ENODEV;
        }

        int err = sys_zalloc(sizeof(CRC_t), device_handle);
        if (not err) {
                CRC_t *hdl = *device_handle;
                hdl->polynomial = DEFAULT_POLYNOMIAL;
                hdl->initial_value = DEFAULT_INITIAL_VALUE;
                hdl->crc = DEFAULT_INITIAL_VALUE;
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
API_MOD_RELEASE(CRC, void *device_handle)
{
        CRC_t *hdl = device_handle;

        int err = drv_lock(&hdl->file_lock);
        if (not err) {
                sys_free(cast(void **, &hdl));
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
API_MOD_OPEN(CRC, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        CRC_t *hdl = device_handle;

        return drv_lock(&hdl->file_lock);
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
API_MOD_CLOSE(CRC, void *device_handle, bool force)
{
        CRC_t *hdl = device_handle;

        int err = drv_check_access(&hdl->file_lock);
        if (not err) {
                err = drv_unlock(&hdl->file_lock, force);
        }

        return err;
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
API_MOD_WRITE(CRC, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        CRC_t *hdl = device_handle;

        int err = drv_check_access(&hdl->file_lock);
        if (not err) {
                u32_t crc = hdl->initial_value;
                size_t i = 0;

                for (; (count - i) >= sizeof(u32_t); i += sizeof(u32_t)) {
                        u32_t word = src[i] | (src[i + 1] << 8) | (src[i + 2] << 16) | (cast(u32_t, src[i + 3]) << 24);
                        crc = calculate(crc, hdl->polynomial, word, 32);
                }

                /* bytes which do not fill the whole word */
                for (; i < count; i++) {
                        crc = calculate(crc, hdl->polynomial, src[i], 8);
                }

                hdl->crc = crc;
                *wrcnt = count;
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
API_MOD_READ(CRC, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        CRC_t *hdl = device_handle;

        int err = drv_check_access(&hdl->file_lock);
        if (not err) {
                size_t n = 0;

                for (size_t pos = *fpos; (n < count) and (pos < sizeof(u32_t)); pos++) {
                        dst[n++] = hdl->crc >> (8 * pos);
                }

                *rdcnt = n;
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
API_MOD_IOCTL(CRC, void *device_handle, int request, void *arg)
{
        CRC_t *hdl = device_handle;

        int err = drv_check_access(&hdl->file_lock);
        if (not err) {
                const u32_t *value = arg;

                switch (request) {
                case IOCTL_CRC__SET_INITIAL_VALUE:
                        if (value) {
                                hdl->initial_value = *value;
                        } else {
                                err = EINVAL;
                        }
                        break;

                case IOCTL_CRC__SET_POLYNOMIAL:
                        /* even polynomials are not supported by hardware */
                        if (value and (*value & 1)) {
                                hdl->polynomial = *value;
                        } else {
                                err = EINVAL;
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
API_MOD_FLUSH(CRC, void *device_handle)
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
API_MOD_STAT(CRC, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);

        device_stat->st_major = 0;
        device_stat->st_minor = 0;
        device_stat->st_size = 4;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Calculate CRC of data (the most significant bit first).
 *
 * @param  crc          current CRC value
 * @param  polynomial   polynomial
 * @param  data         data
 * @param  bits         number of data bits
 *
 * @return New CRC value.
 */
//==============================================================================
static u32_t calculate(u32_t crc, u32_t polynomial, u32_t data, size_t bits)
{
        crc ^= data << (32 - bits);

        for (size_t i = 0; i < bits; i++) {
                crc = (crc & 0x80000000) ? ((crc << 1) ^ polynomial) : (crc << 1);
        }

        return crc;
}

/*==============================================================================
  End of file
==============================================================================*/
