/*==============================================================================
@file    eth.c

@author  Daniel Zorychta

@brief   This driver support Ethernet interface.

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


==============================================================================*/

#pragma GCC optimize("Os")

/*==============================================================================
  Include files
==============================================================================*/
#include <stdalign.h>
#include "drivers/driver.h"
#include "eth_ioctl.h"
#include "../../class/ethif/ethif_cfgstr.h"
#include "stm32h7xx_hal_eth.h"
#include "stm32h7xx.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define DEBUG 0

#define MUTEX_TIMEOUT       10000
#define PHY_BSR_LINK_STATUS (1 << 2)

#define AHBxENR                AHB1ENR
#define RCC_AHBxENR_ETHMACRXEN RCC_AHB1ENR_ETH1RXEN
#define RCC_AHBxENR_ETHMACTXEN RCC_AHB1ENR_ETH1TXEN
#define RCC_AHBxENR_ETHMACEN   RCC_AHB1ENR_ETH1MACEN

#if _CPUCTL_CACHE_ALIGN != ETH_CPU_CACHE_ALIGN
#error "CPU cache alignments are different!"
#endif

#define DMA_BUFFER_MASK (_CPUCTL_CACHE_ALIGN - 1)
#define DMA_ALIGN_UP(n) (((n) + DMA_BUFFER_MASK) & ~DMA_BUFFER_MASK)

#define RX_DESC_ARRAY_SIZE DMA_ALIGN_UP(sizeof(ETH_DMADescTypeDef) * __ETH_RXBUFNB__)
#define TX_DESC_ARRAY_SIZE DMA_ALIGN_UP(sizeof(ETH_DMADescTypeDef) * __ETH_TXBUFNB__)
#define RX_BUF_ARRAY_SIZE  DMA_ALIGN_UP(ETH_RX_BUF_SIZE_ALIGN *__ETH_RXBUFNB__)
#define TX_BUF_ARRAY_SIZE  DMA_ALIGN_UP(ETH_TX_BUF_SIZE_ALIGN *__ETH_TXBUFNB__)

#define DESCS_BUFFS_SIZE (RX_DESC_ARRAY_SIZE + TX_DESC_ARRAY_SIZE + RX_BUF_ARRAY_SIZE + TX_BUF_ARRAY_SIZE)

/* one descriptor is not used, so DMA tail pointer never means full and empty ring at once */
#define TX_QUEUE_LEN        (__ETH_TXBUFNB__ - 1)

/* maximum time of waiting for free TX descriptor, full queue is sent in a few ms */
#define TX_WAIT_TIMEOUT     1000

/* HAL_ETH_ReleaseTxPacket() wraps descriptor index by bit mask */
_Static_assert((__ETH_TXBUFNB__ >= 2) && ((__ETH_TXBUFNB__ & (__ETH_TXBUFNB__ - 1)) == 0),
               "__ETH_TXBUFNB__ must be power of 2");

/*==============================================================================
  Local object types
==============================================================================*/
struct eth {
        u8_t major;
        u8_t minor;
        ksem_t *rx_semaphore;
        ksem_t *tx_semaphore;
        kmtx_t *mutex;
        ETH_DMADescTypeDef *DMA_rx_desc;
        ETH_DMADescTypeDef *DMA_tx_desc;
        uint8_t *rx_buff;
        uint8_t *tx_buff;
        ETH_HandleTypeDef eth;
        ETHIF_config_t config;
        bool irq_yield;
        bool configured;
        bool run;
        u32_t rx_timeout_ms;
        u32_t tx_timeout_ms;
        alignas(_CPUCTL_CACHE_ALIGN) u8_t descs_and_buffs[DESCS_BUFFS_SIZE];

        struct {
                bool link_up[2];
                u32_t rx_packets;
                u32_t tx_packets;
                u64_t rx_bytes;
                u64_t tx_bytes;
                u32_t rx_dropped_frames;
        } stats;
};

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int configure_str(struct eth *hdl, const char *str);
static int eth_start(struct eth *hdl);
static int start_interface(struct eth *hdl);
static int eth_stop(struct eth *hdl);
static int eth_get_info(struct eth *hdl, ETHIF_status_t *status);
static int eth_flush(struct eth *hdl);
static int packet_receive(struct eth *hdl, ETHIF_packet_t *pkt);
static int packet_send(struct eth *hdl, const ETHIF_packet_t *pkt);
static int wait_for_tx_descriptor(struct eth *hdl);
static void update_dropped_rx_frames(struct eth *hdl);
static int configure_PHY(struct eth *hdl);
static void get_phy_status(struct eth *hdl, ETHIF_status_t *status);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(ETH);

static struct eth *eth;
static const char *eth_mem[] = {__CPU_SRAM1_NAME__, __CPU_SRAM2_NAME__, NULL};

