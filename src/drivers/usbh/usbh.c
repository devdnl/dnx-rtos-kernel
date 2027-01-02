/*=========================================================================*//**
@file    usbh.c

@author  Daniel Zorychta

@brief   USB host driver (TinyUSB stack): port, hubs, disks (mass storage),
         serial ports, keyboards, mice and gamepads.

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
         file: LICENSES/LicenseRef-dnx-RTOS.txt.


*//*==========================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "usbh_ioctl.h"
#include "usbh_lld.h"
#include "usbh_hid.h"
#include "tusb.h"
#include "class/cdc/cdc.h"
#include "host/hcd.h"
#include "host/usbh_pvt.h"
#include "host/hub.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define DEVICES      (CFG_TUH_DEVICE_MAX)
#define HUBS         (CFG_TUH_HUB)
#define DISKS        (__USBH_MSC_DISKS__)
#define DISK_ID      (__USBH_DISK_ID__)
#define SERIAL_PORTS (CFG_TUH_CDC)
#define HID_ITFS     (CFG_TUH_HID)
#define GAMEPADS     (min(HID_ITFS, USBH_GAMEPAD_MAX))
#define XBOX_PADS    (min(GAMEPADS, DEVICES))

#define MUTEX_TIMEOUT      _WAIT_FOREVER_MS
#define THREAD_STOP_MS     10000
#define THREAD_POLL_MS     1000
#define PORT_OFF_MS        500 /* restart of the port: device without supply */
#define PORT_TRIES         3   /* device which cannot be configured */
#define CONFIGURE_MS       20000
#define CONNECTION_MS      ((HUBS > 0) ? 15000 : 5000) /* enumeration after restart of the port */
#define REMOVAL_MS         1000                        /* hub reports disconnection later than transfers fail */
#define INITIALIZE_MS      3000 /* enumeration of device connected a moment ago */
#define POLL_MS            10
#define READY_TIMEOUT_MS   5000 /* start of the disk */
#define RETRY_MS           50
#define COMMAND_TIMEOUT_MS 5000
#define READ_TIMEOUT_MS    5000
#define WRITE_TIMEOUT_MS   10000 /* pendrives stop for seconds to erase flash memory */
#define TRANSFER_TRIES     4
#define TRANSFER_SIZE_MAX  65536
#define DEFAULT_BLOCK_SIZE 512
#define MAX_BLOCK_SIZE     4096
#define LANG_ID_ENGLISH    0x0409
#define SENSE_SIZE         18
#define CAPACITY_SIZE      8
#define CDB_SIZE           16
#define SERIAL_CHUNK       1024 /* bytes copied under mutex */
#define WAIT_GUARD_MS      100
#define CONTROL_TIMEOUT_MS 5000 /* configuration of serial port */
#define CONTROL_RETRY_MS   10
#define CONTROL_TRIES      5
#define STRING_TRIES       50   /* full queue of control requests */
#define PORT_SCAN_MS       5000 /* from connection of the last device to check of hub ports */
#define HUB_PORT_BITS      4    /* one level of @ref device_t.location */
#define HUB_PORT_MASK      ((1 << HUB_PORT_BITS) - 1)
#define TEXT_FIFO_SIZE     128 /* power of 2, multiple of event size */
#define MOUSE_FIFO_SIZE    8   /* power of 2 */
#define PAD_FIFO_SIZE      8   /* power of 2 */
#define XBOX_SUBCLASS      0x5D /* Xbox 360 interface of vendor class */
#define XBOX_PROTOCOL      0x01 /* gamepad */
#define XBOX_BUF_SIZE      64
#define KEY_CAPS_LOCK      0x39
#define KEY_SCROLL_LOCK    0x47
#define KEY_NUM_LOCK       0x53
#define KEY_MODIFIERS      0xE0
#define LEDS_UNKNOWN       0xFF

/* additional sense codes */
#define ASC_BECOMING_READY 0x04
#define ASC_MEDIUM_CHANGED 0x28

_Static_assert((DISKS > 0) && (DISKS <= USBH_MSC_MAX), "USBH: incorrect number of disks");
_Static_assert(SERIAL_PORTS <= USBH_SERIAL_MAX, "USBH: incorrect number of serial ports");
#if SERIAL_PORTS > 0
_Static_assert(CFG_TUH_CDC_RX_BUFSIZE >= TUH_EPSIZE_BULK_MAX, "USBH: too small receive buffer of serial port");
#endif
_Static_assert((TEXT_FIFO_SIZE % sizeof(USBH_keyboard_event_t)) == 0, "USBH: incorrect size of buffer");

/*==============================================================================
  Local object types
==============================================================================*/
enum disk_state {
        DISK__EMPTY, /* not used: the next disk is accepted */
        DISK__READY,
        DISK__LOST, /* disconnected: open files cannot use other disk */
};

typedef struct {
        enum disk_state state;
        u32_t blocks;
        u32_t block_size;
        u32_t connection; /* number of connection (1..) of the disk in use */
        u32_t identity;   /* identity of device in use */
        u16_t location;   /* hub port of device in use */
        u16_t files;      /* open files */
        volatile u8_t addr;      /* address of connected device, 0: not connected */
        u8_t lun;                /* logical unit of the device */
        volatile bool recovered; /* the same disk is accepted after restart of the port */
#if DISK_ID
        USBH_disk_config_t cfg;
#endif
} disk_t;

/* connected device (not a hub), index: address - 1 */
typedef struct {
        volatile bool configured; /* configured by USB stack, names are read */
        volatile bool ready;      /* status is valid */
        bool string_active;       /* name is being received */
        u8_t string;              /* received name */
        u8_t string_tries;
        u8_t hid_found;    /* HID interfaces, also not supported by configuration */
        u8_t serial_found; /* CDC-ACM ports */
        u16_t location;    /* ports of hubs, the last one in the lowest bits, 0: connected directly */
        u32_t connection;  /* number of connection (1..) */
        u32_t identity;
        u16_t desc_string[USBH_STRING_LEN + 1];
        USBH_status_t status;
} device_t;

/* serial port, adapter is configured by USB thread */
typedef struct {
        USBH_serial_config_t cfg;
        ksem_t *rx;                  /* data received, port disconnected */
        ksem_t *tx;                  /* data sent, port disconnected */
        ksem_t *configured;          /* configuration finished */
        kmtx_t *cfg_mtx;             /* one configuration at a time */
        volatile bool set_coding;    /* requests of configuration */
        volatile bool set_lines;
        u8_t tries;
        int err;                     /* result of configuration */
} serial_t;

/* HID interface, used by USB thread */
typedef struct {
        _USBH_HID_layout_t layout;
        u8_t keys[_USBH_HID_KEYS_SIZE]; /* pressed keys */
        u8_t buttons;
        u8_t leds;      /* state of LEDs sent to the keyboard */
        u8_t report[2]; /* report of LEDs */
        u8_t addr;      /* address of device, 0: not used */
        u8_t pad;       /* number of gamepad from 1, 0: not a gamepad */
} hid_itf_t;

/* keyboard: all interfaces with keys */
typedef struct {
        USBH_keyboard_config_t cfg;
        ksem_t *rx;
        u16_t files;
        u8_t modifiers;
        u8_t locks;
        u8_t repeat; /* repeated key, 0: none */
        clock_t trepeat;
        u32_t repeat_time;
        u8_t fifo[TEXT_FIFO_SIZE]; /* characters or events */
        u32_t head;
        u32_t tail;
} keyboard_t;

/* mouse: all interfaces with movement */
typedef struct {
        ksem_t *rx;
        u16_t files;
        u8_t buttons;
        USBH_mouse_event_t fifo[MOUSE_FIFO_SIZE];
        u32_t head;
        u32_t tail;
} mouse_t;

typedef struct {
        ksem_t *rx;
        u16_t files;
        USBH_gamepad_state_t state; /* current state */
        USBH_gamepad_state_t fifo[PAD_FIFO_SIZE];
        u32_t head;
        u32_t tail;
} gamepad_t;

/* gamepad with Xbox 360 protocol, used by USB thread */
typedef struct {
        u8_t addr; /* address of device, 0: not used */
        u8_t itf;  /* number of interface */
        u8_t ep_in;
        u8_t ep_out;
        u16_t size; /* size of packet */
        u8_t pad;   /* number of gamepad from 1, 0: not connected */
} xbox_t;

/* USB host, common for all minor numbers */
typedef struct {
        kmtx_t *mtx;       /* configuration */
        kmtx_t *io_mtx;    /* disks, one command at a time */
        kmtx_t *stack_mtx; /* USB stack: start of transfer, restart of the port */
        ksem_t *stopped;   /* thread finished */
        USBH_config_t cfg;
        tid_t thread;
        volatile bool run;
        volatile bool restart; /* request of the port restart */
        bool started;          /* thread is running */
        bool active;           /* USB stack is initialized */
        u8_t rhport;
        u8_t users; /* initialized disks */

        /* connected devices, written by the thread */
        volatile bool detected; /* device in the port (events of USB stack) */
        volatile bool lost;     /* device was disconnected from the port: nothing is recovered */
        clock_t trestart;       /* the last restart of the port */
        u32_t connections;
        u32_t recoveries;
        device_t device[DEVICES];

        /* command executed by the thread */
        struct {
                ksem_t *done;
                volatile u32_t number;
                volatile u32_t removed; /* number of command of removed device, 0: none */
                u8_t addr;              /* address of device */
                volatile bool active;
                int err;
                bool passed;
        } cmd;

        disk_t disk[DISKS];

        volatile bool control_active; /* control request of serial port or keyboard is executed */
        u8_t control_addr;            /* address of device */

#if HUBS > 0
        /* check of hub ports: device which was not configured is reported */
        struct {
                volatile clock_t tattach; /* the last connection */
                volatile bool request;
                volatile bool active; /* status of port is read */
                u8_t hub;             /* number of hub (0..) */
                u8_t port;
                u8_t status[4];
        } scan;
#endif

#if SERIAL_PORTS > 0
        serial_t serial[SERIAL_PORTS];
#endif

#if HID_ITFS > 0
        hid_itf_t hid[HID_ITFS];
        keyboard_t keyboard;
        mouse_t mouse;
        gamepad_t gamepad[GAMEPADS];
        xbox_t xbox[XBOX_PADS];
#endif
} usb_t;

/* device of driver */
typedef struct {
        u8_t major;
        u8_t minor;
} usbdev_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int host_create(void);
static void host_destroy(void);
static int configure(const USBH_config_t *cfg);
static int configure_str(const char *str);
static int start(void);
static void stop(void);
static int port_start(void);
static void port_stop(void);
static int usb_thread(void *arg);
static bool is_configuration_stuck(void);
static bool disable_stuck_device(void);
#if HUBS > 0
static void port_disabled(tuh_xfer_t *xfer);
static void scan_ports(void);
static void port_status(tuh_xfer_t *xfer);
#endif
static void recover_disks(void);
static device_t *get_device(u8_t addr);
static const device_t *find_device(const usbdev_t *hdl);
static int get_device_status(u8_t number, USBH_status_t *status);
static void copy_status(const device_t *dev, USBH_status_t *status);
static u16_t get_location(u8_t addr);
static void print_location(u16_t location, char *str, size_t size);
static void print_functions(const USBH_status_t *status, char *str, size_t size);
static void get_next_string(device_t *dev);
static void string_received(tuh_xfer_t *xfer);
static void device_ready(device_t *dev);
static bool wait_for_disk(u8_t disk, u32_t timeout);
static bool is_disk_removed(u8_t disk);
static void restart_port(void);
static u32_t command_begin(u8_t addr);
static void command_finish(u32_t number, int err, bool passed);
static bool command_complete(uint8_t addr, const tuh_msc_complete_data_t *data);
static void reset_complete(uint8_t addr, bool success, uintptr_t arg);
static int command_wait_done(u32_t timeout);
static int command_wait(u32_t timeout);
static int scsi_transfer(u8_t disk_num, const u8_t *cdb, size_t cdb_len, bool in, void *buf, u32_t len, u32_t timeout,
        bool *passed);
static int scsi_command(u8_t disk_num, const u8_t *cdb, size_t cdb_len, bool in, void *buf, u32_t len, u32_t timeout);
static int msc_reset(u8_t disk_num);
#if DISK_ID
static int disk_configure(u8_t disk_num, const USBH_disk_config_t *cfg, u16_t own_files);
static int disk_configure_str(u8_t disk_num, const char *str, u16_t own_files);
static bool parse_hex(const char **str, u16_t *val);
#endif
static bool disk_is_selected(const disk_t *disk);
static bool disk_accepts(const disk_t *disk, const device_t *dev);
static u8_t disk_connect_all(const device_t *dev);
static bool disk_connect(const device_t *dev, u8_t lun);
static int disk_identify(u8_t disk_num);
static int disk_prepare(u8_t disk_num);
static int disk_transfer(u8_t disk_num, bool write, u8_t *buf, size_t count, u64_t pos, size_t *done);
static bool is_disk(const usbdev_t *hdl);
static u8_t disk_number(const usbdev_t *hdl);
static bool is_serial(const usbdev_t *hdl);
static bool is_keyboard(const usbdev_t *hdl);
static bool is_mouse(const usbdev_t *hdl);
static bool is_gamepad(const usbdev_t *hdl);
static u32_t service(void);
static bool count_init(void);
static uint16_t count_open(uint8_t rhport, uint8_t dev_addr, const tusb_desc_interface_t *desc, uint16_t max_len);
static void count_close(uint8_t dev_addr);
#if SERIAL_PORTS > 0
static void wake_up(void);
static void wake_up_call(void *arg);
#endif

#if SERIAL_PORTS > 0
static int serial_create(void);
static void serial_destroy(void);
static int serial_configure(u8_t port, const USBH_serial_config_t *cfg);
static int serial_configure_str(u8_t port, const char *str);
static bool serial_is_connected(u8_t port);
static bool serial_service(void);
static void serial_configured(tuh_xfer_t *xfer);
static int serial_write(u8_t port, const u8_t *src, size_t count, size_t *wrcnt, enum vfs_wr_mode mode);
static int serial_read(u8_t port, u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode);
static int serial_flush(u8_t port);
#endif

#if HID_ITFS > 0
static int hid_create(void);
static void hid_destroy(void);
static int keyboard_configure(const USBH_keyboard_config_t *cfg);
static int keyboard_configure_str(const char *str);
static void keyboard_open(void);
static void keyboard_close(void);
static bool keyboard_leds(void);
static u32_t keyboard_repeat(void);
static void keyboard_update(hid_itf_t *itf, const u8_t *keys);
static void keyboard_key(u8_t key, bool pressed);
static void keyboard_put(const void *data, size_t size);
static void keyboard_text(u8_t key);
static int keyboard_read(u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode);
static void mouse_open(void);
static void mouse_close(void);
static void mouse_update(hid_itf_t *itf, const _USBH_HID_state_t *state);
static int mouse_read(u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode);
static i16_t add_limited(i16_t a, i16_t b);
static void gamepad_open(gamepad_t *pad);
static void gamepad_close(gamepad_t *pad);
static u8_t gamepad_connect(void);
static void gamepad_update(gamepad_t *pad, const USBH_gamepad_state_t *state);
static int gamepad_read(gamepad_t *pad, u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode);
static bool xbox_init(void);
static bool xbox_deinit(void);
static uint16_t xbox_open(uint8_t rhport, uint8_t dev_addr, const tusb_desc_interface_t *desc, uint16_t max_len);
static bool xbox_set_config(uint8_t dev_addr, uint8_t itf_num);
static void xbox_start(tuh_xfer_t *xfer);
static xbox_t *xbox_get(u8_t addr);
static void xbox_receive(xbox_t *xbox);
static bool xbox_xfer(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t result, uint32_t len);
static void xbox_close(uint8_t dev_addr);
#endif

static void put_be32(u8_t *buf, u32_t val);
static u32_t get_be32(const u8_t *buf);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(USBH);

static const _thread_attr_t THREAD_ATTR = {
        .stack_size = _STACK_SIZE_2K,
        .priority = _PRIORITY_NORMAL,
        .detached = true,
};

