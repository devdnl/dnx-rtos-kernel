/*==============================================================================
File    irq.c

Author

Brief   IRQ driver, POSIX simulator (no EXTI lines: every line is a counter of
        pulses set by the board model)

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
#include "../irq_ioctl.h"
#include "posix/host/host.h"

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define NUMBER_OF_IRQs 16

/*==============================================================================
  Local types, enums definitions
==============================================================================*/
typedef struct {
        u8_t major;
        u8_t minor;
        u8_t trigger;
} IRQ_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int configure_trigger(IRQ_t *hdl, IRQ_config_t trigger);
static int configure_str(IRQ_t *hdl, const char *str);

/*==============================================================================
  Local object definitions
==============================================================================*/
MODULE_NAME(IRQ);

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
API_MOD_INIT(IRQ, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        int err = ENODEV;

        if ((major == 0) && (minor < NUMBER_OF_IRQs)) {
                err = sys_zalloc(sizeof(IRQ_t), device_handle);
                if (!err) {
                        IRQ_t *hdl = *device_handle;

                        hdl->major = major;
                        hdl->minor = minor;
                        hdl->trigger = IRQ_CONFIG__IRQ_DISABLED;

                        if (config) {
                                err = configure_str(hdl, config);
                                if (err) {
                                        sys_free(device_handle);
                                }
                        }
                }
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
API_MOD_RELEASE(IRQ, void *device_handle)
{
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
API_MOD_OPEN(IRQ, void *device_handle, u32_t flags)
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
API_MOD_CLOSE(IRQ, void *device_handle, bool force)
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
 * @param[in ]           mode                   file access attributes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_WRITE(IRQ, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_rd_mode mode)
{
        UNUSED_ARG6(device_handle, src, count, fpos, wrcnt, mode);

        return ENOTSUP;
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
 * @param[in ]           mode                   file access attributes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_READ(IRQ, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG6(device_handle, dst, count, fpos, rdcnt, mode);

        return ENOTSUP;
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
API_MOD_IOCTL(IRQ, void *device_handle, int request, void *arg)
{
        IRQ_t *hdl = device_handle;
        int err = EINVAL;

        if (arg) {
                switch (request) {
                case IOCTL_IRQ__CATCH: {
                        const u32_t *timeout = arg;
                        u32_t start;
                        u32_t count;

                        if (_host_irq_counter(hdl->major, hdl->minor, &start) != 0) {
                                err = ENODEV;
                                break;
                        }

                        u32_t tref = sys_get_uptime_ms();
                        count = start;
                        err = ETIME;
                        while (count == start) {
                                if ((sys_get_uptime_ms() - tref) >= *timeout) {
                                        break;
                                }
                                sys_sleep_ms(1);
                                if (_host_irq_counter(hdl->major, hdl->minor, &count) != 0) {
                                        break;
                                }
                        }
                        if (count != start) {
                                err = ESUCC;
                        }
                        break;
                }

                case IOCTL_IRQ__TRIGGER:
                        err = ENOTSUP;
                        break;

                case IOCTL_IRQ__CONFIGURE:
                        err = configure_trigger(hdl, *cast(const IRQ_config_t *, arg));
                        break;

                case IOCTL_IRQ__CONFIGURE_STR:
                        err = configure_str(hdl, arg);
                        break;

                case IOCTL_IRQ__GET_COUNTER: {
                        u32_t count;
                        if (_host_irq_counter(hdl->major, hdl->minor, &count) == 0) {
                                *cast(u32_t *, arg) = count;
                                err = ESUCC;
                        } else {
                                err = ENODEV;
                        }
                        break;
                }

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
API_MOD_FLUSH(IRQ, void *device_handle)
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
API_MOD_STAT(IRQ, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);

        device_stat->st_size = 0;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Store the trigger configuration of the line. The simulator does not
 *         generate interrupts, so the trigger is accepted and kept only.
 *
 * @param  hdl          device handle
 * @param  trigger      trigger configuration
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_trigger(IRQ_t *hdl, IRQ_config_t trigger)
{
        if (trigger > IRQ_CONFIG__TRIGGER_ON_HIGH_LEVEL) {
                return EINVAL;
        }

        hdl->trigger = trigger;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function configures line by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_IRQ__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(IRQ_t *hdl, const char *str)
{
        static const char *const TRIGGER[] = {
                [IRQ_CONFIG__IRQ_DISABLED] = "disabled",
                [IRQ_CONFIG__TRIGGER_ON_FALLING_EDGE] = "falling",
                [IRQ_CONFIG__TRIGGER_ON_RISING_EDGE] = "rising",
                [IRQ_CONFIG__TRIGGER_ON_BOTH_EDGES] = "both",
                [IRQ_CONFIG__TRIGGER_ON_LOW_LEVEL] = "low",
                [IRQ_CONFIG__TRIGGER_ON_HIGH_LEVEL] = "high",
        };

        int trigger = sys_opt_get_enum(str, "trigger", TRIGGER, ARRAY_SIZE(TRIGGER), -1);
        if (trigger < 0) {
                return EINVAL;
        }

        return configure_trigger(hdl, cast(IRQ_config_t, trigger));
}

/*==============================================================================
  End of file
==============================================================================*/
