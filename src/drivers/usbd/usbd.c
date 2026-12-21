/*=========================================================================*//**
@file    usbd.c

@author  Daniel Zorychta

@brief   USB device driver (TinyUSB stack).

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


*//*==========================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "usbd_ioctl.h"
#include "usbd_lld.h"
#include "tusb.h"
#include "device/usbd_pvt.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define CDC_PORTS (__USBD_CDC_PORTS__)
#define HID_ITFS  (__USBD_HID_INTERFACES__)

#define MUTEX_TIMEOUT    _WAIT_FOREVER_MS
#define WAIT_GUARD_MS    500 /* state is checked again also without event */
#define THREAD_STOP_MS   1000
#define STRING_LEN       32
#define CDC_CHUNK        1024 /* bytes copied under mutex */
#define CDC_NOTIF_SIZE   8
#define HID_INTERVAL     10 /* polling at full speed [ms] */
#define HID_INTERVAL_HS  7  /* polling at high speed: 2^(n-1) * 125 us = 8 ms */
#define HID_RX_QUEUE_LEN 4
#define CONFIG_DESC_SIZE (TUD_CONFIG_DESC_LEN + (CDC_PORTS * TUD_CDC_DESC_LEN) + (HID_ITFS * TUD_HID_INOUT_DESC_LEN))

#define DEFAULT_VID          0x1209
#define DEFAULT_PID          0x0001
#define DEFAULT_RELEASE      0x0100
#define DEFAULT_POWER_MA     100
#define DEFAULT_MANUFACTURER "dnx RTOS"
#define DEFAULT_PRODUCT      "USB device"

_Static_assert(HID_ITFS <= USBD_HID_MAX, "USBD: too many HID interfaces");
_Static_assert(CDC_PORTS < USBD_MINOR__HID(0), "USBD: too many CDC ports");

/*==============================================================================
  Local object types
==============================================================================*/
enum string_idx {
        STR_LANG,
        STR_MANUFACTURER,
        STR_PRODUCT,
        STR_SERIAL,
        STR_COUNT,
};

/* report received from the host */
typedef struct {
        u8_t len;
        u8_t data[USBD_HID_RAW_REPORT_SIZE];
} hid_report_t;

/* USB device, common for all minor numbers */
typedef struct {
        kmtx_t *mtx;       /* configuration and calls of USB stack */
        ksem_t *stopped;   /* thread finished */
        USBD_config_t cfg; /* strings are in str */
        tid_t thread;
        volatile bool run;
        bool started; /* USB stack is initialized */
        u8_t rhport;
        u8_t users; /* initialized functions */
#if CDC_PORTS > 0
        ksem_t *cdc_rx[CDC_PORTS]; /* data received */
        ksem_t *cdc_tx[CDC_PORTS]; /* data sent, port closed */
#endif
#if HID_ITFS > 0
        ksem_t *hid_tx[HID_ITFS];   /* report sent */
        kqueue_t *hid_rx[HID_ITFS]; /* received reports */
#endif
        /* descriptors must exist until end of transfer */
        tusb_desc_device_t desc_device;
#if TUD_OPT_HIGH_SPEED
        tusb_desc_device_qualifier_t desc_qualifier;
#endif
        u8_t desc_config[CONFIG_DESC_SIZE];
        u16_t desc_string[STRING_LEN];
        char str[STR_COUNT][STRING_LEN];
} usb_t;

/* device of driver */
typedef struct {
        u8_t major;
        u8_t minor;
} usbdev_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int device_create(void);
static void device_destroy(void);
static int configure(const USBD_config_t *cfg);
static int configure_str(const char *str);
static int check_config(const USBD_config_t *cfg);
static int start(void);
static void stop(void);
static int usb_thread(void *arg);
static void wake_up(void *arg);
static void signal_all(void);
static size_t make_config_desc(bool high_speed, u8_t type);
static bool is_cdc(const usbdev_t *hdl);
static bool is_hid(const usbdev_t *hdl);
#if CDC_PORTS > 0
static bool cdc_is_connected(u8_t port);
static int cdc_write(u8_t port, const u8_t *src, size_t count, size_t *wrcnt, enum vfs_wr_mode mode);
static int cdc_read(u8_t port, u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode);
static int cdc_flush(u8_t port);
#endif
#if HID_ITFS > 0
static int hid_instance(u8_t itf);
static int hid_interface(u8_t instance);
static size_t hid_report_size(USBD_hid_type_t type);
static const u8_t *hid_report_desc(USBD_hid_type_t type, size_t *size);
static int hid_write(u8_t itf, const u8_t *src, size_t count, size_t *wrcnt, enum vfs_wr_mode mode);
static int hid_read(u8_t itf, u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode);
#endif

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(USBD);

static const _thread_attr_t THREAD_ATTR = {
        .stack_depth = _STACK_DEPTH_LOW,
        .priority = _PRIORITY_NORMAL,
        .detached = true,
};

/* callbacks of USB stack have no context, one USB device exists in the system */
static usb_t *usb;

#if HID_ITFS > 0
static const u8_t HID_DESC_MOUSE[] = {TUD_HID_REPORT_DESC_MOUSE()};
static const u8_t HID_DESC_KEYBOARD[] = {TUD_HID_REPORT_DESC_KEYBOARD()};
static const u8_t HID_DESC_RAW[] = {TUD_HID_REPORT_DESC_GENERIC_INOUT(USBD_HID_RAW_REPORT_SIZE)};
#endif

