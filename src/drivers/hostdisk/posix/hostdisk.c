/*==============================================================================
@file    hostdisk.c

@author  Daniel Zorychta

@brief   Host disk driver (POSIX simulator). Driver gives access to host file
         as block device.

@note    Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

         This program is free software; you can redistribute it and/or modify
         it under the terms of the GNU General Public License version 2 as
         published by the Free Software Foundation.

         The dnx RTOS is distributed in the hope that it will be useful,
         but WITHOUT ANY WARRANTY; without even the implied warranty of
         MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
         GNU General Public License for more details.

         Programs using the kernel by system calls are not covered by the license,
         drivers and file systems of drvset partition: exception, see the license
         file: doc/license.txt.


==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "drivers/class/storage/ioctl.h"
#include "posix/host/host.h"
#include "../hostdisk_ioctl.h"

/*==============================================================================
  Local macros
==============================================================================*/
/* maximal size of single host operation (task switching latency) */
#define MAX_CHUNK_SIZE (64 * 1024)

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        u8_t major;
        u8_t minor;
        u64_t size;
        bool read_only;
        u32_t block_size;   /* emulated block size (0 or 1: none) */
        u32_t buffer_align; /* emulated data buffer alignment (0 or 1: none) */
        i32_t fail_after;   /* write requests left to the emulated power loss (-1: not armed) */
        u32_t torn;         /* bytes of the interrupted request that reach the disk */
        bool power_lost;    /* emulated power loss: written data are dropped */
} HOSTDISK_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int check_constraints(HOSTDISK_t *hdl, const void *buf, size_t count, fpos_t fpos);
static size_t power_fail_filter(HOSTDISK_t *hdl, size_t count);
static int configure_str(HOSTDISK_t *hdl, const char *str);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(HOSTDISK);

/*==============================================================================
  Exported object
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/
//==============================================================================
/**
 * @brief Function checks emulated constraints of hardware block device.
 *
 * @param hdl           driver instance
 * @param buf           data buffer
 * @param count         request size
 * @param fpos          request position
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int check_constraints(HOSTDISK_t *hdl, const void *buf, size_t count, fpos_t fpos)
{
        if ((hdl->block_size > 1) &&
                (((cast(u64_t, fpos) % hdl->block_size) != 0) || ((count % hdl->block_size) != 0))) {
                dev_dbg(hdl, "request not aligned to block size (pos %llu, size %u)", cast(u64_t, fpos),
                        cast(uint, count));
                return EINVAL;
        }

        if ((hdl->buffer_align > 1) && ((cast(uintptr_t, buf) % hdl->buffer_align) != 0)) {
                dev_dbg(hdl, "buffer %p not aligned to %u", buf, cast(uint, hdl->buffer_align));
                return EFAULT;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief Function emulates power loss during write: after the configured
 *        number of write requests the next one is interrupted (only the first
 *        `torn` bytes reach the disk) and all following data are dropped
 *        without error, so the system continues as if the writes succeeded.
 *
 * @param hdl           driver instance
 * @param count         request size
 *
 * @return Number of bytes that really reach the disk.
 */
