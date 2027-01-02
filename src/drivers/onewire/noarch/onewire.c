/*==============================================================================
File    onewire.c

Author  Daniel Zorychta

Brief   1-Wire bus master on UART or on DS2482-100/-800 (I2C bridge)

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
#include "../onewire_ioctl.h"
#include "uart/uart_ioctl.h"
#include "gpio/gpio_ddi.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define BAUD_RESET      9600
#define BAUD_SLOT       115200
#define RESET_CHAR      0xF0
#define SLOT_1          0xFF
#define SLOT_0          0x00
#define ECHO_TIMEOUT_MS 50

#define CMD_MATCH_ROM 0x55
#define CMD_SKIP_ROM  0xCC

/* DS2482 commands */
#define DS_DRST 0xF0 /* device reset */
#define DS_SRP  0xE1 /* set read pointer */
#define DS_WCFG 0xD2 /* write configuration */
#define DS_CHSL 0xC3 /* channel select (DS2482-800) */
#define DS_1WRS 0xB4 /* 1-Wire reset */
#define DS_1WWB 0xA5 /* 1-Wire write byte */
#define DS_1WRB 0x96 /* 1-Wire read byte */
#define DS_1WT  0x78 /* 1-Wire triplet */

/* DS2482 read pointer codes */
#define DS_PTR_STATUS 0xF0
#define DS_PTR_DATA   0xE1

/* DS2482 status register */
#define DS_ST_1WB 0x01
#define DS_ST_PPD 0x02
#define DS_ST_SD  0x04
#define DS_ST_RST 0x10
#define DS_ST_SBR 0x20
#define DS_ST_TSB 0x40
#define DS_ST_DIR 0x80

/* DS2482 configuration register */
#define DS_CFG_APU 0x01
#define DS_CFG_SPU 0x04

/* time of the longest 1-Wire operation (reset 1.15 ms) with margin */
#define DS_BUSY_TIMEOUT_MS 20

/*==============================================================================
  Local object types
==============================================================================*/
/* DS2482 chip: shared by devices of the same major number (channels of DS2482-800) */
typedef struct ds2482 {
        struct ds2482 *next;
        kfile_t *i2c;
        kmtx_t *mtx;
        u8_t major;
        u8_t type;
        u8_t channel; /* selected channel (UINT8_MAX: unknown) */
        u8_t refs;
        char path[64];
} ds2482_t;

typedef struct {
        kmtx_t *mtx;
        ONEWIRE_config_t conf;
        u8_t major;
        u8_t minor;

        /* UART */
        kfile_t *uart;
        u32_t baud;

        /* DS2482 */
        ds2482_t *ds;
} ONEWIRE_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int configure(ONEWIRE_t *hdl, const ONEWIRE_config_t *cfg);
static int configure_str(ONEWIRE_t *hdl, const char *str);
static void deconfigure(ONEWIRE_t *hdl);
static int bus_lock(ONEWIRE_t *hdl);
static void bus_unlock(ONEWIRE_t *hdl);
static int bus_reset(ONEWIRE_t *hdl, bool *presence);
static int bus_write(ONEWIRE_t *hdl, const u8_t *src, size_t len, u16_t spu_ms);
static int bus_read(ONEWIRE_t *hdl, u8_t *dst, size_t len);
static int search(ONEWIRE_t *hdl, ONEWIRE_search_t *s);
static int transfer(ONEWIRE_t *hdl, ONEWIRE_transfer_t *t);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(ONEWIRE);

