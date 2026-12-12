/*==============================================================================
File    dci.c

Author  Daniel Zorychta

Brief   Digital Camera Interface of the POSIX simulator. Frames are read from
        the camera model of the board (dci.attach("DCI:<major>", camera) in the
        board script, e.g. the OV2640 or OV5640 model). Without the model the
        driver returns a test image (constant frame) of the configured
        resolution and pixel format.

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
        file: doc/license.txt.

==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "../dci_ioctl.h"
#include "posix/host/host.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define DCI_COUNT        4 /* number of camera interfaces of the board model */
#define FRAME_TIME_MAX   10000
#define COLOR_BAR_COUNT  8

/*==============================================================================
  Local object types
==============================================================================*/
typedef enum {
        PATTERN__BARS, /*!< vertical color bars */
        PATTERN__GRAY, /*!< horizontal gray scale ramp */
        PATTERN__GRID, /*!< grid lines on the gray background */
        PATTERN__AMOUNT
} pattern_t;

typedef struct {
        dev_lock_t lock;
        u8_t major;
        pattern_t pattern;
        u32_t frame_time; /* time of one frame in ms (0: frame is returned immediately) */
} DCI_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int configure(DCI_t *hdl, const char *config);
static size_t frame_size(void);
static void set_pixel(u8_t *dst, u8_t r, u8_t g, u8_t b);
static void generate_pattern(DCI_t *hdl, u8_t *dst);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(DCI);

static const char *const PATTERN_NAME[] = {
        [PATTERN__BARS] = "bars",
        [PATTERN__GRAY] = "gray",
        [PATTERN__GRID] = "grid",
};

