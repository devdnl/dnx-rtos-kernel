/*==============================================================================
File    pwm.c

Author

Brief   PWM driver, POSIX simulator (the signal is not generated: settings of
        channels are passed to the board model)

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
#include "../pwm_ioctl.h"
#include "posix/host/host.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define TIMERS         14 /* TIM1..TIM14 */
#define CHANNELS       4
#define TIMER_CLOCK_HZ 72000000UL
#define PRESCALER_MAX  65536UL
#define RELOAD_MAX     65535UL

/*==============================================================================
  Local object types
==============================================================================*/
/* timer, prescaler and reload are common for all channels */
typedef struct {
        u32_t prescaler; /* 1..65536 */
        u16_t reload;
        u16_t value[CHANNELS];
        bool enabled[CHANNELS];
} PWM_timer_t;

typedef struct {
        u8_t timer;
        u8_t channel;
} PWM_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void set_channel(const PWM_t *hdl, bool enabled, u16_t value);
static int configure_timer(const PWM_t *hdl, u32_t prescaler, u32_t reload);
static int configure_str(const PWM_t *hdl, const char *str);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(PWM);

/* as registers of STM32 timers: reset values, configuration is kept after release of channels */
static PWM_timer_t timer[TIMERS] = {
        [0 ... TIMERS - 1] = {.prescaler = 1, .reload = RELOAD_MAX},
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
API_MOD_INIT(PWM, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        if ((major >= TIMERS) || (minor >= CHANNELS)) {
                return ENODEV;
        }

        int err = sys_zalloc(sizeof(PWM_t), device_handle);
        if (!err) {
                PWM_t *hdl = *device_handle;
                hdl->timer = major;
                hdl->channel = minor;

                /* timer is configured before the channel is enabled: board gets final settings */
                if (config) {
                        err = configure_str(hdl, config);
                }

                if (!err) {
                        set_channel(hdl, true, 0);
                } else {
                        sys_free(device_handle);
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
API_MOD_RELEASE(PWM, void *device_handle)
{
        set_channel(device_handle, false, 0);

        return sys_free(&device_handle);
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
API_MOD_OPEN(PWM, void *device_handle, u32_t flags)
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
API_MOD_CLOSE(PWM, void *device_handle, bool force)
{
        UNUSED_ARG2(device_handle, force);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Write data to device (PWM value: 16-bit or 8-bit when one byte is written).
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]          *src                    data source
 * @param[in ]           count                  number of bytes to write
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *wrcnt                  number of written bytes
 * @param[in ]           mode                   file access attributes
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_WRITE(PWM, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG1(mode);

        if (count > 0) {
                u16_t value = src[0];

                if (count > 1) {
                        value |= src[1] << 8;
                }

                set_channel(device_handle, true, value);
        }

        *wrcnt = min(count, sizeof(u16_t));
        *fpos = 0;

        return ESUCC;
}

//==============================================================================
/**
 * @brief Read data from device (PWM value).
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *dst                    data destination
 * @param[in ]           count                  number of bytes to read
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *rdcnt                  number of read bytes
 * @param[in ]           mode                   file access attributes
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_READ(PWM, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        const PWM_t *hdl = device_handle;
        const u16_t value = timer[hdl->timer].value[hdl->channel];

        if (count > 0) {
                dst[0] = value & 0xFF;
        }

        if (count > 1) {
                dst[1] = value >> 8;
        }

        *rdcnt = min(count, sizeof(u16_t));
        *fpos = 0;

        return ESUCC;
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
API_MOD_IOCTL(PWM, void *device_handle, int request, void *arg)
{
        const PWM_t *hdl = device_handle;
        const PWM_timer_t *tim = &timer[hdl->timer];

        int err = EINVAL;

        switch (request) {
        case IOCTL_PWM__SET_CONFIGURATION:
                if (arg) {
                        const PWM_config_t *conf = arg;
                        err = configure_timer(hdl, conf->prescaler, conf->reload);
                }
                break;

        case IOCTL_PWM__CONFIGURE_STR:
                if (arg) {
                        err = configure_str(hdl, arg);
                }
                break;

        case IOCTL_PWM__AUTO_ADJUST:
                if (arg) {
                        const PWM_auto_adjust_t *adj = arg;

                        if (adj->frequency > 0) {
                                u32_t prescaler = TIMER_CLOCK_HZ / (adj->reload + 1) / adj->frequency;
                                err = configure_timer(hdl, prescaler, adj->reload);
                        }
                }
                break;

        case IOCTL_PWM__GET_BASE_FREQUENCY:
                if (arg) {
                        *cast(u32_t *, arg) = TIMER_CLOCK_HZ;
                        err = ESUCC;
                }
                break;

        case IOCTL_PWM__SET_VALUE:
                if (arg) {
                        set_channel(hdl, true, *cast(const u16_t *, arg));
                        err = ESUCC;
                }
                break;

        case IOCTL_PWM__GET_VALUE:
                if (arg) {
                        *cast(u16_t *, arg) = tim->value[hdl->channel];
                        err = ESUCC;
                }
                break;

        case IOCTL_PWM__GET_RELOAD:
                if (arg) {
                        *cast(u16_t *, arg) = tim->reload;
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
API_MOD_FLUSH(PWM, void *device_handle)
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
API_MOD_STAT(PWM, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);

        device_stat->st_size = 2;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Pass settings of channel to the board model. Called in critical
 *         section: the board gets settings in order of changes.
 *
 * @param  tim          timer index
 * @param  channel      channel index
 */
//==============================================================================
static void update_board(u8_t tim, u8_t channel)
{
        _host_pwm_output(tim, channel, timer[tim].enabled[channel], TIMER_CLOCK_HZ, timer[tim].prescaler,
                timer[tim].reload, timer[tim].value[channel]);
}

//==============================================================================
/**
 * @brief  Set state and value of channel.
 *
 * @param  hdl          device handle
 * @param  enabled      channel state
 * @param  value        PWM value
 */
//==============================================================================
static void set_channel(const PWM_t *hdl, bool enabled, u16_t value)
{
        sys_critical_section_begin();

        timer[hdl->timer].enabled[hdl->channel] = enabled;
        timer[hdl->timer].value[hdl->channel] = value;

        update_board(hdl->timer, hdl->channel);

        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Configure timer (common for all channels). Values out of range are
 *         refused and the configuration is not changed.
 *
 * @param  hdl          device handle
 * @param  prescaler    prescaler (1..65536, 0 is the same as 1)
 * @param  reload       reload value (0..65535)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_timer(const PWM_t *hdl, u32_t prescaler, u32_t reload)
{
        if ((prescaler > PRESCALER_MAX) || (reload > RELOAD_MAX)) {
                return EINVAL;
        }

        sys_critical_section_begin();

        timer[hdl->timer].prescaler = max(prescaler, 1);
        timer[hdl->timer].reload = reload;

        for (u8_t ch = 0; ch < CHANNELS; ch++) {
                if (timer[hdl->timer].enabled[ch]) {
                        update_board(hdl->timer, ch);
                }
        }

        sys_critical_section_end();

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_PWM__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(const PWM_t *hdl, const char *str)
{
        u32_t prescaler = sys_opt_get_int(str, "prescaler", timer[hdl->timer].prescaler);
        u32_t reload = sys_opt_get_int(str, "reload", timer[hdl->timer].reload);

        return configure_timer(hdl, prescaler, reload);
}

/*==============================================================================
  End of file
==============================================================================*/
