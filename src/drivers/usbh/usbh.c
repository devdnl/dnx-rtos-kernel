/*=========================================================================*//**
@file    usbh.c

@author  Daniel Zorychta

@brief   USB host driver (TinyUSB stack): port and disks (mass storage).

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
#include "usbh_ioctl.h"
#include "usbh_lld.h"
#include "tusb.h"
#include "host/hcd.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define DISKS (__USBH_MSC_DISKS__)

#define MUTEX_TIMEOUT      _WAIT_FOREVER_MS
#define THREAD_STOP_MS     10000
#define THREAD_POLL_MS     1000
#define PORT_OFF_MS        500 /* restart of the port: device without supply */
#define PORT_TRIES         3   /* device which cannot be configured */
#define CONFIGURE_MS       20000
#define CONNECTION_MS      5000 /* enumeration after restart of the port */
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

/* additional sense codes */
#define ASC_BECOMING_READY 0x04
#define ASC_MEDIUM_CHANGED 0x28

_Static_assert((DISKS > 0) && (DISKS <= USBH_MSC_MAX), "USBH: incorrect number of disks");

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
        u32_t connection; /* number of connection (1..) */
        u32_t identity;   /* identity of device */
        u16_t files;      /* open files */
} disk_t;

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

        /* connected device, written by the thread */
        volatile bool detected; /* device in the port (events of USB stack) */
        volatile bool ready;    /* device is configured, status is valid */
        volatile bool removed;
        u8_t addr;
        u8_t string; /* received string */
        u32_t identity;
        volatile u32_t recovered; /* number of connection before restart of the port (0: none) */
        USBH_status_t status;
        u16_t desc_string[USBH_STRING_LEN + 1];

        /* command executed by the thread */
        struct {
                ksem_t *done;
                volatile u32_t number;
                volatile bool active;
                int err;
                bool passed;
        } cmd;

        disk_t disk[DISKS];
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
static void get_next_string(void);
static void string_received(tuh_xfer_t *xfer);
static bool wait_for_device(u32_t timeout);
static void restart_port(void);
static void command_finish(u32_t number, int err, bool passed);
static bool command_complete(uint8_t addr, const tuh_msc_complete_data_t *data);
static void reset_complete(uint8_t addr, bool success, uintptr_t arg);
static int command_wait(u32_t timeout);
static int scsi_transfer(u8_t lun, const u8_t *cdb, size_t cdb_len, bool in, void *buf, u32_t len, u32_t timeout,
        bool *passed);
static int scsi_command(u8_t lun, const u8_t *cdb, size_t cdb_len, bool in, void *buf, u32_t len, u32_t timeout);
static int msc_reset(void);
static int disk_identify(u8_t lun);
static int disk_prepare(u8_t lun);
static int disk_transfer(u8_t lun, bool write, u8_t *buf, size_t count, u64_t pos, size_t *done);
static bool is_disk(const usbdev_t *hdl);
static u8_t disk_number(const usbdev_t *hdl);
static void put_be32(u8_t *buf, u32_t val);
static u32_t get_be32(const u8_t *buf);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(USBH);

