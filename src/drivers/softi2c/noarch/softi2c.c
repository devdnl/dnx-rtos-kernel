/*==============================================================================
@file    softi2c.c

@author  Daniel Zorychta

@brief   Software I2C master on GPIO pins.

@note    Copyright (C) 2027 Daniel Zorychta <daniel.zorychta@gmail.com>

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
#include "gpio_ddi.h"
#include "../softi2c_ioctl.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define ACCESS_TIMEOUT     30000
#define PIN_NONE           UINT8_MAX /* pin not selected */
#define DEFAULT_FREQUENCY  100000
#define MIN_FREQUENCY      100
#define DEFAULT_TIMEOUT_MS 100
#define MIN_PERIOD_US      3 /* SCL low 2 us, SCL high 1 us (fast mode: 1.3 us, 0.6 us) */
#define DATA_HOLD_US       1 /* SDA is changed after SCL falling edge */
#define BUSY_WAIT_MS       2 /* longer clock stretching: thread is sleeping */
#define RECOVERY_PULSES    9
#define HEADER_ADDR_10BIT  0xF0
#define ADDR_READ          0x01

/*==============================================================================
  Local object types
==============================================================================*/
/* bus, common for devices of the same major number */
typedef struct bus {
        struct bus *next;
        kmtx_t *mtx;
        SOFTI2C_bus_config_t cfg;
        u16_t low_us;  /* time of SCL low */
        u16_t high_us; /* time of SCL high */
        u16_t dev_cnt;
        u8_t major;
} bus_t;

typedef struct {
        bus_t *bus;
        I2C_config_t config;
        dev_lock_t lock;
        u8_t major;
        u8_t minor;
} SOFTI2C_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int get_bus(u8_t major, bus_t **bus);
static void put_bus(bus_t *bus);
static int start(bus_t *bus, bool repeated);
static void stop(bus_t *bus);
static int send_address(SOFTI2C_t *hdl, bool read, bool restart);
static int send_subaddress(SOFTI2C_t *hdl, u32_t address);
static int write_byte(bus_t *bus, u8_t byte, int nack_err);
static int read_byte(bus_t *bus, u8_t *byte, bool ack);
static int configure(SOFTI2C_t *hdl, const I2C_config_t *config);
static int configure_bus(bus_t *bus, const SOFTI2C_bus_config_t *cfg);
static int configure_str(SOFTI2C_t *hdl, const char *str);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(SOFTI2C);

