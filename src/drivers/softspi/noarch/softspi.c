/*==============================================================================
@file    softspi.c

@author  Daniel Zorychta

@brief   Software SPI master on GPIO pins.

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
#include "../softspi_ioctl.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define MAX_DEVICE_CLOCK  100000000 /* clock divided by clk_divider of device */
#define MAX_TIMED_CLOCK   1000000   /* faster clock is generated without delays */
#define MIN_FREQUENCY     100
#define CLK_DIVIDER(div)  (2 << (div)) /* enum SPI_clk_div -> number */
#define FLUSH_BYTE        0x00         /* sent by read */
#define RAW_MODE_SLEEP_MS 10

/*==============================================================================
  Local object types
==============================================================================*/
/* bus, common for devices of the same major number */
typedef struct bus {
        struct bus *next;
        kmtx_t *mtx;
        SOFTSPI_bus_config_t cfg;
        dev_lock_t RAW_mode;
        u16_t dev_cnt;
        u8_t major;
} bus_t;

typedef struct {
        bus_t *bus;
        SPI_config_t config;
        dev_lock_t lock;
        u8_t major;
        u8_t minor;
} SOFTSPI_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int get_bus(u8_t major, bus_t **bus);
static void put_bus(bus_t *bus);
static int bus_lock(SOFTSPI_t *hdl, bool *RAW_mode);
static void slave_select(SOFTSPI_t *hdl);
static void slave_deselect(SOFTSPI_t *hdl);
static void clock_idle(SOFTSPI_t *hdl);
static int transceive(SOFTSPI_t *hdl, const u8_t *tx, u8_t *rx, size_t count);
static int transfer(SOFTSPI_t *hdl, const u8_t *tx, u8_t *rx, size_t count);
static int transfer_chain(SOFTSPI_t *hdl, const SPI_transceive_t *tr);
static int raw_select(SOFTSPI_t *hdl);
static int raw_deselect(SOFTSPI_t *hdl);
static int configure(SOFTSPI_t *hdl, const SPI_config_t *config);
static int configure_bus(SOFTSPI_t *hdl, const SOFTSPI_bus_config_t *cfg);
static int configure_str(SOFTSPI_t *hdl, const char *str);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(SOFTSPI);

static const SPI_config_t DEFAULT_CFG = {
        .clk_divider = SPI_CLK_DIV__2,
        .mode = SPI_MODE__0,
        .msb_first = true,
        .CS_port_idx = SOFTSPI_PIN_NONE,
        .CS_pin_idx = SOFTSPI_PIN_NONE,
        .CS_reverse = false,
};