/*==============================================================================
  Exported objects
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
API_MOD_INIT(USBD, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        usbdev_t dev = {.major = major, .minor = minor};

        if ((major != 0) || ((minor != USBD_MINOR__DEVICE) && !is_cdc(&dev) && !is_hid(&dev))) {
                return ENODEV;
        }

        if (minor != USBD_MINOR__DEVICE) {
                if (!usb) {
                        dev_dbg2(major, minor, "device 0 is not initialized");
                        return ENODEV;
                }

                if (config) {
                        dev_dbg2(major, minor, "only device 0 can be configured");
                        return EINVAL;
                }
        }

        int err = sys_zalloc(sizeof(usbdev_t), device_handle);
        if (err) {
                return err;
        }

        *cast(usbdev_t *, *device_handle) = dev;

        if (minor == USBD_MINOR__DEVICE) {
                err = device_create();

                if (!err && config) {
                        err = configure_str(config);

                        if (err) {
                                device_destroy();
                        }
                }

        } else {
                err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                if (!err) {
                        usb->users++;
                        sys_mutex_unlock(usb->mtx);
                }
        }

        if (err) {
                sys_free(device_handle);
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
API_MOD_RELEASE(USBD, void *device_handle)
{
        usbdev_t *hdl = device_handle;

        int err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
        if (err) {
                return err;
        }

        if (hdl->minor != USBD_MINOR__DEVICE) {
                usb->users--;
                sys_mutex_unlock(usb->mtx);

        } else if (usb->users > 0) {
                sys_mutex_unlock(usb->mtx);
                return EBUSY; /* release functions first */

        } else {
                stop();
                sys_mutex_unlock(usb->mtx);
                device_destroy();
        }

        sys_free(&device_handle);

        return ESUCC;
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
API_MOD_OPEN(USBD, void *device_handle, u32_t flags)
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
API_MOD_CLOSE(USBD, void *device_handle, bool force)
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
API_MOD_WRITE(USBD, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG4(fpos, src, count, mode);

        usbdev_t *hdl = device_handle;

        *wrcnt = 0;

#if CDC_PORTS > 0
        if (is_cdc(hdl)) {
                return cdc_write(hdl->minor - USBD_MINOR__CDC(0), src, count, wrcnt, mode);
        }
#endif

#if HID_ITFS > 0
        if (is_hid(hdl)) {
                return hid_write(hdl->minor - USBD_MINOR__HID(0), src, count, wrcnt, mode);
        }
#endif

        UNUSED_ARG1(hdl);

        return ENOTSUP;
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
API_MOD_READ(USBD, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG4(fpos, dst, count, mode);

        usbdev_t *hdl = device_handle;

        *rdcnt = 0;

#if CDC_PORTS > 0
        if (is_cdc(hdl)) {
                return cdc_read(hdl->minor - USBD_MINOR__CDC(0), dst, count, rdcnt, mode);
        }
#endif

#if HID_ITFS > 0
        if (is_hid(hdl)) {
                return hid_read(hdl->minor - USBD_MINOR__HID(0), dst, count, rdcnt, mode);
        }
#endif

        UNUSED_ARG1(hdl);

        return ENOTSUP;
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
API_MOD_IOCTL(USBD, void *device_handle, int request, void *arg)
{
        usbdev_t *hdl = device_handle;

        bool control = (request == IOCTL_USBD__CONNECT) || (request == IOCTL_USBD__DISCONNECT);

        if (!arg && !control) {
                return EINVAL;
        }

        if (hdl->minor != USBD_MINOR__DEVICE) {
                if (control || (request == IOCTL_USBD__CONFIGURE) || (request == IOCTL_USBD__CONFIGURE_STR)) {
                        return EPERM; /* device 0 */
                }
        }

        int err = ESUCC;

        switch (request) {
        case IOCTL_USBD__CONFIGURE:
                err = configure(arg);
                break;

        case IOCTL_USBD__CONFIGURE_STR:
                err = configure_str(arg);
                break;

        case IOCTL_USBD__GET_STATUS:
                err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                if (!err) {
                        USBD_status_t *status = arg;
                        status->connected = usb->started && tud_connected();
                        status->configured = usb->started && tud_mounted();
                        status->suspended = usb->started && tud_suspended();
                        status->high_speed = usb->started && (tud_speed_get() == TUSB_SPEED_HIGH);
                        sys_mutex_unlock(usb->mtx);
                }
                break;

        case IOCTL_USBD__CONNECT:
        case IOCTL_USBD__DISCONNECT:
                err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                if (!err) {
                        if (!usb->started) {
                                err = EPERM;

                        } else if (request == IOCTL_USBD__CONNECT) {
                                _USBD_LLD__connect(true);
                                tud_connect();

                        } else {
                                tud_disconnect();
                                _USBD_LLD__connect(false);
                        }

                        sys_mutex_unlock(usb->mtx);
                }
                break;

#if CDC_PORTS > 0
        case IOCTL_USBD__GET_CDC_STATUS:
                if (!is_cdc(hdl)) {
                        return EBADRQC;
                }

                err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                if (!err) {
                        u8_t port = hdl->minor - USBD_MINOR__CDC(0);
                        cdc_line_coding_t line;
                        memset(&line, 0, sizeof(line));

                        if (usb->started) {
                                tud_cdc_n_get_line_coding(port, &line);
                        }

                        USBD_CDC_status_t *status = arg;
                        status->baud = line.bit_rate;
                        status->data_bits = line.data_bits;
                        status->parity = line.parity;
                        status->stop_bits = line.stop_bits;
                        status->connected = cdc_is_connected(port);
                        status->rts = usb->started && (tud_cdc_n_get_line_state(port) & 2);
                        sys_mutex_unlock(usb->mtx);
                }
                break;
#endif

        default:
                err = EBADRQC;
                break;
        }

        return err;
}

//==============================================================================
/**
 * @brief Flush device: wait until data are transmitted.
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_FLUSH(USBD, void *device_handle)
{
#if CDC_PORTS > 0
        usbdev_t *hdl = device_handle;

        if (is_cdc(hdl)) {
                return cdc_flush(hdl->minor - USBD_MINOR__CDC(0));
        }
#else
        UNUSED_ARG1(device_handle);
#endif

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
API_MOD_STAT(USBD, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);

        device_stat->st_size = 0;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function creates object of USB device.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int device_create(void)
{
        int err = sys_zalloc(sizeof(usb_t), cast(void **, &usb));
        if (err) {
                return err;
        }

        err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &usb->mtx);

        if (!err) {
                err = sys_semaphore_create(1, 0, &usb->stopped);
        }

#if CDC_PORTS > 0
        for (int i = 0; !err && (i < CDC_PORTS); i++) {
                err = sys_semaphore_create(1, 0, &usb->cdc_rx[i]);
                if (!err) {
                        err = sys_semaphore_create(1, 0, &usb->cdc_tx[i]);
                }
        }
#endif

#if HID_ITFS > 0
        for (int i = 0; !err && (i < HID_ITFS); i++) {
                err = sys_semaphore_create(1, 0, &usb->hid_tx[i]);
                if (!err) {
                        err = sys_queue_create(HID_RX_QUEUE_LEN, sizeof(hid_report_t), &usb->hid_rx[i]);
                }
        }
#endif

        if (err) {
                device_destroy();
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function destroys object of USB device (USB stack is stopped).
 */
//==============================================================================
static void device_destroy(void)
{
#if CDC_PORTS > 0
        for (int i = 0; i < CDC_PORTS; i++) {
                if (usb->cdc_rx[i]) {
                        sys_semaphore_destroy(usb->cdc_rx[i]);
                }

                if (usb->cdc_tx[i]) {
                        sys_semaphore_destroy(usb->cdc_tx[i]);
                }
        }
#endif

#if HID_ITFS > 0
        for (int i = 0; i < HID_ITFS; i++) {
                if (usb->hid_tx[i]) {
                        sys_semaphore_destroy(usb->hid_tx[i]);
                }

                if (usb->hid_rx[i]) {
                        sys_queue_destroy(usb->hid_rx[i]);
                }
        }
#endif

        if (usb->stopped) {
                sys_semaphore_destroy(usb->stopped);
        }

        if (usb->mtx) {
                sys_mutex_destroy(usb->mtx);
        }

        sys_free(cast(void **, &usb));
}

//==============================================================================
/**
 * @brief  Function configures USB device and connects it to the host.
 *
 * @param  cfg          configuration
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int configure(const USBD_config_t *cfg)
{
        int err = check_config(cfg);
        if (err) {
                return err;
        }

        err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
        if (err) {
                return err;
        }

        stop();

        usb->cfg = *cfg;

        /* strings of caller */
        usb->cfg.manufacturer = NULL;
        usb->cfg.product = NULL;
        usb->cfg.serial = NULL;

        sys_strlcpy(usb->str[STR_MANUFACTURER], cfg->manufacturer ? cfg->manufacturer : DEFAULT_MANUFACTURER,
                STRING_LEN);
        sys_strlcpy(usb->str[STR_PRODUCT], cfg->product ? cfg->product : DEFAULT_PRODUCT, STRING_LEN);

        if (cfg->serial) {
                sys_strlcpy(usb->str[STR_SERIAL], cfg->serial, STRING_LEN);
        } else {
                u32_t uid[3] = {0, 0, 0};
                _USBD_LLD__get_uid(uid);
                sys_strfmt(usb->str[STR_SERIAL], STRING_LEN, "%08X%08X%08X", uid[0], uid[1], uid[2]);
        }

        err = start();

        sys_mutex_unlock(usb->mtx);

        return err;
}

//==============================================================================
/**
 * @brief  Function configures USB device by configuration string.
 *
 * @param  str          configuration string
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int configure_str(const char *str)
{
        static const char *const PORT[] = {[USBD_PORT__FS] = "fs", [USBD_PORT__HS] = "hs"};
        static const char *const SPEED[] = {[USBD_SPEED__HIGH] = "high", [USBD_SPEED__FULL] = "full"};
        static const char *const HID[] = {[USBD_HID__NONE] = "none",
                [USBD_HID__MOUSE] = "mouse",
                [USBD_HID__KEYBOARD] = "keyboard",
                [USBD_HID__RAW] = "raw"};

        char manufacturer[STRING_LEN];
        char product[STRING_LEN];
        char serial[STRING_LEN];

        USBD_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));

        int port = sys_opt_get_enum(str, "port", PORT, ARRAY_SIZE(PORT), USBD_PORT__FS);
        int speed = sys_opt_get_enum(str, "speed", SPEED, ARRAY_SIZE(SPEED), USBD_SPEED__HIGH);
        int hid0 = sys_opt_get_enum(str, "hid0", HID, ARRAY_SIZE(HID), USBD_HID__NONE);
        int hid1 = sys_opt_get_enum(str, "hid1", HID, ARRAY_SIZE(HID), USBD_HID__NONE);
        int cdc = sys_opt_get_int(str, "cdc", 0);

        if ((port < 0) || (speed < 0) || (hid0 < 0) || (hid1 < 0) || (cdc < 0) || (cdc > UINT8_MAX)) {
                return EINVAL;
        }

        cfg.port = port;
        cfg.speed = speed;
        cfg.cdc = cdc;
        cfg.hid[0] = hid0;
        cfg.hid[1] = hid1;
        cfg.vid = sys_opt_get_int(str, "vid", DEFAULT_VID);
        cfg.pid = sys_opt_get_int(str, "pid", DEFAULT_PID);
        cfg.release = sys_opt_get_int(str, "release", DEFAULT_RELEASE);
        cfg.power_ma = sys_opt_get_int(str, "power_ma", DEFAULT_POWER_MA);
        cfg.self_powered = sys_opt_get_bool(str, "self_powered", false);
        cfg.vbus_sense = sys_opt_get_bool(str, "vbus_sense", false);

        if (sys_opt_get_str_copy(str, "manufacturer", manufacturer, sizeof(manufacturer))) {
                cfg.manufacturer = manufacturer;
        }

        if (sys_opt_get_str_copy(str, "product", product, sizeof(product))) {
                cfg.product = product;
        }

        if (sys_opt_get_str_copy(str, "serial", serial, sizeof(serial))) {
                cfg.serial = serial;
        }

        int pullup_port = sys_opt_get_int(str, "pullup_port", -1);
        int pullup_pin = sys_opt_get_int(str, "pullup_pin", -1);
        cfg.pullup_used = (pullup_port >= 0) && (pullup_pin >= 0);
        cfg.pullup_port_idx = pullup_port;
        cfg.pullup_pin_idx = pullup_pin;
        cfg.pullup_active_low = sys_opt_get_bool(str, "pullup_low", false);

        return configure(&cfg);
}

//==============================================================================
/**
 * @brief  Function checks configuration.
 *
 * @param  cfg          configuration
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int check_config(const USBD_config_t *cfg)
{
        if ((cfg->port > USBD_PORT__HS) || (cfg->speed > USBD_SPEED__FULL) || (cfg->power_ma > 500)) {
                return EINVAL;
        }

        u32_t endpoints = 2U * cfg->cdc;
        u32_t functions = cfg->cdc;

        for (size_t i = 0; i < USBD_HID_MAX; i++) {
                if (cfg->hid[i] > USBD_HID__RAW) {
                        return EINVAL;
                }

                if (cfg->hid[i] != USBD_HID__NONE) {
                        endpoints++;
                        functions++;

                        if ((i + 1) > HID_ITFS) {
                                dev_dbg2(0, 0, "hid%u not enabled in kernel configuration", cast(uint, i));
                                return ENOSPC;
                        }
                }
        }

        if (cfg->cdc > CDC_PORTS) {
                dev_dbg2(0, 0, "%u serial ports in kernel configuration", CDC_PORTS);
                return ENOSPC;
        }

        if (functions == 0) {
                dev_dbg2(0, 0, "no function selected");
                return EINVAL;
        }

        u8_t available = _USBD_LLD__get_endpoints(cfg->port);

        if (available == 0) {
                dev_dbg2(0, 0, "port not available");
                return ENODEV;
        }

        if (endpoints > available) {
                dev_dbg2(0, 0, "%u endpoints required, %u available", cast(uint, endpoints), available);
                return ENOSPC;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function starts USB stack (called with mutex).
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int start(void)
{
        int err = _USBD_LLD__init(&usb->cfg, &usb->rhport);
        if (err) {
                return err;
        }

        const tusb_rhport_init_t init = {
                .role = TUSB_ROLE_DEVICE,
                .speed = TUD_OPT_HIGH_SPEED ? TUSB_SPEED_HIGH : TUSB_SPEED_FULL,
        };

        if (!tud_rhport_init(usb->rhport, &init)) {
                tud_deinit(usb->rhport);
                _USBD_LLD__release();
                dev_dbg2(0, 0, "USB stack error");
                return EIO;
        }

        _USBD_LLD__set_speed(&usb->cfg);

        usb->run = true;
        err = sys_thread_create(usb_thread, &THREAD_ATTR, NULL, &usb->thread);

        if (err) {
                dev_dbg2(0, 0, "thread not created (error %d)", err);
                usb->run = false;
                tud_deinit(usb->rhport);
                _USBD_LLD__release();

        } else {
                usb->started = true;
                _USBD_LLD__connect(true);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function stops USB stack (called with mutex). The thread is finished
 *         by itself, because it can own mutexes of USB stack.
 */
//==============================================================================
static void stop(void)
{
        if (!usb->started) {
                return;
        }

        usb->started = false;
        _USBD_LLD__connect(false);

        usb->run = false;
        usbd_defer_func(wake_up, NULL, false);

        if (sys_semaphore_wait(usb->stopped, THREAD_STOP_MS) != ESUCC) {
                dev_dbg2(0, 0, "thread not finished");
                sys_thread_destroy(usb->thread);
        }

        tud_deinit(usb->rhport);
        _USBD_LLD__release();

        signal_all();
}

//==============================================================================
/**
 * @brief  Thread of USB stack: handles events of the peripheral and requests
 *         of the host. Callbacks tud_*_cb() are called by this thread.
 *
 * @param  arg          not used
 *
 * @return Exit status.
 */
//==============================================================================
static int usb_thread(void *arg)
{
        UNUSED_ARG1(arg);

        while (usb->run) {
                tud_task_ext(UINT32_MAX, false);
        }

        sys_semaphore_signal(usb->stopped);

        return 0;
}

//==============================================================================
/**
 * @brief  Function executed by thread of USB stack to finish waiting for event.
 *
 * @param  arg          not used
 */
//==============================================================================
static void wake_up(void *arg)
{
        UNUSED_ARG1(arg);
}

//==============================================================================
/**
 * @brief  Function wakes up all threads waiting for data or buffers (state of
 *         connection changed).
 */
//==============================================================================
static void signal_all(void)
{
#if CDC_PORTS > 0
        for (int i = 0; i < CDC_PORTS; i++) {
                sys_semaphore_signal(usb->cdc_tx[i]);
        }
#endif

#if HID_ITFS > 0
        for (int i = 0; i < HID_ITFS; i++) {
                sys_semaphore_signal(usb->hid_tx[i]);
        }
#endif
}

//==============================================================================
/**
 * @brief  Function checks if device is virtual serial port.
 *
 * @param  hdl          device
 *
 * @return If device is serial port then true is returned.
 */
//==============================================================================
static bool is_cdc(const usbdev_t *hdl)
{
        return (hdl->minor >= USBD_MINOR__CDC(0)) && (hdl->minor < USBD_MINOR__CDC(CDC_PORTS));
}

//==============================================================================
/**
 * @brief  Function checks if device is HID interface.
 *
 * @param  hdl          device
 *
 * @return If device is HID interface then true is returned.
 */
//==============================================================================
static bool is_hid(const usbdev_t *hdl)
{
        return (hdl->minor >= USBD_MINOR__HID(0)) && (hdl->minor < USBD_MINOR__HID(HID_ITFS));
}

//==============================================================================
/**
 * @brief  Function creates configuration descriptor in usb->desc_config.
 *
 * @param  high_speed   descriptor for high speed
 * @param  type         type of descriptor (configuration, other speed)
 *
 * @return Size of descriptor.
 */
//==============================================================================
static size_t make_config_desc(bool high_speed, u8_t type)
{
        u8_t *desc = usb->desc_config;
        size_t size = TUD_CONFIG_DESC_LEN;
        u8_t itf = 0;
        u8_t ep = 1;

        UNUSED_ARG2(high_speed, ep);

#if CDC_PORTS > 0
        for (int i = 0; i < usb->cfg.cdc; i++) {
                const u16_t bulk = high_speed ? 512 : 64;
                const u8_t cdc[] = {
                        TUD_CDC_DESCRIPTOR(itf, 0, 0x80 | ep, CDC_NOTIF_SIZE, ep + 1, 0x80 | (ep + 1), bulk)};
                memcpy(&desc[size], cdc, sizeof(cdc));
                size += sizeof(cdc);
                itf += 2;
                ep += 2;
        }
#endif

#if HID_ITFS > 0
        for (int i = 0; i < HID_ITFS; i++) {
                USBD_hid_type_t type_ = usb->cfg.hid[i];
                if (type_ == USBD_HID__NONE) {
                        continue;
                }

                const u8_t interval = high_speed ? HID_INTERVAL_HS : HID_INTERVAL;
                size_t len = 0;
                hid_report_desc(type_, &len);

                if (type_ == USBD_HID__RAW) {
                        const u8_t hid[] = {TUD_HID_INOUT_DESCRIPTOR(itf, 0, HID_ITF_PROTOCOL_NONE, len, ep, 0x80 | ep,
                                CFG_TUD_HID_EP_BUFSIZE, interval)};
                        memcpy(&desc[size], hid, sizeof(hid));
                        size += sizeof(hid);

                } else {
                        const u8_t protocol = (type_ == USBD_HID__MOUSE) ? HID_ITF_PROTOCOL_MOUSE
                                                                         : HID_ITF_PROTOCOL_KEYBOARD;
                        const u8_t hid[] = {
                                TUD_HID_DESCRIPTOR(itf, 0, protocol, len, 0x80 | ep, CFG_TUD_HID_EP_BUFSIZE, interval)};
                        memcpy(&desc[size], hid, sizeof(hid));
                        size += sizeof(hid);
                }

                itf++;
                ep++;
        }
#endif

        const u8_t header[] = {TUD_CONFIG_DESCRIPTOR(1, itf, 0, size,
                usb->cfg.self_powered ? TUSB_DESC_CONFIG_ATT_SELF_POWERED : 0, usb->cfg.power_ma)};
        memcpy(desc, header, sizeof(header));
        desc[1] = type;

        return size;
}

#if CDC_PORTS > 0
//==============================================================================
/**
 * @brief  Function checks if port is open on the host (called with mutex).
 *
 * @param  port         serial port
 *
 * @return If sent data can be received then true is returned.
 */
//==============================================================================
static bool cdc_is_connected(u8_t port)
{
        return usb->started && tud_cdc_n_connected(port);
}

//==============================================================================
/**
 * @brief  Function writes data to serial port.
 *
 * @param  port         serial port
 * @param  src          data
 * @param  count        number of bytes
 * @param  wrcnt        number of written bytes
 * @param  mode         write mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int cdc_write(u8_t port, const u8_t *src, size_t count, size_t *wrcnt, enum vfs_wr_mode mode)
{
        while (count > 0) {
                int err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                bool connected = cdc_is_connected(port);
                size_t n = 0;

                if (usb->started) {
                        n = tud_cdc_n_write(port, src, min(count, (size_t)CDC_CHUNK));
                        tud_cdc_n_write_flush(port);
                }

                sys_mutex_unlock(usb->mtx);

                if (!connected) {
                        /* nobody receives data (the buffer keeps the last ones) */
                        *wrcnt += count;
                        break;
                }

                src += n;
                count -= n;
                *wrcnt += n;

                if (n == 0) {
                        if (mode == VFS_WR_MODE_NON_BLOCKING) {
                                break;
                        }

                        sys_semaphore_wait(usb->cdc_tx[port], WAIT_GUARD_MS);
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function reads data from serial port.
 *
 * @param  port         serial port
 * @param  dst          buffer
 * @param  count        number of bytes
 * @param  rdcnt        number of read bytes
 * @param  mode         read mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int cdc_read(u8_t port, u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode)
{
        while (count > 0) {
                int err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                size_t n = usb->started ? tud_cdc_n_read(port, dst, min(count, (size_t)CDC_CHUNK)) : 0;

                sys_mutex_unlock(usb->mtx);

                dst += n;
                count -= n;
                *rdcnt += n;

                if (n == 0) {
                        if ((mode == VFS_RD_MODE_NON_BLOCKING) || ((mode == VFS_RD_MODE_NON_STRICT) && (*rdcnt > 0))) {
                                break;
                        }

                        sys_semaphore_wait(usb->cdc_rx[port], WAIT_GUARD_MS);
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function waits until data of serial port are taken by the host.
 *
 * @param  port         serial port
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int cdc_flush(u8_t port)
{
        for (;;) {
                int err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                bool empty = !cdc_is_connected(port) || (tud_cdc_n_write_available(port) == CFG_TUD_CDC_TX_BUFSIZE);

                sys_mutex_unlock(usb->mtx);

                if (empty) {
                        return ESUCC;
                }

                sys_semaphore_wait(usb->cdc_tx[port], WAIT_GUARD_MS);
        }
}
#endif /* CDC_PORTS > 0 */

#if HID_ITFS > 0
//==============================================================================
/**
 * @brief  Function returns instance number of USB stack (interfaces of type
 *         "none" do not exist in descriptor).
 *
 * @param  itf          HID interface of driver
 *
 * @return Instance number, -1 if interface is not used.
 */
//==============================================================================
static int hid_instance(u8_t itf)
{
        int instance = -1;

        for (int i = 0; i <= itf; i++) {
                if (usb->cfg.hid[i] != USBD_HID__NONE) {
                        instance++;
                }
        }

        return (usb->cfg.hid[itf] != USBD_HID__NONE) ? instance : -1;
}

//==============================================================================
/**
 * @brief  Function returns interface of driver for instance of USB stack.
 *
 * @param  instance     instance number of USB stack
 *
 * @return HID interface of driver, -1 if not found.
 */
//==============================================================================
static int hid_interface(u8_t instance)
{
        for (int i = 0; i < HID_ITFS; i++) {
                if (hid_instance(i) == instance) {
                        return i;
                }
        }

        return -1;
}

//==============================================================================
/**
 * @brief  Function returns size of report sent to the host.
 *
 * @param  type         type of interface
 *
 * @return Size of report.
 */
//==============================================================================
static size_t hid_report_size(USBD_hid_type_t type)
{
        switch (type) {
        case USBD_HID__MOUSE:
                return sizeof(USBD_HID_mouse_report_t);
        case USBD_HID__KEYBOARD:
                return sizeof(USBD_HID_keyboard_report_t);
        case USBD_HID__RAW:
                return USBD_HID_RAW_REPORT_SIZE;
        default:
                return 0;
        }
}

//==============================================================================
/**
 * @brief  Function returns report descriptor.
 *
 * @param  type         type of interface
 * @param  size         size of descriptor
 *
 * @return Descriptor.
 */
//==============================================================================
static const u8_t *hid_report_desc(USBD_hid_type_t type, size_t *size)
{
        switch (type) {
        case USBD_HID__MOUSE:
                *size = sizeof(HID_DESC_MOUSE);
                return HID_DESC_MOUSE;
        case USBD_HID__KEYBOARD:
                *size = sizeof(HID_DESC_KEYBOARD);
                return HID_DESC_KEYBOARD;
        default:
                *size = sizeof(HID_DESC_RAW);
                return HID_DESC_RAW;
        }
}

//==============================================================================
/**
 * @brief  Function sends report to the host.
 *
 * @param  itf          HID interface
 * @param  src          report
 * @param  count        size of report
 * @param  wrcnt        number of written bytes
 * @param  mode         write mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int hid_write(u8_t itf, const u8_t *src, size_t count, size_t *wrcnt, enum vfs_wr_mode mode)
{
        u8_t report[USBD_HID_RAW_REPORT_SIZE];

        for (;;) {
                int err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                int instance = hid_instance(itf);
                size_t size = hid_report_size(usb->cfg.hid[itf]);
                bool sent = false;

                if (!usb->started || (instance < 0) || !tud_ready()) {
                        err = ENOTCONN;

                } else if ((count == 0) || (count > size)) {
                        err = EINVAL;

                } else if (tud_hid_n_ready(instance)) {
                        memset(report, 0, sizeof(report));
                        memcpy(report, src, count);
                        sent = tud_hid_n_report(instance, 0, report, size);
                }

                sys_mutex_unlock(usb->mtx);

                if (sent) {
                        *wrcnt = count;
                }

                if (err || sent) {
                        return err;
                }

                if (mode == VFS_WR_MODE_NON_BLOCKING) {
                        return ESUCC;
                }

                /* previous report is not sent yet */
                sys_semaphore_wait(usb->hid_tx[itf], WAIT_GUARD_MS);
        }
}

//==============================================================================
/**
 * @brief  Function reads report received from the host.
 *
 * @param  itf          HID interface
 * @param  dst          buffer
 * @param  count        size of buffer (rest of longer report is lost)
 * @param  rdcnt        number of read bytes
 * @param  mode         read mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int hid_read(u8_t itf, u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode)
{
        hid_report_t report;

        int err = sys_queue_receive(usb->hid_rx[itf], &report,
                (mode == VFS_RD_MODE_NON_BLOCKING) ? 0 : _WAIT_FOREVER_MS);
        if (!err) {
                *rdcnt = min(count, (size_t)report.len);
                memcpy(dst, report.data, *rdcnt);
        }

        return ESUCC;
}
#endif /* HID_ITFS > 0 */

/*==============================================================================
  Callbacks of USB stack (thread of USB stack)
==============================================================================*/

//==============================================================================
/**
 * @brief  Device descriptor.
 *
 * @return Descriptor.
 */
//==============================================================================
const uint8_t *tud_descriptor_device_cb(void)
{
        const USBD_config_t *cfg = &usb->cfg;

        /* serial port uses interface association descriptor */
        bool iad = cfg->cdc > 0;

        usb->desc_device = (tusb_desc_device_t) {
                .bLength = sizeof(tusb_desc_device_t),
                .bDescriptorType = TUSB_DESC_DEVICE,
                .bcdUSB = 0x0200,
                .bDeviceClass = iad ? TUSB_CLASS_MISC : 0,
                .bDeviceSubClass = iad ? MISC_SUBCLASS_COMMON : 0,
                .bDeviceProtocol = iad ? MISC_PROTOCOL_IAD : 0,
                .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
                .idVendor = cfg->vid,
                .idProduct = cfg->pid,
                .bcdDevice = cfg->release,
                .iManufacturer = STR_MANUFACTURER,
                .iProduct = STR_PRODUCT,
                .iSerialNumber = STR_SERIAL,
                .bNumConfigurations = 1,
        };

        return cast(const uint8_t *, &usb->desc_device);
}

//==============================================================================
/**
 * @brief  Configuration descriptor.
 *
 * @param  index        configuration index
 *
 * @return Descriptor.
 */
//==============================================================================
const uint8_t *tud_descriptor_configuration_cb(uint8_t index)
{
        UNUSED_ARG1(index);

        make_config_desc(tud_speed_get() == TUSB_SPEED_HIGH, TUSB_DESC_CONFIGURATION);

        return usb->desc_config;
}

#if TUD_OPT_HIGH_SPEED
//==============================================================================
/**
 * @brief  Device qualifier descriptor (parameters of device at other speed).
 *
 * @return Descriptor, NULL if device supports only full speed.
 */
//==============================================================================
const uint8_t *tud_descriptor_device_qualifier_cb(void)
{
        if (!_USBD_LLD__is_high_speed(&usb->cfg)) {
                return NULL;
        }

        const tusb_desc_device_t *dev = cast(const tusb_desc_device_t *, tud_descriptor_device_cb());

        usb->desc_qualifier = (tusb_desc_device_qualifier_t) {
                .bLength = sizeof(tusb_desc_device_qualifier_t),
                .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
                .bcdUSB = 0x0200,
                .bDeviceClass = dev->bDeviceClass,
                .bDeviceSubClass = dev->bDeviceSubClass,
                .bDeviceProtocol = dev->bDeviceProtocol,
                .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
                .bNumConfigurations = 1,
                .bReserved = 0,
        };

        return cast(const uint8_t *, &usb->desc_qualifier);
}

//==============================================================================
/**
 * @brief  Configuration descriptor of other speed.
 *
 * @param  index        configuration index
 *
 * @return Descriptor, NULL if device supports only full speed.
 */
//==============================================================================
const uint8_t *tud_descriptor_other_speed_configuration_cb(uint8_t index)
{
        UNUSED_ARG1(index);

        if (!_USBD_LLD__is_high_speed(&usb->cfg)) {
                return NULL;
        }

        make_config_desc(tud_speed_get() != TUSB_SPEED_HIGH, TUSB_DESC_OTHER_SPEED_CONFIG);

        return usb->desc_config;
}
#endif /* TUD_OPT_HIGH_SPEED */

//==============================================================================
/**
 * @brief  String descriptor.
 *
 * @param  index        string index
 * @param  langid       language ID (not used)
 *
 * @return Descriptor, NULL if string does not exist.
 */
//==============================================================================
const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
        UNUSED_ARG1(langid);

        if (index >= STR_COUNT) {
                return NULL;
        }

        size_t len = 0;

        if (index == STR_LANG) {
                usb->desc_string[++len] = 0x0409; /* English (US) */
        } else {
                const char *str = usb->str[index];
                while (str[len] && (len < (STRING_LEN - 1))) {
                        u8_t c = str[len];
                        usb->desc_string[++len] = (c < 0x80) ? c : '?';
                }
        }

        usb->desc_string[0] = (TUSB_DESC_STRING << 8) | ((len + 1) * sizeof(u16_t));

        return usb->desc_string;
}

//==============================================================================
/**
 * @brief  Device is configured by the host.
 */
//==============================================================================
void tud_mount_cb(void)
{
        signal_all();
}

//==============================================================================
/**
 * @brief  Device is not configured (reset of bus, disconnection).
 */
//==============================================================================
void tud_umount_cb(void)
{
        signal_all();
}

//==============================================================================
/**
 * @brief  Bus is suspended.
 *
 * @param  remote_wakeup_en     host allows wake up by the device (not used)
 */
//==============================================================================
void tud_suspend_cb(bool remote_wakeup_en)
{
        UNUSED_ARG1(remote_wakeup_en);

        signal_all();
}

#if CDC_PORTS > 0
//==============================================================================
/**
 * @brief  Serial port received data.
 *
 * @param  itf          serial port
 */
//==============================================================================
void tud_cdc_rx_cb(uint8_t itf)
{
        sys_semaphore_signal(usb->cdc_rx[itf]);
}

//==============================================================================
/**
 * @brief  Serial port sent data.
 *
 * @param  itf          serial port
 */
//==============================================================================
void tud_cdc_tx_complete_cb(uint8_t itf)
{
        sys_semaphore_signal(usb->cdc_tx[itf]);
}

//==============================================================================
/**
 * @brief  Serial port is opened or closed by the host.
 *
 * @param  itf          serial port
 * @param  dtr          DTR state
 * @param  rts          RTS state
 */
//==============================================================================
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
        UNUSED_ARG2(dtr, rts);

        sys_semaphore_signal(usb->cdc_tx[itf]);
}
#endif /* CDC_PORTS > 0 */

