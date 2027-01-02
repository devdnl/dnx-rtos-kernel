/*==============================================================================
File    w5500_priv.h

Author  Daniel Zorychta

Brief   W5500 SPI Ethernet controller (private definitions)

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

#ifndef _W5500_PRIV_H_
#define _W5500_PRIV_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "../w5500_ioctl.h"

/*==============================================================================
  Exported macros
==============================================================================*/
/* socket mode is built only when it can be used by the network stack (net/inethw) */
#if (__ENABLE_TCPIP_STACK__ > 0) && (__ENABLE_TCPIP_HW_SOCKETS__ > 0)
#define W5500_SOCKET_MODE 1
#else
#define W5500_SOCKET_MODE 0
#endif

#define W5500_CHIP_SOCKETS 8
#define W5500_MEMORY_KB    16

/* blocks (BSB) */
#define BLK_COMMON 0x00
#define BLK_REG(n) (((n) * 4) + 1) /* socket registers */
#define BLK_TX(n)  (((n) * 4) + 2) /* socket TX memory */
#define BLK_RX(n)  (((n) * 4) + 3) /* socket RX memory */

#define CTRL_WRITE 0x04

/* common registers */
#define REG_MR       0x0000
#define REG_GAR      0x0001
#define REG_SUBR     0x0005
#define REG_SHAR     0x0009
#define REG_SIPR     0x000F
#define REG_SIR      0x0017
#define REG_SIMR     0x0018
#define REG_PHYCFGR  0x002E
#define REG_VERSIONR 0x0039

#define MR_RST  0x80
#define VERSION 0x04

#define PHYCFGR_RST      0x80
#define PHYCFGR_OPMD     0x40
#define PHYCFGR_OPMDC(x) ((x) << 3)
#define PHYCFGR_DPX      0x04
#define PHYCFGR_SPD      0x02
#define PHYCFGR_LNK      0x01

/* socket registers */
#define Sn_MR         0x0000
#define Sn_CR         0x0001
#define Sn_IR         0x0002
#define Sn_SR         0x0003
#define Sn_PORT       0x0004
#define Sn_DHAR       0x0006
#define Sn_DIPR       0x000C
#define Sn_DPORT      0x0010
#define Sn_PROTO      0x0014
#define Sn_TTL        0x0016
#define Sn_RXBUF_SIZE 0x001E
#define Sn_TXBUF_SIZE 0x001F
#define Sn_TX_FSR     0x0020
#define Sn_TX_WR      0x0024
#define Sn_RX_RSR     0x0026
#define Sn_RX_RD      0x0028
#define Sn_KPALVTR    0x002F

#define Sn_MR_TCP    0x01
#define Sn_MR_UDP    0x02
#define Sn_MR_IPRAW  0x03
#define Sn_MR_MACRAW 0x04
#define Sn_MR_MFEN   0x80 /* MACRAW */
#define Sn_MR_MULTI  0x80 /* UDP */

#define Sn_CR_OPEN    0x01
#define Sn_CR_LISTEN  0x02
#define Sn_CR_CONNECT 0x04
#define Sn_CR_DISCON  0x08
#define Sn_CR_CLOSE   0x10
#define Sn_CR_SEND    0x20
#define Sn_CR_SENDMAC 0x21
#define Sn_CR_RECV    0x40

#define Sn_IR_CON     0x01
#define Sn_IR_DISCON  0x02
#define Sn_IR_RECV    0x04
#define Sn_IR_TIMEOUT 0x08
#define Sn_IR_SENDOK  0x10

#define SOCK_CLOSED      0x00
#define SOCK_INIT        0x13
#define SOCK_LISTEN      0x14
#define SOCK_SYNSENT     0x15
#define SOCK_SYNRECV     0x16
#define SOCK_ESTABLISHED 0x17
#define SOCK_CLOSE_WAIT  0x1C
#define SOCK_UDP         0x22
#define SOCK_IPRAW       0x32
#define SOCK_MACRAW      0x42

/*==============================================================================
  Exported object types
==============================================================================*/
typedef struct {
        kfile_t *spi;
        kmtx_t *mtx;
        W5500_config_t conf;
        char spi_path[64];
        ETHIF_config_t eth;
        struct w5500_sockmode *sm; /* socket mode (NULL: Ethernet frames) */
        bool configured;
        bool run;
        bool lost;     /* chip was reset and is not configured yet */
        clock_t tlost; /* time of the last configuration */
        u32_t rx_timeout_ms;
        u32_t tx_timeout_ms;
        struct {
                u64_t rx_packets;
                u64_t tx_packets;
                u64_t rx_bytes;
                u64_t tx_bytes;
                u32_t rx_dropped;
        } stats;
        u8_t major;
        u8_t minor;
} W5500_t;

/*==============================================================================
  Exported functions
==============================================================================*/
/* w5500.c */
extern int _w5500_xfer(W5500_t *hdl, u16_t addr, u8_t blk, const void *tx, void *rx, size_t len);
extern int _w5500_write8(W5500_t *hdl, u16_t addr, u8_t blk, u8_t val);
extern int _w5500_read8(W5500_t *hdl, u16_t addr, u8_t blk, u8_t *val);
extern int _w5500_write16(W5500_t *hdl, u16_t addr, u8_t blk, u16_t val);
extern int _w5500_read16(W5500_t *hdl, u16_t addr, u8_t blk, u16_t *val);
extern int _w5500_socket_cmd(W5500_t *hdl, u8_t sock, u8_t cmd);
extern int _w5500_set_memory(W5500_t *hdl);
extern int _w5500_start(W5500_t *hdl);
extern int _w5500_stop(W5500_t *hdl);

/* w5500_sock.c */
#if W5500_SOCKET_MODE
extern int _w5500_sock_ioctl(W5500_t *hdl, int request, void *arg);
extern int _w5500_sock_chip_started(W5500_t *hdl);
extern void _w5500_sock_chip_stopped(W5500_t *hdl);
extern void _w5500_sock_chip_lost(W5500_t *hdl);
extern void _w5500_sock_chip_restored(W5500_t *hdl);
extern u8_t _w5500_sock_memory(W5500_t *hdl, u8_t sock);
#endif

#endif /* _W5500_PRIV_H_ */
/*==============================================================================
  End of file
==============================================================================*/