#if __ETH_DEVICE__ == KSZ9893R
static const u8_t PHY_ADDR[] = {1, 2};
#else
static const u8_t PHY_ADDR[] = {__ETH_PHY_ADDRESS__};
#endif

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
API_MOD_INIT(ETH, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        if (major != 0 || minor != 0) {
                return ENODEV;
        }

        int err = sys_zalloc2(sizeof(struct eth), _CPUCTL_CACHE_ALIGN, eth_mem, _MM_FLAG__DMA, _MM_FLAG__DMA,
                device_handle);
        if (!err) {
                struct eth *hdl = *device_handle;

                hdl->major = major;
                hdl->minor = minor;

                hdl->rx_timeout_ms = _WAIT_FOREVER_MS;
                hdl->tx_timeout_ms = _WAIT_FOREVER_MS;

                err = sys_semaphore_create(__ETH_RXBUFNB__, 0, &hdl->rx_semaphore);
                if (!err) {

                        err = sys_semaphore_create(1, 0, &hdl->tx_semaphore);
                        if (!err) {
                                err = sys_mutex_create(KMTX_TYPE_NORMAL, &hdl->mutex);
                        }

                        if (!err) {

                                /*
                                 * Each DMA descriptor array and RX/TX buffer is aligned to CPU cache
                                 * line (handle is allocated with cache line alignment).
                                 */
                                hdl->DMA_rx_desc = cast(void *, &hdl->descs_and_buffs[0]);
                                hdl->DMA_tx_desc = cast(void *, &hdl->descs_and_buffs[RX_DESC_ARRAY_SIZE]);
                                hdl->rx_buff = &hdl->descs_and_buffs[RX_DESC_ARRAY_SIZE + TX_DESC_ARRAY_SIZE];
                                hdl->tx_buff = hdl->rx_buff + RX_BUF_ARRAY_SIZE;

#if DEBUG
                                dev_dbg(hdl, "hdl->descs_and_buffs: %p %u", hdl->descs_and_buffs,
                                        sizeof(hdl->descs_and_buffs));
                                dev_dbg(hdl, "hdl->DMA_rx_desc    : %p %u", hdl->DMA_rx_desc, RX_DESC_ARRAY_SIZE);
                                dev_dbg(hdl, "hdl->DMA_tx_desc    : %p %u", hdl->DMA_tx_desc, TX_DESC_ARRAY_SIZE);
                                dev_dbg(hdl, "hdl->rx_buff        : %p %u", hdl->rx_buff, RX_BUF_ARRAY_SIZE);
                                dev_dbg(hdl, "hdl->tx_buff        : %p %u", hdl->tx_buff, TX_BUF_ARRAY_SIZE);
#endif

                                if (config) {
                                        err = configure_str(hdl, config);
                                }
                        }
                }

                if (!err) {
                        eth = hdl;

                } else {
                        if (hdl->rx_semaphore) {
                                sys_semaphore_destroy(hdl->rx_semaphore);
                        }

                        if (hdl->tx_semaphore) {
                                sys_semaphore_destroy(hdl->tx_semaphore);
                        }

                        if (hdl->mutex) {
                                sys_mutex_destroy(hdl->mutex);
                        }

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
API_MOD_RELEASE(ETH, void *device_handle)
{
        struct eth *hdl = device_handle;

        int err;

        if (not hdl->run) {
                kmtx_t *mtx = hdl->mutex;

                err = sys_mutex_lock(mtx, _WAIT_FOREVER_MS);
                if (!err) {

                        hdl->mutex = NULL;
                        sys_sleep_ms(MUTEX_TIMEOUT + MUTEX_TIMEOUT / 2);

                        HAL_ETH_DeInit(&hdl->eth);
                        NVIC_DisableIRQ(ETH_IRQn);

                        CLEAR_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACRXEN | RCC_AHBxENR_ETHMACTXEN | RCC_AHBxENR_ETHMACEN);

                        sys_mutex_destroy(mtx);
                        sys_semaphore_destroy(hdl->rx_semaphore);
                        sys_semaphore_destroy(hdl->tx_semaphore);
                        sys_free(&device_handle);
                        eth = NULL;
                }
        } else {
                err = EBUSY;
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
API_MOD_OPEN(ETH, void *device_handle, u32_t flags)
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
API_MOD_CLOSE(ETH, void *device_handle, bool force)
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
 * @param[out]          *wrctr                  number of written bytes
 * @param[in ]           mode                   write mode
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_WRITE(ETH, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrctr,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        struct eth *hdl = device_handle;

        int err = EPERM;
        size_t n = 0;

        while (count > 0) {
                size_t len = min(count, ETH_MAX_PACKET_SIZE);

                ETHIF_packet_t pkt;
                pkt.payload = const_cast(src);
                pkt.length = len;
                err = packet_send(hdl, &pkt);
                if (!err) {
                        src += len;
                        count -= len;
                        n += len;
                } else {
                        break;
                }
        }

        *wrctr = n;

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
 * @param[out]          *rdctr                  number of read bytes
 * @param[in ]           mode                   read mode
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_READ(ETH, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdctr, enum vfs_rd_mode mode)
{
        UNUSED_ARG2(fpos, mode);

        struct eth *hdl = device_handle;

        ETHIF_packet_t pkt;
        pkt.payload = dst;
        pkt.length = min(count, ETH_MAX_PACKET_SIZE);
        int err = packet_receive(hdl, &pkt);
        if (!err) {
                *rdctr = pkt.length;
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
API_MOD_IOCTL(ETH, void *device_handle, int request, void *arg)
{
        struct eth *hdl = device_handle;

        int err = EINVAL;

        switch (request) {
        case IOCTL_ETHIF__CONFIGURE:
                if (arg) {
                        hdl->config = *cast(ETHIF_config_t *, arg);
                        hdl->configured = true;
                        err = 0;
                }
                break;

        case IOCTL_ETH__CONFIGURE_STR:
                err = configure_str(hdl, arg);
                break;

        case IOCTL_ETHIF__SEND_PACKET:
                if (arg) {
                        err = packet_send(hdl, arg);
                }
                break;

        case IOCTL_ETHIF__RECEIVE_PACKET:
                if (arg) {
                        err = packet_receive(hdl, arg);
                }
                break;

        case IOCTL_ETHIF__SET_RX_TIMEOUT:
                if (arg) {
                        hdl->rx_timeout_ms = *cast(u32_t *, arg);
                }
                break;

        case IOCTL_ETHIF__SET_TX_TIMEOUT:
                if (arg) {
                        hdl->tx_timeout_ms = *cast(u32_t *, arg);
                }
                break;

        case IOCTL_ETHIF__SET_MULTICAST:
                if (arg) {
                        ETH_MACFilterConfigTypeDef filter;
                        HAL_ETH_GetMACFilterConfig(&hdl->eth, &filter);
                        filter.PassAllMulticast = *cast(const bool *, arg) ? ENABLE : DISABLE;
                        err = (HAL_ETH_SetMACFilterConfig(&hdl->eth, &filter) == HAL_OK) ? ESUCC : EIO;
                } else {
                        err = EINVAL;
                }
                break;

        case IOCTL_ETHIF__START:
                err = eth_start(hdl);
                break;

        case IOCTL_ETHIF__STOP:
                err = eth_stop(hdl);
                break;

        case IOCTL_ETHIF__GET_STATUS:
                if (arg) {
                        err = eth_get_info(hdl, arg);
                }
                break;

        default:
                return EBADRQC;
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
API_MOD_FLUSH(ETH, void *device_handle)
{
        struct eth *hdl = device_handle;
        int err = eth_flush(hdl);
        return err;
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
API_MOD_STAT(ETH, void *device_handle, struct vfs_dev_stat *device_stat)
{
        struct eth *hdl = device_handle;

        device_stat->st_size = 0;
        device_stat->st_major = hdl->major;
        device_stat->st_minor = hdl->minor;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Start Ethernet interface.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int eth_start(struct eth *hdl)
{
        int err = sys_mutex_lock(hdl->mutex, _WAIT_FOREVER_MS);
        if (!err) {
                err = start_interface(hdl);

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Initialize MAC, DMA and PHY and start transfers. Mutex must be locked.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int start_interface(struct eth *hdl)
{
        if (hdl->run) {
                return ESUCC;
        }

        if (not hdl->configured) {
                return EPERM;
        }

        HAL_ETH_DeInit(&hdl->eth);

        hdl->eth.Instance = ETH;
        hdl->eth.Init.MACAddr = hdl->config.MAC;
        hdl->eth.Init.RxDesc = hdl->DMA_rx_desc;
        hdl->eth.Init.TxDesc = hdl->DMA_tx_desc;
        hdl->eth.Init.RxBuffLen = ETH_RX_BUFFER_SIZE;

        // HAL_ETH_Init() does not reset all fields of TX queue of previous start
        memset(&hdl->eth.TxDescList, 0, sizeof(hdl->eth.TxDescList));

        int err = HAL_ETH_Init(&hdl->eth);
        if (!err) {
                err = configure_PHY(hdl);
                if (!err) {
                        err = HAL_ETH_Start_IT(&hdl->eth);
                        if (!err) {
                                hdl->run = true;
                        }
                }
        }

        dev_dbg(hdl, "start %s (%d)", err ? "fail" : "success", err);

        return err;
}

//==============================================================================
/**
 * @brief  Stop Ethernet interface.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int eth_stop(struct eth *hdl)
{
        int err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT);
        if (!err) {
                if (hdl->run) {
                        err = HAL_ETH_Stop(&hdl->eth);
                        if (!err) {
                                hdl->run = false;
                        }
                } else {
                        err = EPERM;
                }

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Get Ethernet interface info data.
 *
 * @param  hdl          device handle
 * @param  status       status data
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int eth_get_info(struct eth *hdl, ETHIF_status_t *status)
{
        int err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT);
        if (!err) {
                if (hdl->run) {
                        get_phy_status(hdl, status);
                } else {
                        status->link_status = ETHIF_LINK_STATUS__PHY_ERROR;
                }

                memcpy(status->MAC, hdl->config.MAC, sizeof(status->MAC));

                status->configured = hdl->configured;
                status->rx_bytes = hdl->stats.rx_bytes;
                status->tx_bytes = hdl->stats.tx_bytes;
                status->rx_packets = hdl->stats.rx_packets;
                status->tx_packets = hdl->stats.tx_packets;

                switch (HAL_ETH_GetState(&hdl->eth)) {
                case HAL_ETH_STATE_RESET:
                        status->state = ETHIF_STATE__RESET;
                        break;
                case HAL_ETH_STATE_READY:
                case HAL_ETH_STATE_BUSY:
                        status->state = ETHIF_STATE__READY;
                        break;
                case HAL_ETH_STATE_ERROR:
                        status->state = ETHIF_STATE__ERROR;
                        break;
                }

                update_dropped_rx_frames(hdl);
                status->rx_dropped_frames = hdl->stats.rx_dropped_frames;

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Flush Ethernet interface Tx buffers.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int eth_flush(struct eth *hdl)
{
        int err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT);
        if (!err) {
                int empty_bufs;
                do {
                        empty_bufs = 0;

                        for (int i = 0; i < __ETH_TXBUFNB__; i++) {

                                if (not(hdl->DMA_tx_desc[i].DESC3 & ETH_DMATXNDESCWBF_OWN)) {
                                        empty_bufs++;
                                }
                        }

                        sys_sleep_ms(10);

                } while (empty_bufs < __ETH_TXBUFNB__);

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Clear packet's checksums.
 *
 * @note   This function is clearing IP, TCP, UDP, and ICMP packets checksums
 *         because are calculated by hardware. If software calculate that
 *         checksums then hardware is adding 0 to every output packet.
 *
 * @param  pkt          packet
 */
//==============================================================================
static void clear_packet_checksum(uint8_t *pkt)
{
        if (!pkt || pkt[12] != 0x08 || pkt[13] != 0x00) {
                return;
        }

        // IPv4 checksum
        uint8_t *ip = pkt + 14;
        ip[10] = 0;
        ip[11] = 0;

        // fragmented datagram: hardware does not insert L4 checksum (calculated by
        // software), next fragments contain only payload (MF flag or fragment offset)
        if ((ip[6] & 0x3F) || ip[7]) {
                return;
        }

        uint32_t ip_len = (ip[0] & 0x0F) * 4;

        uint8_t *l4 = ip + ip_len;
        uint8_t proto = ip[9];

        if (proto == 6) { // TCP checksum
                l4[16] = 0;
                l4[17] = 0;
        } else if (proto == 17) { // UDP checksum
                l4[6] = 0;
                l4[7] = 0;
        } else if (proto == 1) { // ICMP checksum
                l4[2] = 0;
                l4[3] = 0;
        }
}

//==============================================================================
/**
 * @brief  Release sent packets and wait for free TX descriptor. Mutex must be locked.
 *
 * @param  hdl          device handle
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int wait_for_tx_descriptor(struct eth *hdl)
{
        u32_t timeout = min(hdl->tx_timeout_ms, TX_WAIT_TIMEOUT);
        clock_t tref = sys_get_uptime_ms();

        while (HAL_ETH_GetState(&hdl->eth) == HAL_ETH_STATE_STARTED) {

                HAL_ETH_ReleaseTxPacket(&hdl->eth);

                if (hdl->eth.TxDescList.BuffersInUse < TX_QUEUE_LEN) {
                        return ESUCC;
                }

                if (sys_is_time_expired(tref, timeout)) {
                        return ETIME;
                }

                // signaled by TX complete interrupt
                sys_semaphore_wait(hdl->tx_semaphore, 10);
        }

        return EIO;     // DMA or MAC error
}

//==============================================================================
/**
 * @brief  Send packet. Packet is copied to the DMA queue, function does not
 *         wait for end of transmission.
 *
 * @param  hdl          device handle
 * @param  pkt          packet
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int packet_send(struct eth *hdl, const ETHIF_packet_t *pkt)
{
        if (!hdl->run) {
                return EPERM;
        }

        if (pkt->length > ETH_TX_BUF_SIZE_ALIGN) {
                return EINVAL;
        }

        int err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT);
        if (!err) {
                // interface could be stopped while waiting for the mutex
                err = hdl->run ? wait_for_tx_descriptor(hdl) : EPERM;
                if (err) {
                        // DMA error or stuck queue: restart interface (queued packets are lost)
                        if ((err == EIO) or ((err == ETIME) and (hdl->tx_timeout_ms >= TX_WAIT_TIMEOUT))) {
                                dev_dbg(hdl, "TX error (%d), restart", err);
                                HAL_ETH_Stop(&hdl->eth);
                                hdl->run = false;
                                start_interface(hdl);
                        }

                        sys_mutex_unlock(hdl->mutex);
                        return err;
                }

                uint8_t *buffer = hdl->tx_buff + (hdl->eth.TxDescList.CurTxDesc * ETH_TX_BUF_SIZE_ALIGN);
                memcpy(buffer, pkt->payload, pkt->length);
                clear_packet_checksum(buffer);
                sys_dcache_clean((uint32_t *)buffer, pkt->length);

                ETH_BufferTypeDef tx_buffer;
                tx_buffer.buffer = buffer;
                tx_buffer.len = pkt->length;
                tx_buffer.next = NULL;

                ETH_TxPacketConfig tx_config;
                memset(&tx_config, 0, sizeof(ETH_TxPacketConfig));
                tx_config.Attributes = ETH_TX_PACKETS_FEATURES_CSUM | ETH_TX_PACKETS_FEATURES_CRCPAD;
                tx_config.ChecksumCtrl = ETH_CHECKSUM_IPHDR_PAYLOAD_INSERT_PHDR_CALC;
                tx_config.CRCPadCtrl = ETH_CRC_PAD_INSERT;
                tx_config.Length = pkt->length;
                tx_config.TxBuffer = &tx_buffer;
                tx_config.pData = buffer;       // used by HAL to release the descriptor

                err = HAL_ETH_Transmit_IT(&hdl->eth, &tx_config) == HAL_OK ? ESUCC : EIO;

                /* update statistics */
                update_dropped_rx_frames(hdl);
                if (!err) {
                        hdl->stats.tx_packets++;
                        hdl->stats.tx_bytes += pkt->length;
                }

                sys_mutex_unlock(hdl->mutex);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Receive packet.
 *
 * @param  hdl          device handle
 * @param  pkt          packet data
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int packet_receive(struct eth *hdl, ETHIF_packet_t *pkt)
{
        int err = hdl->run ? ESUCC : EPERM;

        clock_t tref = sys_get_uptime_ms();

        while (!err) {
                sys_thread_yield();

                err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT);
                if (!err) {
                        uint32_t *rx_buff;
                        if (HAL_ETH_ReadData(&hdl->eth, cast(void **, &rx_buff)) == 0) {

                                pkt->length = min(pkt->length, *rx_buff);
                                uint8_t *buffer = cast(typeof(buffer), &rx_buff[1]);

                                sys_dcache_invalidate((uint32_t *)buffer, pkt->length);
                                memcpy(pkt->payload, buffer, pkt->length);

                                /* update statistics */
                                update_dropped_rx_frames(hdl);
                                hdl->stats.rx_packets++;
                                hdl->stats.rx_bytes += pkt->length;

                        } else {
                                sys_mutex_unlock(hdl->mutex);

                                if (sys_is_time_expired(tref, hdl->rx_timeout_ms)) {
                                        err = ETIME;
                                        break;
                                }

                                sys_semaphore_wait(hdl->rx_semaphore, 50);
                                continue;
                        }

                        sys_mutex_unlock(hdl->mutex);
                }

                break;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Ethenet auto-negotiation.
 *
 * @param  hdl          device handle
 * @param  phy_address  PHY address
 * @param  duplex       negotiated duplex
 * @param  speed        negotiated speed
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int autonegotiate_connection(struct eth *hdl, u8_t phy_address, enum ETHIF_duplex *duplex,
        enum ETHIF_speed *speed)
{
        int err;
        uint32_t phyreg;
        clock_t tref = sys_get_uptime_ms();

        /* Wait for linked status */
        do {
                err = HAL_ETH_ReadPHYRegister(&hdl->eth, phy_address, PHY_BSR, &phyreg);
                if (err) {
                        dev_dbg(hdl, "PHY%u auto-negotiation IO error.", phy_address);
                        return EIO;

                } else if (sys_is_time_expired(tref, 1000)) {
                        dev_dbg(hdl, "PHY%u auto-negotiation error, no link.", phy_address);
                        return ETIME;

                } else {
                        sys_sleep_ms(50);
                }

        } while (((phyreg & PHY_LINKED_STATUS) != PHY_LINKED_STATUS));

        dev_dbg(hdl, "PHY%u auto-negotiation in progress...", phy_address);

        /* Enable Auto-Negotiation */
        err = HAL_ETH_WritePHYRegister(&hdl->eth, phy_address, PHY_BCR, PHY_AUTONEGOTIATION);
        if (err) {
                dev_dbg(hdl, "PHY%u auto-negotiation IO error.", phy_address);
                return EIO;
        }

        /* Wait until the auto-negotiation will be completed */
        tref = sys_get_uptime_ms();
        do {
                err = HAL_ETH_ReadPHYRegister(&hdl->eth, phy_address, PHY_BSR, &phyreg);
                if (err) {
                        dev_dbg(hdl, "PHY%u auto-negotiation IO error.", phy_address);
                        return EIO;

                } else if (sys_is_time_expired(tref, 1000)) {
                        dev_dbg(hdl, "PHY%u auto-negotiation timeout.", phy_address);
                        return ETIME;
                }

        } while (((phyreg & PHY_AUTONEGO_COMPLETE) != PHY_AUTONEGO_COMPLETE));

        /* Read the result of the auto-negotiation */
        err = HAL_ETH_ReadPHYRegister(&hdl->eth, phy_address, PHY_SR, &phyreg);
        if (err) {
                dev_dbg(hdl, "PHY%u auto-negotiation IO error.", phy_address);
                return EIO;
        }

        /* Configure the MAC with the Duplex Mode fixed by the auto-negotiation process */
        *duplex = (phyreg & PHY_DUPLEX_STATUS) ? ETHIF_DUPLEX__FULL : ETHIF_DUPLEX__HALF;
        *speed = (phyreg & PHY_SPEED_STATUS) ? ETHIF_SPEED__10Mbps : ETHIF_SPEED__100Mbps;

        dev_dbg(hdl, "PHY%u auto-negotiated parameters: %d Mbps/%s Duplex.", phy_address,
                (*speed == ETHIF_SPEED__10Mbps) ? 10 : 100, (*duplex == ETHIF_DUPLEX__HALF) ? "Half" : "Full");

        return ESUCC;
}

//==============================================================================
/**
 * @brief  PHY configuration.
 *
 * @param  hdl          driver handle
 *
 * @return On success 0 is returned.
 */
//==============================================================================
static int configure_PHY(struct eth *hdl)
{
        enum ETHIF_speed speed = hdl->config.speed;
        enum ETHIF_duplex duplex = hdl->config.duplex;

        int err = 0;

        for (size_t i = 0; i < ARRAY_SIZE(PHY_ADDR); i++) {
                err = HAL_ETH_WritePHYRegister(&hdl->eth, PHY_ADDR[i], PHY_BCR, PHY_RESET);
                if (err) {
                        return EIO;
                }
        }

        sys_sleep_ms(PHY_RESET_DELAY);

        if (hdl->config.auto_negotiation) {
                for (size_t i = 0; i < ARRAY_SIZE(PHY_ADDR); i++) {
#if __ETH_DEVICE__ == KSZ9893R
                        /*
                         * NOTE: In case of KSZ9893R PHY the RMII/MII speed is set according
                         * to configuration. It not depends on autonegotiation state.
                         */
                        enum ETHIF_speed speed;
                        enum ETHIF_duplex duplex;
#endif
                        err = autonegotiate_connection(hdl, PHY_ADDR[i], &duplex, &speed);
                        if (err) {
                                err = HAL_ETH_WritePHYRegister(&eth->eth, PHY_ADDR[i], PHY_BCR,
                                        (hdl->config.speed << 13) | (hdl->config.duplex << 8));
                        }
                }
        } else {
                for (size_t i = 0; i < ARRAY_SIZE(PHY_ADDR); i++) {
                        err = HAL_ETH_WritePHYRegister(&eth->eth, PHY_ADDR[i], PHY_BCR, (speed << 13) | (duplex << 8));
                }
        }

        sys_sleep_ms(PHY_CONFIG_DELAY);

        if (not err) {
                ETH_MACConfigTypeDef MACConf;
                HAL_ETH_GetMACConfig(&hdl->eth, &MACConf);

                MACConf.Speed = (speed == ETHIF_SPEED__100Mbps) ? ETH_SPEED_100M : ETH_SPEED_10M;
                MACConf.DuplexMode = (duplex == ETHIF_DUPLEX__FULL) ? ETH_FULLDUPLEX_MODE : ETH_HALFDUPLEX_MODE;

                HAL_ETH_SetMACConfig(&hdl->eth, &MACConf);
        }

        return err;
}

//==============================================================================
/**
 * @brief  PHY status.
 *
 * @param  hdl          driver handle
 * @param  status       status
 *
 * @return On success 0 is returned.
 */
//==============================================================================
static void get_phy_status(struct eth *hdl, ETHIF_status_t *status)
{
        enum ETHIF_duplex duplex;
        enum ETHIF_speed speed;

        for (size_t i = 0; i < ARRAY_SIZE(PHY_ADDR); i++) {

                uint32_t bsr;
                int err = HAL_ETH_ReadPHYRegister(&hdl->eth, PHY_ADDR[i], PHY_BSR, &bsr);
                if (not err) {
                        bool linked = (bsr & PHY_BSR_LINK_STATUS);

                        if (linked and not hdl->stats.link_up[i]) {
                                dev_dbg(hdl, "PHY%u link connected.", PHY_ADDR[i]);

                                if (hdl->config.auto_negotiation) {
                                        int e = autonegotiate_connection(hdl, PHY_ADDR[i], &duplex, &speed);
#if __ETH_DEVICE__ != KSZ9893R
                                        if (not e) {
                                                // link parameters can be different than at interface start
                                                MODIFY_REG(hdl->eth.Instance->MACCR, ETH_MACCR_FES | ETH_MACCR_DM,
                                                        ((speed == ETHIF_SPEED__100Mbps) ? ETH_SPEED_100M
                                                                                         : ETH_SPEED_10M)
                                                        | ((duplex == ETHIF_DUPLEX__FULL) ? ETH_FULLDUPLEX_MODE
                                                                                          : ETH_HALFDUPLEX_MODE));
                                        }
#else
                                        UNUSED_ARG1(e);
#endif
                                }

                        } else if (not linked and hdl->stats.link_up[i]) {
                                dev_dbg(hdl, "PHY%u link disconnected.", PHY_ADDR[i]);
                        }

                        hdl->stats.link_up[i] = linked;
                        status->link_status = linked ? ETHIF_LINK_STATUS__CONNECTED : ETHIF_LINK_STATUS__DISCONNECTED;
                } else {
                        hdl->stats.link_up[i] = false;
                        status->link_status = ETHIF_LINK_STATUS__PHY_ERROR;
                }

                if (not err and (ARRAY_SIZE(PHY_ADDR) == 1)) {
                        uint32_t sr;
                        err = HAL_ETH_ReadPHYRegister(&hdl->eth, PHY_ADDR[i], __ETH_PHY_SR__, &sr);
                        if (not err) {
                                if (sr & __ETH_PHY_SPEED_STATUS_BM__) {
                                        status->speed = ETHIF_SPEED__10Mbps;
                                } else {
                                        status->speed = ETHIF_SPEED__100Mbps;
                                }

                                if (sr & __ETH_PHY_DUPLEX_STATUS_BM__) {
                                        status->duplex = ETHIF_DUPLEX__FULL;
                                } else {
                                        status->duplex = ETHIF_DUPLEX__HALF;
                                }
                        } else {
                                hdl->stats.link_up[i] = false;
                                status->link_status = ETHIF_LINK_STATUS__PHY_ERROR;
                        }
                }
        }

#if __ETH_DEVICE__ == KSZ9893R
        status->link_status = ETHIF_LINK_STATUS__CONNECTED;
        status->speed = hdl->config.speed;
        status->duplex = hdl->config.duplex;
#endif
}

//==============================================================================
/**
 * @brief  Low level Ethernet initialization (library callback).
 *
 * @param  heth         hal ethernet handler
 */
//==============================================================================
void HAL_ETH_MspInit(ETH_HandleTypeDef *heth)
{
        UNUSED_ARG1(heth);

        /* Enable the Ethernet global Interrupt */
        NVIC_SetPriority(ETH_IRQn, _CPU_IRQ_SAFE_PRIORITY_);
        NVIC_EnableIRQ(ETH_IRQn);

        SET_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACEN);
        volatile u32_t tmp = READ_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACEN);

        SET_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACTXEN);
        tmp = READ_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACTXEN);

        SET_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACRXEN);
        tmp = READ_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACRXEN);

        UNUSED_ARG1(tmp);
}

//==============================================================================
/**
 * @brief  Low level Ethernet deinitialization (library callback).
 *
 * @param  heth         hal ethernet handler
 */
//==============================================================================
void HAL_ETH_MspDeInit(ETH_HandleTypeDef *heth)
{
        UNUSED_ARG1(heth);

        NVIC_DisableIRQ(ETH_IRQn);

        CLEAR_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACEN);
        volatile u32_t tmp = READ_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACEN);

        CLEAR_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACTXEN);
        tmp = READ_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACTXEN);

        CLEAR_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACRXEN);
        tmp = READ_BIT(RCC->AHBxENR, RCC_AHBxENR_ETHMACRXEN);

        UNUSED_ARG1(tmp);
}

//==============================================================================
/**
 * @brief  Ethernet Tx Transfer completed callback
 * @param  heth: ETH handle
 * @retval None
 */
//==============================================================================
void HAL_ETH_TxCpltCallback(ETH_HandleTypeDef *heth)
{
        UNUSED_ARG1(heth);
        sys_semaphore_signal_from_ISR(eth->tx_semaphore, &eth->irq_yield);
}

//==============================================================================
/**
 * @brief  Packet receive complete callback (library callback).
 *
 * @param  heth         hal ethernet handler
 */
//==============================================================================
void HAL_ETH_RxCpltCallback(ETH_HandleTypeDef *heth)
{
        UNUSED_ARG1(heth);
        sys_semaphore_signal_from_ISR(eth->rx_semaphore, &eth->irq_yield);
}

//==============================================================================
/**
 * @brief  Ethernet DMA transfer error callback
 * @param  heth: ETH handle
 * @retval None
 */
//==============================================================================
void HAL_ETH_ErrorCallback(ETH_HandleTypeDef *heth)
{
        if ((HAL_ETH_GetDMAError(heth) & ETH_DMACSR_RBU) == ETH_DMACSR_RBU) {
        }
}

//==============================================================================
/**
 * @brief  Ethernet Power Management module IT callback
 * @param  heth: pointer to a ETH_HandleTypeDef structure that contains
 *         the configuration information for ETHERNET module
 * @retval None
 */
//==============================================================================
void HAL_ETH_PMTCallback(ETH_HandleTypeDef *heth)
{
        UNUSED_ARG1(heth);
}

//==============================================================================
/**
 * @brief  Energy Efficient Etherent IT callback
 * @param  heth: pointer to a ETH_HandleTypeDef structure that contains
 *         the configuration information for ETHERNET module
 * @retval None
 */
//==============================================================================
void HAL_ETH_EEECallback(ETH_HandleTypeDef *heth)
{
        UNUSED_ARG1(heth);
}

//==============================================================================
/**
 * @brief  ETH WAKEUP interrupt callback
 * @param  heth: pointer to a ETH_HandleTypeDef structure that contains
 *         the configuration information for ETHERNET module
 * @retval None
 */
//==============================================================================
void HAL_ETH_WakeUpCallback(ETH_HandleTypeDef *heth)
{
        UNUSED_ARG1(heth);
}

//==============================================================================
/**
 * @brief  Rx Allocate callback.
 * @param  buff: pointer to allocated buffer
 * @retval None
 */
//==============================================================================
void HAL_ETH_RxAllocateCallback(uint8_t **buff)
{
        /*
         * HAL does not give descriptor index and its list indexes are not updated
         * while descriptors are built. Descriptors are built one by one from
         * RxBuildDescIdx, so the current one is the first without buffer.
         */
        uint32_t idx = eth->eth.RxDescList.RxBuildDescIdx;

        while (cast(ETH_DMADescTypeDef *, eth->eth.RxDescList.RxDesc[idx])->BackupAddr0 != 0) {
                idx = (idx + 1) % __ETH_RXBUFNB__;
        }

        *buff = eth->rx_buff + (idx * ETH_RX_BUF_SIZE_ALIGN) +
                sizeof(uint32_t); // first 4 bytes used for packet length
}

//==============================================================================
/**
 * @brief  Rx Link callback.
 * @param  pStart: pointer to packet start
 * @param  pStart: pointer to packet end
 * @param  buff: pointer to received data
 * @param  Length: received data length
 * @retval None
 */
//==============================================================================
void HAL_ETH_RxLinkCallback(void **pStart, void **pEnd, uint8_t *buff, uint16_t Length)
{
        UNUSED_ARG1(pEnd);

        uint32_t *rx_buff = cast(void *, (buff - sizeof(uint32_t)));
        *rx_buff = Length;

        *pStart = (void *)rx_buff;
}

//==============================================================================
/**
 * @brief  Tx Free callback.
 * @param  buff: pointer to buffer to free
 * @retval None
 */
//==============================================================================
void HAL_ETH_TxFreeCallback(uint32_t *buff)
{
        UNUSED_ARG1(buff);
}

//==============================================================================
/**
 * @brief  Tx Ptp callback.
 * @param  buff: pointer to application buffer
 * @retval None
 */
//==============================================================================
void HAL_ETH_TxPtpCallback(uint32_t *buff, ETH_TimeStampTypeDef *timestamp)
{
        UNUSED_ARG2(buff, timestamp);
}

//==============================================================================
/**
 * @brief  Read number of dropped frames.
 *
 * @param  hdl          device handle
 */
//==============================================================================
static void update_dropped_rx_frames(struct eth *hdl)
{
        u32_t DMACMFCR = ETH->DMACMFCR;
        u32_t MFC = (DMACMFCR & ETH_DMACMFCR_MFC) >> ETH_DMACMFCR_MFC_Pos;
        hdl->stats.rx_dropped_frames += MFC;
}

//==============================================================================
/**
 * @brief  Ethernet interrupt
 * @param  None
 * @return None
 */
//==============================================================================
void ETH_IRQHandler(void)
{
        HAL_ETH_IRQHandler(&eth->eth);
        sys_thread_yield_from_ISR(eth->irq_yield);
}

//==============================================================================
/**
 * @brief  Function configures interface by configuration string.
 *
 * @param  hdl          driver handle
 * @param  str          configuration string (IOCTL_ETH__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(struct eth *hdl, const char *str)
{
        if (!str || (ETHIF_config_from_str(&hdl->config, &hdl->configured, str) < 0)) {
                return EINVAL;
        }

        return ESUCC;
}

/*==============================================================================
  End of file
==============================================================================*/
