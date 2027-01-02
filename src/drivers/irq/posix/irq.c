/*==============================================================================
File    irq.c

Author

Brief   IRQ driver, POSIX simulator (the board counts selected edges of the GPIO
        pin connected to the line, irq.connect() of the board script)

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
#include "../irq_ioctl.h"
#include "../irq_ddi.h"
#include "posix/host/host.h"

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define NUMBER_OF_IRQs   16
#define POLL_INTERVAL_MS 1

/*==============================================================================
  Local types, enums definitions
==============================================================================*/
/* line used by IRQ device or by other driver */
typedef struct {
        bool used;
        u8_t trigger;
        u32_t caught;     /* counter of the line at the last caught (or ignored) pulse */
        _IRQ_DDI_cb_t cb; /* callback, line is used by other driver */
        void *arg;
} line_t;

typedef struct {
        u8_t minor;
        ksem_t *wait; /* never signaled: wait of IOCTL_IRQ__CATCH interrupted by kill of process */
} IRQ_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int line_alloc(u8_t minor, _IRQ_DDI_cb_t cb, void *arg);
static void line_free(u8_t minor);
static int service(void *arg);
static bool is_pulse_pending(u8_t minor);
static int catch_pulse(IRQ_t *hdl, u32_t timeout);
static void set_trigger(u8_t minor, IRQ_config_t trigger);
static int configure_trigger(IRQ_t *hdl, IRQ_config_t trigger);
static int configure_str(IRQ_t *hdl, const char *str);

/*==============================================================================
  Local object definitions
==============================================================================*/
MODULE_NAME(IRQ);

static const _thread_attr_t SERVICE_ATTR = {
        .stack_size = _STACK_SIZE_1K,
        .priority = _PRIORITY_NORMAL,
        .detached = true,
};