//==============================================================================
static size_t power_fail_filter(HOSTDISK_t *hdl, size_t count)
{
        size_t real = count;

        sys_critical_section_begin();

        if (hdl->power_lost) {
                real = 0;

        } else if (hdl->fail_after == 0) {
                hdl->power_lost = true;
                hdl->fail_after = -1;
                real = min(count, cast(size_t, hdl->torn));

        } else if (hdl->fail_after > 0) {
                hdl->fail_after--;
        }

        sys_critical_section_end();

        return real;
}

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
API_MOD_INIT(HOSTDISK, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        if ((major >= _HOST_DISK_COUNT) || (minor != 0)) {
                return ENODEV;
        }

        u64_t size = 0;
        bool read_only = true;

        if (_host_disk_open(major, &size, &read_only) != 0) {
                dev_dbg2(major, minor, "disk not connected (use --disk %u=<file>) or used", major);
                return ENODEV;
        }

        int err = sys_zalloc(sizeof(HOSTDISK_t), device_handle);
        if (!err) {
                HOSTDISK_t *hdl = *device_handle;

                hdl->major = major;
                hdl->minor = minor;
                hdl->size = size;
                hdl->read_only = read_only;
                hdl->fail_after = -1;

                if (config) {
                        err = configure_str(hdl, config);
                        if (err) {
                                sys_free(device_handle);
                        }
                }
        }

        if (err) {
                _host_disk_close(major);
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
API_MOD_RELEASE(HOSTDISK, void *device_handle)
{
        HOSTDISK_t *hdl = device_handle;

        _host_disk_close(hdl->major);

        return sys_free(&device_handle);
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
API_MOD_OPEN(HOSTDISK, void *device_handle, u32_t flags)
{
        UNUSED_ARG2(device_handle, flags);

        return ESUCC;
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
API_MOD_CLOSE(HOSTDISK, void *device_handle, bool force)
{
        UNUSED_ARG2(device_handle, force);
        return ESUCC;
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
 * @param[in ]           fattr                  file attributes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_WRITE(HOSTDISK, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        struct vfs_fattr fattr)
{
        UNUSED_ARG1(fattr);

        HOSTDISK_t *hdl = device_handle;

        if (hdl->read_only) {
                return EROFS;
        }

        int err = check_constraints(hdl, src, count, *fpos);
        if (err) {
                return err;
        }

        *wrcnt = 0;

        if (*fpos >= hdl->size) {
                return ESUCC;
        }

        count = min(count, cast(size_t, hdl->size - *fpos));

        /* emulated power loss: the system works as if the data were written */
        size_t real = power_fail_filter(hdl, count);

        while (*wrcnt < real) {
                size_t len = min(real - *wrcnt, cast(size_t, MAX_CHUNK_SIZE));

                int n = _host_disk_write(hdl->major, *fpos + *wrcnt, &src[*wrcnt], len);
                if (n <= 0) {
                        return EIO;
                }

                *wrcnt += cast(size_t, n);
        }

        *wrcnt = count;

        return ESUCC;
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
 * @param[in ]           fattr                  file attributes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_READ(HOSTDISK, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt,
        struct vfs_fattr fattr)
{
        UNUSED_ARG1(fattr);

        HOSTDISK_t *hdl = device_handle;

        int err = check_constraints(hdl, dst, count, *fpos);
        if (err) {
                return err;
        }

        *rdcnt = 0;

        if (*fpos >= hdl->size) {
                return ESUCC;
        }

        count = min(count, cast(size_t, hdl->size - *fpos));

        while (*rdcnt < count) {
                size_t len = min(count - *rdcnt, cast(size_t, MAX_CHUNK_SIZE));

                int n = _host_disk_read(hdl->major, *fpos + *rdcnt, &dst[*rdcnt], len);
                if (n < 0) {
                        return EIO;
                } else if (n == 0) {
                        break;
                }

                *rdcnt += cast(size_t, n);
        }

        return ESUCC;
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
API_MOD_IOCTL(HOSTDISK, void *device_handle, int request, void *arg)
{
        HOSTDISK_t *hdl = device_handle;

        int err = EBADRQC;

        switch (request) {
        case IOCTL_STORAGE__INITIALIZE:
                err = ESUCC;
                break;

        case IOCTL_HOSTDISK__CONFIGURE_STR:
                err = configure_str(hdl, arg);
                break;

        default:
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
API_MOD_FLUSH(HOSTDISK, void *device_handle)
{
        HOSTDISK_t *hdl = device_handle;

        if (hdl->power_lost) {
                return ESUCC;
        }

        return (_host_disk_sync(hdl->major) == 0) ? ESUCC : EIO;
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
API_MOD_STAT(HOSTDISK, void *device_handle, struct vfs_dev_stat *device_stat)
{
        HOSTDISK_t *hdl = device_handle;

        device_stat->st_size = hdl->size;
        device_stat->st_blksize = max(hdl->block_size, 1);
        device_stat->st_rdbufalign = hdl->buffer_align;
        device_stat->st_wrbufalign = hdl->buffer_align;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_HOSTDISK__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(HOSTDISK_t *hdl, const char *str)
{
        int err = EINVAL;

        if (str) {
                int bs = sys_opt_get_int(str, "block_size", hdl->block_size);
                int align = sys_opt_get_int(str, "buffer_align", hdl->buffer_align);
                int torn = sys_opt_get_int(str, "torn", hdl->torn);
                int fail = sys_opt_get_int(str, "fail_after", -1);
                size_t len = 0;
                bool fail_given = sys_opt_get_str_ref(str, "fail_after", &len) != NULL;

                if ((bs >= 0) && (align >= 0) && ((align & (align - 1)) == 0) && (torn >= 0)) {
                        hdl->block_size = bs;
                        hdl->buffer_align = align;
                        hdl->torn = torn;

                        /* arming (or disarming) of the emulated power loss restores the power */
                        if (fail_given) {
                                sys_critical_section_begin();
                                hdl->fail_after = (fail >= 0) ? fail : -1;
                                hdl->power_lost = false;
                                sys_critical_section_end();
                        }

                        err = ESUCC;
                } else {
                        err = EINVAL;
                }
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