static bus_t *bus_list;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  External objects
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
API_MOD_INIT(SOFTI2C, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        int err = sys_zalloc(sizeof(SOFTI2C_t), device_handle);
        if (!err) {
                SOFTI2C_t *hdl = *device_handle;
                hdl->major = major;
                hdl->minor = minor;
                hdl->config.mode = I2C_MODE__MASTER;

                err = get_bus(major, &hdl->bus);

                if (!err && config) {
                        err = configure_str(hdl, config);
                        if (err) {
                                put_bus(hdl->bus);
                        }
                }

                if (!err) {
                        drv_unlock(&hdl->lock, true);
                } else {
                        sys_free(device_handle);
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
API_MOD_RELEASE(SOFTI2C, void *device_handle)
{
        SOFTI2C_t *hdl = device_handle;

        int err = drv_lock(&hdl->lock);
        if (!err) {
                put_bus(hdl->bus);
                sys_free(&device_handle);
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
API_MOD_OPEN(SOFTI2C, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        SOFTI2C_t *hdl = device_handle;

        return drv_lock(&hdl->lock);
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
API_MOD_CLOSE(SOFTI2C, void *device_handle, bool force)
{
        SOFTI2C_t *hdl = device_handle;

        return drv_unlock(&hdl->lock, force);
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
API_MOD_WRITE(SOFTI2C, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG1(mode);

        SOFTI2C_t *hdl = device_handle;
        bus_t *bus = hdl->bus;
        *wrcnt = 0;

        int err = sys_mutex_lock(bus->mtx, ACCESS_TIMEOUT);
        if (!err) {
                err = start(bus, false);
                if (!err) {
                        err = send_address(hdl, false, false);

                        if (!err) {
                                err = send_subaddress(hdl, *fpos);
                        }

                        for (size_t i = 0; !err && (i < count); i++) {
                                err = write_byte(bus, src[i], EIO);
                                if (!err) {
                                        (*wrcnt)++;
                                }
                        }

                        stop(bus);
                }

                sys_mutex_unlock(bus->mtx);
        }

        if (err) {
                dev_dbg(hdl, "write operation fail %d", err);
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
API_MOD_READ(SOFTI2C, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG1(mode);

        SOFTI2C_t *hdl = device_handle;
        bus_t *bus = hdl->bus;
        *rdcnt = 0;

        int err = sys_mutex_lock(bus->mtx, ACCESS_TIMEOUT);
        if (!err) {
                err = start(bus, false);
                if (!err) {
                        bool restart = (hdl->config.sub_addr_mode != I2C_SUB_ADDR_MODE__DISABLED);

                        if (restart) {
                                err = send_address(hdl, false, false);

                                if (!err) {
                                        err = send_subaddress(hdl, *fpos);
                                }

                                if (!err) {
                                        err = start(bus, true);
                                }
                        }

                        if (!err) {
                                err = send_address(hdl, true, restart);
                        }

                        for (size_t i = 0; !err && (i < count); i++) {
                                err = read_byte(bus, &dst[i], (i + 1) < count);
                                if (!err) {
                                        (*rdcnt)++;
                                }
                        }

                        stop(bus);
                }

                sys_mutex_unlock(bus->mtx);
        }

        if (err) {
                dev_dbg(hdl, "read operation fail %d", err);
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
API_MOD_IOCTL(SOFTI2C, void *device_handle, int request, void *arg)
{
        SOFTI2C_t *hdl = device_handle;
        int err = EINVAL;

        if (arg) {
                switch (request) {
                case IOCTL_I2C__CONFIGURE:
                        err = configure(hdl, arg);
                        break;

                case IOCTL_SOFTI2C__CONFIGURE_BUS:
                        err = configure_bus(hdl->bus, arg);
                        break;

                case IOCTL_SOFTI2C__CONFIGURE_STR:
                        err = configure_str(hdl, arg);
                        break;

                case IOCTL_I2C__SLAVE_WAIT_FOR_SELECTION:
                        err = ENOTSUP;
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
API_MOD_FLUSH(SOFTI2C, void *device_handle)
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
API_MOD_STAT(SOFTI2C, void *device_handle, struct vfs_dev_stat *device_stat)
{
        SOFTI2C_t *hdl = device_handle;

        device_stat->st_size = 0;
        device_stat->st_major = hdl->major;
        device_stat->st_minor = hdl->minor;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function returns bus of selected number, the bus is created by the
 *         first device.
 *
 * @param  major        bus number
 * @param  bus          bus
 *
 * @return One of errno value.
 */
//==============================================================================
static int get_bus(u8_t major, bus_t **bus)
{
        for (bus_t *b = bus_list; b; b = b->next) {
                if (b->major == major) {
                        b->dev_cnt++;
                        *bus = b;
                        return ESUCC;
                }
        }

        bus_t *b;
        int err = sys_zalloc(sizeof(*b), cast(void **, &b));
        if (!err) {
                err = sys_mutex_create(KMTX_TYPE_NORMAL, &b->mtx);
                if (!err) {
                        b->major = major;
                        b->dev_cnt = 1;
                        b->cfg.SCL.port_idx = PIN_NONE;
                        b->cfg.SCL.pin_idx = PIN_NONE;
                        b->cfg.SDA.port_idx = PIN_NONE;
                        b->cfg.SDA.pin_idx = PIN_NONE;
                        b->cfg.frequency = DEFAULT_FREQUENCY;
                        b->cfg.timeout_ms = DEFAULT_TIMEOUT_MS;

                        sys_scheduler_lock();
                        b->next = bus_list;
                        bus_list = b;
                        sys_scheduler_unlock();

                        *bus = b;
                } else {
                        sys_free(cast(void **, &b));
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function releases bus, the bus is removed with the last device.
 *
 * @param  bus          bus
 */
//==============================================================================
static void put_bus(bus_t *bus)
{
        if (--bus->dev_cnt == 0) {
                sys_scheduler_lock();
                for (bus_t **b = &bus_list; *b; b = &(*b)->next) {
                        if (*b == bus) {
                                *b = bus->next;
                                break;
                        }
                }
                sys_scheduler_unlock();

                sys_mutex_destroy(bus->mtx);
                sys_free(cast(void **, &bus));
        }
}

//==============================================================================
/**
 * @brief  Function checks that pins of bus are selected.
 *
 * @param  cfg          bus configuration
 *
 * @return true: pins are selected
 */
//==============================================================================
static bool is_bus_configured(const SOFTI2C_bus_config_t *cfg)
{
        return (cfg->SCL.port_idx != PIN_NONE) && (cfg->SCL.pin_idx != PIN_NONE) && (cfg->SDA.port_idx != PIN_NONE) &&
                (cfg->SDA.pin_idx != PIN_NONE);
}

//==============================================================================
/**
 * @brief  Function releases (high) or pulls down SDA line.
 *
 * @param  bus          bus
 * @param  high         true: line is released
 */
//==============================================================================
static void sda_set(bus_t *bus, bool high)
{
        if (high) {
                _GPIO_DDI_set_pin(bus->cfg.SDA.port_idx, bus->cfg.SDA.pin_idx);
        } else {
                _GPIO_DDI_clear_pin(bus->cfg.SDA.port_idx, bus->cfg.SDA.pin_idx);
        }
}

//==============================================================================
/**
 * @brief  Function reads SDA line.
 *
 * @param  bus          bus
 *
 * @return true: high level
 */
//==============================================================================
static bool sda_get(bus_t *bus)
{
        return _GPIO_DDI_get_pin(bus->cfg.SDA.port_idx, bus->cfg.SDA.pin_idx) == 1;
}

//==============================================================================
/**
 * @brief  Function pulls down SCL line.
 *
 * @param  bus          bus
 */
//==============================================================================
static void scl_low(bus_t *bus)
{
        _GPIO_DDI_clear_pin(bus->cfg.SCL.port_idx, bus->cfg.SCL.pin_idx);
}

//==============================================================================
/**
 * @brief  Function releases SCL line and waits for high level (rise time of the
 *         line, clock stretching).
 *
 * @param  bus          bus
 *
 * @return ESUCC or ETIME when SCL is held low.
 */
//==============================================================================
static int scl_high(bus_t *bus)
{
        _GPIO_DDI_set_pin(bus->cfg.SCL.port_idx, bus->cfg.SCL.pin_idx);

        clock_t tref = sys_get_uptime_ms();

        while (_GPIO_DDI_get_pin(bus->cfg.SCL.port_idx, bus->cfg.SCL.pin_idx) != 1) {
                if (sys_is_time_expired(tref, bus->cfg.timeout_ms + 1)) {
                        return ETIME;
                }

                if (sys_is_time_expired(tref, BUSY_WAIT_MS)) {
                        sys_sleep_ms(1);
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function transfers one bit. SCL is low at start and end of bit.
 *
 * @param  bus          bus
 * @param  out          bit to send (true: line is released, e.g. to read bit)
 * @param  in           level of SDA line
 *
 * @return One of errno value.
 */
//==============================================================================
static int transfer_bit(bus_t *bus, bool out, bool *in)
{
        sys_sleep_us(DATA_HOLD_US);
        sda_set(bus, out);
        sys_sleep_us(bus->low_us - DATA_HOLD_US);

        int err = scl_high(bus);
        if (!err) {
                sys_sleep_us(bus->high_us);
                *in = sda_get(bus);
        }

        scl_low(bus);

        return err;
}

//==============================================================================
/**
 * @brief  Function releases SDA line held low by device (e.g. interrupted in the
 *         middle of read): device gets clock pulses until the line is released.
 *
 * @param  bus          bus
 *
 * @return One of errno value.
 */
//==============================================================================
static int recovery(bus_t *bus)
{
        int err = ESUCC;

        for (int i = 0; !err && !sda_get(bus) && (i < RECOVERY_PULSES); i++) {
                scl_low(bus);
                sys_sleep_us(bus->low_us);
                err = scl_high(bus);
                sys_sleep_us(bus->high_us);
        }

        if (!err) {
                stop(bus);
                err = sda_get(bus) ? ESUCC : EIO;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function generates START condition. SCL is low after START.
 *
 * @param  bus          bus
 * @param  repeated     true: repeated START
 *
 * @return One of errno value, lines are released on error of not repeated START.
 */
//==============================================================================
static int start(bus_t *bus, bool repeated)
{
        if (!is_bus_configured(&bus->cfg)) {
                return ENODEV;
        }

        if (repeated) {
                sys_sleep_us(DATA_HOLD_US);
        }

        sda_set(bus, true);
        sys_sleep_us(bus->low_us);

        int err = scl_high(bus);
        if (!err) {
                sys_sleep_us(bus->high_us);

                if (!sda_get(bus)) {
                        err = repeated ? EIO : recovery(bus);
                }
        }

        if (!err) {
                sda_set(bus, false);
                sys_sleep_us(bus->high_us);
                scl_low(bus);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function generates STOP condition, lines are released.
 *
 * @param  bus          bus
 */
//==============================================================================
static void stop(bus_t *bus)
{
        scl_low(bus);
        sys_sleep_us(DATA_HOLD_US);
        sda_set(bus, false);
        sys_sleep_us(bus->low_us);
        scl_high(bus);
        sys_sleep_us(bus->high_us);
        sda_set(bus, true);
        sys_sleep_us(bus->low_us);
}

//==============================================================================
/**
 * @brief  Function sends byte and checks its acknowledge.
 *
 * @param  bus          bus
 * @param  byte         byte to send
 * @param  nack_err     error returned when the byte is not acknowledged
 *
 * @return One of errno value.
 */
//==============================================================================
static int write_byte(bus_t *bus, u8_t byte, int nack_err)
{
        int err = ESUCC;
        bool in = false;

        for (u8_t mask = 0x80; !err && mask; mask >>= 1) {
                bool out = (byte & mask) != 0;

                err = transfer_bit(bus, out, &in);
                if (!err && out && !in) {
                        err = EIO; // line is held low by other device
                }
        }

        if (!err) {
                err = transfer_bit(bus, true, &in);
                if (!err && in) {
                        err = nack_err;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function receives byte.
 *
 * @param  bus          bus
 * @param  byte         received byte
 * @param  ack          true: byte is acknowledged (next byte is read)
 *
 * @return One of errno value.
 */
//==============================================================================
static int read_byte(bus_t *bus, u8_t *byte, bool ack)
{
        int err = ESUCC;
        bool in = false;
        u8_t value = 0;

        for (int i = 0; !err && (i < 8); i++) {
                err = transfer_bit(bus, true, &in);
                value = (value << 1) | (in ? 1 : 0);
        }

        if (!err) {
                *byte = value;
                err = transfer_bit(bus, !ack, &in);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function sends address of device. 10-bit address is sent with write
 *         direction first, read is selected after repeated START.
 *
 * @param  hdl          device handle
 * @param  read         true: read transfer
 * @param  restart      true: address after repeated START (device is addressed)
 *
 * @return One of errno value, ENXIO when address is not acknowledged.
 */
//==============================================================================
static int send_address(SOFTI2C_t *hdl, bool read, bool restart)
{
        u8_t dir = read ? ADDR_READ : 0;

        if (!hdl->config.addr_10bit) {
                return write_byte(hdl->bus, ((hdl->config.address & 0x7F) << 1) | dir, ENXIO);
        }

        int err = ESUCC;
        u8_t header = HEADER_ADDR_10BIT | ((hdl->config.address >> 7) & 0x06);

        if (!restart) {
                err = write_byte(hdl->bus, header, ENXIO);
                if (!err) {
                        err = write_byte(hdl->bus, hdl->config.address & 0xFF, ENXIO);
                }

                if (!err && read) {
                        err = start(hdl->bus, true);
                }
        }

        if (!err && read) {
                err = write_byte(hdl->bus, header | dir, ENXIO);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function sends sub-address (the most significant byte first).
 *
 * @param  hdl          device handle
 * @param  address      sub-address
 *
 * @return One of errno value.
 */
//==============================================================================
static int send_subaddress(SOFTI2C_t *hdl, u32_t address)
{
        int err = ESUCC;

        for (int i = hdl->config.sub_addr_mode; !err && (i > 0); i--) {
                err = write_byte(hdl->bus, address >> (8 * (i - 1)), EIO);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures device.
 *
 * @param  hdl          device handle
 * @param  config       configuration
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure(SOFTI2C_t *hdl, const I2C_config_t *config)
{
        if (config->mode != I2C_MODE__MASTER) {
                return ENOTSUP;
        }

        if (config->sub_addr_mode > I2C_SUB_ADDR_MODE__4_BYTES) {
                return EINVAL;
        }

        int err = sys_mutex_lock(hdl->bus->mtx, ACCESS_TIMEOUT);
        if (!err) {
                hdl->config = *config;
                sys_mutex_unlock(hdl->bus->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures bus, lines of selected pins are released.
 *
 * @param  bus          bus
 * @param  cfg          configuration
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_bus(bus_t *bus, const SOFTI2C_bus_config_t *cfg)
{
        if (cfg->frequency < MIN_FREQUENCY) {
                return EINVAL;
        }

        int err = sys_mutex_lock(bus->mtx, ACCESS_TIMEOUT);
        if (!err) {
                u32_t period_us = max((1000000 + cfg->frequency - 1) / cfg->frequency, (u32_t)MIN_PERIOD_US);

                bus->cfg = *cfg;
                bus->high_us = period_us / 2;
                bus->low_us = period_us - bus->high_us;

                if (is_bus_configured(cfg)) {
                        sda_set(bus, true);
                        _GPIO_DDI_set_pin(cfg->SCL.port_idx, cfg->SCL.pin_idx);
                }

                sys_mutex_unlock(bus->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures device and bus by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_SOFTI2C__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(SOFTI2C_t *hdl, const char *str)
{
        /* bus: keys not given keep current values */
        SOFTI2C_bus_config_t bus = hdl->bus->cfg;

        int pin[4] = {
                sys_opt_get_int(str, "scl_port", bus.SCL.port_idx),
                sys_opt_get_int(str, "scl_pin", bus.SCL.pin_idx),
                sys_opt_get_int(str, "sda_port", bus.SDA.port_idx),
                sys_opt_get_int(str, "sda_pin", bus.SDA.pin_idx),
        };

        for (size_t i = 0; i < ARRAY_SIZE(pin); i++) {
                if ((pin[i] < 0) || (pin[i] > UINT8_MAX)) {
                        return EINVAL;
                }
        }

        bus.SCL.port_idx = pin[0];
        bus.SCL.pin_idx = pin[1];
        bus.SDA.port_idx = pin[2];
        bus.SDA.pin_idx = pin[3];

        int freq = sys_opt_get_int(str, "freq", bus.frequency);
        int timeout = sys_opt_get_int(str, "timeout", bus.timeout_ms);
        if ((freq < MIN_FREQUENCY) || (timeout < 0)) {
                return EINVAL;
        }

        bus.frequency = freq;
        bus.timeout_ms = timeout;

        I2C_config_t config = {
                .address = sys_opt_get_int(str, "address", 0),
                .sub_addr_mode = sys_opt_get_int(str, "sub_addr_mode", 0),
                .addr_10bit = sys_opt_get_bool(str, "addr_10bit", false),
                .mode = I2C_MODE__MASTER,
        };

        int err = configure(hdl, &config);
        if (!err) {
                err = configure_bus(hdl->bus, &bus);
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