static const SOFTSPI_bus_config_t DEFAULT_BUS_CFG = {
        .SCK = {.port_idx = SOFTSPI_PIN_NONE, .pin_idx = SOFTSPI_PIN_NONE},
        .MOSI = {.port_idx = SOFTSPI_PIN_NONE, .pin_idx = SOFTSPI_PIN_NONE},
        .MISO = {.port_idx = SOFTSPI_PIN_NONE, .pin_idx = SOFTSPI_PIN_NONE},
        .frequency = 0,
};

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
API_MOD_INIT(SOFTSPI, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        int err = sys_zalloc(sizeof(SOFTSPI_t), device_handle);
        if (!err) {
                SOFTSPI_t *hdl = *device_handle;
                hdl->major = major;
                hdl->minor = minor;
                hdl->config = DEFAULT_CFG;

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
API_MOD_RELEASE(SOFTSPI, void *device_handle)
{
        SOFTSPI_t *hdl = device_handle;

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
API_MOD_OPEN(SOFTSPI, void *device_handle, u32_t flags)
{
        UNUSED_ARG1(flags);

        SOFTSPI_t *hdl = device_handle;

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
API_MOD_CLOSE(SOFTSPI, void *device_handle, bool force)
{
        SOFTSPI_t *hdl = device_handle;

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
API_MOD_WRITE(SOFTSPI, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        int err = transfer(device_handle, src, NULL, count);
        if (!err) {
                *wrcnt = count;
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
API_MOD_READ(SOFTSPI, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        int err = transfer(device_handle, NULL, dst, count);
        if (!err) {
                *rdcnt = count;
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
API_MOD_IOCTL(SOFTSPI, void *device_handle, int request, void *arg)
{
        SOFTSPI_t *hdl = device_handle;
        int err = EINVAL;

        switch (request) {
        case IOCTL_SPI__SET_CONFIGURATION:
                if (arg) {
                        err = configure(hdl, arg);
                }
                break;

        case IOCTL_SPI__GET_CONFIGURATION:
                if (arg) {
                        *cast(SPI_config_t *, arg) = hdl->config;
                        err = ESUCC;
                }
                break;

        case IOCTL_SOFTSPI__CONFIGURE_BUS:
                if (arg) {
                        err = configure_bus(hdl, arg);
                }
                break;

        case IOCTL_SOFTSPI__CONFIGURE_STR:
                if (arg) {
                        err = configure_str(hdl, arg);
                }
                break;

        case IOCTL_SPI__SELECT:
                err = raw_select(hdl);
                break;

        case IOCTL_SPI__DESELECT:
                err = raw_deselect(hdl);
                break;

        case IOCTL_SPI__TRANSCEIVE:
                if (arg) {
                        err = transfer_chain(hdl, arg);
                }
                break;

        case IOCTL_SPI__TRANSMIT_NO_SELECT:
                if (arg) {
                        err = sys_mutex_lock(hdl->bus->mtx, _WAIT_FOREVER_MS);
                        if (!err) {
                                slave_deselect(hdl);
                                clock_idle(hdl);
                                err = transceive(hdl, arg, NULL, 1);
                                sys_mutex_unlock(hdl->bus->mtx);
                        }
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
 * @brief Flush device
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_FLUSH(SOFTSPI, void *device_handle)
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
API_MOD_STAT(SOFTSPI, void *device_handle, struct vfs_dev_stat *device_stat)
{
        SOFTSPI_t *hdl = device_handle;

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
                        b->cfg = DEFAULT_BUS_CFG;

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
 * @brief  Lock bus for transfer of device. When other device uses the bus in RAW
 *         mode (IOCTL_SPI__SELECT), the function waits for its end.
 *
 * @param  hdl          device handle
 * @param  RAW_mode     true: device is the owner of RAW mode (slave is selected),
 *                      false: device selects its slave for the transfer
 *
 * @return One of errno value (errno.h), bus is locked on success.
 */
//==============================================================================
static int bus_lock(SOFTSPI_t *hdl, bool *RAW_mode)
{
        bus_t *bus = hdl->bus;

        for (;;) {
                int err = sys_mutex_lock(bus->mtx, _WAIT_FOREVER_MS);
                if (err) {
                        return err;
                }

                if (!drv_is_locked(&bus->RAW_mode)) {
                        *RAW_mode = false;
                        return ESUCC;
                }

                if (drv_check_access(&bus->RAW_mode) == ESUCC) {
                        *RAW_mode = true;
                        return ESUCC;
                }

                sys_mutex_unlock(bus->mtx);
                sys_sleep_ms(RAW_MODE_SLEEP_MS);
        }
}

//==============================================================================
/**
 * @brief  Function checks that pin is used.
 *
 * @param  pin          pin
 *
 * @return true: pin is used
 */
//==============================================================================
static bool is_pin_used(const SOFTSPI_pin_t *pin)
{
        return (pin->port_idx != SOFTSPI_PIN_NONE) && (pin->pin_idx != SOFTSPI_PIN_NONE);
}

//==============================================================================
/**
 * @brief  Function sets state of output pin.
 *
 * @param  pin          pin
 * @param  high         level
 */
//==============================================================================
static void set_pin(const SOFTSPI_pin_t *pin, bool high)
{
        if (high) {
                _GPIO_DDI_set_pin(pin->port_idx, pin->pin_idx);
        } else {
                _GPIO_DDI_clear_pin(pin->port_idx, pin->pin_idx);
        }
}

//==============================================================================
/**
 * @brief  Function sets state of CS pin.
 *
 * @param  hdl          device handle
 * @param  high         level
 */
//==============================================================================
static void set_CS(SOFTSPI_t *hdl, bool high)
{
        const SOFTSPI_pin_t CS = {.port_idx = hdl->config.CS_port_idx, .pin_idx = hdl->config.CS_pin_idx};

        if (is_pin_used(&CS)) {
                set_pin(&CS, high);
        }
}

//==============================================================================
/**
 * @brief  Function selects slave.
 *
 * @param  hdl          device handle
 */
//==============================================================================
static void slave_select(SOFTSPI_t *hdl)
{
        set_CS(hdl, hdl->config.CS_reverse);
}

//==============================================================================
/**
 * @brief  Function deselects slave.
 *
 * @param  hdl          device handle
 */
//==============================================================================
static void slave_deselect(SOFTSPI_t *hdl)
{
        set_CS(hdl, !hdl->config.CS_reverse);
}

//==============================================================================
/**
 * @brief  Function sets idle state of clock (before selection of slave).
 *
 * @param  hdl          device handle
 */
//==============================================================================
static void clock_idle(SOFTSPI_t *hdl)
{
        if (is_pin_used(&hdl->bus->cfg.SCK)) {
                set_pin(&hdl->bus->cfg.SCK, hdl->config.mode >= SPI_MODE__2);
        }
}

//==============================================================================
/**
 * @brief  Function generates delay (if any).
 *
 * @param  us           time [us]
 */
//==============================================================================
static inline void delay(u32_t us)
{
        if (us) {
                sys_sleep_us(us);
        }
}

//==============================================================================
/**
 * @brief  Function transfers data, slave must be selected and clock must be in idle
 *         state.
 *
 * @param  hdl          device handle
 * @param  tx           data to send (NULL: flush byte)
 * @param  rx           received data (NULL: data are ignored)
 * @param  count        number of bytes
 *
 * @return One of errno value.
 */
//==============================================================================
static int transceive(SOFTSPI_t *hdl, const u8_t *tx, u8_t *rx, size_t count)
{
        const SOFTSPI_bus_config_t *cfg = &hdl->bus->cfg;

        if (!is_pin_used(&cfg->SCK)) {
                return ENODEV;
        }

        const bool CPOL = hdl->config.mode >= SPI_MODE__2;
        const bool CPHA = (hdl->config.mode == SPI_MODE__1) || (hdl->config.mode == SPI_MODE__3);
        const bool MOSI = is_pin_used(&cfg->MOSI);
        const bool MISO = is_pin_used(&cfg->MISO) && rx;
        const u8_t first = hdl->config.msb_first ? 0x80 : 0x01;

        u32_t frequency = MAX_DEVICE_CLOCK / CLK_DIVIDER(hdl->config.clk_divider);
        if (cfg->frequency) {
                frequency = min(frequency, cfg->frequency);
        }

        u32_t period_us = (frequency > MAX_TIMED_CLOCK) ? 0 : (1000000 + frequency - 1) / frequency;
        u32_t second_us = period_us / 2;
        u32_t first_us = period_us - second_us;

        for (size_t i = 0; i < count; i++) {
                const u8_t out = tx ? tx[i] : FLUSH_BYTE;
                u8_t in = 0;

                for (u8_t mask = first; mask; mask = (first == 0x80) ? (mask >> 1) : (mask << 1)) {
                        /* CPHA = 0: data are valid before the first edge of clock and changed after the
                         * second one, CPHA = 1: data are changed by the first edge and valid at the second */
                        if (CPHA) {
                                set_pin(&cfg->SCK, !CPOL);
                        }

                        if (MOSI) {
                                set_pin(&cfg->MOSI, (out & mask) != 0);
                        }

                        delay(first_us);
                        set_pin(&cfg->SCK, CPHA ? CPOL : !CPOL);
                        delay(second_us);

                        if (MISO && (_GPIO_DDI_get_pin(cfg->MISO.port_idx, cfg->MISO.pin_idx) == 1)) {
                                in |= mask;
                        }

                        if (!CPHA) {
                                set_pin(&cfg->SCK, CPOL);
                        }
                }

                if (rx) {
                        rx[i] = MISO ? in : 0xFF;
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function transfers chain of buffers. Slave is selected by the function
 *         or by the owner of RAW mode.
 *
 * @param  hdl          device handle
 * @param  tr           transfer (chain)
 *
 * @return One of errno value.
 */
//==============================================================================
static int transfer_chain(SOFTSPI_t *hdl, const SPI_transceive_t *tr)
{
        if (tr->count == 0) {
                return EINVAL;
        }

        bool RAW_mode = false;
        int err = bus_lock(hdl, &RAW_mode);
        if (!err) {
                if (!RAW_mode) {
                        slave_deselect(hdl);
                        clock_idle(hdl);
                }

                for (const SPI_transceive_t *t = tr; !err && t && t->count; t = t->next) {
                        if (!RAW_mode) {
                                slave_select(hdl);
                        }

                        err = transceive(hdl, t->tx_buffer, t->rx_buffer, t->count);

                        if (!RAW_mode && t->separated) {
                                slave_deselect(hdl);
                        }
                }

                if (!RAW_mode) {
                        slave_deselect(hdl);
                }

                sys_mutex_unlock(hdl->bus->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function transfers one buffer.
 *
 * @param  hdl          device handle
 * @param  tx           data to send (NULL: flush byte)
 * @param  rx           received data (NULL: data are ignored)
 * @param  count        number of bytes
 *
 * @return One of errno value.
 */
//==============================================================================
static int transfer(SOFTSPI_t *hdl, const u8_t *tx, u8_t *rx, size_t count)
{
        const SPI_transceive_t tr = {.tx_buffer = tx, .rx_buffer = rx, .count = count};

        return (count > 0) ? transfer_chain(hdl, &tr) : ESUCC;
}

//==============================================================================
/**
 * @brief  Function selects slave until raw_deselect() (RAW mode).
 *
 * @param  hdl          device handle
 *
 * @return One of errno value.
 */
//==============================================================================
static int raw_select(SOFTSPI_t *hdl)
{
        int err = sys_mutex_lock(hdl->bus->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                err = drv_lock(&hdl->bus->RAW_mode);
                if (!err) {
                        slave_deselect(hdl);
                        clock_idle(hdl);
                        slave_select(hdl);
                }

                sys_mutex_unlock(hdl->bus->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function deselects slave selected by raw_select().
 *
 * @param  hdl          device handle
 *
 * @return One of errno value.
 */
//==============================================================================
static int raw_deselect(SOFTSPI_t *hdl)
{
        int err = sys_mutex_lock(hdl->bus->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                err = drv_unlock(&hdl->bus->RAW_mode, false);
                if (!err) {
                        slave_deselect(hdl);
                }

                sys_mutex_unlock(hdl->bus->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures device, slave is deselected.
 *
 * @param  hdl          device handle
 * @param  config       configuration
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure(SOFTSPI_t *hdl, const SPI_config_t *config)
{
        if ((config->mode > SPI_MODE__3) || (config->clk_divider > SPI_CLK_DIV__256)) {
                return EINVAL;
        }

        int err = sys_mutex_lock(hdl->bus->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                hdl->config = *config;
                slave_deselect(hdl);
                sys_mutex_unlock(hdl->bus->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures bus.
 *
 * @param  hdl          device handle
 * @param  cfg          configuration
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_bus(SOFTSPI_t *hdl, const SOFTSPI_bus_config_t *cfg)
{
        if (cfg->frequency && (cfg->frequency < MIN_FREQUENCY)) {
                return EINVAL;
        }

        int err = sys_mutex_lock(hdl->bus->mtx, _WAIT_FOREVER_MS);
        if (!err) {
                hdl->bus->cfg = *cfg;
                sys_mutex_unlock(hdl->bus->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures device and bus by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_SOFTSPI__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(SOFTSPI_t *hdl, const char *str)
{
        SPI_config_t cfg = hdl->config;
        SOFTSPI_bus_config_t bus = hdl->bus->cfg;

        int pin[8] = {
                sys_opt_get_int(str, "cs_port", cfg.CS_port_idx),
                sys_opt_get_int(str, "cs_pin", cfg.CS_pin_idx),
                sys_opt_get_int(str, "sck_port", bus.SCK.port_idx),
                sys_opt_get_int(str, "sck_pin", bus.SCK.pin_idx),
                sys_opt_get_int(str, "mosi_port", bus.MOSI.port_idx),
                sys_opt_get_int(str, "mosi_pin", bus.MOSI.pin_idx),
                sys_opt_get_int(str, "miso_port", bus.MISO.port_idx),
                sys_opt_get_int(str, "miso_pin", bus.MISO.pin_idx),
        };

        for (size_t i = 0; i < ARRAY_SIZE(pin); i++) {
                if ((pin[i] < 0) || (pin[i] > SOFTSPI_PIN_NONE)) {
                        return EINVAL;
                }
        }

        cfg.CS_port_idx = pin[0];
        cfg.CS_pin_idx = pin[1];
        bus.SCK = (SOFTSPI_pin_t) {.port_idx = pin[2], .pin_idx = pin[3]};
        bus.MOSI = (SOFTSPI_pin_t) {.port_idx = pin[4], .pin_idx = pin[5]};
        bus.MISO = (SOFTSPI_pin_t) {.port_idx = pin[6], .pin_idx = pin[7]};

        int mode = sys_opt_get_int(str, "mode", cfg.mode);
        int freq = sys_opt_get_int(str, "freq", bus.frequency);

        /* value is a real divider: 2, 4, 8 .. 256 */
        int div = sys_opt_get_int(str, "clk_divider", CLK_DIVIDER(cfg.clk_divider));
        bool div_ok = (div >= 2) && (div <= 256) && ((div & (div - 1)) == 0);

        if (!div_ok || (mode < 0) || (mode > SPI_MODE__3) || (freq < 0)) {
                return EINVAL;
        }

        cfg.mode = mode;
        cfg.clk_divider = __builtin_ctz(div) - 1;
        cfg.msb_first = sys_opt_get_bool(str, "msb_first", cfg.msb_first);
        cfg.CS_reverse = sys_opt_get_bool(str, "cs_reverse", cfg.CS_reverse);
        bus.frequency = freq;

        int err = configure_bus(hdl, &bus);
        if (!err) {
                err = configure(hdl, &cfg);
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