static ds2482_t *ds2482_list;

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Initialize device.
 * @param[out]          **device_handle        device allocated memory
 * @param[in ]            major                major device number
 * @param[in ]            minor                minor device number
 * @param[in ]            config               configuration string (NULL: not given)
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_INIT(ONEWIRE, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        int err = sys_zalloc(sizeof(ONEWIRE_t), device_handle);
        if (!err) {
                ONEWIRE_t *hdl = *device_handle;
                hdl->major = major;
                hdl->minor = minor;

                err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &hdl->mtx);

                if (!err && config) {
                        err = configure_str(hdl, config);
                }

                if (err) {
                        if (hdl->mtx) {
                                sys_mutex_destroy(hdl->mtx);
                        }
                        sys_free(device_handle);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Release device.
 * @param[in ]          *device_handle          device allocated memory
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_RELEASE(ONEWIRE, void *device_handle)
{
        ONEWIRE_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mtx, 0);
        if (!err) {
                deconfigure(hdl);

                kmtx_t *mtx = hdl->mtx;
                sys_mutex_unlock(mtx);
                sys_mutex_destroy(mtx);

                sys_free(&device_handle);
        }

        return err;
}

//==============================================================================
/**
 * @brief Open device.
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           flags                  file operation flags
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_OPEN(ONEWIRE, void *device_handle, u32_t flags)
{
        UNUSED_ARG2(device_handle, flags);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Close device.
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           force                  device force close (true)
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_CLOSE(ONEWIRE, void *device_handle, bool force)
{
        UNUSED_ARG2(device_handle, force);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Write data to device.
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]          *src                    data source
 * @param[in ]           count                  number of bytes to write
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *wrcnt                  number of written bytes
 * @param[in ]           mode                   write mode
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_WRITE(ONEWIRE, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        ONEWIRE_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                err = bus_lock(hdl);
                if (!err) {
                        err = bus_write(hdl, src, count, 0);
                        if (!err) {
                                *wrcnt = count;
                        }
                        bus_unlock(hdl);
                }
                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief Read data from device.
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *dst                    data destination
 * @param[in ]           count                  number of bytes to read
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *rdcnt                  number of read bytes
 * @param[in ]           mode                   read mode
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_READ(ONEWIRE, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        ONEWIRE_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                err = bus_lock(hdl);
                if (!err) {
                        err = bus_read(hdl, dst, count);
                        if (!err) {
                                *rdcnt = count;
                        }
                        bus_unlock(hdl);
                }
                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief IO control.
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_IOCTL(ONEWIRE, void *device_handle, int request, void *arg)
{
        ONEWIRE_t *hdl = device_handle;

        if (!arg) {
                return EINVAL;
        }

        if (request == IOCTL_ONEWIRE__CONFIGURE) {
                return configure(hdl, arg);
        }

        if (request == IOCTL_ONEWIRE__CONFIGURE_STR) {
                return configure_str(hdl, arg);
        }

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                err = bus_lock(hdl);
                if (!err) {
                        if (request == IOCTL_ONEWIRE__RESET) {
                                err = bus_reset(hdl, arg);

                        } else if (request == IOCTL_ONEWIRE__SEARCH) {
                                err = search(hdl, arg);

                        } else if (request == IOCTL_ONEWIRE__TRANSFER) {
                                err = transfer(hdl, arg);

                        } else {
                                err = EBADRQC;
                        }

                        bus_unlock(hdl);
                }

                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief Flush device.
 * @param[in ]          *device_handle          device allocated memory
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_FLUSH(ONEWIRE, void *device_handle)
{
        UNUSED_ARG1(device_handle);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Device information.
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *device_stat            device status
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_STAT(ONEWIRE, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);
        device_stat->st_size = 0;
        return ESUCC;
}

/*==============================================================================
  UART master
==============================================================================*/

//==============================================================================
/**
 * @brief  Function sets baud rate of UART.
 * @param  hdl          driver handle
 * @param  baud         baud rate
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int set_baud(ONEWIRE_t *hdl, u32_t baud)
{
        if (hdl->baud == baud) {
                return ESUCC;
        }

        UART_config_t cfg = {
                .mode = UART_MODE__NORMAL,
                .parity = UART_PARITY__OFF,
                .stop_bits = UART_STOP_BIT__1,
                .tx_enable = true,
                .rx_enable = true,
                .baud = baud,
                .features = hdl->conf.single_wire ? UART_FEATURE__SINGLE_WIRE : 0,
        };

        int err = sys_ioctl(hdl->uart, IOCTL_UART__SET_CONFIGURATION, &cfg);
        hdl->baud = err ? 0 : baud;

        return err;
}

//==============================================================================
/**
 * @brief  Function sends characters and reads their echo (line state).
 * @param  hdl          driver handle
 * @param  buf          characters to send, received characters
 * @param  len          number of characters
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int uart_xfer(ONEWIRE_t *hdl, u8_t *buf, size_t len)
{
        u8_t junk[8];
        size_t n = 0;

        /* characters received out of transfer (noise) */
        while ((sys_fread(junk, sizeof(junk), &n, hdl->uart) == ESUCC) && (n > 0)) {
        }

        int err = sys_fwrite(buf, len, &n, hdl->uart);
        if (err) {
                return err;
        }

        size_t got = 0;
        clock_t tref = sys_get_uptime_ms();
        u32_t timeout = ECHO_TIMEOUT_MS + ((len * 10 * 1000) / hdl->baud);

        while (got < len) {
                err = sys_fread(buf + got, len - got, &n, hdl->uart);
                if (err) {
                        return err;
                }

                got += n;

                if (got < len) {
                        if (sys_is_time_expired(tref, timeout)) {
                                /* late characters must not be taken as echo of next transfer */
                                sys_sleep_ms(ECHO_TIMEOUT_MS);
                                while ((sys_fread(junk, sizeof(junk), &n, hdl->uart) == ESUCC) && (n > 0)) {
                                }
                                dev_dbg(hdl, "no echo from UART");
                                return EIO;
                        }
                        sys_sleep_ms(1);
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function executes reset pulse (UART).
 * @param  hdl          driver handle
 * @param  presence     presence pulse detected
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int uart_reset(ONEWIRE_t *hdl, bool *presence)
{
        u8_t c = RESET_CHAR;

        int err = set_baud(hdl, BAUD_RESET);
        if (!err) {
                err = uart_xfer(hdl, &c, 1);
        }

        int err2 = set_baud(hdl, BAUD_SLOT);

        if (!err && (c == 0x00)) {
                dev_dbg(hdl, "line shorted");
                err = EIO;
        }

        *presence = (c != RESET_CHAR);

        return err ? err : err2;
}

//==============================================================================
/**
 * @brief  Function executes time slots (UART).
 * @param  hdl          driver handle
 * @param  bits         bits to write (LSB first), 1: read slot
 * @param  nbits        number of bits (up to 32)
 * @param  result       read bits (can be NULL)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int uart_slots(ONEWIRE_t *hdl, u32_t bits, u8_t nbits, u32_t *result)
{
        u8_t buf[32];

        int err = set_baud(hdl, BAUD_SLOT);
        if (err) {
                return err;
        }

        for (u8_t i = 0; i < nbits; i++) {
                buf[i] = (bits & (1UL << i)) ? SLOT_1 : SLOT_0;
        }

        err = uart_xfer(hdl, buf, nbits);
        if (!err && result) {
                *result = 0;
                for (u8_t i = 0; i < nbits; i++) {
                        if (buf[i] == SLOT_1) {
                                *result |= 1UL << i;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function transfers bytes (UART: write or read slots).
 * @param  hdl          driver handle
 * @param  src          bytes to send (NULL: read slots)
 * @param  dst          received bytes (can be NULL)
 * @param  len          number of bytes
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int uart_bytes(ONEWIRE_t *hdl, const u8_t *src, u8_t *dst, size_t len)
{
        int err = ESUCC;

        while (!err && len) {
                size_t n = min(len, 4U); /* 32 slots */
                u32_t bits = 0xFFFFFFFF;

                if (src) {
                        bits = 0;
                        for (size_t i = 0; i < n; i++) {
                                bits |= cast(u32_t, src[i]) << (i * 8);
                        }
                        src += n;
                }

                u32_t res;
                err = uart_slots(hdl, bits, n * 8, &res);
                if (!err && dst) {
                        for (size_t i = 0; i < n; i++) {
                                *dst++ = res >> (i * 8);
                        }
                }

                len -= n;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function executes search triplet (UART): two read slots and write
 *         of direction.
 * @param  hdl          driver handle
 * @param  pref         direction when both bits are 0 (discrepancy)
 * @param  id           first read bit
 * @param  cmp          second read bit (complement)
 * @param  dir          written direction
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int uart_triplet(ONEWIRE_t *hdl, bool pref, bool *id, bool *cmp, bool *dir)
{
        u32_t r;
        int err = uart_slots(hdl, 0x3, 2, &r);
        if (!err) {
                *id = r & 1;
                *cmp = r & 2;
                *dir = (*id != *cmp) ? *id : (*id ? true : pref);

                if (!(*id && *cmp)) {
                        err = uart_slots(hdl, *dir, 1, NULL);
                }
        }

        return err;
}

/*==============================================================================
  DS2482-100/-800 master
==============================================================================*/

//==============================================================================
/**
 * @brief  Function sends command to DS2482.
 * @param  ds           chip
 * @param  cmd          command
 * @param  param        parameter
 * @param  has_param    parameter is sent
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_cmd(ds2482_t *ds, u8_t cmd, u8_t param, bool has_param)
{
        u8_t buf[2] = {cmd, param};
        size_t n = 0;

        int err = sys_fwrite(buf, has_param ? 2 : 1, &n, ds->i2c);
        if (!err && (n != (has_param ? 2U : 1U))) {
                err = EIO;
        }

        if (err) {
                ds->channel = UINT8_MAX;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function reads register selected by read pointer.
 * @param  ds           chip
 * @param  val          value
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_read(ds2482_t *ds, u8_t *val)
{
        size_t n = 0;

        int err = sys_fread(val, 1, &n, ds->i2c);
        if (!err && (n != 1)) {
                err = EIO;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function waits for end of 1-Wire operation (1WB = 0).
 * @param  ds           chip
 * @param  status       status register
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_wait(ds2482_t *ds, u8_t *status)
{
        clock_t tref = sys_get_uptime_ms();
        int polls = 0;

        for (;;) {
                int err = ds_read(ds, status);
                if (err) {
                        return err;
                }

                if (!(*status & DS_ST_1WB)) {
                        return ESUCC;
                }

                if (sys_is_time_expired(tref, DS_BUSY_TIMEOUT_MS)) {
                        dev_dbg2(ds->major, 0, "DS2482 is busy");
                        return EIO;
                }

                /* short operations are polled, longer ones with sleep */
                if (++polls > 4) {
                        sys_sleep_ms(1);
                }
        }
}

//==============================================================================
/**
 * @brief  Function writes configuration register.
 * @param  ds           chip
 * @param  cfg          configuration (lower nibble)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_write_cfg(ds2482_t *ds, u8_t cfg)
{
        int err = ds_cmd(ds, DS_WCFG, (cfg & 0x0F) | ((~cfg & 0x0F) << 4), true);
        if (!err) {
                u8_t rd;
                err = ds_read(ds, &rd);
                if (!err && ((rd & 0x0F) != (cfg & 0x0F))) {
                        err = EIO;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function selects channel of DS2482-800.
 * @param  hdl          driver handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_select(ONEWIRE_t *hdl)
{
        static const u8_t CODE[8] = {0xF0, 0xE1, 0xD2, 0xC3, 0xB4, 0xA5, 0x96, 0x87};
        static const u8_t CONFIRM[8] = {0xB8, 0xB1, 0xAA, 0xA3, 0x9C, 0x95, 0x8E, 0x87};

        ds2482_t *ds = hdl->ds;
        u8_t ch = hdl->conf.channel;

        if ((ds->type != ONEWIRE_TYPE__DS2482_800) || (ds->channel == ch)) {
                return ESUCC;
        }

        int err = ds_cmd(ds, DS_CHSL, CODE[ch], true);
        if (!err) {
                u8_t rd;
                err = ds_read(ds, &rd);
                if (!err && (rd != CONFIRM[ch])) {
                        dev_dbg(hdl, "channel %u not selected", ch);
                        err = EIO;
                }
        }

        ds->channel = err ? UINT8_MAX : ch;

        return err;
}

//==============================================================================
/**
 * @brief  Function executes 1-Wire command of DS2482 and waits for result.
 * @param  hdl          driver handle
 * @param  cmd          command
 * @param  param        parameter
 * @param  has_param    parameter is sent
 * @param  status       status register after operation
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_ow_cmd(ONEWIRE_t *hdl, u8_t cmd, u8_t param, bool has_param, u8_t *status)
{
        int err = ds_select(hdl);
        if (!err) {
                err = ds_cmd(hdl->ds, cmd, param, has_param);
        }
        if (!err) {
                err = ds_wait(hdl->ds, status);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function executes reset pulse (DS2482).
 * @param  hdl          driver handle
 * @param  presence     presence pulse detected
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_reset(ONEWIRE_t *hdl, bool *presence)
{
        u8_t st;
        int err = ds_ow_cmd(hdl, DS_1WRS, 0, false, &st);
        if (!err) {
                *presence = st & DS_ST_PPD;

                if (st & DS_ST_SD) {
                        dev_dbg(hdl, "line shorted");
                        err = EIO;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function transfers bytes (DS2482: write or read bytes).
 * @param  hdl          driver handle
 * @param  src          bytes to send (NULL: read)
 * @param  dst          received bytes (can be NULL)
 * @param  len          number of bytes
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_bytes(ONEWIRE_t *hdl, const u8_t *src, u8_t *dst, size_t len)
{
        int err = ESUCC;

        for (size_t i = 0; !err && (i < len); i++) {
                u8_t st;

                if (src) {
                        err = ds_ow_cmd(hdl, DS_1WWB, src[i], true, &st);

                } else {
                        err = ds_ow_cmd(hdl, DS_1WRB, 0, false, &st);
                        if (!err) {
                                err = ds_cmd(hdl->ds, DS_SRP, DS_PTR_DATA, true);
                        }

                        u8_t byte = 0xFF;
                        if (!err) {
                                err = ds_read(hdl->ds, &byte);
                        }

                        if (dst) {
                                dst[i] = byte;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function executes search triplet (DS2482 1WT command).
 * @param  hdl          driver handle
 * @param  pref         direction when both bits are 0 (discrepancy)
 * @param  id           first read bit
 * @param  cmp          second read bit (complement)
 * @param  dir          written direction
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_triplet(ONEWIRE_t *hdl, bool pref, bool *id, bool *cmp, bool *dir)
{
        u8_t st;
        int err = ds_ow_cmd(hdl, DS_1WT, pref ? 0x80 : 0x00, true, &st);
        if (!err) {
                *id = st & DS_ST_SBR;
                *cmp = st & DS_ST_TSB;
                *dir = st & DS_ST_DIR;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function writes byte with strong pull-up activated after the byte
 *         (DS2482 SPU bit).
 * @param  hdl          driver handle
 * @param  byte         byte to send
 * @param  ms           time of strong pull-up
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_write_spu(ONEWIRE_t *hdl, u8_t byte, u16_t ms)
{
        u8_t cfg = hdl->conf.apu ? DS_CFG_APU : 0;

        int err = ds_select(hdl);
        if (!err) {
                err = ds_write_cfg(hdl->ds, cfg | DS_CFG_SPU);
        }

        if (!err) {
                u8_t st;
                err = ds_ow_cmd(hdl, DS_1WWB, byte, true, &st);
                if (!err) {
                        sys_sleep_ms(ms);
                }

                /* end of strong pull-up */
                int err2 = ds_write_cfg(hdl->ds, cfg);
                err = err ? err : err2;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function finds chip of the major number or opens new one.
 * @param  hdl          driver handle
 * @param  cfg          configuration
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int ds_attach(ONEWIRE_t *hdl, const ONEWIRE_config_t *cfg)
{
        int err = ESUCC;
        ds2482_t *ds = NULL;

        sys_critical_section_begin();
        {
                for (ds = ds2482_list; ds; ds = ds->next) {
                        if (ds->major == hdl->major) {
                                break;
                        }
                }

                if (ds) {
                        if ((ds->type != cfg->type) || (strcmp(ds->path, cfg->path) != 0)) {
                                err = EADDRINUSE;
                        } else {
                                ds->refs++;
                        }
                }
        }
        sys_critical_section_end();

        if (err) {
                dev_dbg(hdl, "major %u is used by other DS2482", hdl->major);
                return err;
        }

        if (ds) {
                hdl->ds = ds;
                return ESUCC;
        }

        /* new chip */
        err = sys_zalloc(sizeof(ds2482_t), cast(void **, &ds));
        if (err) {
                return err;
        }

        ds->major = hdl->major;
        ds->type = cfg->type;
        ds->channel = UINT8_MAX;
        ds->refs = 1;
        sys_strlcpy(ds->path, cfg->path, sizeof(ds->path));

        err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &ds->mtx);

        if (!err) {
                err = sys_fopen(cfg->path, O_RDWR, 0, &ds->i2c);
        }

        /* device reset: RST bit confirms the chip */
        if (!err) {
                err = ds_cmd(ds, DS_DRST, 0, false);
                if (err) {
                        err = ENODEV;
                }
        }

        if (!err) {
                u8_t st;
                err = ds_read(ds, &st);
                if (err || !(st & DS_ST_RST)) {
                        dev_dbg(hdl, "DS2482 not found (%s)", cfg->path);
                        err = ENODEV;
                }
        }

        if (!err) {
                sys_critical_section_begin();
                {
                        ds->next = ds2482_list;
                        ds2482_list = ds;
                }
                sys_critical_section_end();

                hdl->ds = ds;

        } else {
                if (ds->i2c) {
                        sys_fclose(ds->i2c);
                }
                if (ds->mtx) {
                        sys_mutex_destroy(ds->mtx);
                }
                sys_free(cast(void **, &ds));
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function releases chip (closed when not used by other devices).
 * @param  hdl          driver handle
 */
//==============================================================================
static void ds_detach(ONEWIRE_t *hdl)
{
        ds2482_t *ds = hdl->ds;
        bool last = false;

        sys_critical_section_begin();
        {
                if (--ds->refs == 0) {
                        last = true;

                        for (ds2482_t **pp = &ds2482_list; *pp; pp = &(*pp)->next) {
                                if (*pp == ds) {
                                        *pp = ds->next;
                                        break;
                                }
                        }
                }
        }
        sys_critical_section_end();

        if (last) {
                sys_fclose(ds->i2c);
                sys_mutex_destroy(ds->mtx);
                sys_free(cast(void **, &ds));
        }

        hdl->ds = NULL;
}

/*==============================================================================
  Bus operations
==============================================================================*/

//==============================================================================
/**
 * @brief  Function locks bus (DS2482: channels of chip use common bus).
 * @param  hdl          driver handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int bus_lock(ONEWIRE_t *hdl)
{
        if (hdl->ds) {
                return sys_mutex_lock(hdl->ds->mtx, _WAIT_FOREVER_MS);
        }

        return hdl->uart ? ESUCC : ENODEV;
}

//==============================================================================
/**
 * @brief  Function unlocks bus.
 * @param  hdl          driver handle
 */
//==============================================================================
static void bus_unlock(ONEWIRE_t *hdl)
{
        if (hdl->ds) {
                sys_mutex_unlock(hdl->ds->mtx);
        }
}

//==============================================================================
/**
 * @brief  Function executes reset pulse.
 * @param  hdl          driver handle
 * @param  presence     presence pulse detected
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int bus_reset(ONEWIRE_t *hdl, bool *presence)
{
        return hdl->ds ? ds_reset(hdl, presence) : uart_reset(hdl, presence);
}

//==============================================================================
/**
 * @brief  Function writes bytes, optional strong pull-up after the last byte.
 * @param  hdl          driver handle
 * @param  src          bytes
 * @param  len          number of bytes
 * @param  spu_ms       time of strong pull-up (0: none)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int bus_write(ONEWIRE_t *hdl, const u8_t *src, size_t len, u16_t spu_ms)
{
        if (hdl->ds) {
                if (spu_ms && len) {
                        int err = ds_bytes(hdl, src, NULL, len - 1);
                        return err ? err : ds_write_spu(hdl, src[len - 1], spu_ms);
                }

                return ds_bytes(hdl, src, NULL, len);
        }

        int err = uart_bytes(hdl, src, NULL, len);

        if (!err && spu_ms) {
                if (hdl->conf.spu_pin_used) {
                        _GPIO_DDI_set_pin(hdl->conf.spu_port_idx, hdl->conf.spu_pin_idx);
                        sys_sleep_ms(spu_ms);
                        _GPIO_DDI_clear_pin(hdl->conf.spu_port_idx, hdl->conf.spu_pin_idx);
                } else {
                        sys_sleep_ms(spu_ms);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function reads bytes.
 */
//==============================================================================
static int bus_read(ONEWIRE_t *hdl, u8_t *dst, size_t len)
{
        return hdl->ds ? ds_bytes(hdl, NULL, dst, len) : uart_bytes(hdl, NULL, dst, len);
}

//==============================================================================
/**
 * @brief  Function executes search triplet.
 */
//==============================================================================
static int bus_triplet(ONEWIRE_t *hdl, bool pref, bool *id, bool *cmp, bool *dir)
{
        return hdl->ds ? ds_triplet(hdl, pref, id, cmp, dir) : uart_triplet(hdl, pref, id, cmp, dir);
}

//==============================================================================
/**
 * @brief  Function calculates CRC8 of 1-Wire (polynomial x^8 + x^5 + x^4 + 1).
 * @param  data         data
 * @param  len          data size
 * @return CRC.
 */
//==============================================================================
static u8_t crc8(const u8_t *data, size_t len)
{
        u8_t crc = 0;

        while (len--) {
                crc ^= *data++;
                for (int i = 0; i < 8; i++) {
                        crc = (crc & 1) ? ((crc >> 1) ^ 0x8C) : (crc >> 1);
                }
        }

        return crc;
}

//==============================================================================
/**
 * @brief  Function finds next device (Maxim AN187).
 * @param  hdl          driver handle
 * @param  s            search state
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int search(ONEWIRE_t *hdl, ONEWIRE_search_t *s)
{
        if ((s->cmd != ONEWIRE_SEARCH__ALL) && (s->cmd != ONEWIRE_SEARCH__ALARM)) {
                return EINVAL;
        }

        if (s->last_device) {
                return ENOENT;
        }

        bool presence;
        int err = bus_reset(hdl, &presence);
        if (err) {
                return err;
        }

        if (!presence) {
                s->last_discrepancy = 0;
                return ENOENT;
        }

        err = bus_write(hdl, &s->cmd, 1, 0);

        u8_t last_zero = 0;

        for (u8_t bit = 1; !err && (bit <= 64); bit++) {
                u8_t *byte = &s->rom[(bit - 1) / 8];
                u8_t mask = 1 << ((bit - 1) % 8);

                /* direction of discrepancy: path of previous search or 1 in last discrepancy */
                bool pref;
                if (bit < s->last_discrepancy) {
                        pref = (*byte & mask) != 0;
                } else {
                        pref = (bit == s->last_discrepancy);
                }

                bool id = true, cmp = true, dir = true;
                err = bus_triplet(hdl, pref, &id, &cmp, &dir);
                if (err) {
                        break;
                }

                if (id && cmp) {
                        /* no devices */
                        s->last_discrepancy = 0;
                        return ENOENT;
                }

                if (!dir && !id && !cmp) {
                        last_zero = bit;
                }

                if (dir) {
                        *byte |= mask;
                } else {
                        *byte &= ~mask;
                }
        }

        if (!err) {
                s->last_discrepancy = last_zero;
                s->last_device = (last_zero == 0);

                if ((crc8(s->rom, 7) != s->rom[7]) || (s->rom[0] == 0)) {
                        dev_dbg(hdl, "CRC error of ROM code");
                        err = EIO;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function executes transaction.
 * @param  hdl          driver handle
 * @param  t            transaction
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int transfer(ONEWIRE_t *hdl, ONEWIRE_transfer_t *t)
{
        if ((t->tx_len && !t->tx) || (t->rx_len && !t->rx)) {
                return EINVAL;
        }

        bool presence;
        int err = bus_reset(hdl, &presence);
        if (!err && !presence) {
                err = ENODEV;
        }

        /* strong pull-up after the last written byte (data or ROM command) */
        u16_t spu_ms = t->tx_len ? 0 : t->spu_ms;

        if (!err) {
                if (t->rom) {
                        u8_t cmd = CMD_MATCH_ROM;
                        err = bus_write(hdl, &cmd, 1, 0);
                        if (!err) {
                                err = bus_write(hdl, t->rom, 8, spu_ms);
                        }
                } else {
                        u8_t cmd = CMD_SKIP_ROM;
                        err = bus_write(hdl, &cmd, 1, spu_ms);
                }
        }

        if (!err && t->tx_len) {
                err = bus_write(hdl, t->tx, t->tx_len, t->spu_ms);
        }

        if (!err && t->rx_len) {
                err = bus_read(hdl, t->rx, t->rx_len);
        }

        return err;
}

/*==============================================================================
  Configuration
==============================================================================*/

//==============================================================================
/**
 * @brief  Function closes bus of device.
 * @param  hdl          driver handle
 */
//==============================================================================
static void deconfigure(ONEWIRE_t *hdl)
{
        if (hdl->uart) {
                sys_fclose(hdl->uart);
                hdl->uart = NULL;
        }

        if (hdl->ds) {
                ds_detach(hdl);
        }
}

//==============================================================================
/**
 * @brief  Function configures driver.
 * @param  hdl          driver handle
 * @param  cfg          configuration
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int configure(ONEWIRE_t *hdl, const ONEWIRE_config_t *cfg)
{
        if (!cfg->path) {
                return EINVAL;
        }

        bool ds = (cfg->type == ONEWIRE_TYPE__DS2482_100) || (cfg->type == ONEWIRE_TYPE__DS2482_800);

        if ((cfg->type != ONEWIRE_TYPE__UART) && !ds) {
                return EINVAL;
        }

        if ((cfg->type == ONEWIRE_TYPE__DS2482_800) && (cfg->channel > 7)) {
                return EINVAL;
        }

        int err = sys_mutex_lock(hdl->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                deconfigure(hdl);

                hdl->conf = *cfg;
                hdl->conf.path = NULL;
                hdl->baud = 0;

                if (ds) {
                        err = ds_attach(hdl, cfg);

                        if (!err) {
                                err = sys_mutex_lock(hdl->ds->mtx, _WAIT_FOREVER_MS);
                                if (!err) {
                                        hdl->ds->channel = UINT8_MAX;
                                        err = ds_select(hdl);
                                        if (!err) {
                                                err = ds_write_cfg(hdl->ds, cfg->apu ? DS_CFG_APU : 0);
                                        }
                                        sys_mutex_unlock(hdl->ds->mtx);
                                }

                                if (err) {
                                        ds_detach(hdl);
                                }
                        }

                } else {
                        err = sys_fopen(cfg->path, O_RDWR, 0, &hdl->uart);
                        if (!err) {
                                err = sys_ioctl(hdl->uart, IOCTL_VFS__NON_BLOCKING_RD_MODE);
                                if (!err) {
                                        err = set_baud(hdl, BAUD_SLOT);
                                }

                                if (err) {
                                        sys_fclose(hdl->uart);
                                        hdl->uart = NULL;
                                }
                        }

                        if (!err && cfg->spu_pin_used) {
                                _GPIO_DDI_clear_pin(cfg->spu_port_idx, cfg->spu_pin_idx);
                        }
                }

                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures driver by configuration string.
 *
 * @param  hdl          driver handle
 * @param  str          configuration string (IOCTL_ONEWIRE__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(ONEWIRE_t *hdl, const char *str)
{
        char path[64];
        char type[16];
        ONEWIRE_config_t cfg;
        memset(&cfg, 0, sizeof(cfg));

        cfg.path = sys_opt_get_str_copy(str, "path", path, sizeof(path)) ? path : NULL;

        if (!sys_opt_get_str_copy(str, "type", type, sizeof(type)) || isstreq(type, "uart")) {
                cfg.type = ONEWIRE_TYPE__UART;
        } else if (isstreq(type, "ds2482") || isstreq(type, "ds2482-100")) {
                cfg.type = ONEWIRE_TYPE__DS2482_100;
        } else if (isstreq(type, "ds2482-800")) {
                cfg.type = ONEWIRE_TYPE__DS2482_800;
        } else {
                return EINVAL;
        }

        cfg.single_wire = sys_opt_get_bool(str, "single_wire", false);
        int port = sys_opt_get_int(str, "spu_port", -1);
        int pin = sys_opt_get_int(str, "spu_pin", -1);
        cfg.spu_pin_used = (port >= 0) && (pin >= 0);
        cfg.spu_port_idx = port;
        cfg.spu_pin_idx = pin;

        cfg.channel = sys_opt_get_int(str, "channel", hdl->minor);
        cfg.apu = sys_opt_get_bool(str, "apu", true);

        return configure(hdl, &cfg);
}

/*==============================================================================
  End of file
==============================================================================*/
