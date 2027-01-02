/*==============================================================================
File    w5500.c

Author  Daniel Zorychta

Brief   W5500 SPI Ethernet controller (configuration, MACRAW mode)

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
#include "w5500_priv.h"
#include "../../class/ethif/ethif_cfgstr.h"
#include "spi/spi_ioctl.h"
#include "gpio/gpio_ddi.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define MUTEX_TIMEOUT     10000
#define CMD_TIMEOUT_MS    20
#define TX_TIMEOUT_MS     100
#define RECOVER_PERIOD_MS 2000
#define TX_FAST_POLLS     20 /* full frame is sent in 0.12 ms (100 Mbps), shorter than sleep */
#define RX_POLL_MS        2
#define MAX_FRAME         1514U
#define MIN_FRAME         14U

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int eth_status(W5500_t *hdl, ETHIF_status_t *status);
static int eth_send(W5500_t *hdl, const ETHIF_packet_t *pkt);
static int eth_receive(W5500_t *hdl, ETHIF_packet_t *pkt);
static int configure(W5500_t *hdl, const W5500_config_t *conf);
static int configure_str(W5500_t *hdl, const char *str);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(W5500);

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
API_MOD_INIT(W5500, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        if (minor != 0) {
                return ENODEV;
        }

        int err = sys_zalloc(sizeof(W5500_t), device_handle);
        if (!err) {
                W5500_t *hdl = *device_handle;
                hdl->major = major;
                hdl->minor = minor;
                hdl->tx_timeout_ms = TX_TIMEOUT_MS;

                err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &hdl->mtx);
                if (!err && config) {
                        err = configure_str(hdl, config);
                        if (err) {
                                sys_mutex_destroy(hdl->mtx);
                        }
                }

                if (err) {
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
API_MOD_RELEASE(W5500, void *device_handle)
{
        W5500_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mtx, 0);
        if (!err) {
                if (hdl->run || hdl->sm) {
                        sys_mutex_unlock(hdl->mtx);
                        return EBUSY;
                }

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
API_MOD_OPEN(W5500, void *device_handle, u32_t flags)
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
API_MOD_CLOSE(W5500, void *device_handle, bool force)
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
API_MOD_WRITE(W5500, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        ETHIF_packet_t pkt = {.payload = const_cast(src), .length = count};

        int err = (count > MAX_FRAME) ? EINVAL : eth_send(device_handle, &pkt);
        if (!err) {
                *wrcnt = count;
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
API_MOD_READ(W5500, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        ETHIF_packet_t pkt = {.payload = dst, .length = min(count, IOCTL_ETHIF_MAX_PACKET_SIZE)};

        int err = eth_receive(device_handle, &pkt);
        if (!err) {
                *rdcnt = pkt.length;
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
API_MOD_IOCTL(W5500, void *device_handle, int request, void *arg)
{
        W5500_t *hdl = device_handle;

        if ((request == IOCTL_ETHIF__START) || (request == IOCTL_ETHIF__STOP)) {
                return (request == IOCTL_ETHIF__START) ? _w5500_start(hdl) : _w5500_stop(hdl);
        }

#if W5500_SOCKET_MODE
        if ((request == IOCTL_SOCKIF__START) || (request == IOCTL_SOCKIF__STOP)) {
                return _w5500_sock_ioctl(hdl, request, NULL);
        }
#endif

        if (!arg) {
                return EINVAL;
        }

        int err = ESUCC;

        switch (request) {
        case IOCTL_W5500__CONFIGURE:
                err = configure(hdl, arg);
                break;

        case IOCTL_W5500__CONFIGURE_STR:
                err = configure_str(hdl, arg);
                break;

        case IOCTL_ETHIF__CONFIGURE:
                hdl->eth = *cast(const ETHIF_config_t *, arg);
                hdl->configured = true;
                break;

        case IOCTL_ETHIF__SEND_PACKET:
                err = eth_send(hdl, arg);
                break;

        case IOCTL_ETHIF__RECEIVE_PACKET:
                err = eth_receive(hdl, arg);
                break;

        case IOCTL_ETHIF__SET_RX_TIMEOUT:
                hdl->rx_timeout_ms = *cast(const u32_t *, arg);
                break;

        case IOCTL_ETHIF__SET_TX_TIMEOUT:
                hdl->tx_timeout_ms = *cast(const u32_t *, arg);
                break;

        case IOCTL_ETHIF__SET_MULTICAST:
                /* MACRAW socket with MAC filter receives multicast frames (MMB bit not set) */
                err = arg ? ESUCC : EINVAL;
                break;

        case IOCTL_ETHIF__GET_STATUS:
                err = eth_status(hdl, arg);
                break;

        default:
#if W5500_SOCKET_MODE
                err = _w5500_sock_ioctl(hdl, request, arg);
#else
                err = EBADRQC;
#endif
                break;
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
API_MOD_FLUSH(W5500, void *device_handle)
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
API_MOD_STAT(W5500, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);
        device_stat->st_size = 0;
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function transfers data of register block.
 * @param  hdl          driver handle
 * @param  addr         offset address
 * @param  blk          block (BSB)
 * @param  tx           data to write (NULL: read)
 * @param  rx           read data
 * @param  len          data size
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _w5500_xfer(W5500_t *hdl, u16_t addr, u8_t blk, const void *tx, void *rx, size_t len)
{
        u8_t hdr[3] = {addr >> 8, addr, (blk << 3) | (tx ? CTRL_WRITE : 0)};

        SPI_transceive_t tdata = {
                .tx_buffer = tx,
                .rx_buffer = rx,
                .count = len,
                .separated = false,
                .next = NULL,
        };

        SPI_transceive_t thdr = {
                .tx_buffer = hdr,
                .rx_buffer = NULL,
                .count = sizeof(hdr),
                .separated = false,
                .next = &tdata,
        };

        return sys_ioctl(hdl->spi, IOCTL_SPI__TRANSCEIVE, &thdr);
}

int _w5500_write8(W5500_t *hdl, u16_t addr, u8_t blk, u8_t val)
{
        return _w5500_xfer(hdl, addr, blk, &val, NULL, 1);
}

int _w5500_read8(W5500_t *hdl, u16_t addr, u8_t blk, u8_t *val)
{
        return _w5500_xfer(hdl, addr, blk, NULL, val, 1);
}

int _w5500_write16(W5500_t *hdl, u16_t addr, u8_t blk, u16_t val)
{
        u8_t b[2] = {val >> 8, val};
        return _w5500_xfer(hdl, addr, blk, b, NULL, 2);
}

//==============================================================================
/**
 * @brief  Function reads 16-bit register changed by the chip (read until two
 *         reads are equal).
 */
//==============================================================================
int _w5500_read16(W5500_t *hdl, u16_t addr, u8_t blk, u16_t *val)
{
        u8_t b[2];
        u16_t prev = 0;

        for (int i = 0; i < 8; i++) {
                int err = _w5500_xfer(hdl, addr, blk, NULL, b, 2);
                if (err) {
                        return err;
                }

                *val = (b[0] << 8) | b[1];
                if ((i > 0) && (*val == prev)) {
                        return ESUCC;
                }
                prev = *val;
        }

        return EIO;
}

//==============================================================================
/**
 * @brief  Function executes socket command.
 * @param  hdl          driver handle
 * @param  sock         chip socket
 * @param  cmd          command
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _w5500_socket_cmd(W5500_t *hdl, u8_t sock, u8_t cmd)
{
        int err = _w5500_write8(hdl, Sn_CR, BLK_REG(sock), cmd);

        clock_t tref = sys_get_uptime_ms();
        while (!err) {
                u8_t cr;
                err = _w5500_read8(hdl, Sn_CR, BLK_REG(sock), &cr);
                if (!err && (cr == 0)) {
                        break;
                }

                if (sys_is_time_expired(tref, CMD_TIMEOUT_MS)) {
                        err = ETIME;
                } else {
                        sys_sleep_ms(1);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function opens socket 0 in MACRAW mode.
 * @param  hdl          driver handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int socket_open(W5500_t *hdl)
{
        u8_t sr = 0;

        int err = _w5500_write8(hdl, Sn_MR, BLK_REG(0), Sn_MR_MFEN | Sn_MR_MACRAW);
        if (!err) {
                err = _w5500_socket_cmd(hdl, 0, Sn_CR_OPEN);
        }
        if (!err) {
                err = _w5500_read8(hdl, Sn_SR, BLK_REG(0), &sr);
        }
        if (!err && (sr != SOCK_MACRAW)) {
                dev_dbg(hdl, "socket not opened (SR %02Xh)", sr);
                err = EIO;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function divides memory of chip between sockets (closed).
 * @param  hdl          driver handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _w5500_set_memory(W5500_t *hdl)
{
        int err = ESUCC;

        for (u8_t s = 0; !err && (s < W5500_CHIP_SOCKETS); s++) {
                /* Ethernet frames: all memory for socket 0 */
                u8_t size = (s == 0) ? W5500_MEMORY_KB : 0;
#if W5500_SOCKET_MODE
                if (hdl->sm) {
                        size = _w5500_sock_memory(hdl, s);
                }
#endif
                u8_t kb[2] = {size, size};
                err = _w5500_xfer(hdl, Sn_RXBUF_SIZE, BLK_REG(s), kb, NULL, sizeof(kb));
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function initializes chip.
 * @param  hdl          driver handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int chip_init(W5500_t *hdl)
{
        if (hdl->conf.reset_pin_used) {
                _GPIO_DDI_clear_pin(hdl->conf.reset_port_idx, hdl->conf.reset_pin_idx);
                sys_sleep_ms(1);
                _GPIO_DDI_set_pin(hdl->conf.reset_port_idx, hdl->conf.reset_pin_idx);
                sys_sleep_ms(2);
        }

        int err = _w5500_write8(hdl, REG_MR, BLK_COMMON, MR_RST);

        clock_t tref = sys_get_uptime_ms();
        u8_t val = MR_RST;
        while (!err && (val & MR_RST)) {
                err = _w5500_read8(hdl, REG_MR, BLK_COMMON, &val);
                if (!err && (val & MR_RST) && sys_is_time_expired(tref, CMD_TIMEOUT_MS)) {
                        err = ENODEV;
                }
        }

        if (!err) {
                err = _w5500_read8(hdl, REG_VERSIONR, BLK_COMMON, &val);
                if (!err && (val != VERSION)) {
                        dev_dbg(hdl, "chip not detected (version %02Xh)", val);
                        err = ENODEV;
                }
        }

        if (!err) {
                err = _w5500_set_memory(hdl);
        }

        if (!err) {
                err = _w5500_xfer(hdl, REG_SHAR, BLK_COMMON, hdl->eth.MAC, NULL, sizeof(hdl->eth.MAC));
        }

        if (!err) {
                u8_t opmdc = 7; /* all capable, auto-negotiation */
                if (!hdl->eth.auto_negotiation) {
                        opmdc = ((hdl->eth.speed == ETHIF_SPEED__100Mbps) ? 2 : 0) |
                                ((hdl->eth.duplex == ETHIF_DUPLEX__FULL) ? 1 : 0);
                }

                u8_t phy = PHYCFGR_OPMD | PHYCFGR_OPMDC(opmdc);
                err = _w5500_write8(hdl, REG_PHYCFGR, BLK_COMMON, phy);
                if (!err) {
                        err = _w5500_write8(hdl, REG_PHYCFGR, BLK_COMMON, phy | PHYCFGR_RST);
                }
        }

        if (!err) {
#if W5500_SOCKET_MODE
                err = hdl->sm ? _w5500_sock_chip_started(hdl) : socket_open(hdl);
#else
                err = socket_open(hdl);
#endif
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function starts interface.
 * @param  hdl          driver handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _w5500_start(W5500_t *hdl)
{
        int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
        if (!err) {
                if (hdl->run || !hdl->configured || !hdl->conf.spi_path) {
                        err = EPERM;
                } else {
                        err = sys_fopen(hdl->conf.spi_path, O_RDWR, 0, &hdl->spi);
                        if (!err) {
                                err = chip_init(hdl);
                                if (err) {
                                        sys_fclose(hdl->spi);
                                        hdl->spi = NULL;
                                } else {
                                        hdl->run = true;
                                        hdl->lost = false;
                                }
                        }
                }

                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function stops interface.
 * @param  hdl          driver handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _w5500_stop(W5500_t *hdl)
{
        int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
        if (!err) {
                if (hdl->run) {
#if W5500_SOCKET_MODE
                        if (hdl->sm) {
                                _w5500_sock_chip_stopped(hdl);
                        }
#endif
                        _w5500_socket_cmd(hdl, 0, Sn_CR_CLOSE);
                        _w5500_write8(hdl, REG_MR, BLK_COMMON, MR_RST);
                        sys_fclose(hdl->spi);
                        hdl->spi = NULL;
                        hdl->run = false;
                }

                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures chip again after its unexpected reset (e.g. drop
 *         of supply voltage, disturbance of reset pin). Connections are lost.
 * @param  hdl          driver handle
 * @param  phy          PHYCFGR register
 */
//==============================================================================
static void chip_recover(W5500_t *hdl, u8_t phy)
{
        if (!hdl->lost) {
                dev_dbg(hdl, "chip was reset (PHYCFGR %02Xh), starting again", phy);
                hdl->lost = true;
#if W5500_SOCKET_MODE
                if (hdl->sm) {
                        _w5500_sock_chip_lost(hdl);
                }
#endif
        } else if (!sys_is_time_expired(hdl->tlost, RECOVER_PERIOD_MS)) {
                return;
        }

        hdl->tlost = sys_get_uptime_ms();

        if (chip_init(hdl) == ESUCC) {
                hdl->lost = false;
#if W5500_SOCKET_MODE
                if (hdl->sm) {
                        _w5500_sock_chip_restored(hdl);
                }
#endif
        }
}

//==============================================================================
/**
 * @brief  Function reads interface status.
 * @param  hdl          driver handle
 * @param  status       status
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int eth_status(W5500_t *hdl, ETHIF_status_t *status)
{
        int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
        if (!err) {
                u8_t phy = 0;

                status->link_status = ETHIF_LINK_STATUS__PHY_ERROR;
                status->speed = hdl->eth.speed;
                status->duplex = hdl->eth.duplex;

                bool valid = hdl->run && (_w5500_read8(hdl, REG_PHYCFGR, BLK_COMMON, &phy) == ESUCC);

                /* bit is set by the driver and cleared by reset of the chip */
                if (valid && !(phy & PHYCFGR_OPMD)) {
                        u8_t first = phy;
                        valid = (_w5500_read8(hdl, REG_PHYCFGR, BLK_COMMON, &phy) == ESUCC);

                        if (valid && (phy & PHYCFGR_OPMD)) {
                                dev_dbg(hdl, "SPI read error (PHYCFGR %02Xh, then %02Xh)", first, phy);
                        } else if (valid) {
                                chip_recover(hdl, phy);
                                valid = false;
                        }
                }

                if (valid) {
                        status->link_status = (phy & PHYCFGR_LNK) ? ETHIF_LINK_STATUS__CONNECTED
                                                                  : ETHIF_LINK_STATUS__DISCONNECTED;
                        status->speed = (phy & PHYCFGR_SPD) ? ETHIF_SPEED__100Mbps : ETHIF_SPEED__10Mbps;
                        status->duplex = (phy & PHYCFGR_DPX) ? ETHIF_DUPLEX__FULL : ETHIF_DUPLEX__HALF;
                }

                memcpy(status->MAC, hdl->eth.MAC, sizeof(status->MAC));
                status->state = hdl->run ? ETHIF_STATE__READY : ETHIF_STATE__RESET;
                status->configured = hdl->configured;
                status->rx_packets = hdl->stats.rx_packets;
                status->tx_packets = hdl->stats.tx_packets;
                status->rx_bytes = hdl->stats.rx_bytes;
                status->tx_bytes = hdl->stats.tx_bytes;
                status->rx_dropped_frames = hdl->stats.rx_dropped;

                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function sends frame.
 * @param  hdl          driver handle
 * @param  pkt          frame
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int eth_send(W5500_t *hdl, const ETHIF_packet_t *pkt)
{
        if ((pkt->length < MIN_FRAME) || (pkt->length > MAX_FRAME)) {
                return EINVAL;
        }

        int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
        if (err) {
                return err;
        }

        if (!hdl->run || hdl->sm) {
                err = EPERM;
                goto finish;
        }

        clock_t tref = sys_get_uptime_ms();
        for (;;) {
                u16_t fsr;
                err = _w5500_read16(hdl, Sn_TX_FSR, BLK_REG(0), &fsr);
                if (err || (fsr >= pkt->length)) {
                        break;
                }

                if (sys_is_time_expired(tref, hdl->tx_timeout_ms)) {
                        err = ETIME;
                        break;
                }
                sys_sleep_ms(1);
        }

        u16_t ptr = 0;
        if (!err) {
                err = _w5500_read16(hdl, Sn_TX_WR, BLK_REG(0), &ptr);
        }
        if (!err) {
                err = _w5500_xfer(hdl, ptr, BLK_TX(0), pkt->payload, NULL, pkt->length);
        }
        if (!err) {
                err = _w5500_write16(hdl, Sn_TX_WR, BLK_REG(0), ptr + pkt->length);
        }
        if (!err) {
                err = _w5500_socket_cmd(hdl, 0, Sn_CR_SEND);
        }

        tref = sys_get_uptime_ms();
        for (u8_t polls = 0; !err;) {
                u8_t ir;
                err = _w5500_read8(hdl, Sn_IR, BLK_REG(0), &ir);
                if (!err && (ir & Sn_IR_SENDOK)) {
                        err = _w5500_write8(hdl, Sn_IR, BLK_REG(0), Sn_IR_SENDOK);
                        break;
                }

                if (sys_is_time_expired(tref, hdl->tx_timeout_ms)) {
                        err = ETIME;
                } else if (polls < TX_FAST_POLLS) {
                        polls++;
                } else {
                        sys_sleep_ms(1);
                }
        }

        if (!err) {
                hdl->stats.tx_packets++;
                hdl->stats.tx_bytes += pkt->length;
        } else {
                dev_dbg(hdl, "frame not sent (%d)", err);
        }

finish:
        sys_mutex_unlock(hdl->mtx);
        return err;
}

//==============================================================================
/**
 * @brief  Function receives frame from RX memory.
 * @param  hdl          driver handle
 * @param  pkt          frame buffer (length: buffer size, received size)
 * @param  size         number of bytes in RX memory
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int frame_read(W5500_t *hdl, ETHIF_packet_t *pkt, u16_t size)
{
        u16_t ptr;
        u8_t hdr[2];

        int err = _w5500_read16(hdl, Sn_RX_RD, BLK_REG(0), &ptr);
        if (!err) {
                err = _w5500_xfer(hdl, ptr, BLK_RX(0), NULL, hdr, sizeof(hdr));
        }
        if (err) {
                return err;
        }

        u16_t len = (hdr[0] << 8) | hdr[1];
        if ((len < (MIN_FRAME + 2)) || (len > (MAX_FRAME + 2)) || (len > size)) {
                /* memory corrupted: socket reopen */
                dev_dbg(hdl, "invalid frame size %u", len);
                hdl->stats.rx_dropped++;
                err = _w5500_socket_cmd(hdl, 0, Sn_CR_CLOSE);
                if (!err) {
                        err = socket_open(hdl);
                }
                return err ? err : EIO;
        }

        u16_t n = min(pkt->length, len - 2);
        err = _w5500_xfer(hdl, ptr + 2, BLK_RX(0), NULL, pkt->payload, n);
        if (!err) {
                err = _w5500_write16(hdl, Sn_RX_RD, BLK_REG(0), ptr + len);
        }
        if (!err) {
                err = _w5500_socket_cmd(hdl, 0, Sn_CR_RECV);
        }
        if (!err) {
                pkt->length = n;
                hdl->stats.rx_packets++;
                hdl->stats.rx_bytes += n;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function receives frame (waits RX timeout).
 * @param  hdl          driver handle
 * @param  pkt          frame buffer (length: buffer size, received size)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int eth_receive(W5500_t *hdl, ETHIF_packet_t *pkt)
{
        clock_t tref = sys_get_uptime_ms();

        for (;;) {
                int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                u16_t size = 0;
                if (!hdl->run || hdl->sm) {
                        err = EPERM;
                } else {
                        err = _w5500_read16(hdl, Sn_RX_RSR, BLK_REG(0), &size);
                        if (!err && size) {
                                err = frame_read(hdl, pkt, size);
                        }
                }

                sys_mutex_unlock(hdl->mtx);

                if (err || size) {
                        return err;
                }

                if (sys_is_time_expired(tref, hdl->rx_timeout_ms)) {
                        return ETIME;
                }

                sys_sleep_ms(RX_POLL_MS);
        }
}

//==============================================================================
/**
 * @brief  Function configures device (not running).
 *
 * @param  hdl          device handle
 * @param  conf         configuration
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure(W5500_t *hdl, const W5500_config_t *conf)
{
        int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
        if (!err) {
                if (hdl->run) {
                        err = EBUSY;

                } else if (!conf->spi_path || (conf->sockets > W5500_CHIP_SOCKETS) ||
                        (conf->backlog > W5500_CHIP_SOCKETS)) {
                        err = EINVAL;

                } else {
                        hdl->conf = *conf;
                }

                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_W5500__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(W5500_t *hdl, const char *str)
{
        if (!str) {
                return EINVAL;
        }

        int keys = ETHIF_config_from_str(&hdl->eth, &hdl->configured, str);
        if (keys < 0) {
                return EINVAL;
        }

        /* only keys of Ethernet interface: configuration of chip is not changed */
        static const char *const CHIP_KEYS[] = {"spi_path", "reset_port", "reset_pin", "irq_port", "irq_pin", "sockets",
                "backlog"};

        bool chip = (keys == 0);
        for (size_t i = 0; !chip && (i < ARRAY_SIZE(CHIP_KEYS)); i++) {
                size_t len;
                chip = (sys_opt_get_str_ref(str, CHIP_KEYS[i], &len) != NULL);
        }
        if (!chip) {
                return ESUCC;
        }

        int port = sys_opt_get_int(str, "reset_port", -1);
        int pin = sys_opt_get_int(str, "reset_pin", -1);
        int irq_port = sys_opt_get_int(str, "irq_port", -1);
        int irq_pin = sys_opt_get_int(str, "irq_pin", -1);
        int sockets = sys_opt_get_int(str, "sockets", 0);
        int backlog = sys_opt_get_int(str, "backlog", 0);

        if ((sockets < 0) || (sockets > W5500_CHIP_SOCKETS) || (backlog < 0) || (backlog > W5500_CHIP_SOCKETS)) {
                return EINVAL;
        }

        W5500_config_t conf = {
                .spi_path = sys_opt_get_str_copy(str, "spi_path", hdl->spi_path, sizeof(hdl->spi_path)) ? hdl->spi_path
                                                                                                        : NULL,
                .reset_pin_used = (port >= 0) && (pin >= 0),
                .reset_port_idx = port,
                .reset_pin_idx = pin,
                .irq_pin_used = (irq_port >= 0) && (irq_pin >= 0),
                .irq_port_idx = irq_port,
                .irq_pin_idx = irq_pin,
                .sockets = sockets,
                .backlog = backlog,
        };

        return configure(hdl, &conf);
}

/*==============================================================================
  End of file
==============================================================================*/