/* colors of the color bars (white, yellow, cyan, green, magenta, red, blue, black) */
static const u8_t COLOR_BAR[COLOR_BAR_COUNT][3] = {
        {255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0},
        {255, 0, 255}, {255, 0, 0}, {0, 0, 255}, {0, 0, 0},
};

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
API_MOD_INIT(DCI, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        if ((major >= DCI_COUNT) || (minor != 0)) {
                return ENODEV;
        }

        int err = sys_zalloc(sizeof(DCI_t), device_handle);
        if (!err) {
                DCI_t *hdl = *device_handle;
                hdl->major = major;
                hdl->pattern = (__DCI_PATTERN__ < PATTERN__AMOUNT) ? __DCI_PATTERN__ : PATTERN__BARS;
                hdl->frame_time = __DCI_FRAME_TIME_MS__;

                err = configure(hdl, config);
                if (err) {
                        sys_free(device_handle);
                } else {
                        drv_unlock(&hdl->lock, true);

                        printk("%s: frame %ux%u, %u B/px%s", GET_MODULE_NAME(), __DCI_CAM_RES_X__,
                                __DCI_CAM_RES_Y__, __DCI_BYTES_PER_PIXEL__, __DCI_JPEG__ ? ", JPEG mode" : "");

                        if (_host_dci_is_available(hdl->major)) {
                                printk("%s: camera model DCI:%u of the board", GET_MODULE_NAME(), hdl->major);
                        } else {
                                printk("%s: no camera model: test image '%s'", GET_MODULE_NAME(),
                                        PATTERN_NAME[hdl->pattern]);
                        }
                }
        }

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
API_MOD_RELEASE(DCI, void *device_handle)
{
        DCI_t *hdl = device_handle;

        int err = drv_lock(&hdl->lock);
        if (!err) {
                sys_free(&device_handle);
        }

        return err;
}

//==============================================================================
/**
 * @brief Open device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           flags                  file operation flags (O_RDONLY, O_WRONLY, O_RDWR)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_OPEN(DCI, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        DCI_t *hdl = device_handle;

        return drv_lock(&hdl->lock);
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
API_MOD_CLOSE(DCI, void *device_handle, bool force)
{
        DCI_t *hdl = device_handle;

        return drv_unlock(&hdl->lock, force);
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
 * @param[in ]           fattr                  file attributes
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_WRITE(DCI, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        struct vfs_fattr fattr)
{
        UNUSED_ARG6(device_handle, src, count, fpos, wrcnt, fattr);

        return EPERM;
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
 * @param[in ]           fattr                  file attributes
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_READ(DCI, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt,
        struct vfs_fattr fattr)
{
        UNUSED_ARG1(fattr);

        DCI_t *hdl = device_handle;

        if (*fpos != 0) {
                printk("%s: file seek not 0", GET_MODULE_NAME());
                return ESPIPE;
        }

        if (count == 0) {
                return ESUCC;
        }

        if (not __DCI_JPEG__ and (count != frame_size())) {
                printk("%s: invalid frame size: %u vs %u", GET_MODULE_NAME(), count, frame_size());
                return ENOTSUP;
        }

        int err = ESUCC;

        if (_host_dci_is_available(hdl->major)) {
                size_t len = 0;

                if (_host_dci_capture(hdl->major, dst, count, &len) != 0) {
                        printk("%s: camera model does not return the frame", GET_MODULE_NAME());
                        err = ETIME;

                } else if (len > count) {
                        printk("%s: frame of the camera model truncated: %u of %u bytes "
                               "(resolution or format of the camera differs)", GET_MODULE_NAME(), count, len);
                        *rdcnt = count;

                } else if (__DCI_JPEG__) {
                        *rdcnt = len;

                } else {
                        if (len < count) {
                                /* model returned a shorter frame (e.g. other resolution) */
                                printk("%s: frame of the camera model: %u of %u bytes", GET_MODULE_NAME(), len,
                                        count);
                                memset(dst + len, 0, count - len);
                        }

                        *rdcnt = count;
                }

        } else if (__DCI_JPEG__) {
                printk("%s: JPEG test image is not supported (attach camera model to DCI:%u)",
                        GET_MODULE_NAME(), hdl->major);
                err = ENODEV;

        } else {
                generate_pattern(hdl, dst);
                *rdcnt = count;
        }

        if (!err and (hdl->frame_time > 0)) {
                /* time of the frame (frame rate of the camera) */
                sys_sleep_ms(hdl->frame_time);
        }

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
API_MOD_IOCTL(DCI, void *device_handle, int request, void *arg)
{
        UNUSED_ARG1(device_handle);

        int err = EINVAL;

        switch (request) {
        case IOCTL_DCI__GET_PARAMS:
                if (arg) {
                        DCI_params_t *params = arg;
                        params->x_resolution = __DCI_CAM_RES_X__;
                        params->y_resolution = __DCI_CAM_RES_Y__;
                        params->bytes_per_pixel = __DCI_JPEG__ ? 1 : __DCI_BYTES_PER_PIXEL__;
                        params->JPEG_mode = __DCI_JPEG__;
                        err = ESUCC;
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
 * @brief Flush device.
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_FLUSH(DCI, void *device_handle)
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
API_MOD_STAT(DCI, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);

        device_stat->st_size = __DCI_JPEG__ ? __DCI_JPEG_TRANSFER_SIZE__ : frame_size();

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Configure driver by the configuration string.
 *
 * @param  hdl          device handle
 * @param  config       configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int configure(DCI_t *hdl, const char *config)
{
        if (not config) {
                return ESUCC;
        }

        int pattern = sys_opt_get_enum(config, "pattern", PATTERN_NAME, ARRAY_SIZE(PATTERN_NAME), hdl->pattern);
        if (pattern < 0) {
                printk("%s: invalid test image name", GET_MODULE_NAME());
                return EINVAL;
        }

        int frame_time = sys_opt_get_int(config, "frame_time", hdl->frame_time);
        if ((frame_time < 0) || (frame_time > FRAME_TIME_MAX)) {
                printk("%s: invalid frame time: %d ms (0..%d ms)", GET_MODULE_NAME(), frame_time, FRAME_TIME_MAX);
                return EINVAL;
        }

        hdl->pattern = pattern;
        hdl->frame_time = frame_time;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Size of the uncompressed frame.
 *
 * @return Frame size in bytes.
 */
//==============================================================================
static size_t frame_size(void)
{
        return cast(size_t, __DCI_CAM_RES_X__) * __DCI_CAM_RES_Y__ * __DCI_BYTES_PER_PIXEL__;
}

//==============================================================================
/**
 * @brief  Write pixel of the color in the configured pixel format: 1 byte
 *         (luminance), 2 bytes (RGB565), 3 bytes (RGB888) or 4 bytes
 *         (ARGB8888), little endian as the camera sends pixels.
 *
 * @param  dst          pixel destination
 * @param  r            red
 * @param  g            green
 * @param  b            blue
 */
//==============================================================================
static void set_pixel(u8_t *dst, u8_t r, u8_t g, u8_t b)
{
        switch (__DCI_BYTES_PER_PIXEL__) {
        default:
        case 1:
                dst[0] = ((77 * r) + (150 * g) + (29 * b)) / 256;
                break;

        case 2: {
                u16_t rgb565 = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
                dst[0] = rgb565 & 0xFF;
                dst[1] = rgb565 >> 8;
                break;
        }

        case 3:
                dst[0] = b;
                dst[1] = g;
                dst[2] = r;
                break;

        case 4:
                dst[0] = b;
                dst[1] = g;
                dst[2] = r;
                dst[3] = 0xFF;
                break;
        }
}

//==============================================================================
/**
 * @brief  Generate the test image (constant frame of the driver, used when the
 *         board has no camera model).
 *
 * @param  hdl          device handle
 * @param  dst          frame destination (frame_size() bytes)
 */
//==============================================================================
static void generate_pattern(DCI_t *hdl, u8_t *dst)
{
        for (size_t y = 0; y < __DCI_CAM_RES_Y__; y++) {
                for (size_t x = 0; x < __DCI_CAM_RES_X__; x++) {
                        u8_t r = 0, g = 0, b = 0;

                        switch (hdl->pattern) {
                        default:
                        case PATTERN__BARS: {
                                size_t bar = (x * COLOR_BAR_COUNT) / __DCI_CAM_RES_X__;
                                r = COLOR_BAR[bar][0];
                                g = COLOR_BAR[bar][1];
                                b = COLOR_BAR[bar][2];

                                /* bottom of the image: brightness of the bars */
                                if (y >= ((__DCI_CAM_RES_Y__ * 3) / 4)) {
                                        r = (r * x) / __DCI_CAM_RES_X__;
                                        g = (g * x) / __DCI_CAM_RES_X__;
                                        b = (b * x) / __DCI_CAM_RES_X__;
                                }
                                break;
                        }

                        case PATTERN__GRAY:
                                r = g = b = (__DCI_CAM_RES_X__ > 1) ? ((x * 255) / (__DCI_CAM_RES_X__ - 1)) : 128;
                                break;

                        case PATTERN__GRID:
                                if (((x % 32) == 0) || ((y % 32) == 0)) {
                                        r = g = b = 255;
                                } else {
                                        r = g = b = 48;
                                }

                                /* cross in the center of the image */
                                if ((x == (__DCI_CAM_RES_X__ / 2)) || (y == (__DCI_CAM_RES_Y__ / 2))) {
                                        r = 255;
                                        g = b = 0;
                                }
                                break;
                        }

                        set_pixel(dst, r, g, b);
                        dst += __DCI_BYTES_PER_PIXEL__;
                }
        }
}

/*==============================================================================
  End of file
==============================================================================*/