static const _thread_attr_t THREAD_ATTR = {
        .stack_depth = _STACK_DEPTH_MEDIUM,
        .priority = _PRIORITY_NORMAL,
        .detached = true,
};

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

        if ((major != 0) || ((minor != USBH_MINOR__HOST) && !is_disk(&dev))) {
                return ENODEV;
        }

        if (minor != USBH_MINOR__HOST) {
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

        if (minor == USBH_MINOR__HOST) {
                err = host_create();

                if (!err && config) {
                        err = configure_str(config);

                        if (err) {
                                host_destroy();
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

        } else if (usb->users > 0) {
                sys_mutex_unlock(usb->mtx);
                return EBUSY; /* release disks first */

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
        case IOCTL_USBH__CONFIGURE_STR:
                if (is_disk(hdl)) {
                        return EPERM; /* device 0 */
                }

                err = (request == IOCTL_USBH__CONFIGURE) ? configure(arg) : configure_str(arg);
                break;

        case IOCTL_USBH__GET_STATUS: {
                USBH_status_t *status = arg;

                sys_critical_section_begin();
                *status = usb->status;
                status->connected = usb->ready;
                sys_critical_section_end();
                break;
        }

        case IOCTL_USBH__GET_MANUFACTURER_STRING:
        case IOCTL_USBH__GET_PRODUCT_STRING:
        case IOCTL_USBH__GET_SERIAL_STRING: {
                usbh_buf_t *buf = arg;

                if (!buf->ptr || !buf->len) {
                        return EINVAL;
                }

                if (!usb->ready) {
                        return ENOMEDIUM;
                }

                const char *str = (request == IOCTL_USBH__GET_MANUFACTURER_STRING) ? usb->status.manufacturer
                        : (request == IOCTL_USBH__GET_PRODUCT_STRING)              ? usb->status.product
                                                                                   : usb->status.serial;
                sys_strlcpy(buf->ptr, str, buf->len);
                break;
        }

        case IOCTL_STORAGE__INITIALIZE:
                if (!is_disk(hdl)) {
                        return EBADRQC;
                }

                wait_for_device(INITIALIZE_MS);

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
 * @brief  Flush device: each write is finished by the disk, there is nothing to
 *         wait for. SYNCHRONIZE CACHE is not sent: write cache of pendrives is
 *         not reported and some of them stop working after unknown command.
 *
 * @param  device_handle device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_FLUSH(USBH, void *device_handle)
{
        UNUSED_ARG1(device_handle);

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

                if ((disk->state == DISK__READY) && usb->ready) {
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

        usb->ready = false;

        if (usb->active) {
                usb->active = false;
                tuh_deinit(usb->rhport);
                _USBH_LLD__release();
        }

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
        clock_t tdetect = 0;

        while (usb->run) {
                if (usb->active) {
                        tuh_task_ext(THREAD_POLL_MS, false);
                } else {
                        sys_sleep_ms(POLL_MS); /* the port was not started again */
                }

                if (detected != usb->detected) {
                        detected = usb->detected;
                        tdetect = sys_get_uptime_ms();
                        printk("USBH: device %s", detected ? "detected" : "disconnected");
                }

                if (usb->removed) {
                        /* transfers of removed device are finished by USB stack before */
                        usb->removed = false;
                        command_finish(usb->cmd.number, ENOMEDIUM, false);
                }

                /* USB stack has no time limit of mass storage commands during configuration */
                if (usb->ready) {
                        tries = 0;
                } else if (detected && (tries < PORT_TRIES) && sys_is_time_expired(tdetect, CONFIGURE_MS)) {
                        tries++;
                        usb->restart = true;
                }

                if (usb->restart && usb->run) {
                        const u32_t connection = usb->ready ? usb->status.connections : usb->recovered;

                        detected = false;
                        usb->status.recoveries++;
                        printk("USBH: no response, restart of the port");

                        port_stop();
                        sys_sleep_ms(PORT_OFF_MS);

                        if (port_start() != ESUCC) {
                                printk("USBH: port not started");
                        }

                        /* disconnection seen by the host clears it */
                        usb->recovered = connection;
                        usb->restart = false;
                }
        }

        usb->restart = false;
        sys_semaphore_signal(usb->stopped);

        return 0;
}

/*==============================================================================
  Callbacks of USB stack (USB thread)
==============================================================================*/

//==============================================================================
/**
 * @brief  Event of USB stack.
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
        } else if (eventid == HCD_EVENT_DEVICE_REMOVE) {
                usb->detected = false;
                usb->recovered = 0;
        }
}

//==============================================================================
/**
 * @brief  Device is configured: read names.
 *
 * @param  daddr        address of device
 */
//==============================================================================
void tuh_mount_cb(uint8_t daddr)
{
        USBH_status_t *status = &usb->status;

        usb->addr = daddr;
        usb->string = 0;

        tuh_bus_info_t bus;
        memset(&bus, 0, sizeof(bus));
        tuh_bus_info_get(daddr, &bus);

        status->speed = (bus.speed == TUSB_SPEED_HIGH) ? USBH_SPEED__HIGH
                : (bus.speed == TUSB_SPEED_LOW)        ? USBH_SPEED__LOW
                                                       : USBH_SPEED__FULL;

        tuh_vid_pid_get(daddr, &status->vid, &status->pid);
        status->disks = tuh_msc_get_maxlun(daddr); /* 0: other class */
        status->manufacturer[0] = '\0';
        status->product[0] = '\0';
        status->serial[0] = '\0';

        get_next_string();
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
        UNUSED_ARG1(daddr);

        usb->ready = false;
        usb->removed = true;
}

//==============================================================================
/**
 * @brief  Function reads the next name of device. The device is ready after the
 *         last one, names are optional.
 */
//==============================================================================
static void get_next_string(void)
{
        tusb_desc_device_t desc;

        if (!tuh_descriptor_get_device_local(usb->addr, &desc)) {
                return; /* disconnected */
        }

        const u8_t index[] = {desc.iManufacturer, desc.iProduct, desc.iSerialNumber};

        while (usb->string < ARRAY_SIZE(index)) {
                u8_t i = index[usb->string];

                if ((i != 0) &&
                        tuh_descriptor_get_string(usb->addr, i, LANG_ID_ENGLISH, usb->desc_string,
                                sizeof(usb->desc_string), string_received, 0)) {
                        return;
                }

                usb->string++;
        }

        USBH_status_t *status = &usb->status;

        u32_t identity = (cast(u32_t, status->vid) << 16) | status->pid;
        for (size_t i = 0; i < USBH_STRING_LEN; i++) {
                identity = (identity * 31) + status->serial[i];
                if (status->serial[i] == '\0') {
                        break;
                }
        }

        usb->identity = identity;
        status->connections++;
        usb->ready = true;

        printk("USBH: %s %s (%04X:%04X), %s speed, disks: %u", status->manufacturer, status->product, status->vid,
                status->pid,
                (status->speed == USBH_SPEED__HIGH)           ? "high"
                        : (status->speed == USBH_SPEED__FULL) ? "full"
                                                              : "low",
                cast(uint, status->disks));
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
        USBH_status_t *status = &usb->status;
        char *dst[] = {status->manufacturer, status->product, status->serial};

        if (!tuh_mounted(usb->addr) || (usb->string >= ARRAY_SIZE(dst))) {
                return; /* disconnected */
        }

        if ((xfer->result == XFER_RESULT_SUCCESS) && (xfer->actual_len >= 2)) {
                /* UTF-16: length and type of descriptor, characters */
                size_t len = min(cast(size_t, usb->desc_string[0] & 0xFF), cast(size_t, xfer->actual_len)) / 2;
                char *str = dst[usb->string];
                size_t n = 0;

                for (size_t i = 1; (i < len) && (n < (USBH_STRING_LEN - 1)); i++) {
                        u16_t c = usb->desc_string[i];
                        str[n++] = ((c >= ' ') && (c < 0x7F)) ? c : '?';
                }

                /* names are often filled by spaces */
                while ((n > 0) && (str[n - 1] == ' ')) {
                        n--;
                }

                str[n] = '\0';
        }

        usb->string++;
        get_next_string();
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
        if (sys_semaphore_wait(usb->cmd.done, timeout) == ESUCC) {
                return usb->cmd.err;
        }

        restart_port();

        /* finished by the restart (or by configuration, or a moment ago) */
        sys_semaphore_wait(usb->cmd.done, _WAIT_FOREVER_MS);

        return ETIME;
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
 * @brief  Function waits for configured device.
 *
 * @param  timeout      time limit [ms]
 *
 * @return If device is ready then true is returned.
 */
//==============================================================================
static bool wait_for_device(u32_t timeout)
{
        clock_t tref = sys_get_uptime_ms();

        while (!usb->ready && usb->run && !sys_is_time_expired(tref, timeout)) {
                sys_sleep_ms(POLL_MS);
        }

        return usb->ready;
}

//==============================================================================
/**
 * @brief  Function sends one command to the disk.
 *
 * @param  lun          disk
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
static int scsi_transfer(u8_t lun, const u8_t *cdb, size_t cdb_len, bool in, void *buf, u32_t len, u32_t timeout,
        bool *passed)
{
        *passed = false;

        msc_cbw_t cbw;
        memset(&cbw, 0, sizeof(cbw));
        cbw.signature = MSC_CBW_SIGNATURE;
        cbw.total_bytes = len;
        cbw.dir = in ? TUSB_DIR_IN_MASK : 0;
        cbw.lun = lun;
        cbw.cmd_len = cdb_len;
        memcpy(cbw.command, cdb, cdb_len);

        sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);

        if (!usb->ready) {
                sys_mutex_unlock(usb->stack_mtx);
                return ENOMEDIUM;
        }

        sys_semaphore_wait(usb->cmd.done, 0);
        cbw.tag = ++usb->cmd.number;
        usb->cmd.active = true;

        bool sent = tuh_msc_scsi_command(usb->addr, &cbw, buf, command_complete, cbw.tag);
        if (!sent) {
                usb->cmd.active = false;
        }

        sys_mutex_unlock(usb->stack_mtx);

        if (!sent) {
                return usb->ready ? EPIPE : ENOMEDIUM;
        }

        int err = command_wait(timeout);
        *passed = !err && usb->cmd.passed;

        return err;
}

//==============================================================================
/**
 * @brief  Function executes command and checks its status.
 *
 * @param  lun          disk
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
static int scsi_command(u8_t lun, const u8_t *cdb, size_t cdb_len, bool in, void *buf, u32_t len, u32_t timeout)
{
        bool passed;

        int err = scsi_transfer(lun, cdb, cdb_len, in, buf, len, timeout, &passed);

        if (err == EPIPE) {
                /* many disks report errors by stalled data stage: reason is known after the reset */
                err = msc_reset();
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

        err = scsi_transfer(lun, request_sense, sizeof(request_sense), true, sense, sizeof(sense), COMMAND_TIMEOUT_MS,
                &passed);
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
                printk("USBH: disk %u: command %02X, sense %X/%02X/%02X", cast(uint, lun), cdb[0], key, asc, sense[13]);
                return EIO;
        }
}

//==============================================================================
/**
 * @brief  Function resets mass storage after failed transfer.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int msc_reset(void)
{
        sys_mutex_lock(usb->stack_mtx, MUTEX_TIMEOUT);

        if (!usb->ready) {
                sys_mutex_unlock(usb->stack_mtx);
                return ENOMEDIUM;
        }

        sys_semaphore_wait(usb->cmd.done, 0);
        u32_t number = ++usb->cmd.number;
        usb->cmd.active = true;

        bool started = tuh_msc_reset(usb->addr, reset_complete, number);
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

//==============================================================================
/**
 * @brief  Function waits until the disk is ready and reads its size.
 *
 * @param  lun          disk
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int disk_identify(u8_t lun)
{
        const u8_t test_unit_ready[] = {SCSI_CMD_TEST_UNIT_READY, 0, 0, 0, 0, 0};
        const u8_t read_capacity[] = {SCSI_CMD_READ_CAPACITY_10, 0, 0, 0, 0, 0, 0, 0, 0, 0};

        if (!usb->ready || (lun >= usb->status.disks)) {
                return ENOMEDIUM;
        }

        const u32_t connection = usb->status.connections;
        disk_t *disk = &usb->disk[lun];
        u8_t capacity[CAPACITY_SIZE];
        clock_t tref = sys_get_uptime_ms();
        int err;

        for (;;) {
                err = scsi_command(lun, test_unit_ready, sizeof(test_unit_ready), false, NULL, 0, COMMAND_TIMEOUT_MS);

                if (!err) {
                        err = scsi_command(lun, read_capacity, sizeof(read_capacity), true, capacity, sizeof(capacity),
                                COMMAND_TIMEOUT_MS);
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
                printk("USBH: disk %u: block size %lu is not supported", cast(uint, lun), cast(unsigned long, size));
                return EMEDIUMTYPE;
        }

        disk->blocks = (last == UINT32_MAX) ? last : (last + 1);
        disk->block_size = size;
        disk->identity = usb->identity;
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
 * @param  lun          disk
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int disk_prepare(u8_t lun)
{
        disk_t *disk = &usb->disk[lun];

        if (disk->state == DISK__EMPTY) {
                return disk_identify(lun);
        }

        if (disk->state == DISK__READY) {
                const u32_t connection = usb->status.connections;

                if (usb->ready && (disk->connection == connection)) {
                        return ESUCC;
                }

                if (usb->ready && (usb->recovered != 0) && (usb->identity == disk->identity) &&
                        (disk->connection == usb->recovered) && (connection == (usb->recovered + 1))) {

                        const u32_t blocks = disk->blocks;
                        const u32_t block_size = disk->block_size;

                        if ((disk_identify(lun) == ESUCC) && (disk->blocks == blocks) &&
                                (disk->block_size == block_size)) {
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
 * @param  lun          disk
 * @param  write        true: write
 * @param  buf          data
 * @param  count        number of bytes
 * @param  pos          position
 * @param  done         number of transferred bytes
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int disk_transfer(u8_t lun, bool write, u8_t *buf, size_t count, u64_t pos, size_t *done)
{
        int err = sys_mutex_lock(usb->io_mtx, MUTEX_TIMEOUT);
        if (err) {
                return err;
        }

        disk_t *disk = &usb->disk[lun];

        err = disk_prepare(lun);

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
                        err = scsi_command(lun, cdb, sizeof(cdb), !write, buf, size,
                                write ? WRITE_TIMEOUT_MS : READ_TIMEOUT_MS);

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

                        printk("USBH: disk %u: %s error at block %lu, try %d", cast(uint, lun),
                                write ? "write" : "read", cast(unsigned long, lba), i);

                        if (err == EAGAIN) {
                                sys_sleep_ms(RETRY_MS);
                                continue;
                        }

                        if ((err == EPIPE) && usb->ready) {
                                restart_port();
                        }

                        /* restarted port: the same disk is required */
                        wait_for_device(CONNECTION_MS);
                        err = disk_prepare(lun);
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

/*==============================================================================
  End of file
==============================================================================*/