static line_t lines[NUMBER_OF_IRQs];
static bool service_run;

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
                err = line_alloc(minor, NULL, NULL);
                if (!err) {
                        IRQ_t *hdl = NULL;

                        err = sys_zalloc(sizeof(IRQ_t), device_handle);
                        if (!err) {
                                hdl = *device_handle;
                                hdl->minor = minor;
                                err = sys_semaphore_create(1, 0, &hdl->wait);
                        }

                        if (!err && config) {
                                err = configure_str(hdl, config);
                        }

                        if (err) {
                                line_free(minor);

                                if (hdl) {
                                        if (hdl->wait) {
                                                sys_semaphore_destroy(hdl->wait);
                                        }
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
        IRQ_t *hdl = device_handle;

        line_free(hdl->minor);

        int err = sys_semaphore_destroy(hdl->wait);
        if (!err) {
                hdl->wait = NULL;
                err = sys_free(&device_handle);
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
        enum vfs_wr_mode mode)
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
API_MOD_READ(IRQ, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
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

        if (request == IOCTL_IRQ__TRIGGER) { // request without argument
                _host_irq_trigger(0, hdl->minor);
                err = ESUCC;

        } else if (arg) {
                switch (request) {
                case IOCTL_IRQ__CATCH:
                        err = catch_pulse(hdl, *cast(const u32_t *, arg));
                        break;

                case IOCTL_IRQ__CONFIGURE:
                        err = configure_trigger(hdl, *cast(const IRQ_config_t *, arg));
                        break;

                case IOCTL_IRQ__CONFIGURE_STR:
                        err = configure_str(hdl, arg);
                        break;

                case IOCTL_IRQ__GET_COUNTER: {
                        u32_t count;
                        if (_host_irq_counter(0, hdl->minor, &count) == 0) {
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
 * @brief  Reserve line for IRQ device or for other driver.
 *
 * @param  minor        line
 * @param  cb           callback of other driver (NULL: IRQ device)
 * @param  arg          callback argument
 *
 * @return One of errno value (EADDRINUSE: line is used).
 */
//==============================================================================
static int line_alloc(u8_t minor, _IRQ_DDI_cb_t cb, void *arg)
{
        int err = EADDRINUSE;

        sys_critical_section_begin();
        {
                if (!lines[minor].used) {
                        lines[minor] = (line_t) {.used = true,
                                .trigger = IRQ_CONFIG__IRQ_DISABLED,
                                .cb = cb,
                                .arg = arg};
                        err = ESUCC;
                }
        }
        sys_critical_section_end();

        return err;
}

//==============================================================================
/**
 * @brief  Disable and release line.
 *
 * @param  minor        line
 */
//==============================================================================
static void line_free(u8_t minor)
{
        sys_critical_section_begin();
        {
                set_trigger(minor, IRQ_CONFIG__IRQ_DISABLED);
                _host_irq_connect(0, minor, -1);
                lines[minor] = (line_t) {.used = false};
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function attaches callback to EXTI line and enables the line (driver
 *         interface, irq_ddi.h). There are no interrupts in the simulator:
 *         callbacks are called by the service thread.
 *
 * @param  line         EXTI line (0-15)
 * @param  port         GPIO port of line: 0 for PA, 1 for PB, ...
 * @param  mode         trigger
 * @param  cb           callback
 * @param  arg          callback argument
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _IRQ_DDI_attach(u8_t line, u8_t port, IRQ_config_t mode, _IRQ_DDI_cb_t cb, void *arg)
{
        if ((line >= NUMBER_OF_IRQs) || (cb == NULL) || (mode == IRQ_CONFIG__IRQ_DISABLED) ||
                (mode > IRQ_CONFIG__TRIGGER_ON_BOTH_EDGES)) {
                return EINVAL;
        }

        int err = line_alloc(line, cb, arg);
        if (err) {
                return err;
        }

        if (_host_irq_connect(0, line, port) != 0) {
                line_free(line);
                return EINVAL;
        }

        set_trigger(line, mode);

        /* thread is finished when no callback is attached */
        sys_critical_section_begin();
        bool create = !service_run;
        service_run = true;
        sys_critical_section_end();

        if (create) {
                tid_t tid;
                err = sys_thread_create(service, &SERVICE_ATTR, NULL, &tid);
                if (err) {
                        service_run = false;
                        line_free(line);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function disables EXTI line and detaches its callback (driver
 *         interface, irq_ddi.h). The callback is not called after the return.
 *
 * @param  line         EXTI line (0-15)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _IRQ_DDI_detach(u8_t line)
{
        if ((line >= NUMBER_OF_IRQs) || (lines[line].cb == NULL)) {
                return EINVAL;
        }

        line_free(line);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Service of lines used by other drivers: calls callbacks in the critical
 *         section, as from the interrupt (functions from_ISR).
 *
 * @param  arg          not used
 *
 * @return Thread is finished when no callback is attached.
 */
//==============================================================================
static int service(void *arg)
{
        UNUSED_ARG1(arg);

        bool run = true;

        while (run) {
                run = false;

                sys_critical_section_begin();
                {
                        for (u8_t i = 0; i < NUMBER_OF_IRQs; i++) {
                                if (lines[i].cb) {
                                        run = true;

                                        if (is_pulse_pending(i)) {
                                                lines[i].cb(i, lines[i].arg);
                                        }
                                }
                        }

                        service_run = run;
                }
                sys_critical_section_end();

                if (run) {
                        sys_sleep_ms(POLL_INTERVAL_MS);
                }
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Check if pulses were counted on the line since the last call. As the
 *         semaphore of the hardware driver: many pulses are reported once, pulses
 *         counted when the line is disabled are ignored. A counter set by the
 *         board to a lower value (e.g. cleared) is not a pulse.
 *
 * @param  minor        line
 *
 * @return True when pulse is pending (it is taken by this call).
 */
//==============================================================================
static bool is_pulse_pending(u8_t minor)
{
        bool pending = false;
        u32_t count;

        sys_critical_section_begin();
        {
                if (_host_irq_counter(0, minor, &count) == 0) {
                        line_t *line = &lines[minor];
                        pending = (cast(i32_t, count - line->caught) > 0) &&
                                (line->trigger != IRQ_CONFIG__IRQ_DISABLED);
                        line->caught = count;
                }
        }
        sys_critical_section_end();

        return pending;
}

//==============================================================================
/**
 * @brief  Wait for pulse of the line. A pulse counted before the call and not
 *         caught yet finishes the wait at once.
 *
 * @param  hdl          device handle
 * @param  timeout      timeout [ms]
 *
 * @return One of errno value (ETIME: timeout, ECANCELED: process is killed).
 */
//==============================================================================
static int catch_pulse(IRQ_t *hdl, u32_t timeout)
{
        clock_t tref = sys_get_uptime_ms();

        while (!is_pulse_pending(hdl->minor)) {
                if (sys_is_time_expired(tref, timeout)) {
                        return ETIME;
                }

                int err = sys_semaphore_wait(hdl->wait, POLL_INTERVAL_MS);
                if (err != ETIME) {
                        return err;
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Set trigger of the line: edges of the connected pin counted by the board.
 *
 * @param  minor        line
 * @param  trigger      trigger configuration (disabled or edge)
 */
//==============================================================================
static void set_trigger(u8_t minor, IRQ_config_t trigger)
{
        sys_critical_section_begin();
        {
                if (lines[minor].trigger == IRQ_CONFIG__IRQ_DISABLED) {
                        is_pulse_pending(minor); // pulses of disabled line are ignored
                }

                lines[minor].trigger = trigger;

                bool both = (trigger == IRQ_CONFIG__TRIGGER_ON_BOTH_EDGES);
                _host_irq_configure(0, minor, both || (trigger == IRQ_CONFIG__TRIGGER_ON_FALLING_EDGE),
                        both || (trigger == IRQ_CONFIG__TRIGGER_ON_RISING_EDGE));
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Configure trigger of the line. Level triggers are not supported, as in
 *         drivers of microcontrollers.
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

        if (trigger > IRQ_CONFIG__TRIGGER_ON_BOTH_EDGES) {
                return ENOTSUP;
        }

        set_trigger(hdl->minor, trigger);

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