#if HID_ITFS > 0
//==============================================================================
/**
 * @brief  Report descriptor of HID interface.
 *
 * @param  instance     instance number
 *
 * @return Descriptor.
 */
//==============================================================================
const uint8_t *tud_hid_descriptor_report_cb(uint8_t instance)
{
        size_t size = 0;
        int itf = hid_interface(instance);
        return hid_report_desc((itf >= 0) ? usb->cfg.hid[itf] : USBD_HID__NONE, &size);
}

//==============================================================================
/**
 * @brief  Host reads report by control request (not supported).
 *
 * @param  instance     instance number
 * @param  report_id    report ID
 * @param  report_type  report type
 * @param  buffer       buffer
 * @param  reqlen       size of buffer
 *
 * @return Size of report (0: request is rejected).
 */
//==============================================================================
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t *buffer,
        uint16_t reqlen)
{
        UNUSED_ARG5(instance, report_id, report_type, buffer, reqlen);

        return 0;
}

//==============================================================================
/**
 * @brief  Host sent report (control request or OUT endpoint).
 *
 * @param  instance     instance number
 * @param  report_id    report ID
 * @param  report_type  report type
 * @param  buffer       report
 * @param  bufsize      size of report
 */
//==============================================================================
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t const *buffer,
        uint16_t bufsize)
{
        UNUSED_ARG2(report_id, report_type);

        int itf = hid_interface(instance);
        if (itf < 0) {
                return;
        }

        hid_report_t report;
        report.len = min(bufsize, sizeof(report.data));
        memcpy(report.data, buffer, report.len);

        /* the oldest report is lost when nobody reads reports */
        while (sys_queue_send(usb->hid_rx[itf], &report, 0) != ESUCC) {
                hid_report_t old;
                sys_queue_receive(usb->hid_rx[itf], &old, 0);
        }
}

//==============================================================================
/**
 * @brief  Report was sent to the host.
 *
 * @param  instance     instance number
 * @param  report       report
 * @param  len          size of report
 */
//==============================================================================
void tud_hid_report_complete_cb(uint8_t instance, uint8_t const *report, uint16_t len)
{
        UNUSED_ARG2(report, len);

        int itf = hid_interface(instance);
        if (itf >= 0) {
                sys_semaphore_signal(usb->hid_tx[itf]);
        }
}
#endif /* HID_ITFS > 0 */

/*==============================================================================
  End of file
==============================================================================*/