/* class drivers added to TinyUSB, called before its own drivers */
static const usbh_class_driver_t CLASS_DRIVER[] = {
        /* the first one only counts interfaces, it is never used by an interface */
        {
                .name = "COUNT",
                .init = count_init,
                .open = count_open,
                .close = count_close,
        },
#if HID_ITFS > 0
        {
                .name = "XBOX",
                .init = xbox_init,
                .deinit = xbox_deinit,
                .open = xbox_open,
                .set_config = xbox_set_config,
                .xfer_cb = xbox_xfer,
                .close = xbox_close,
        },
#endif
};

#if HID_ITFS > 0
/* transfer buffers of Xbox 360 gamepad */
CFG_TUH_MEM_SECTION static struct {
        TUH_EPBUF_DEF(in, XBOX_BUF_SIZE);
        TUH_EPBUF_DEF(out, XBOX_BUF_SIZE);
} xbox_buf[XBOX_PADS];
#endif

/* callbacks of USB stack have no context, one USB host exists in the system */
static usb_t *usb;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/
//==============================================================================
/**
 * @brief  Initialize device.
 *
 * @param  device_handle device allocated memory
 * @param  major        major device number
 * @param  minor        minor device number
 * @param  config       configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_INIT(USBH, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        usbdev_t dev = {.major = major, .minor = minor};

        if ((major != 0) ||
                ((minor != USBH_MINOR__HOST) && !is_disk(&dev) && !is_serial(&dev) && !is_keyboard(&dev) &&
                        !is_mouse(&dev) && !is_gamepad(&dev))) {
                return ENODEV;
        }

        if (minor != USBH_MINOR__HOST) {
                if (!usb) {
                        dev_dbg2(major, minor, "device 0 is not initialized");
                        return ENODEV;
                }

                if (config && !is_serial(&dev) && !is_keyboard(&dev) && !(DISK_ID && is_disk(&dev))) {
                        dev_dbg2(major, minor, "device has no configuration");
                        return EINVAL;
                }
        }

        int err = sys_zalloc(sizeof(usbdev_t), device_handle);
        if (err) {
                return err;
        }

        *cast(usbdev_t *, *device_handle) = dev;

        if (minor == USBH_MINOR__HOST) {
                err = host_create();

                if (!err && config) {
                        err = configure_str(config);

                        if (err) {
                                host_destroy();
                        }
                }

        } else {
#if SERIAL_PORTS > 0
                if (is_serial(&dev) && config) {
                        err = serial_configure_str(minor - USBH_MINOR__SERIAL(0), config);
                }
#endif
#if HID_ITFS > 0
                if (is_keyboard(&dev) && config) {
                        err = keyboard_configure_str(config);
                }
#endif
#if DISK_ID
                if (is_disk(&dev) && config) {
                        err = disk_configure_str(disk_number(&dev), config, 0);
                }
#endif

                if (!err) {
                        err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
                }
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
 * @brief  Release device.
 *
 * @param  device_handle device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_RELEASE(USBH, void *device_handle)
{
        usbdev_t *hdl = device_handle;

        int err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
        if (err) {
                return err;
        }

        if (hdl->minor != USBH_MINOR__HOST) {
                usb->users--;
                sys_mutex_unlock(usb->mtx);

#if DISK_ID
                if (is_disk(hdl)) {
                        const USBH_disk_config_t cfg = {.id_used = false};
                        disk_configure(disk_number(hdl), &cfg, 0);
                }
#endif

        } else if (usb->users > 0) {
                sys_mutex_unlock(usb->mtx);
                return EBUSY; /* release other devices first */

        } else {
                stop();
                sys_mutex_unlock(usb->mtx);
                host_destroy();
        }

        sys_free(&device_handle);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Open device. The disk can be opened without medium.
 *
 * @param  device_handle device allocated memory
 * @param  flags        file operation flags (O_RDONLY, O_WRONLY, O_RDWR)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_OPEN(USBH, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        usbdev_t *hdl = device_handle;

#if HID_ITFS > 0
        if (is_keyboard(hdl)) {
                keyboard_open();
        } else if (is_mouse(hdl)) {
                mouse_open();
        } else if (is_gamepad(hdl)) {
                gamepad_open(&usb->gamepad[hdl->minor - USBH_MINOR__GAMEPAD(0)]);
        }
#endif

        if (!is_disk(hdl)) {
                return ESUCC;
        }

        int err = sys_mutex_lock(usb->io_mtx, MUTEX_TIMEOUT);
        if (!err) {
                usb->disk[disk_number(hdl)].files++;
                disk_prepare(disk_number(hdl)); /* size of blocks is read by the system after open */
                sys_mutex_unlock(usb->io_mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Close device. The next disk is accepted when all files are closed.
 *
 * @param  device_handle device allocated memory
 * @param  force        device force close (true)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_CLOSE(USBH, void *device_handle, bool force)
{
        UNUSED_ARG1(force);

        usbdev_t *hdl = device_handle;

#if HID_ITFS > 0
        if (is_keyboard(hdl)) {
                keyboard_close();
        } else if (is_mouse(hdl)) {
                mouse_close();
        } else if (is_gamepad(hdl)) {
                gamepad_close(&usb->gamepad[hdl->minor - USBH_MINOR__GAMEPAD(0)]);
        }
#endif

        if (!is_disk(hdl)) {
                return ESUCC;
        }

        int err = sys_mutex_lock(usb->io_mtx, MUTEX_TIMEOUT);
        if (!err) {
                disk_t *disk = &usb->disk[disk_number(hdl)];

                if (disk->files > 0) {
                        disk->files--;
                }

                if (disk->files == 0) {
                        disk->state = DISK__EMPTY;
                }

                sys_mutex_unlock(usb->io_mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Write data to device.
 *
 * @param  device_handle device allocated memory
 * @param  src          data source
 * @param  count        number of bytes
 * @param  fpos         file position
 * @param  wrcnt        number of written bytes
 * @param  mode         write mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_WRITE(USBH, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG1(mode);

        usbdev_t *hdl = device_handle;

        *wrcnt = 0;

#if SERIAL_PORTS > 0
        if (is_serial(hdl)) {
                return serial_write(hdl->minor - USBH_MINOR__SERIAL(0), src, count, wrcnt, mode);
        }
#endif

        if (!is_disk(hdl)) {
                return ENOTSUP;
        }

        return disk_transfer(disk_number(hdl), true, const_cast(src), count, *fpos, wrcnt);
}

//==============================================================================
/**
 * @brief  Read data from device.
 *
 * @param  device_handle device allocated memory
 * @param  dst          data destination
 * @param  count        number of bytes
 * @param  fpos         file position
 * @param  rdcnt        number of read bytes
 * @param  mode         read mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_READ(USBH, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        usbdev_t *hdl = device_handle;

        *rdcnt = 0;

#if SERIAL_PORTS > 0
        if (is_serial(hdl)) {
                return serial_read(hdl->minor - USBH_MINOR__SERIAL(0), dst, count, rdcnt, mode);
        }
#endif

#if HID_ITFS > 0
        if (is_keyboard(hdl)) {
                return keyboard_read(dst, count, rdcnt, mode);
        } else if (is_mouse(hdl)) {
                return mouse_read(dst, count, rdcnt, mode);
        } else if (is_gamepad(hdl)) {
                return gamepad_read(&usb->gamepad[hdl->minor - USBH_MINOR__GAMEPAD(0)], dst, count, rdcnt, mode);
        }
#endif

        if (!is_disk(hdl)) {
                return ENOTSUP;
        }

        return disk_transfer(disk_number(hdl), false, dst, count, *fpos, rdcnt);
}

//==============================================================================
/**
 * @brief  IO control.
 *
 * @param  device_handle device allocated memory
 * @param  request      request
 * @param  arg          request's argument
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_IOCTL(USBH, void *device_handle, int request, void *arg)
{
        usbdev_t *hdl = device_handle;

        if (!arg && (request != IOCTL_STORAGE__INITIALIZE)) {
                return EINVAL;
        }

        int err = ESUCC;

        switch (request) {
        case IOCTL_USBH__CONFIGURE:
                err = (hdl->minor == USBH_MINOR__HOST) ? configure(arg) : EPERM;
                break;

        case IOCTL_USBH__CONFIGURE_STR:
                if (hdl->minor == USBH_MINOR__HOST) {
                        err = configure_str(arg);
#if SERIAL_PORTS > 0
                } else if (is_serial(hdl)) {
                        err = serial_configure_str(hdl->minor - USBH_MINOR__SERIAL(0), arg);
#endif
#if HID_ITFS > 0
                } else if (is_keyboard(hdl)) {
                        err = keyboard_configure_str(arg);
#endif
#if DISK_ID
                } else if (is_disk(hdl)) {
                        err = disk_configure_str(disk_number(hdl), arg, 1);
#endif
                } else {
                        err = EPERM;
                }
                break;

#if SERIAL_PORTS > 0
        case IOCTL_USBH__SET_SERIAL_CONFIG:
                err = is_serial(hdl) ? serial_configure(hdl->minor - USBH_MINOR__SERIAL(0), arg) : EBADRQC;
                break;

        case IOCTL_USBH__GET_SERIAL_CONFIG:
                if (is_serial(hdl)) {
                        *cast(USBH_serial_config_t *, arg) = usb->serial[hdl->minor - USBH_MINOR__SERIAL(0)].cfg;
                } else {
                        err = EBADRQC;
                }
                break;
#endif

#if HID_ITFS > 0
        case IOCTL_USBH__SET_KEYBOARD_CONFIG:
                err = is_keyboard(hdl) ? keyboard_configure(arg) : EBADRQC;
                break;

        case IOCTL_USBH__GET_KEYBOARD_CONFIG:
                if (is_keyboard(hdl)) {
                        *cast(USBH_keyboard_config_t *, arg) = usb->keyboard.cfg;
                } else {
                        err = EBADRQC;
                }
                break;

        case IOCTL_USBH__GET_GAMEPAD_STATE:
                if (is_gamepad(hdl)) {
                        sys_critical_section_begin();
                        *cast(USBH_gamepad_state_t *, arg) = usb->gamepad[hdl->minor - USBH_MINOR__GAMEPAD(0)].state;
                        sys_critical_section_end();
                } else {
                        err = EBADRQC;
                }
                break;
#endif

#if DISK_ID
        case IOCTL_USBH__SET_DISK_CONFIG:
                err = is_disk(hdl) ? disk_configure(disk_number(hdl), arg, 1) : EBADRQC;
                break;

        case IOCTL_USBH__GET_DISK_CONFIG:
                if (is_disk(hdl)) {
                        *cast(USBH_disk_config_t *, arg) = usb->disk[disk_number(hdl)].cfg;
                } else {
                        err = EBADRQC;
                }
                break;
#endif

        case IOCTL_USBH__GET_STATUS:
                sys_critical_section_begin();
                copy_status(find_device(hdl), arg);
                sys_critical_section_end();
                break;

        case IOCTL_USBH__GET_DEVICE_STATUS: {
                USBH_device_status_t *status = arg;
                err = get_device_status(status->device, &status->status);
                break;
        }

        case IOCTL_USBH__GET_MANUFACTURER_STRING:
        case IOCTL_USBH__GET_PRODUCT_STRING:
        case IOCTL_USBH__GET_SERIAL_STRING: {
                usbh_buf_t *buf = arg;

                if (!buf->ptr || !buf->len) {
                        return EINVAL;
                }

                const device_t *dev = find_device(hdl);
                if (!dev) {
                        return ENOMEDIUM;
                }

                const char *str = (request == IOCTL_USBH__GET_MANUFACTURER_STRING) ? dev->status.manufacturer
                        : (request == IOCTL_USBH__GET_PRODUCT_STRING)              ? dev->status.product
                                                                                   : dev->status.serial;
                sys_strlcpy(buf->ptr, str, buf->len);
                break;
        }

        case IOCTL_STORAGE__INITIALIZE:
                if (!is_disk(hdl)) {
                        return EBADRQC;
                }

                wait_for_disk(disk_number(hdl), INITIALIZE_MS);

                err = sys_mutex_lock(usb->io_mtx, MUTEX_TIMEOUT);
                if (!err) {
                        /* the connected disk is accepted also by files opened before */
                        usb->disk[disk_number(hdl)].state = DISK__EMPTY;
                        err = disk_prepare(disk_number(hdl));
                        sys_mutex_unlock(usb->io_mtx);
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
 * @brief  Flush device. Serial port: wait until data is sent. Disks: each write
 *         is finished by the disk, there is nothing to wait for. SYNCHRONIZE
 *         CACHE is not sent: write cache of pendrives is not reported and some
 *         of them stop working after unknown command.
 *
 * @param  device_handle device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_FLUSH(USBH, void *device_handle)
{
        UNUSED_ARG1(device_handle);

#if SERIAL_PORTS > 0
        usbdev_t *hdl = device_handle;

        if (is_serial(hdl)) {
                return serial_flush(hdl->minor - USBH_MINOR__SERIAL(0));
        }
#endif

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Device information (without access to the disk).
 *
 * @param  device_handle device allocated memory
 * @param  device_stat  device status
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_STAT(USBH, void *device_handle, struct vfs_dev_stat *device_stat)
{
        usbdev_t *hdl = device_handle;

        device_stat->st_size = 0;

        if (is_disk(hdl)) {
                const disk_t *disk = &usb->disk[disk_number(hdl)];

                device_stat->st_blksize = DEFAULT_BLOCK_SIZE;

                if ((disk->state == DISK__READY) && (disk->addr != 0)) {
                        device_stat->st_blksize = disk->block_size;
                        device_stat->st_size = cast(u64_t, disk->blocks) * disk->block_size;
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function creates object of USB host.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int host_create(void)
{
        int err = sys_zalloc(sizeof(usb_t), cast(void **, &usb));
        if (err) {
                return err;
        }

        err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &usb->mtx);

        if (!err) {
                err = sys_mutex_create(KMTX_TYPE_NORMAL, &usb->io_mtx);
        }

        if (!err) {
                err = sys_mutex_create(KMTX_TYPE_NORMAL, &usb->stack_mtx);
        }

        if (!err) {
                err = sys_semaphore_create(1, 0, &usb->stopped);
        }

        if (!err) {
                err = sys_semaphore_create(1, 0, &usb->cmd.done);
        }

#if SERIAL_PORTS > 0
        if (!err) {
                err = serial_create();
        }
#endif

#if HID_ITFS > 0
        if (!err) {
                err = hid_create();
        }
#endif

        if (err) {
                host_destroy();
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function destroys object of USB host (USB stack is stopped).
 */
//==============================================================================
static void host_destroy(void)
{
#if HID_ITFS > 0
        hid_destroy();
#endif

#if SERIAL_PORTS > 0
        serial_destroy();
#endif

        if (usb->cmd.done) {
                sys_semaphore_destroy(usb->cmd.done);
        }

        if (usb->stopped) {
                sys_semaphore_destroy(usb->stopped);
        }

        if (usb->stack_mtx) {
                sys_mutex_destroy(usb->stack_mtx);
        }

        if (usb->io_mtx) {
                sys_mutex_destroy(usb->io_mtx);
        }

        if (usb->mtx) {
                sys_mutex_destroy(usb->mtx);
        }

        sys_free(cast(void **, &usb));
}

//==============================================================================
/**
 * @brief  Function configures USB host and enables the port.
 *
 * @param  cfg          configuration
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int configure(const USBH_config_t *cfg)
{
        if (cfg->port > USBH_PORT__HS) {
                return EINVAL;
        }

        int err = sys_mutex_lock(usb->mtx, MUTEX_TIMEOUT);
        if (!err) {
                stop();
                usb->cfg = *cfg;
                err = start();
                sys_mutex_unlock(usb->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures USB host by configuration string.
 *
 * @param  str          configuration string
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int configure_str(const char *str)
{
        static const char *const PORT[] = {[USBH_PORT__FS] = "fs", [USBH_PORT__HS] = "hs"};

        USBH_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));

        int port = sys_opt_get_enum(str, "port", PORT, ARRAY_SIZE(PORT), USBH_PORT__FS);
        if (port < 0) {
                return EINVAL;
        }

        int vbus_port = sys_opt_get_int(str, "vbus_port", -1);
        int vbus_pin = sys_opt_get_int(str, "vbus_pin", -1);

        cfg.port = port;
        cfg.vbus_used = (vbus_port >= 0) && (vbus_pin >= 0);
        cfg.vbus_port_idx = vbus_port;
        cfg.vbus_pin_idx = vbus_pin;
        cfg.vbus_active_low = sys_opt_get_bool(str, "vbus_low", false);

        int reset_port = sys_opt_get_int(str, "phy_rst_port", -1);
        int reset_pin = sys_opt_get_int(str, "phy_rst_pin", -1);

        cfg.phy_reset_used = (reset_port >= 0) && (reset_pin >= 0);
        cfg.phy_reset_port_idx = reset_port;
        cfg.phy_reset_pin_idx = reset_pin;
        cfg.phy_reset_active_low = sys_opt_get_bool(str, "phy_rst_low", false);

        return configure(&cfg);
}

//==============================================================================
/**
 * @brief  Function starts USB stack and its thread (called with mutex).
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int start(void)
{
        int err = port_start();
        if (err) {
                return err;
        }

        usb->run = true;
        usb->restart = false;
        err = sys_thread_create(usb_thread, &THREAD_ATTR, NULL, &usb->thread);

        if (err) {
                dev_dbg2(0, 0, "thread not created (error %d)", err);
                usb->run = false;
                port_stop();
        } else {
                usb->started = true;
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
        usb->run = false;

        sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);
        if (usb->active) {
                tuh_task_stop(); /* wakes up the thread */
        }
        sys_mutex_unlock(usb->stack_mtx);

        if (sys_semaphore_wait(usb->stopped, THREAD_STOP_MS) != ESUCC) {
                dev_dbg2(0, 0, "thread not finished");
                sys_thread_destroy(usb->thread);
        }

        port_stop();
}

//==============================================================================
/**
 * @brief  Function starts the peripheral and USB stack and enables VBUS.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int port_start(void)
{
        usb->detected = false;

        int err = _USBH_LLD__init(&usb->cfg, &usb->rhport);
        if (err) {
                return err;
        }

        const tusb_rhport_init_t init = {
                .role = TUSB_ROLE_HOST,
                .speed = TUH_OPT_HIGH_SPEED ? TUSB_SPEED_HIGH : TUSB_SPEED_FULL,
        };

        if (!tuh_rhport_init(usb->rhport, &init)) {
                tuh_deinit(usb->rhport);
                _USBH_LLD__release();
                dev_dbg2(0, 0, "USB stack error");
                return EIO;
        }

        _USBH_LLD__power_on();
        usb->active = true;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function stops USB stack and the peripheral. The thread is finished or
 *         it calls this function. Executed command is finished with error.
 */
//==============================================================================
static void port_stop(void)
{
        sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);

        if (usb->active) {
                usb->active = false;
                tuh_deinit(usb->rhport);
                _USBH_LLD__release();
        }

        usb->control_active = false;
#if HUBS > 0
        usb->scan.active = false;
#endif

        sys_mutex_unlock(usb->stack_mtx);

        /* buffer is not used by the peripheral from now */
        command_finish(usb->cmd.number, ENOMEDIUM, false);
}

//==============================================================================
/**
 * @brief  Thread of USB stack: handles events of the peripheral. Callbacks tuh_*()
 *         are called by this thread.
 *
 * @param  arg          not used
 *
 * @return Exit status.
 */
//==============================================================================
static int usb_thread(void *arg)
{
        UNUSED_ARG1(arg);

        bool detected = false;
        u8_t tries = 0;
        clock_t tstuck = sys_get_uptime_ms();
        clock_t tcorrect = tstuck;

        while (usb->run) {
                const u32_t poll = service();

                if (usb->active) {
                        tuh_task_ext(poll, false);
                } else {
                        sys_sleep_ms(POLL_MS); /* the port was not started again */
                }

                if (detected != usb->detected) {
                        detected = usb->detected;
                        printk("USBH: device %s", detected ? "detected" : "disconnected");
                }

                if (usb->cmd.removed != 0) {
                        /* transfers of removed device are finished by USB stack before */
                        command_finish(usb->cmd.removed, ENOMEDIUM, false);
                        usb->cmd.removed = 0;
                }

                if (usb->lost) {
                        tries = 0;
                        for (size_t i = 0; i < DISKS; i++) {
                                usb->disk[i].recovered = false;
                        }
                        usb->lost = false;
                }

                /* USB stack has no time limit of mass storage commands during configuration */
                if (detected && is_configuration_stuck()) {
                        tcorrect = sys_get_uptime_ms();

                        if (sys_is_time_expired(tstuck, CONFIGURE_MS)) {
                                if (disable_stuck_device()) {
                                        tstuck = sys_get_uptime_ms();
                                } else if (tries < PORT_TRIES) {
                                        tries++;
                                        usb->restart = true;
                                }
                        }
                } else {
                        tstuck = sys_get_uptime_ms();

                        /* other devices of the hub can work between restarts */
                        if (sys_is_time_expired(tcorrect, CONFIGURE_MS)) {
                                tries = 0;
                        }
                }

                if (usb->restart && usb->run) {
                        detected = false;
                        usb->recoveries++;
                        printk("USBH: no response, restart of the port");

                        recover_disks();
                        port_stop();
                        sys_sleep_ms(PORT_OFF_MS);

                        if (port_start() != ESUCC) {
                                printk("USBH: port not started");
                        }

                        usb->trestart = sys_get_uptime_ms();
                        tstuck = usb->trestart;
                        usb->restart = false;
                }
        }

        usb->restart = false;
        sys_semaphore_signal(usb->stopped);

        return 0;
}

//==============================================================================
/**
 * @brief  Function checks if configuration of devices is not finished (USB thread).
 *
 * @return If any device is not ready or there is no device then true is returned.
 */
//==============================================================================
static bool is_configuration_stuck(void)
{
        bool found = false;

        for (u8_t addr = 1; addr <= (DEVICES + HUBS); addr++) {
                if (tuh_connected(addr)) {
                        if ((addr <= DEVICES) ? !get_device(addr)->ready : !tuh_mounted(addr)) {
                                return true;
                        }
                        found = true;
                }
        }

        return !found;
}

//==============================================================================
/**
 * @brief  Function disables port of hub with device which is not configured. USB
 *         stack configures one device at a time, so other devices of the hub
 *         wait for it. The port is enabled again when the device is replaced.
 *
 * @return If the port was disabled then true is returned, false: there is no such
 *         device connected to a hub.
 */
//==============================================================================
static bool disable_stuck_device(void)
{
#if HUBS > 0
        for (u8_t addr = 1; addr <= DEVICES; addr++) {
                tuh_bus_info_t bus;

                if (tuh_connected(addr) && !get_device(addr)->ready && tuh_bus_info_get(addr, &bus) &&
                        (bus.hub_addr != 0)) {

                        char str[32];
                        print_location(get_location(addr), str, sizeof(str));
                        printk("USBH: device does not respond, disabled%s", str);

                        hub_port_clear_feature(bus.hub_addr, bus.hub_port, HUB_FEATURE_PORT_ENABLE, port_disabled, 0);

                        const hcd_event_t event = {
                                .rhport = usb->rhport,
                                .event_id = HCD_EVENT_DEVICE_REMOVE,
                                .connection = {.hub_addr = bus.hub_addr, .hub_port = bus.hub_port},
                        };
                        hcd_event_handler(&event, false);

                        return true;
                }
        }
#endif

        return false;
}

#if HUBS > 0
//==============================================================================
/**
 * @brief  Port of hub is disabled (USB thread).
 *
 * @param  xfer         transfer
 */
//==============================================================================
static void port_disabled(tuh_xfer_t *xfer)
{
        UNUSED_ARG1(xfer);
}

//==============================================================================
/**
 * @brief  Function reads status of hub ports some time after connection of the last
 *         device (USB thread). USB stack disables port of device which cannot be
 *         configured and does not report it.
 */
//==============================================================================
static void scan_ports(void)
{
        if (!usb->scan.request || usb->scan.active) {
                return;
        }

        if (is_configuration_stuck()) {
                usb->scan.tattach = sys_get_uptime_ms();
        }

        if (!sys_is_time_expired(usb->scan.tattach, PORT_SCAN_MS)) {
                usb->scan.hub = 0;
                usb->scan.port = 1;
                return;
        }

        for (; usb->scan.hub < HUBS; usb->scan.hub++, usb->scan.port = 1) {
                const u8_t addr = DEVICES + 1 + usb->scan.hub;

                if ((usb->scan.port <= HUB_PORT_MASK) && tuh_mounted(addr)) {
                        const tusb_control_request_t setup = {
                                .bmRequestType = 0xA3, /* class request, IN, port */
                                .bRequest = HUB_REQUEST_GET_STATUS,
                                .wValue = 0,
                                .wIndex = usb->scan.port,
                                .wLength = sizeof(usb->scan.status),
                        };

                        tuh_xfer_t xfer = {
                                .daddr = addr,
                                .ep_addr = 0,
                                .setup = &setup,
                                .buffer = usb->scan.status,
                                .complete_cb = port_status,
                        };

                        usb->scan.active = true;
                        if (!tuh_control_xfer(&xfer)) {
                                usb->scan.active = false; /* repeated by the next call */
                        }
                        return;
                }
        }

        usb->scan.request = false;
}

//==============================================================================
/**
 * @brief  Status of hub port is read (USB thread).
 *
 * @param  xfer         transfer
 */
//==============================================================================
static void port_status(tuh_xfer_t *xfer)
{
        usb->scan.active = false;

        if ((xfer->result != XFER_RESULT_SUCCESS) || (xfer->actual_len < sizeof(usb->scan.status))) {
                usb->scan.port = HUB_PORT_MASK + 1; /* the last port of this hub */
                return;
        }

        hub_port_status_response_t status;
        memcpy(&status, usb->scan.status, sizeof(status));

        if (status.status.connection && !status.status.port_enable && (status.change.value == 0)) {
                char str[32];
                print_location((get_location(xfer->daddr) << HUB_PORT_BITS) | usb->scan.port, str, sizeof(str));
                printk("USBH: device not configured (no response or too many devices)%s", str);
        }

        usb->scan.port++;
}
#endif

//==============================================================================
/**
 * @brief  Function marks used disks before restart of the port: the same disks are
 *         accepted after it.
 */
//==============================================================================
static void recover_disks(void)
{
        for (size_t i = 0; i < DISKS; i++) {
                disk_t *disk = &usb->disk[i];
                const device_t *dev = get_device(disk->addr);

                /* also disk which was not connected yet after the previous restart */
                if ((disk->state == DISK__READY) &&
                        ((dev && (dev->connection == disk->connection)) || (!dev && disk->recovered))) {
                        disk->addr = 0; /* not cleared by disconnection */
                        disk->recovered = true;
                }
        }
}

/*==============================================================================
  Devices
==============================================================================*/

//==============================================================================
/**
 * @brief  Function returns device by address.
 *
 * @param  addr         address of device
 *
 * @return Device, NULL: hub or not connected.
 */
//==============================================================================
static device_t *get_device(u8_t addr)
{
        return ((addr > 0) && (addr <= DEVICES)) ? &usb->device[addr - 1] : NULL;
}

//==============================================================================
/**
 * @brief  Function finds connected device which is used by device of the driver.
 *         Host: the first connected device.
 *
 * @param  hdl          device of the driver
 *
 * @return Connected device, NULL: not connected.
 */
//==============================================================================
static const device_t *find_device(const usbdev_t *hdl)
{
        const device_t *dev = NULL;

        if ((hdl->minor == USBH_MINOR__HOST) || ((HUBS == 0) && !is_disk(hdl))) {
                for (u8_t addr = 1; !dev && (addr <= DEVICES); addr++) {
                        dev = get_device(addr);
                        if (!dev->ready) {
                                dev = NULL;
                        }
                }

        } else if (is_disk(hdl)) {
                dev = get_device(usb->disk[disk_number(hdl)].addr);

#if (SERIAL_PORTS > 0) && (HUBS > 0)
        } else if (is_serial(hdl)) {
                tuh_itf_info_t info;
                const u8_t port = hdl->minor - USBH_MINOR__SERIAL(0);
                if (tuh_cdc_mounted(port) && tuh_cdc_itf_get_info(port, &info)) {
                        dev = get_device(info.daddr);
                }
#endif

#if (HID_ITFS > 0) && (HUBS > 0)
        } else {
                for (size_t i = 0; !dev && (i < HID_ITFS); i++) {
                        const hid_itf_t *itf = &usb->hid[i];

                        if ((is_keyboard(hdl) && itf->layout.keyboard) || (is_mouse(hdl) && itf->layout.mouse) ||
                                (is_gamepad(hdl) && (itf->pad == (hdl->minor - USBH_MINOR__GAMEPAD(0) + 1)))) {
                                dev = get_device(itf->addr);
                        }
                }

                for (size_t i = 0; !dev && is_gamepad(hdl) && (i < XBOX_PADS); i++) {
                        if (usb->xbox[i].pad == (hdl->minor - USBH_MINOR__GAMEPAD(0) + 1)) {
                                dev = get_device(usb->xbox[i].addr);
                        }
                }
#endif
        }

        return (dev && dev->ready) ? dev : NULL;
}

//==============================================================================
/**
 * @brief  Function returns state of one of devices.
 *
 * @param  number       number of device (0..)
 * @param  status       state
 *
 * @return One of errno value (errno.h), EINVAL: number above the limit.
 */
//==============================================================================
static int get_device_status(u8_t number, USBH_status_t *status)
{
        if (number >= DEVICES) {
                return EINVAL;
        }

        const device_t *dev = &usb->device[number];

        sys_critical_section_begin();
        copy_status(dev->ready ? dev : NULL, status);
        sys_critical_section_end();

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function copies state of device (called in critical section).
 *
 * @param  dev          device (NULL: not connected)
 * @param  status       state
 */
//==============================================================================
static void copy_status(const device_t *dev, USBH_status_t *status)
{
        if (dev) {
                *status = dev->status;
                status->connected = true;

                for (size_t i = 0; i < DISKS; i++) {
                        if (get_device(usb->disk[i].addr) == dev) {
                                status->disk_numbers |= 1 << i;
                        }
                }
        } else {
                memset(status, 0, sizeof(*status));
        }

        status->connections = usb->connections;
        status->recoveries = usb->recoveries;
}

//==============================================================================
/**
 * @brief  Function returns place of device: ports of hubs from the root port.
 *
 * @param  addr         address of device
 *
 * @return Location (see @ref device_t), 0: connected directly.
 */
//==============================================================================
static u16_t get_location(u8_t addr)
{
        u16_t location = 0;

        for (int shift = 0; (HUBS > 0) && (shift < 16); shift += HUB_PORT_BITS) {
                tuh_bus_info_t bus;
                memset(&bus, 0, sizeof(bus));

                if (!tuh_bus_info_get(addr, &bus) || (bus.hub_addr == 0)) {
                        break;
                }

                location |= (bus.hub_port & HUB_PORT_MASK) << shift;
                addr = bus.hub_addr;
        }

        return location;
}

//==============================================================================
/**
 * @brief  Function writes place of device as text, e.g. ", hub port 1.3".
 *
 * @param  location     location
 * @param  str          buffer (empty text: connected directly)
 * @param  size         size of buffer
 */
//==============================================================================
static void print_location(u16_t location, char *str, size_t size)
{
        str[0] = '\0';

        if ((HUBS > 0) && (location != 0)) {
                size_t len = sys_strfmt(str, size, ", hub port ");
                bool next = false;

                for (int shift = 16 - HUB_PORT_BITS; shift >= 0; shift -= HUB_PORT_BITS) {
                        const uint port = (location >> shift) & HUB_PORT_MASK;
                        if ((port != 0) && (len < size)) {
                                len += sys_strfmt(&str[len], size - len, next ? ".%u" : "%u", port);
                                next = true;
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Print functions of a device, only those that the device has.
 *
 * @param  status       status of device
 * @param  str          destination buffer
 * @param  size         buffer size
 */
//==============================================================================
static void print_functions(const USBH_status_t *status, char *str, size_t size)
{
        const struct {
                const char *name;
                u8_t count;
                bool numbered;
        } functions[] = {
                {"disks", status->disks, true},
                {"serial ports", status->serial_ports, true},
                {"keyboard", status->keyboard, false},
                {"mouse", status->mouse, false},
                {"gamepad", status->gamepads, false},
        };

        size_t len = 0;
        for (size_t i = 0; i < ARRAY_SIZE(functions); i++) {
                if ((functions[i].count > 0) && (len < size)) {
                        len += sys_strfmt(&str[len], size - len, functions[i].numbered ? "%s%s: %u" : "%s%s",
                                (len > 0) ? ", " : "", functions[i].name, cast(uint, functions[i].count));
                }
        }

        if (len == 0) {
                sys_strlcpy(str, "no supported functions", size);
        }
}

/*==============================================================================
  Callbacks of USB stack (USB thread)
==============================================================================*/

//==============================================================================
/**
 * @brief  Event of USB stack: the port or a port of hub.
 *
 * @param  rhport       port number
 * @param  eventid      event
 * @param  in_isr       called from interrupt
 */
//==============================================================================
void tuh_event_hook_cb(uint8_t rhport, uint32_t eventid, bool in_isr)
{
        UNUSED_ARG2(rhport, in_isr);

        if (eventid == HCD_EVENT_DEVICE_ATTACH) {
                usb->detected = true;
#if HUBS > 0
                usb->scan.tattach = sys_get_uptime_ms();
                usb->scan.request = true;
#endif
        } else if ((eventid == HCD_EVENT_DEVICE_REMOVE) && ((HUBS == 0) || !hcd_port_connect_status(rhport))) {
                usb->detected = false;
                usb->lost = true;
        }
}

//==============================================================================
/**
 * @brief  Device is configured (it is not called for hubs): read names.
 *
 * @param  daddr        address of device
 */
//==============================================================================
void tuh_mount_cb(uint8_t daddr)
{
        device_t *dev = get_device(daddr);
        if (!dev) {
                return;
        }

        USBH_status_t *status = &dev->status;
        memset(status, 0, sizeof(*status));

        tuh_bus_info_t bus;
        memset(&bus, 0, sizeof(bus));
        tuh_bus_info_get(daddr, &bus);

        status->speed = (bus.speed == TUSB_SPEED_HIGH) ? USBH_SPEED__HIGH
                : (bus.speed == TUSB_SPEED_LOW)        ? USBH_SPEED__LOW
                                                       : USBH_SPEED__FULL;

        dev->location = get_location(daddr);
        status->hub_port = dev->location & HUB_PORT_MASK;

        tuh_vid_pid_get(daddr, &status->vid, &status->pid);
        status->disks = tuh_msc_get_maxlun(daddr); /* 0: other class */

#if SERIAL_PORTS > 0
        for (u8_t i = 0; i < SERIAL_PORTS; i++) {
                tuh_itf_info_t info;
                if (tuh_cdc_mounted(i) && tuh_cdc_itf_get_info(i, &info) && (info.daddr == daddr)) {
                        status->serial_ports++;
                        status->serial_numbers |= 1 << i;
                }
        }
#endif

#if HID_ITFS > 0
        for (size_t i = 0; i < HID_ITFS; i++) {
                const hid_itf_t *itf = &usb->hid[i];
                if (itf->addr == daddr) {
                        status->keyboard |= itf->layout.keyboard;
                        status->mouse |= itf->layout.mouse;
                        status->gamepads += (itf->pad != 0) ? 1 : 0;
                }
        }

        for (size_t i = 0; i < XBOX_PADS; i++) {
                status->gamepads += ((usb->xbox[i].addr == daddr) && (usb->xbox[i].pad != 0)) ? 1 : 0;
        }
#endif

        dev->string = 0;
        dev->string_tries = 0;
        dev->configured = true;

        get_next_string(dev);
}

//==============================================================================
/**
 * @brief  Device is disconnected.
 *
 * @param  daddr        address of device
 */
//==============================================================================
void tuh_umount_cb(uint8_t daddr)
{
        device_t *dev = get_device(daddr);
        if (!dev) {
                return;
        }

        const u16_t location = dev->location;

        sys_critical_section_begin();
        dev->ready = false;
        dev->configured = false;
        dev->string_active = false;

        for (size_t i = 0; i < DISKS; i++) {
                if (usb->disk[i].addr == daddr) {
                        usb->disk[i].addr = 0;
                        usb->disk[i].recovered = false;
                }
        }

        if (usb->cmd.active && (usb->cmd.addr == daddr)) {
                usb->cmd.removed = usb->cmd.number; /* finished by the thread */
        }

        if (usb->control_addr == daddr) {
                usb->control_active = false;
        }
        sys_critical_section_end();

        /* disconnection from the port is reported by the thread */
        if ((HUBS > 0) && (location != 0) && usb->active) {
                char str[32];
                print_location(location, str, sizeof(str));
                printk("USBH: device disconnected%s", str);
        }
}

//==============================================================================
/**
 * @brief  Function reads the next name of device. The device is ready after the
 *         last one, names are optional.
 *
 * @param  dev          device
 */
//==============================================================================
static void get_next_string(device_t *dev)
{
        const u8_t addr = (dev - usb->device) + 1;
        tusb_desc_device_t desc;

        if (!tuh_descriptor_get_device_local(addr, &desc)) {
                return; /* disconnected */
        }

        const u8_t index[] = {desc.iManufacturer, desc.iProduct, desc.iSerialNumber};

        while (dev->string < ARRAY_SIZE(index)) {
                u8_t i = index[dev->string];

                if (i != 0) {
                        dev->string_active = true;

                        if (tuh_descriptor_get_string(addr, i, LANG_ID_ENGLISH, dev->desc_string,
                                    sizeof(dev->desc_string), string_received, 0)) {
                                return;
                        }

                        dev->string_active = false;

                        if (++dev->string_tries < STRING_TRIES) {
                                return; /* queue of requests is full: repeated by service() */
                        }
                }

                dev->string++;
                dev->string_tries = 0;
        }

        device_ready(dev);
}

//==============================================================================
/**
 * @brief  Name of device is received.
 *
 * @param  xfer         transfer
 */
//==============================================================================
static void string_received(tuh_xfer_t *xfer)
{
        device_t *dev = get_device(xfer->daddr);

        if (!dev || !dev->configured || !tuh_connected(xfer->daddr)) {
                return; /* disconnected */
        }

        char *dst[] = {dev->status.manufacturer, dev->status.product, dev->status.serial};

        if (dev->string >= ARRAY_SIZE(dst)) {
                return;
        }

        if ((xfer->result == XFER_RESULT_SUCCESS) && (xfer->actual_len >= 2)) {
                /* UTF-16: length and type of descriptor, characters */
                size_t len = min(cast(size_t, dev->desc_string[0] & 0xFF), cast(size_t, xfer->actual_len)) / 2;
                char *str = dst[dev->string];
                size_t n = 0;

                for (size_t i = 1; (i < len) && (n < (USBH_STRING_LEN - 1)); i++) {
                        u16_t c = dev->desc_string[i];
                        str[n++] = ((c >= ' ') && (c < 0x7F)) ? c : '?';
                }

                /* names are often filled by spaces */
                while ((n > 0) && (str[n - 1] == ' ')) {
                        n--;
                }

                str[n] = '\0';
        }

        dev->string_active = false;
        dev->string_tries = 0;
        dev->string++;
        get_next_string(dev);
}

//==============================================================================
/**
 * @brief  Names of device are received: disks get numbers, the device can be used.
 *
 * @param  dev          device
 */
//==============================================================================
static void device_ready(device_t *dev)
{
        USBH_status_t *status = &dev->status;

        u32_t identity = (cast(u32_t, status->vid) << 16) | status->pid;
        for (size_t i = 0; i < USBH_STRING_LEN; i++) {
                identity = (identity * 31) + status->serial[i];
                if (status->serial[i] == '\0') {
                        break;
                }
        }

        char str[64];
        print_location(dev->location, str, sizeof(str));

        printk("USBH: %s %s (%04X:%04X), %s speed%s", status->manufacturer, status->product, status->vid, status->pid,
                (status->speed == USBH_SPEED__HIGH)           ? "high"
                        : (status->speed == USBH_SPEED__FULL) ? "full"
                                                              : "low",
                str);

        dev->identity = identity;
        dev->connection = ++usb->connections;

        sys_critical_section_begin();
        const u8_t refused = disk_connect_all(dev);
        dev->ready = true;
        sys_critical_section_end();

        print_functions(status, str, sizeof(str));
        printk("USBH: %s", str);

        for (size_t i = 0; ((HUBS > 0) || DISK_ID) && (i < DISKS); i++) {
                if (get_device(usb->disk[i].addr) == dev) {
                        printk("USBH: disk %u: serial number %s", cast(uint, i),
                                status->serial[0] ? status->serial : "not available");
                }
        }

        if (refused > 0) {
                printk("USBH: %u disk(s) not used: no free number (__USBH_MSC_DISKS__) or other id",
                        cast(uint, refused));
        }

        uint hid_found = 0;
        uint serial_found = 0;
        for (size_t i = 0; i < DEVICES; i++) {
                hid_found += usb->device[i].hid_found;
                serial_found += usb->device[i].serial_found;
        }

        if ((dev->hid_found > 0) && (hid_found > HID_ITFS)) {
                printk("USBH: %u HID interfaces, configured: %u (__USBH_HID_INTERFACES__)", hid_found,
                        cast(uint, HID_ITFS));
        }

        if ((dev->serial_found > 0) && (serial_found > SERIAL_PORTS)) {
                printk("USBH: %u serial ports, configured: %u (__USBH_SERIAL_PORTS__)", serial_found,
                        cast(uint, SERIAL_PORTS));
        }
}

//==============================================================================
/**
 * @brief  SCSI command is finished.
 *
 * @param  addr         address of device
 * @param  data         result
 *
 * @return Always true.
 */
//==============================================================================
static bool command_complete(uint8_t addr, const tuh_msc_complete_data_t *data)
{
        UNUSED_ARG1(addr);

        int err = ESUCC;
        bool passed = data->csw->status == MSC_CSW_STATUS_PASSED;

        if (data->csw->status > MSC_CSW_STATUS_FAILED) {
                err = EPIPE; /* phase error, also failed transfer */

        } else if (passed && (data->csw->data_residue != 0) && (data->cbw->total_bytes >= DEFAULT_BLOCK_SIZE)) {
                err = EPIPE; /* data not complete */
        }

        command_finish(data->user_arg, err, passed);

        return true;
}

//==============================================================================
/**
 * @brief  Reset of mass storage is finished.
 *
 * @param  addr         address of device
 * @param  success      result
 * @param  arg          number of command
 */
//==============================================================================
static void reset_complete(uint8_t addr, bool success, uintptr_t arg)
{
        UNUSED_ARG1(addr);

        command_finish(arg, success ? ESUCC : EPIPE, success);
}

/*==============================================================================
  Commands
==============================================================================*/

//==============================================================================
/**
 * @brief  Function starts command.
 *
 * @param  addr         address of device
 *
 * @return Number of command.
 */
//==============================================================================
static u32_t command_begin(u8_t addr)
{
        sys_critical_section_begin();
        const u32_t number = ++usb->cmd.number;
        usb->cmd.addr = addr;
        usb->cmd.active = true;
        sys_critical_section_end();

        return number;
}

//==============================================================================
/**
 * @brief  Function finishes command and wakes up the waiting thread.
 *
 * @param  number       number of command
 * @param  err          error
 * @param  passed       status of command
 */
//==============================================================================
static void command_finish(u32_t number, int err, bool passed)
{
        sys_critical_section_begin();
        bool finish = usb->cmd.active && (usb->cmd.number == number);
        if (finish) {
                usb->cmd.active = false;
                usb->cmd.err = err;
                usb->cmd.passed = passed;
        }
        sys_critical_section_end();

        if (finish) {
                sys_semaphore_signal(usb->cmd.done);
        }
}

//==============================================================================
/**
 * @brief  Function waits until the command is finished. Kill of the process does
 *         not stop the waiting: the buffer is in use and the disk works
 *         correctly, so the port must not be restarted.
 *
 * @param  timeout      time limit [ms]
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int command_wait_done(u32_t timeout)
{
        clock_t tref = sys_get_uptime_ms();
        int err;

        do {
                err = sys_semaphore_wait(usb->cmd.done, timeout);
        } while ((err == ECANCELED) && ((timeout == _WAIT_FOREVER_MS) || !sys_is_time_expired(tref, timeout)));

        return err;
}

//==============================================================================
/**
 * @brief  Function waits for the end of command. Command without response is
 *         finished by restart of the port, because the buffer is in use until
 *         then.
 *
 * @param  timeout      time limit [ms]
 *
 * @return Error of command, ETIME: the port was restarted.
 */
//==============================================================================
static int command_wait(u32_t timeout)
{
        if (command_wait_done(timeout) == ESUCC) {
                return usb->cmd.err;
        }

        restart_port();

        /* finished by the restart (or by configuration, or a moment ago) */
        command_wait_done(_WAIT_FOREVER_MS);

        return ETIME;
}

//==============================================================================
/**
 * @brief  Function checks if failed disk was disconnected. Disconnection from a hub
 *         is reported after the failed transfer, other devices of the hub should not
 *         be disturbed by restart of the port then.
 *
 * @param  disk         number of disk
 *
 * @return If the disk is disconnected then true is returned.
 */
//==============================================================================
static bool is_disk_removed(u8_t disk)
{
        const device_t *dev = get_device(usb->disk[disk].addr);

        if ((HUBS > 0) && dev && (dev->location != 0)) {
                clock_t tref = sys_get_uptime_ms();

                while ((usb->disk[disk].addr != 0) && usb->run && !sys_is_time_expired(tref, REMOVAL_MS)) {
                        sys_sleep_ms(POLL_MS);
                }
        }

        return usb->disk[disk].addr == 0;
}

//==============================================================================
/**
 * @brief  Function restarts the port and waits until it is started.
 */
//==============================================================================
static void restart_port(void)
{
        sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);
        usb->restart = usb->run;
        if (usb->active) {
                tuh_task_stop(); /* wakes up the thread */
        }
        sys_mutex_unlock(usb->stack_mtx);

        while (usb->restart) {
                sys_sleep_ms(POLL_MS);
        }
}

//==============================================================================
/**
 * @brief  Function waits until the disk is connected.
 *
 * @param  disk         number of disk
 * @param  timeout      time limit [ms]
 *
 * @return If the disk is connected then true is returned.
 */
//==============================================================================
static bool wait_for_disk(u8_t disk, u32_t timeout)
{
        clock_t tref = sys_get_uptime_ms();

        while ((usb->disk[disk].addr == 0) && usb->run && !sys_is_time_expired(tref, timeout)) {
                sys_sleep_ms(POLL_MS);
        }

        return usb->disk[disk].addr != 0;
}

//==============================================================================
/**
 * @brief  Function sends one command to the disk.
 *
 * @param  disk_num     number of disk
 * @param  cdb          command
 * @param  cdb_len      length of command
 * @param  in           direction of data, true: from the disk
 * @param  buf          data (NULL: no data)
 * @param  len          size of data
 * @param  timeout      time limit [ms]
 * @param  passed       command passed
 *
 * @return ESUCC: command executed, ENOMEDIUM: disconnected, EPIPE: failed
 *         transfer (reset is required), ETIME: no response, port restarted.
 */
//==============================================================================
static int scsi_transfer(u8_t disk_num, const u8_t *cdb, size_t cdb_len, bool in, void *buf, u32_t len, u32_t timeout,
        bool *passed)
{
        *passed = false;

        msc_cbw_t cbw;
        memset(&cbw, 0, sizeof(cbw));
        cbw.signature = MSC_CBW_SIGNATURE;
        cbw.total_bytes = len;
        cbw.dir = in ? TUSB_DIR_IN_MASK : 0;
        cbw.lun = usb->disk[disk_num].lun;
        cbw.cmd_len = cdb_len;
        memcpy(cbw.command, cdb, cdb_len);

        sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);

        const u8_t addr = usb->disk[disk_num].addr;
        if (addr == 0) {
                sys_mutex_unlock(usb->stack_mtx);
                return ENOMEDIUM;
        }

        sys_semaphore_wait(usb->cmd.done, 0);
        cbw.tag = command_begin(addr);

        bool sent = tuh_msc_scsi_command(addr, &cbw, buf, command_complete, cbw.tag);
        if (!sent) {
                usb->cmd.active = false;
        }

        sys_mutex_unlock(usb->stack_mtx);

        if (!sent) {
                return (usb->disk[disk_num].addr != 0) ? EPIPE : ENOMEDIUM;
        }

        int err = command_wait(timeout);
        *passed = !err && usb->cmd.passed;

        return err;
}

//==============================================================================
/**
 * @brief  Function executes command and checks its status.
 *
 * @param  disk_num     number of disk
 * @param  cdb          command
 * @param  cdb_len      length of command
 * @param  in           direction of data, true: from the disk
 * @param  buf          data (NULL: no data)
 * @param  len          size of data
 * @param  timeout      time limit [ms]
 *
 * @return ESUCC: passed, EAGAIN: command can be repeated, EMEDIUMTYPE: medium
 *         was changed, ENOMEDIUM: no medium, EPIPE: failed transfer (restart of
 *         the port is required), ETIME: no response, port restarted, other: error.
 */
//==============================================================================
static int scsi_command(u8_t disk_num, const u8_t *cdb, size_t cdb_len, bool in, void *buf, u32_t len, u32_t timeout)
{
        bool passed;

        int err = scsi_transfer(disk_num, cdb, cdb_len, in, buf, len, timeout, &passed);

        if (err == EPIPE) {
                /* many disks report errors by stalled data stage: reason is known after the reset */
                err = msc_reset(disk_num);
                if (err) {
                        return err;
                }
        }

        if (err || passed) {
                return err;
        }

        const u8_t request_sense[] = {SCSI_CMD_REQUEST_SENSE, 0, 0, 0, SENSE_SIZE, 0};
        u8_t sense[SENSE_SIZE];
        memset(sense, 0, sizeof(sense));

        err = scsi_transfer(disk_num, request_sense, sizeof(request_sense), true, sense, sizeof(sense),
                COMMAND_TIMEOUT_MS, &passed);
        if (err) {
                return err;
        }

        const u8_t key = sense[2] & 0x0F;
        const u8_t asc = sense[12];

        switch (key) {
        case SCSI_SENSE_NONE:
        case SCSI_SENSE_RECOVERED_ERROR:
        case SCSI_SENSE_ABORTED_COMMAND:
                return EAGAIN;

        case SCSI_SENSE_NOT_READY:
                return (asc == SCSI_ASC_MEDIUM_NOT_PRESENT) ? ENOMEDIUM : (asc == ASC_BECOMING_READY) ? EAGAIN : EIO;

        case SCSI_SENSE_UNIT_ATTENTION:
                return (asc == ASC_MEDIUM_CHANGED) ? EMEDIUMTYPE : EAGAIN;

        case SCSI_SENSE_DATA_PROTECT:
                return EROFS;

        default:
                printk("USBH: disk %u: command %02X, sense %X/%02X/%02X", cast(uint, disk_num), cdb[0], key, asc,
                        sense[13]);
                return EIO;
        }
}

//==============================================================================
/**
 * @brief  Function resets mass storage after failed transfer.
 *
 * @param  disk_num     number of disk
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int msc_reset(u8_t disk_num)
{
        sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);

        const u8_t addr = usb->disk[disk_num].addr;
        if (addr == 0) {
                sys_mutex_unlock(usb->stack_mtx);
                return ENOMEDIUM;
        }

        sys_semaphore_wait(usb->cmd.done, 0);
        u32_t number = command_begin(addr);

        bool started = tuh_msc_reset(addr, reset_complete, number);
        if (!started) {
                usb->cmd.active = false;
        }

        sys_mutex_unlock(usb->stack_mtx);

        /* control transfers have own time limit (CFG_TUH_CONTROL_TIMEOUT_MS) */
        return started ? command_wait(_WAIT_FOREVER_MS) : EPIPE;
}

/*==============================================================================
  Disks (called with io_mtx)
==============================================================================*/

#if DISK_ID
//==============================================================================
/**
 * @brief  Function configures the disk: device which uses it. Connected device is
 *         moved to other number when it is not in use.
 *
 * @param  disk_num     number of disk
 * @param  cfg          configuration
 * @param  own_files    files opened to change the configuration
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int disk_configure(u8_t disk_num, const USBH_disk_config_t *cfg, u16_t own_files)
{
        int err = sys_mutex_lock(usb->io_mtx, MUTEX_TIMEOUT);
        if (err) {
                return err;
        }

        disk_t *disk = &usb->disk[disk_num];

        sys_critical_section_begin();

        disk->cfg = *cfg;
        disk->cfg.serial[USBH_STRING_LEN - 1] = '\0';

        if (disk->files <= own_files) {
                const device_t *dev = get_device(disk->addr);

                if (dev && !disk_accepts(disk, dev)) {
                        disk->addr = 0;
                        disk->state = DISK__EMPTY;
                }

                for (size_t i = 0; disk->cfg.id_used && (disk->addr == 0) && (i < DISKS); i++) {
                        disk_t *other = &usb->disk[i];
                        dev = get_device(other->addr);

                        if (dev && !other->cfg.id_used && (other->files == 0) && disk_accepts(disk, dev)) {
                                disk->lun = other->lun;
                                disk->addr = other->addr;
                                disk->state = DISK__EMPTY;
                                other->addr = 0;
                                other->state = DISK__EMPTY;
                        }
                }

                for (size_t i = 0; i < DEVICES; i++) {
                        if (usb->device[i].ready) {
                                disk_connect_all(&usb->device[i]);
                        }
                }
        }

        sys_critical_section_end();
        sys_mutex_unlock(usb->io_mtx);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function configures the disk by configuration string.
 *
 * @param  disk_num     number of disk
 * @param  str          configuration string
 * @param  own_files    files opened to change the configuration
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int disk_configure_str(u8_t disk_num, const char *str, u16_t own_files)
{
        USBH_disk_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));

        size_t len = 0;
        const char *id = sys_opt_get_str_ref(str, "id", &len);

        if (id && (len > 0)) {
                /* <vid>:<pid>[:<serial>] */
                const char *end = id + len;

                if (!parse_hex(&id, &cfg.vid) || (*id++ != ':') || !parse_hex(&id, &cfg.pid) ||
                        ((id != end) && (*id++ != ':'))) {
                        return EINVAL;
                }

                len = min(cast(size_t, end - id), sizeof(cfg.serial) - 1);
                memcpy(cfg.serial, id, len);
                cfg.id_used = true;
        }

        return disk_configure(disk_num, &cfg, own_files);
}

//==============================================================================
/**
 * @brief  Function reads hexadecimal number (1 to 4 digits).
 *
 * @param  str          text, moved to the first character after the number
 * @param  val          number
 *
 * @return If the number is correct then true is returned.
 */
//==============================================================================
static bool parse_hex(const char **str, u16_t *val)
{
        int digits = 0;
        *val = 0;

        for (;; (*str)++, digits++) {
                const char c = **str | 0x20; /* lower case */
                const int digit = ((**str >= '0') && (**str <= '9')) ? (**str - '0')
                        : ((c >= 'a') && (c <= 'f'))                 ? (c - 'a' + 10)
                                                                     : -1;
                if (digit < 0) {
                        return (digits > 0) && (digits <= 4);
                }

                *val = (*val << 4) | digit;
        }
}
#endif /* DISK_ID */

//==============================================================================
/**
 * @brief  Function checks if the device can use the disk.
 *
 * @param  disk         disk
 * @param  dev          device
 *
 * @return If the device is accepted then true is returned.
 */
//==============================================================================
static bool disk_accepts(const disk_t *disk, const device_t *dev)
{
#if DISK_ID
        const USBH_disk_config_t *cfg = &disk->cfg;

        return !cfg->id_used ||
                ((cfg->vid == dev->status.vid) && (cfg->pid == dev->status.pid) &&
                        ((cfg->serial[0] == '\0') || (strcmp(cfg->serial, dev->status.serial) == 0)));
#else
        UNUSED_ARG2(disk, dev);
        return true;
#endif
}

//==============================================================================
/**
 * @brief  Function checks if the disk is used only by selected device.
 *
 * @param  disk         disk
 *
 * @return If the device is selected by identifier then true is returned.
 */
//==============================================================================
static bool disk_is_selected(const disk_t *disk)
{
#if DISK_ID
        return disk->cfg.id_used;
#else
        UNUSED_ARG1(disk);
        return false;
#endif
}

//==============================================================================
/**
 * @brief  Function assigns logical units without number to free disks (called in
 *         critical section).
 *
 * @param  dev          device
 *
 * @return Number of logical units without disk.
 */
//==============================================================================
static u8_t disk_connect_all(const device_t *dev)
{
        const u8_t addr = (dev - usb->device) + 1;
        u8_t refused = 0;

        for (u8_t lun = 0; lun < dev->status.disks; lun++) {
                bool connected = false;

                for (size_t i = 0; i < DISKS; i++) {
                        connected |= (usb->disk[i].addr == addr) && (usb->disk[i].lun == lun);
                }

                if (!connected && !disk_connect(dev, lun)) {
                        refused++;
                }
        }

        return refused;
}

//==============================================================================
/**
 * @brief  Function assigns logical unit of connected device to a free disk: used
 *         before restart of the port, selected by identifier or the first one.
 *
 * @param  dev          device
 * @param  lun          logical unit
 *
 * @return If there is no free disk then false is returned.
 */
//==============================================================================
static bool disk_connect(const device_t *dev, u8_t lun)
{
        enum {
                NONE,
                RESERVED,
                FREE,
                SELECTED,
                RECOVERED
        } best = NONE;
        disk_t *found = NULL;

        const bool recovery = (usb->trestart != 0) && !sys_is_time_expired(usb->trestart, CONNECTION_MS);

        for (size_t i = 0; i < DISKS; i++) {
                disk_t *disk = &usb->disk[i];

                if ((disk->addr != 0) || !disk_accepts(disk, dev)) {
                        continue;
                }

                int rank = disk_is_selected(disk) ? SELECTED : FREE;

                if (disk->recovered && recovery) {
                        const bool same = (disk->identity == dev->identity) && (disk->location == dev->location) &&
                                (disk->lun == lun);
                        rank = same ? RECOVERED : RESERVED;
                }

                if (rank > cast(int, best)) {
                        best = rank;
                        found = disk;
                }
        }

        if (found) {
                found->recovered = best == RECOVERED;
                found->lun = lun;
                found->addr = (dev - usb->device) + 1;
        }

        return found != NULL;
}

//==============================================================================
/**
 * @brief  Function waits until the disk is ready and reads its size.
 *
 * @param  disk_num     number of disk
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int disk_identify(u8_t disk_num)
{
        const u8_t test_unit_ready[] = {SCSI_CMD_TEST_UNIT_READY, 0, 0, 0, 0, 0};
        const u8_t read_capacity[] = {SCSI_CMD_READ_CAPACITY_10, 0, 0, 0, 0, 0, 0, 0, 0, 0};

        disk_t *disk = &usb->disk[disk_num];
        const device_t *dev = get_device(disk->addr);

        if (!dev) {
                return ENOMEDIUM;
        }

        const u32_t connection = dev->connection;
        const u32_t identity = dev->identity;
        const u16_t location = dev->location;
        u8_t capacity[CAPACITY_SIZE];
        clock_t tref = sys_get_uptime_ms();
        int err;

        for (;;) {
                err = scsi_command(disk_num, test_unit_ready, sizeof(test_unit_ready), false, NULL, 0,
                        COMMAND_TIMEOUT_MS);

                if (!err) {
                        err = scsi_command(disk_num, read_capacity, sizeof(read_capacity), true, capacity,
                                sizeof(capacity), COMMAND_TIMEOUT_MS);
                }

                /* start of the disk, medium connected now is also reported as changed */
                if (((err != EAGAIN) && (err != EMEDIUMTYPE)) || sys_is_time_expired(tref, READY_TIMEOUT_MS)) {
                        break;
                }

                sys_sleep_ms(RETRY_MS);
        }

        if (err) {
                return (err == ENOMEDIUM) ? err : EIO;
        }

        const u32_t last = get_be32(&capacity[0]);
        const u32_t size = get_be32(&capacity[4]);

        if ((size < DEFAULT_BLOCK_SIZE) || (size > MAX_BLOCK_SIZE) || (size & (size - 1))) {
                printk("USBH: disk %u: block size %lu is not supported", cast(uint, disk_num),
                        cast(unsigned long, size));
                return EMEDIUMTYPE;
        }

        disk->blocks = (last == UINT32_MAX) ? last : (last + 1);
        disk->block_size = size;
        disk->identity = identity;
        disk->location = location;
        disk->connection = connection;
        disk->state = DISK__READY;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function checks that the disk can be used. The first disk is accepted,
 *         the disk connected again is accepted only after restart of the port
 *         done by the driver.
 *
 * @param  disk_num     number of disk
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int disk_prepare(u8_t disk_num)
{
        disk_t *disk = &usb->disk[disk_num];

        if (disk->state == DISK__EMPTY) {
                return disk_identify(disk_num);
        }

        if (disk->state == DISK__READY) {
                if (disk->recovered) {
                        const u32_t blocks = disk->blocks;
                        const u32_t block_size = disk->block_size;

                        if (wait_for_disk(disk_num, CONNECTION_MS) && disk->recovered &&
                                (disk_identify(disk_num) == ESUCC) && (disk->blocks == blocks) &&
                                (disk->block_size == block_size)) {
                                disk->recovered = false;
                                return ESUCC;
                        }

                        disk->recovered = false;

                } else {
                        const device_t *dev = get_device(disk->addr);

                        if (dev && (dev->connection == disk->connection)) {
                                return ESUCC;
                        }
                }

                disk->state = DISK__LOST;
        }

        return ENOMEDIUM;
}

//==============================================================================
/**
 * @brief  Function reads or writes data of the disk.
 *
 * @param  disk_num     number of disk
 * @param  write        true: write
 * @param  buf          data
 * @param  count        number of bytes
 * @param  pos          position
 * @param  done         number of transferred bytes
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int disk_transfer(u8_t disk_num, bool write, u8_t *buf, size_t count, u64_t pos, size_t *done)
{
        int err = sys_mutex_lock(usb->io_mtx, MUTEX_TIMEOUT);
        if (err) {
                return err;
        }

        disk_t *disk = &usb->disk[disk_num];

        err = disk_prepare(disk_num);

        if (!err && ((pos % disk->block_size) || (count % disk->block_size))) {
                /* file opened without disk: requests are aligned by the system to default size of blocks */
                err = EINVAL;
        }

        u32_t left = 0;
        u32_t lba = 0;

        if (!err) {
                const u64_t first = pos / disk->block_size;

                left = count / disk->block_size;
                lba = first;

                if (first >= disk->blocks) {
                        left = 0;
                        err = write ? ENOSPC : ESUCC;
                } else {
                        left = min(left, disk->blocks - lba);
                }
        }

        while (!err && (left > 0)) {
                const u32_t block_size = disk->block_size;
                const u32_t blocks = min(left, TRANSFER_SIZE_MAX / block_size);
                const u32_t size = blocks * block_size;

                u8_t cdb[10];
                memset(cdb, 0, sizeof(cdb));
                cdb[0] = write ? SCSI_CMD_WRITE_10 : SCSI_CMD_READ_10;
                put_be32(&cdb[2], lba);
                cdb[7] = blocks >> 8;
                cdb[8] = blocks & 0xFF;

                for (int i = 1;; i++) {
                        err = scsi_command(disk_num, cdb, sizeof(cdb), !write, buf, size,
                                write ? WRITE_TIMEOUT_MS : READ_TIMEOUT_MS);

                        if ((err == ENOMEDIUM) && disk->recovered) {
                                err = ETIME; /* port restarted because of other device */
                        }

                        if ((err == ENOMEDIUM) || (err == EMEDIUMTYPE)) {
                                disk->state = DISK__LOST;
                                err = ENOMEDIUM;
                                break;
                        }

                        if ((err != EAGAIN) && (err != EPIPE) && (err != ETIME)) {
                                break;
                        }

                        if (i == TRANSFER_TRIES) {
                                err = EIO;
                                break;
                        }

                        printk("USBH: disk %u: %s error at block %lu, try %d", cast(uint, disk_num),
                                write ? "write" : "read", cast(unsigned long, lba), i);

                        if (err == EAGAIN) {
                                sys_sleep_ms(RETRY_MS);
                                continue;
                        }

                        if ((err == EPIPE) && !is_disk_removed(disk_num)) {
                                restart_port();
                        }

                        /* restarted port: the same disk is required */
                        err = disk_prepare(disk_num);
                        if (err) {
                                break;
                        }
                }

                if (!err) {
                        buf += size;
                        *done += size;
                        lba += blocks;
                        left -= blocks;
                }
        }

        sys_mutex_unlock(usb->io_mtx);

        return err;
}

//==============================================================================
/**
 * @brief  Function checks if device is disk.
 *
 * @param  hdl          device
 *
 * @return If device is disk then true is returned.
 */
//==============================================================================
static bool is_disk(const usbdev_t *hdl)
{
        return (hdl->minor >= USBH_MINOR__MSC(0)) && (hdl->minor < USBH_MINOR__MSC(DISKS));
}

//==============================================================================
/**
 * @brief  Function returns number of disk.
 *
 * @param  hdl          device (disk)
 *
 * @return Number of disk (LUN).
 */
//==============================================================================
static u8_t disk_number(const usbdev_t *hdl)
{
        return hdl->minor - USBH_MINOR__MSC(0);
}

//==============================================================================
/**
 * @brief  Function writes big-endian number.
 *
 * @param  buf          buffer
 * @param  val          number
 */
//==============================================================================
static void put_be32(u8_t *buf, u32_t val)
{
        buf[0] = val >> 24;
        buf[1] = val >> 16;
        buf[2] = val >> 8;
        buf[3] = val;
}

//==============================================================================
/**
 * @brief  Function reads big-endian number.
 *
 * @param  buf          buffer
 *
 * @return Number.
 */
//==============================================================================
static u32_t get_be32(const u8_t *buf)
{
        return (cast(u32_t, buf[0]) << 24) | (cast(u32_t, buf[1]) << 16) | (cast(u32_t, buf[2]) << 8) | buf[3];
}

//==============================================================================
/**
 * @brief  Function checks if device is a serial port.
 *
 * @param  hdl          device
 *
 * @return If device is a serial port then true is returned.
 */
//==============================================================================
static bool is_serial(const usbdev_t *hdl)
{
        return (hdl->minor >= USBH_MINOR__SERIAL(0)) && (hdl->minor < USBH_MINOR__SERIAL(SERIAL_PORTS));
}

//==============================================================================
/**
 * @brief  Function checks if device is the keyboard.
 *
 * @param  hdl          device
 *
 * @return If device is the keyboard then true is returned.
 */
//==============================================================================
static bool is_keyboard(const usbdev_t *hdl)
{
        return (HID_ITFS > 0) && (hdl->minor == USBH_MINOR__KEYBOARD);
}

//==============================================================================
/**
 * @brief  Function checks if device is the mouse.
 *
 * @param  hdl          device
 *
 * @return If device is the mouse then true is returned.
 */
//==============================================================================
static bool is_mouse(const usbdev_t *hdl)
{
        return (HID_ITFS > 0) && (hdl->minor == USBH_MINOR__MOUSE);
}

//==============================================================================
/**
 * @brief  Function checks if device is a gamepad.
 *
 * @param  hdl          device
 *
 * @return If device is a gamepad then true is returned.
 */
//==============================================================================
static bool is_gamepad(const usbdev_t *hdl)
{
        return (hdl->minor >= USBH_MINOR__GAMEPAD(0)) && (hdl->minor < USBH_MINOR__GAMEPAD(GAMEPADS));
}

/*==============================================================================
  Class drivers added to TinyUSB
==============================================================================*/

//==============================================================================
/**
 * @brief  Function returns additional class drivers of TinyUSB.
 *
 * @param  driver_count number of drivers
 *
 * @return Drivers.
 */
//==============================================================================
usbh_class_driver_t const *usbh_app_driver_get_cb(uint8_t *driver_count)
{
        *driver_count = ARRAY_SIZE(CLASS_DRIVER);
        return CLASS_DRIVER;
}

//==============================================================================
/**
 * @brief  Function clears number of interfaces.
 *
 * @return Always true.
 */
//==============================================================================
static bool count_init(void)
{
        for (u8_t addr = 1; addr <= DEVICES; addr++) {
                count_close(addr);
        }

        return true;
}

//==============================================================================
/**
 * @brief  Function counts interfaces of connected device (USB thread). TinyUSB
 *         skips interfaces above limits of the configuration without information.
 *
 * @param  rhport       port
 * @param  dev_addr     address of device
 * @param  desc         interface descriptor
 * @param  max_len      size of remaining descriptors
 *
 * @return Always 0: the interface is used by other driver.
 */
//==============================================================================
static uint16_t count_open(uint8_t rhport, uint8_t dev_addr, const tusb_desc_interface_t *desc, uint16_t max_len)
{
        UNUSED_ARG2(rhport, max_len);

        device_t *dev = get_device(dev_addr);
        if (!dev) {
                return 0; /* hub */
        }

        if (desc->bInterfaceClass == TUSB_CLASS_HID) {
                dev->hid_found++;

        } else if ((desc->bInterfaceClass == TUSB_CLASS_CDC) &&
                (desc->bInterfaceSubClass == CDC_COMM_SUBCLASS_ABSTRACT_CONTROL_MODEL)) {
                dev->serial_found++;
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Device is disconnected.
 *
 * @param  dev_addr     address of device
 */
//==============================================================================
static void count_close(uint8_t dev_addr)
{
        device_t *dev = get_device(dev_addr);

        if (dev) {
                dev->hid_found = 0;
                dev->serial_found = 0;
        }
}

/*==============================================================================
  Requests executed by USB thread
==============================================================================*/

//==============================================================================
/**
 * @brief  Function sends control requests of serial ports and keyboards (one at a
 *         time, other threads only set request flags), repeats refused requests of
 *         names and pressed key.
 *
 * @return Time to the next call [ms].
 */
//==============================================================================
static u32_t service(void)
{
        u32_t next = THREAD_POLL_MS;

        if (!usb->active) {
                return next;
        }

        bool naming = false;

        for (size_t i = 0; i < DEVICES; i++) {
                device_t *dev = &usb->device[i];

                if (dev->configured && !dev->ready) {
                        naming = true;

                        if (!dev->string_active) {
                                get_next_string(dev);
                                next = CONTROL_RETRY_MS;
                        }
                }
        }

        if (!usb->control_active && !naming) {
                bool retry = false;
#if SERIAL_PORTS > 0
                retry = serial_service();
#endif
#if HID_ITFS > 0
                if (!retry && !usb->control_active) {
                        retry = keyboard_leds();
                }
#endif
                if (retry) {
                        next = CONTROL_RETRY_MS;
                }
        }

#if HUBS > 0
        scan_ports();
#endif

#if HID_ITFS > 0
        next = min(next, keyboard_repeat());
#endif

        return next;
}

#if SERIAL_PORTS > 0
//==============================================================================
/**
 * @brief  Function wakes up USB thread to execute requests.
 */
//==============================================================================
static void wake_up(void)
{
        sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);
        if (usb->active) {
                usbh_defer_func(wake_up_call, NULL, false);
        }
        sys_mutex_unlock(usb->stack_mtx);
}

//==============================================================================
/**
 * @brief  Function called by USB thread (requests are executed by service()).
 *
 * @param  arg          not used
 */
//==============================================================================
static void wake_up_call(void *arg)
{
        UNUSED_ARG1(arg);
}
#endif

#if SERIAL_PORTS > 0
/*==============================================================================
  Serial ports
==============================================================================*/

//==============================================================================
/**
 * @brief  Function creates objects of serial ports.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int serial_create(void)
{
        int err = ESUCC;

        for (size_t i = 0; !err && (i < SERIAL_PORTS); i++) {
                serial_t *serial = &usb->serial[i];

                serial->cfg = (USBH_serial_config_t){.baud = 115200, .data_bits = 8, .dtr = true, .rts = true};

                err = sys_semaphore_create(1, 0, &serial->rx);
                if (!err) {
                        err = sys_semaphore_create(1, 0, &serial->tx);
                }
                if (!err) {
                        err = sys_semaphore_create(1, 0, &serial->configured);
                }
                if (!err) {
                        err = sys_mutex_create(KMTX_TYPE_NORMAL, &serial->cfg_mtx);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function destroys objects of serial ports.
 */
//==============================================================================
static void serial_destroy(void)
{
        for (size_t i = 0; i < SERIAL_PORTS; i++) {
                serial_t *serial = &usb->serial[i];

                if (serial->cfg_mtx) {
                        sys_mutex_destroy(serial->cfg_mtx);
                }
                if (serial->configured) {
                        sys_semaphore_destroy(serial->configured);
                }
                if (serial->tx) {
                        sys_semaphore_destroy(serial->tx);
                }
                if (serial->rx) {
                        sys_semaphore_destroy(serial->rx);
                }
        }
}

//==============================================================================
/**
 * @brief  Function configures serial port. The configuration is sent now (when the
 *         adapter is connected) and after each connection.
 *
 * @param  port         serial port
 * @param  cfg          configuration
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int serial_configure(u8_t port, const USBH_serial_config_t *cfg)
{
        if ((cfg->baud == 0) || (cfg->data_bits < 5) || (cfg->data_bits > 8) || (cfg->parity > USBH_PARITY__SPACE) ||
                (cfg->stop_bits > USBH_STOP_BITS__2)) {
                return EINVAL;
        }

        serial_t *serial = &usb->serial[port];

        int err = sys_mutex_lock(serial->cfg_mtx, MUTEX_TIMEOUT);
        if (err) {
                return err;
        }

        const bool connected = serial_is_connected(port);

        sys_semaphore_wait(serial->configured, 0);

        sys_critical_section_begin();
        serial->cfg = *cfg;
        serial->tries = 0;
        serial->err = ESUCC;
        serial->set_coding = true;
        serial->set_lines = true;
        sys_critical_section_end();

        if (connected) {
                wake_up();

                clock_t tref = sys_get_uptime_ms();
                while ((serial->set_coding || serial->set_lines) && serial_is_connected(port) && !err) {
                        sys_semaphore_wait(serial->configured, WAIT_GUARD_MS);
                        err = sys_is_time_expired(tref, CONTROL_TIMEOUT_MS) ? ETIME : ESUCC;
                }

                if (!err) {
                        err = serial->err;
                }
        }

        sys_mutex_unlock(serial->cfg_mtx);

        return err;
}

//==============================================================================
/**
 * @brief  Function configures serial port by configuration string.
 *
 * @param  port         serial port
 * @param  str          configuration string
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int serial_configure_str(u8_t port, const char *str)
{
        static const char *const PARITY[] = {[USBH_PARITY__OFF] = "off", [USBH_PARITY__ODD] = "odd",
                [USBH_PARITY__EVEN] = "even", [USBH_PARITY__MARK] = "mark", [USBH_PARITY__SPACE] = "space"};
        static const char *const STOP[] = {[USBH_STOP_BITS__1] = "1", [USBH_STOP_BITS__1_5] = "1.5",
                [USBH_STOP_BITS__2] = "2"};

        USBH_serial_config_t cfg = usb->serial[port].cfg;

        int baud = sys_opt_get_int(str, "baud", cfg.baud);
        int data_bits = sys_opt_get_int(str, "data_bits", cfg.data_bits);
        int parity = sys_opt_get_enum(str, "parity", PARITY, ARRAY_SIZE(PARITY), cfg.parity);
        int stop_bits = sys_opt_get_enum(str, "stop_bits", STOP, ARRAY_SIZE(STOP), cfg.stop_bits);

        if ((baud <= 0) || (data_bits < 5) || (data_bits > 8) || (parity < 0) || (stop_bits < 0)) {
                return EINVAL;
        }

        cfg.baud = baud;
        cfg.data_bits = data_bits;
        cfg.parity = parity;
        cfg.stop_bits = stop_bits;
        cfg.dtr = sys_opt_get_bool(str, "dtr", cfg.dtr);
        cfg.rts = sys_opt_get_bool(str, "rts", cfg.rts);

        return serial_configure(port, &cfg);
}

//==============================================================================
/**
 * @brief  Function checks if adapter is connected.
 *
 * @param  port         serial port
 *
 * @return If adapter is connected then true is returned.
 */
//==============================================================================
static bool serial_is_connected(u8_t port)
{
        tuh_itf_info_t info;

        if (!usb->active || !tuh_cdc_mounted(port) || !tuh_cdc_itf_get_info(port, &info)) {
                return false;
        }

        const device_t *dev = get_device(info.daddr);

        return dev && dev->ready;
}

//==============================================================================
/**
 * @brief  Function sends configuration of serial ports (USB thread).
 *
 * @return If request shall be repeated later then true is returned.
 */
//==============================================================================
static bool serial_service(void)
{
        for (u8_t port = 0; port < SERIAL_PORTS; port++) {
                serial_t *serial = &usb->serial[port];

                tuh_itf_info_t info;

                if (!tuh_cdc_mounted(port) || (!serial->set_coding && !serial->set_lines) ||
                        !tuh_cdc_itf_get_info(port, &info)) {
                        continue;
                }

                sys_critical_section_begin();
                const USBH_serial_config_t cfg = serial->cfg;
                const bool coding = serial->set_coding;
                sys_critical_section_end();

                usb->control_addr = info.daddr;
                usb->control_active = true;
                bool sent;

                if (coding) {
                        const cdc_line_coding_t line = {
                                .bit_rate = cfg.baud,
                                .stop_bits = cfg.stop_bits,
                                .parity = cfg.parity,
                                .data_bits = cfg.data_bits,
                        };
                        serial->set_coding = false;

                        /* the same settings are refused by PL2303 */
                        cdc_line_coding_t now;
                        if (tuh_cdc_get_line_coding_local(port, &now) && (memcmp(&now, &line, sizeof(line)) == 0)) {
                                usb->control_active = false;
                                return true;
                        }

                        sent = tuh_cdc_set_line_coding(port, &line, serial_configured, port);
                } else {
                        const u16_t lines = (cfg.dtr ? CDC_CONTROL_LINE_STATE_DTR : 0) |
                                (cfg.rts ? CDC_CONTROL_LINE_STATE_RTS : 0);
                        serial->set_lines = false;
                        sent = tuh_cdc_set_control_line_state(port, lines, serial_configured, port);
                }

                if (sent) {
                        return false;
                }

                usb->control_active = false;

                if (++serial->tries < CONTROL_TRIES) {
                        /* queue of control requests can be full */
                        if (coding) {
                                serial->set_coding = true;
                        } else {
                                serial->set_lines = true;
                        }
                        return true;
                }

                /* refused by driver of the adapter; lines are optional (e.g. CDC-ACM without them) */
                serial->tries = 0;
                if (coding) {
                        serial->err = ENOTSUP;
                }
                sys_semaphore_signal(serial->configured);
        }

        return false;
}

//==============================================================================
/**
 * @brief  Configuration request is finished (USB thread).
 *
 * @param  xfer         transfer
 */
//==============================================================================
static void serial_configured(tuh_xfer_t *xfer)
{
        serial_t *serial = &usb->serial[xfer->user_data];

        if (xfer->result != XFER_RESULT_SUCCESS) {
                const bool lines = !serial->set_lines;
                printk("USBH: serial port %u: %s not set", cast(uint, xfer->user_data), lines ? "DTR and RTS" : "baud rate");
                if (!lines) {
                        serial->err = ENOTSUP;
                }
        }

        serial->tries = 0;
        usb->control_active = false;
        sys_semaphore_signal(serial->configured);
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
static int serial_write(u8_t port, const u8_t *src, size_t count, size_t *wrcnt, enum vfs_wr_mode mode)
{
        while (count > 0) {
                int err = sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                const bool connected = serial_is_connected(port);
                size_t n = 0;

                if (connected) {
                        n = tuh_cdc_write(port, src, min(count, (size_t)SERIAL_CHUNK));
                        tuh_cdc_write_flush(port);
                }

                sys_mutex_unlock(usb->stack_mtx);

                if (!connected) {
                        *wrcnt += count; /* nobody receives data */
                        break;
                }

                src += n;
                count -= n;
                *wrcnt += n;

                if (n == 0) {
                        if (mode == VFS_WR_MODE_NON_BLOCKING) {
                                break;
                        }

                        if (sys_semaphore_wait(usb->serial[port].tx, WAIT_GUARD_MS) == ECANCELED) {
                                return ECANCELED; /* process is killed */
                        }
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
static int serial_read(u8_t port, u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode)
{
        while (count > 0) {
                int err = sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                /* the read starts also reception stopped by full buffer or failed transfer */
                size_t n = serial_is_connected(port) ? tuh_cdc_read(port, dst, min(count, (size_t)SERIAL_CHUNK)) : 0;

                sys_mutex_unlock(usb->stack_mtx);

                dst += n;
                count -= n;
                *rdcnt += n;

                if (n == 0) {
                        if ((mode == VFS_RD_MODE_NON_BLOCKING) || ((mode == VFS_RD_MODE_NON_STRICT) && (*rdcnt > 0))) {
                                break;
                        }

                        if (sys_semaphore_wait(usb->serial[port].rx, WAIT_GUARD_MS) == ECANCELED) {
                                return ECANCELED; /* process is killed */
                        }
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function waits until data is sent to the adapter.
 *
 * @param  port         serial port
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int serial_flush(u8_t port)
{
        for (;;) {
                int err = sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                bool empty = !serial_is_connected(port) || (tuh_cdc_write_available(port) == CFG_TUH_CDC_TX_BUFSIZE);

                sys_mutex_unlock(usb->stack_mtx);

                if (empty) {
                        return ESUCC;
                }

                if (sys_semaphore_wait(usb->serial[port].tx, WAIT_GUARD_MS) == ECANCELED) {
                        return ECANCELED; /* process is killed */
                }
        }
}

//==============================================================================
/**
 * @brief  Serial port is connected (USB thread).
 *
 * @param  idx          serial port
 */
//==============================================================================
void tuh_cdc_mount_cb(uint8_t idx)
{
        serial_t *serial = &usb->serial[idx];

        serial->tries = 0;
        serial->set_coding = true;
        serial->set_lines = true;
}

//==============================================================================
/**
 * @brief  Serial port is disconnected.
 *
 * @param  idx          serial port
 */
//==============================================================================
void tuh_cdc_umount_cb(uint8_t idx)
{
        sys_semaphore_signal(usb->serial[idx].rx);
        sys_semaphore_signal(usb->serial[idx].tx);
        sys_semaphore_signal(usb->serial[idx].configured);
}

//==============================================================================
/**
 * @brief  Data is received (USB thread).
 *
 * @param  idx          serial port
 */
//==============================================================================
void tuh_cdc_rx_cb(uint8_t idx)
{
        sys_semaphore_signal(usb->serial[idx].rx);
}

//==============================================================================
/**
 * @brief  Data is sent (USB thread).
 *
 * @param  idx          serial port
 */
//==============================================================================
void tuh_cdc_tx_complete_cb(uint8_t idx)
{
        sys_semaphore_signal(usb->serial[idx].tx);
}
#endif /* SERIAL_PORTS > 0 */

#if HID_ITFS > 0
/*==============================================================================
  Keyboard, mouse and gamepads
==============================================================================*/

//==============================================================================
/**
 * @brief  Function creates objects of keyboard, mouse and gamepads.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int hid_create(void)
{
        usb->keyboard.locks = USBH_KEYBOARD_LED__NUM_LOCK;
        usb->keyboard.cfg.repeat_delay_ms = 500;
        usb->keyboard.cfg.repeat_ms = 40;

        tuh_hid_set_default_protocol(HID_PROTOCOL_REPORT);

        int err = sys_semaphore_create(1, 0, &usb->keyboard.rx);
        if (!err) {
                err = sys_semaphore_create(1, 0, &usb->mouse.rx);
        }

        for (size_t i = 0; !err && (i < GAMEPADS); i++) {
                err = sys_semaphore_create(1, 0, &usb->gamepad[i].rx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function destroys objects of keyboard, mouse and gamepads.
 */
//==============================================================================
static void hid_destroy(void)
{
        for (size_t i = 0; i < GAMEPADS; i++) {
                if (usb->gamepad[i].rx) {
                        sys_semaphore_destroy(usb->gamepad[i].rx);
                }
        }

        if (usb->mouse.rx) {
                sys_semaphore_destroy(usb->mouse.rx);
        }

        if (usb->keyboard.rx) {
                sys_semaphore_destroy(usb->keyboard.rx);
        }
}

//==============================================================================
/**
 * @brief  HID interface is connected (USB thread).
 *
 * @param  dev_addr     address of device
 * @param  idx          interface
 * @param  desc         report descriptor (NULL: not received)
 * @param  len          size of descriptor
 */
//==============================================================================
void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t idx, uint8_t const *desc, uint16_t len)
{
        hid_itf_t *itf = &usb->hid[idx];
        memset(itf, 0, sizeof(*itf));

        if (!desc || !_USBH_HID__parse(&itf->layout, desc, len)) {
                const u8_t protocol = tuh_hid_interface_protocol(dev_addr, idx);

                if ((protocol != HID_ITF_PROTOCOL_KEYBOARD) && (protocol != HID_ITF_PROTOCOL_MOUSE)) {
                        return; /* other interface, e.g. configuration of the mouse */
                }

                /* reports of not known layout are not used: boot protocol */
                _USBH_HID__set_boot_layout(&itf->layout, protocol == HID_ITF_PROTOCOL_MOUSE);
                tuh_hid_set_protocol(dev_addr, idx, HID_PROTOCOL_BOOT);
        }

        itf->leds = LEDS_UNKNOWN;
        itf->addr = dev_addr;

        if (itf->layout.gamepad) {
                itf->pad = gamepad_connect();
        }

        tuh_hid_receive_report(dev_addr, idx);
}

//==============================================================================
/**
 * @brief  HID interface is disconnected: keys are released.
 *
 * @param  dev_addr     address of device
 * @param  idx          interface
 */
//==============================================================================
void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t idx)
{
        UNUSED_ARG1(dev_addr);

        hid_itf_t *itf = &usb->hid[idx];

        if (itf->addr != 0) {
                _USBH_HID_state_t state;
                memset(&state, 0, sizeof(state));

                keyboard_update(itf, state.keys);
                mouse_update(itf, &state);

                if (itf->pad != 0) {
                        gamepad_update(&usb->gamepad[itf->pad - 1], &state.pad); /* not connected */
                        itf->pad = 0;
                }

                itf->addr = 0;
        }
}

//==============================================================================
/**
 * @brief  Report is received (USB thread).
 *
 * @param  dev_addr     address of device
 * @param  idx          interface
 * @param  report       report
 * @param  len          size of report
 */
//==============================================================================
void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t idx, uint8_t const *report, uint16_t len)
{
        hid_itf_t *itf = &usb->hid[idx];

        _USBH_HID_state_t state;
        _USBH_HID__decode(&itf->layout, report, len, &state);

        if (state.keyboard && itf->layout.keyboard) {
                keyboard_update(itf, state.keys);
        }

        if (state.mouse && itf->layout.mouse) {
                mouse_update(itf, &state);
        }

        if (state.gamepad && (itf->pad != 0)) {
                state.pad.connected = true;
                gamepad_update(&usb->gamepad[itf->pad - 1], &state.pad);
        }

        tuh_hid_receive_report(dev_addr, idx);
}

//==============================================================================
/**
 * @brief  Report of LEDs is sent (USB thread). LEDs refused by the keyboard are not
 *         sent again.
 *
 * @param  dev_addr     address of device
 * @param  idx          interface
 * @param  report_id    ID of report
 * @param  report_type  type of report
 * @param  len          size of report (0: error)
 */
//==============================================================================
void tuh_hid_set_report_complete_cb(uint8_t dev_addr, uint8_t idx, uint8_t report_id, uint8_t report_type,
        uint16_t len)
{
        UNUSED_ARG3(dev_addr, idx, report_id);
        UNUSED_ARG2(report_type, len);

        usb->control_active = false;
}

//==============================================================================
/**
 * @brief  Function configures keyboard.
 *
 * @param  cfg          configuration
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int keyboard_configure(const USBH_keyboard_config_t *cfg)
{
        if ((cfg->mode > USBH_KEYBOARD_MODE__EVENT) || (cfg->keymap > USBH_KEYMAP__PL) || (cfg->repeat_ms == 0)) {
                return EINVAL;
        }

        keyboard_t *kbd = &usb->keyboard;

        sys_critical_section_begin();
        if (kbd->cfg.mode != cfg->mode) {
                kbd->tail = kbd->head;
        }
        kbd->cfg = *cfg;
        kbd->repeat = 0;
        sys_critical_section_end();

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function configures keyboard by configuration string.
 *
 * @param  str          configuration string
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int keyboard_configure_str(const char *str)
{
        static const char *const MODE[] = {[USBH_KEYBOARD_MODE__TEXT] = "text", [USBH_KEYBOARD_MODE__EVENT] = "event"};
        static const char *const KEYMAP[] = {[USBH_KEYMAP__US] = "us", [USBH_KEYMAP__PL] = "pl"};

        USBH_keyboard_config_t cfg = usb->keyboard.cfg;

        int mode = sys_opt_get_enum(str, "mode", MODE, ARRAY_SIZE(MODE), cfg.mode);
        int keymap = sys_opt_get_enum(str, "keymap", KEYMAP, ARRAY_SIZE(KEYMAP), cfg.keymap);
        int delay = sys_opt_get_int(str, "repeat_delay", cfg.repeat_delay_ms);
        int period = sys_opt_get_int(str, "repeat_ms", cfg.repeat_ms);

        if ((mode < 0) || (keymap < 0) || (delay < 0) || (delay > UINT16_MAX) || (period <= 0) ||
                (period > UINT16_MAX)) {
                return EINVAL;
        }

        cfg.mode = mode;
        cfg.keymap = keymap;
        cfg.repeat_delay_ms = delay;
        cfg.repeat_ms = period;

        return keyboard_configure(&cfg);
}

//==============================================================================
/**
 * @brief  Function opens keyboard: data is stored from now.
 */
//==============================================================================
static void keyboard_open(void)
{
        sys_critical_section_begin();
        if (usb->keyboard.files++ == 0) {
                usb->keyboard.tail = usb->keyboard.head;
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function closes keyboard.
 */
//==============================================================================
static void keyboard_close(void)
{
        sys_critical_section_begin();
        if (usb->keyboard.files > 0) {
                usb->keyboard.files--;
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function sends state of locks to LEDs of keyboards (USB thread).
 *
 * @return If request shall be repeated later then true is returned.
 */
//==============================================================================
static bool keyboard_leds(void)
{
        for (u8_t i = 0; i < HID_ITFS; i++) {
                hid_itf_t *itf = &usb->hid[i];
                const u8_t leds = usb->keyboard.locks;

                if ((itf->addr == 0) || !itf->layout.keyboard || !itf->layout.leds || (itf->leds == leds)) {
                        continue;
                }

                const u8_t id = itf->layout.led_id;
                size_t len = 0;

                if (id != 0) {
                        itf->report[len++] = id;
                }
                itf->report[len++] = leds;

                usb->control_addr = itf->addr;
                usb->control_active = true;

                if (tuh_hid_set_report(itf->addr, i, id, HID_REPORT_TYPE_OUTPUT, itf->report, len)) {
                        itf->leds = leds;
                        return false;
                }

                usb->control_active = false;
                return true;
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function repeats pressed key in text mode (USB thread).
 *
 * @return Time to the next call [ms].
 */
//==============================================================================
static u32_t keyboard_repeat(void)
{
        keyboard_t *kbd = &usb->keyboard;

        if (kbd->repeat == 0) {
                return THREAD_POLL_MS;
        }

        u32_t elapsed = sys_get_uptime_ms() - kbd->trepeat;

        if (elapsed >= kbd->repeat_time) {
                keyboard_text(kbd->repeat);
                kbd->trepeat = sys_get_uptime_ms();
                kbd->repeat_time = kbd->cfg.repeat_ms;
                elapsed = 0;
        }

        return kbd->repeat_time - elapsed;
}

//==============================================================================
/**
 * @brief  Function finds changed keys (USB thread).
 *
 * @param  itf          interface
 * @param  keys         pressed keys
 */
//==============================================================================
static void keyboard_update(hid_itf_t *itf, const u8_t *keys)
{
        /* released keys, modifier keys, other pressed keys */
        for (int step = 0; step < 3; step++) {
                for (int key = 0; key < (_USBH_HID_KEYS_SIZE * 8); key++) {
                        const u8_t bit = 1 << (key % 8);
                        const bool pressed = keys[key / 8] & bit;
                        const bool modifier = (key >= KEY_MODIFIERS) && (key < (KEY_MODIFIERS + 8));

                        if ((pressed != ((itf->keys[key / 8] & bit) != 0)) &&
                                (pressed ? (step == (modifier ? 1 : 2)) : (step == 0))) {
                                itf->keys[key / 8] ^= bit;
                                keyboard_key(key, pressed);
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Function handles pressed or released key (USB thread).
 *
 * @param  key          key
 * @param  pressed      pressed (true) or released (false)
 */
//==============================================================================
static void keyboard_key(u8_t key, bool pressed)
{
        keyboard_t *kbd = &usb->keyboard;

        if ((key >= KEY_MODIFIERS) && (key < (KEY_MODIFIERS + 8))) {
                const u8_t bit = 1 << (key - KEY_MODIFIERS);
                kbd->modifiers = pressed ? (kbd->modifiers | bit) : (kbd->modifiers & ~bit);

        } else if (pressed) {
                kbd->locks ^= (key == KEY_CAPS_LOCK) ? USBH_KEYBOARD_LED__CAPS_LOCK
                        : (key == KEY_NUM_LOCK)      ? USBH_KEYBOARD_LED__NUM_LOCK
                        : (key == KEY_SCROLL_LOCK)   ? USBH_KEYBOARD_LED__SCROLL_LOCK
                                                     : 0;
        }

        if (kbd->cfg.mode == USBH_KEYBOARD_MODE__EVENT) {
                const USBH_keyboard_event_t event = {
                        .key = key, .modifiers = kbd->modifiers, .locks = kbd->locks, .pressed = pressed};
                keyboard_put(&event, sizeof(event));

        } else if (pressed && (key < KEY_MODIFIERS)) {
                keyboard_text(key);
                kbd->repeat = (kbd->cfg.repeat_delay_ms > 0) ? key : 0;
                kbd->repeat_time = kbd->cfg.repeat_delay_ms;
                kbd->trepeat = sys_get_uptime_ms();

        } else if (!pressed && (key == kbd->repeat)) {
                kbd->repeat = 0;
        }
}

//==============================================================================
/**
 * @brief  Function stores data (whole or nothing when the buffer is full).
 *
 * @param  data         data
 * @param  size         size of data
 */
//==============================================================================
static void keyboard_put(const void *data, size_t size)
{
        keyboard_t *kbd = &usb->keyboard;
        const u8_t *src = data;

        sys_critical_section_begin();
        const bool store = (kbd->files > 0) && ((kbd->head - kbd->tail + size) <= TEXT_FIFO_SIZE);
        for (size_t i = 0; store && (i < size); i++) {
                kbd->fifo[kbd->head++ % TEXT_FIFO_SIZE] = src[i];
        }
        sys_critical_section_end();

        if (store) {
                sys_semaphore_signal(kbd->rx);
        }
}

//==============================================================================
/**
 * @brief  Function stores characters of the key.
 *
 * @param  key          key
 */
//==============================================================================
static void keyboard_text(u8_t key)
{
        char buf[_USBH_HID_TEXT_SIZE];
        size_t n = _USBH_HID__key_to_text(key, usb->keyboard.modifiers, usb->keyboard.locks, usb->keyboard.cfg.keymap,
                buf);

        if (n > 0) {
                keyboard_put(buf, n);
        }
}

//==============================================================================
/**
 * @brief  Function reads characters or events.
 *
 * @param  dst          buffer
 * @param  count        number of bytes
 * @param  rdcnt        number of read bytes
 * @param  mode         read mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int keyboard_read(u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode)
{
        keyboard_t *kbd = &usb->keyboard;

        if ((kbd->cfg.mode == USBH_KEYBOARD_MODE__EVENT) && ((count % sizeof(USBH_keyboard_event_t)) != 0)) {
                return EINVAL;
        }

        while (count > 0) {
                size_t n = 0;

                sys_critical_section_begin();
                while ((n < count) && (kbd->tail != kbd->head)) {
                        dst[n++] = kbd->fifo[kbd->tail++ % TEXT_FIFO_SIZE];
                }
                sys_critical_section_end();

                dst += n;
                count -= n;
                *rdcnt += n;

                if (n == 0) {
                        if ((mode == VFS_RD_MODE_NON_BLOCKING) || ((mode == VFS_RD_MODE_NON_STRICT) && (*rdcnt > 0))) {
                                break;
                        }

                        if (sys_semaphore_wait(kbd->rx, WAIT_GUARD_MS) == ECANCELED) {
                                return ECANCELED; /* process is killed */
                        }
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function opens mouse: events are stored from now.
 */
//==============================================================================
static void mouse_open(void)
{
        sys_critical_section_begin();
        if (usb->mouse.files++ == 0) {
                usb->mouse.tail = usb->mouse.head;
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function closes mouse.
 */
//==============================================================================
static void mouse_close(void)
{
        sys_critical_section_begin();
        if (usb->mouse.files > 0) {
                usb->mouse.files--;
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function stores event of mouse (USB thread). Movement is added to the last
 *         event when it is not read yet and buttons are not changed.
 *
 * @param  itf          interface
 * @param  state        state of mouse
 */
//==============================================================================
static void mouse_update(hid_itf_t *itf, const _USBH_HID_state_t *state)
{
        mouse_t *mouse = &usb->mouse;

        itf->buttons = state->buttons;

        u8_t buttons = 0;
        for (size_t i = 0; i < HID_ITFS; i++) {
                buttons |= usb->hid[i].buttons;
        }

        const bool changed = buttons != mouse->buttons;
        mouse->buttons = buttons;

        if (!changed && (state->x == 0) && (state->y == 0) && (state->wheel == 0) && (state->pan == 0)) {
                return;
        }

        sys_critical_section_begin();
        const bool store = mouse->files > 0;
        const u32_t count = mouse->head - mouse->tail;

        if (store) {
                USBH_mouse_event_t *event = &mouse->fifo[(mouse->head - 1) % MOUSE_FIFO_SIZE];

                /* full buffer: the last event gets the current state of buttons */
                if ((count == 0) || ((event->buttons != buttons) && (count < MOUSE_FIFO_SIZE))) {
                        event = &mouse->fifo[mouse->head++ % MOUSE_FIFO_SIZE];
                        memset(event, 0, sizeof(*event));
                }

                event->x = add_limited(event->x, state->x);
                event->y = add_limited(event->y, state->y);
                event->wheel = add_limited(event->wheel, state->wheel);
                event->pan = add_limited(event->pan, state->pan);
                event->buttons = buttons;
        }
        sys_critical_section_end();

        if (store) {
                sys_semaphore_signal(mouse->rx);
        }
}

//==============================================================================
/**
 * @brief  Function reads events of mouse.
 *
 * @param  dst          buffer
 * @param  count        number of bytes
 * @param  rdcnt        number of read bytes
 * @param  mode         read mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int mouse_read(u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode)
{
        mouse_t *mouse = &usb->mouse;

        if ((count % sizeof(USBH_mouse_event_t)) != 0) {
                return EINVAL;
        }

        while (count > 0) {
                USBH_mouse_event_t event;

                sys_critical_section_begin();
                const bool ready = mouse->tail != mouse->head;
                if (ready) {
                        event = mouse->fifo[mouse->tail++ % MOUSE_FIFO_SIZE];
                }
                sys_critical_section_end();

                if (ready) {
                        memcpy(dst, &event, sizeof(event));
                        dst += sizeof(event);
                        count -= sizeof(event);
                        *rdcnt += sizeof(event);

                } else if ((mode == VFS_RD_MODE_NON_BLOCKING) || ((mode == VFS_RD_MODE_NON_STRICT) && (*rdcnt > 0))) {
                        break;

                } else {
                        if (sys_semaphore_wait(mouse->rx, WAIT_GUARD_MS) == ECANCELED) {
                                return ECANCELED; /* process is killed */
                        }
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function adds numbers with limit of the type.
 *
 * @param  a            number
 * @param  b            number
 *
 * @return Sum.
 */
//==============================================================================
static i16_t add_limited(i16_t a, i16_t b)
{
        return min(max(cast(i32_t, a) + b, INT16_MIN), INT16_MAX);
}

//==============================================================================
/**
 * @brief  Function opens gamepad: the first read returns the current state.
 *
 * @param  pad          gamepad
 */
//==============================================================================
static void gamepad_open(gamepad_t *pad)
{
        sys_critical_section_begin();
        if (pad->files++ == 0) {
                pad->tail = pad->head;
                pad->fifo[pad->head++ % PAD_FIFO_SIZE] = pad->state;
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function closes gamepad.
 *
 * @param  pad          gamepad
 */
//==============================================================================
static void gamepad_close(gamepad_t *pad)
{
        sys_critical_section_begin();
        if (pad->files > 0) {
                pad->files--;
        }
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function assigns the first free gamepad to connected interface (USB
 *         thread).
 *
 * @return Number of gamepad from 1, 0: too many gamepads.
 */
//==============================================================================
static u8_t gamepad_connect(void)
{
        for (size_t i = 0; i < GAMEPADS; i++) {
                if (!usb->gamepad[i].state.connected) {
                        const USBH_gamepad_state_t state = {.connected = true};
                        gamepad_update(&usb->gamepad[i], &state);
                        return i + 1;
                }
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Function stores state of gamepad (USB thread). Not read state is replaced
 *         when only axes are changed.
 *
 * @param  pad          gamepad
 * @param  state        new state
 */
//==============================================================================
static void gamepad_update(gamepad_t *pad, const USBH_gamepad_state_t *state)
{
        const bool keys = (state->buttons != pad->state.buttons) || (state->hat != pad->state.hat) ||
                (state->connected != pad->state.connected);

        if (!keys && (memcmp(state->axis, pad->state.axis, sizeof(state->axis)) == 0)) {
                return;
        }

        sys_critical_section_begin();
        pad->state = *state;

        const bool store = pad->files > 0;
        const u32_t count = pad->head - pad->tail;

        if (store) {
                if ((count == 0) || (keys && (count < PAD_FIFO_SIZE))) {
                        pad->head++;
                }
                pad->fifo[(pad->head - 1) % PAD_FIFO_SIZE] = *state;
        }
        sys_critical_section_end();

        if (store) {
                sys_semaphore_signal(pad->rx);
        }
}

//==============================================================================
/**
 * @brief  Function reads states of gamepad.
 *
 * @param  pad          gamepad
 * @param  dst          buffer
 * @param  count        number of bytes
 * @param  rdcnt        number of read bytes
 * @param  mode         read mode
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int gamepad_read(gamepad_t *pad, u8_t *dst, size_t count, size_t *rdcnt, enum vfs_rd_mode mode)
{
        if ((count % sizeof(USBH_gamepad_state_t)) != 0) {
                return EINVAL;
        }

        while (count > 0) {
                USBH_gamepad_state_t state;

                sys_critical_section_begin();
                const bool ready = pad->tail != pad->head;
                if (ready) {
                        state = pad->fifo[pad->tail++ % PAD_FIFO_SIZE];
                }
                sys_critical_section_end();

                if (ready) {
                        memcpy(dst, &state, sizeof(state));
                        dst += sizeof(state);
                        count -= sizeof(state);
                        *rdcnt += sizeof(state);

                } else if ((mode == VFS_RD_MODE_NON_BLOCKING) || ((mode == VFS_RD_MODE_NON_STRICT) && (*rdcnt > 0))) {
                        break;

                } else {
                        if (sys_semaphore_wait(pad->rx, WAIT_GUARD_MS) == ECANCELED) {
                                return ECANCELED; /* process is killed */
                        }
                }
        }

        return ESUCC;
}

/*==============================================================================
  Gamepads with Xbox 360 protocol: class driver of TinyUSB
==============================================================================*/

//==============================================================================
/**
 * @brief  Initialize class driver.
 *
 * @return Always true.
 */
//==============================================================================
static bool xbox_init(void)
{
        memset(usb->xbox, 0, sizeof(usb->xbox));
        return true;
}

//==============================================================================
/**
 * @brief  Release class driver.
 *
 * @return Always true.
 */
//==============================================================================
static bool xbox_deinit(void)
{
        for (size_t i = 0; i < XBOX_PADS; i++) {
                if (usb->xbox[i].addr != 0) {
                        xbox_close(usb->xbox[i].addr);
                }
        }
        return true;
}

//==============================================================================
/**
 * @brief  Function returns gamepad of device.
 *
 * @param  addr         address of device, 0: not used gamepad
 *
 * @return Gamepad, NULL: not found.
 */
//==============================================================================
static xbox_t *xbox_get(u8_t addr)
{
        for (size_t i = 0; i < XBOX_PADS; i++) {
                if (usb->xbox[i].addr == addr) {
                        return &usb->xbox[i];
                }
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Function checks interface and opens its endpoints (USB thread).
 *
 * @param  rhport       port
 * @param  dev_addr     address of device
 * @param  desc         interface descriptor
 * @param  max_len      size of remaining descriptors
 *
 * @return Size of used descriptors, 0: other interface.
 */
//==============================================================================
static uint16_t xbox_open(uint8_t rhport, uint8_t dev_addr, const tusb_desc_interface_t *desc, uint16_t max_len)
{
        UNUSED_ARG1(rhport);

        xbox_t *xbox = xbox_get(0);

        if ((desc->bInterfaceClass != TUSB_CLASS_VENDOR_SPECIFIC) || (desc->bInterfaceSubClass != XBOX_SUBCLASS) ||
                (desc->bInterfaceProtocol != XBOX_PROTOCOL) || !xbox || xbox_get(dev_addr)) {
                return 0;
        }

        const u8_t *begin = cast(const u8_t *, desc);
        size_t pos = begin[0];

        memset(xbox, 0, sizeof(*xbox));

        /* unknown descriptor and endpoints, up to the next interface */
        while (((pos + 2) <= max_len) && (begin[pos] >= 2) && ((pos + begin[pos]) <= max_len) &&
                (begin[pos + 1] != TUSB_DESC_INTERFACE) && (begin[pos + 1] != TUSB_DESC_INTERFACE_ASSOCIATION)) {

                if ((begin[pos + 1] == TUSB_DESC_ENDPOINT) && (begin[pos] >= sizeof(tusb_desc_endpoint_t))) {
                        const tusb_desc_endpoint_t *ep = cast(const tusb_desc_endpoint_t *, &begin[pos]);
                        const u16_t size = tu_edpt_packet_size(ep);
                        const bool in = tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_IN;

                        if ((size <= XBOX_BUF_SIZE) && ((in ? xbox->ep_in : xbox->ep_out) == 0) &&
                                tuh_edpt_open(dev_addr, ep)) {
                                if (in) {
                                        xbox->ep_in = ep->bEndpointAddress;
                                        xbox->size = size;
                                } else {
                                        xbox->ep_out = ep->bEndpointAddress;
                                }
                        }
                }

                pos += begin[pos];
        }

        if (xbox->ep_in == 0) {
                return 0;
        }

        xbox->addr = dev_addr;
        xbox->itf = desc->bInterfaceNumber;

        return pos;
}

//==============================================================================
/**
 * @brief  Function starts the gamepad (USB thread). Some gamepads send reports only
 *         after this request (it is sent also by Windows and Linux), other ones
 *         refuse it.
 *
 * @param  dev_addr     address of device
 * @param  itf_num      number of interface
 *
 * @return Always true (the end is reported by usbh_driver_set_config_complete()).
 */
//==============================================================================
static bool xbox_set_config(uint8_t dev_addr, uint8_t itf_num)
{
        UNUSED_ARG1(itf_num);

        const xbox_t *xbox = xbox_get(dev_addr);
        if (!xbox) {
                return false;
        }

        static const tusb_control_request_t REQUEST = {
                .bmRequestType_bit = {.recipient = TUSB_REQ_RCPT_INTERFACE, .type = TUSB_REQ_TYPE_VENDOR,
                        .direction = TUSB_DIR_IN},
                .bRequest = 0x01,
                .wValue = 0x0100,
                .wIndex = 0,
                .wLength = 20,
        };

        tuh_xfer_t xfer = {
                .daddr = dev_addr,
                .setup = &REQUEST,
                .buffer = xbox_buf[xbox - usb->xbox].in,
                .complete_cb = xbox_start,
        };

        if (!tuh_control_xfer(&xfer)) {
                xfer.result = XFER_RESULT_FAILED;
                xbox_start(&xfer);
        }

        return true;
}

//==============================================================================
/**
 * @brief  Start request is finished: reports are received from now, LED 1 of the
 *         gamepad is switched on (USB thread).
 *
 * @param  xfer         transfer
 */
//==============================================================================
static void xbox_start(tuh_xfer_t *xfer)
{
        xbox_t *xbox = xbox_get(xfer->daddr);

        if (!xbox) {
                return; /* disconnected */
        }

        u8_t *out = xbox_buf[xbox - usb->xbox].out;

        xbox->pad = gamepad_connect();
        xbox_receive(xbox);

        if ((xbox->ep_out != 0) && usbh_edpt_claim(xbox->addr, xbox->ep_out)) {
                static const u8_t LED[] = {0x01, 0x03, 0x06};
                memcpy(out, LED, sizeof(LED));

                if (!usbh_edpt_xfer(xbox->addr, xbox->ep_out, out, sizeof(LED))) {
                        usbh_edpt_release(xbox->addr, xbox->ep_out);
                }
        }

        usbh_driver_set_config_complete(xbox->addr, xbox->itf);
}

//==============================================================================
/**
 * @brief  Function starts reception of report (USB thread).
 *
 * @param  xbox         gamepad
 */
//==============================================================================
static void xbox_receive(xbox_t *xbox)
{
        if (usbh_edpt_claim(xbox->addr, xbox->ep_in) &&
                !usbh_edpt_xfer(xbox->addr, xbox->ep_in, xbox_buf[xbox - usb->xbox].in, xbox->size)) {
                usbh_edpt_release(xbox->addr, xbox->ep_in);
        }
}

//==============================================================================
/**
 * @brief  Transfer is finished (USB thread).
 *
 * @param  dev_addr     address of device
 * @param  ep_addr      endpoint
 * @param  result       result of transfer
 * @param  len          number of bytes
 *
 * @return If transfer was handled then true is returned.
 */
//==============================================================================
static bool xbox_xfer(uint8_t dev_addr, uint8_t ep_addr, xfer_result_t result, uint32_t len)
{
        xbox_t *xbox = xbox_get(dev_addr);

        if (!xbox || (xbox->ep_in != ep_addr)) {
                return true; /* LED command */
        }

        USBH_gamepad_state_t state;

        if ((result == XFER_RESULT_SUCCESS) && (xbox->pad != 0) &&
                _USBH_HID__decode_xbox(xbox_buf[xbox - usb->xbox].in, len, &state)) {
                state.connected = true;
                gamepad_update(&usb->gamepad[xbox->pad - 1], &state);
        }

        if ((result != XFER_RESULT_STALLED) && (result != XFER_RESULT_ABORTED)) {
                xbox_receive(xbox);
        }

        return true;
}

//==============================================================================
/**
 * @brief  Gamepad is disconnected.
 *
 * @param  dev_addr     address of device
 */
//==============================================================================
static void xbox_close(uint8_t dev_addr)
{
        xbox_t *xbox = (dev_addr != 0) ? xbox_get(dev_addr) : NULL;

        if (xbox) {
                if (xbox->pad != 0) {
                        const USBH_gamepad_state_t state = {.connected = false};
                        gamepad_update(&usb->gamepad[xbox->pad - 1], &state);
                }
                memset(xbox, 0, sizeof(*xbox));
        }
}
#endif /* HID_ITFS > 0 */

/*==============================================================================
  End of file
==============================================================================*/
