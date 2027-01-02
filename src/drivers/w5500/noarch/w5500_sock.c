/*==============================================================================
File    w5500_sock.c

Author  Daniel Zorychta

Brief   W5500 SPI Ethernet controller (socket mode)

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

/*
 * Socket mode: TCP/IP stack of the chip is used by requests of SOCKIF class
 * (drivers/class/sockif.h).
 *
 * Socket ID of the class is an index of handle (sock_t), sockets of the chip are
 * assigned to handles only when they are needed. The chip changes listening
 * socket to the connection, so listening handle has a set of chip sockets
 * (backlog) and when connection is accepted then its chip socket is moved to the
 * new handle and the next free one starts listening. Closed connections are
 * finished in the background (chip socket without handle).
 */

/*==============================================================================
  Include files
==============================================================================*/
#include "w5500_priv.h"

#if W5500_SOCKET_MODE

#include "gpio/gpio_ddi.h"
#if __ENABLE_IRQ__ > 0
#include "irq/irq_ddi.h"
#endif

/*==============================================================================
  Local macros
==============================================================================*/
#define MUTEX_TIMEOUT    10000
#define HANDLES          (2 * W5500_CHIP_SOCKETS) /* all connections and listening sockets without chip socket */
#define MAX_DGRAM        1472
#define UDP_HEADER       8 /* address, port and size before datagram in RX memory */
#define RAW_HEADER       6 /* address and size */
#define PROTO_ICMP       1
#define ICMP_ECHO        8
#define ICMP_HEADER      8
#define MULTICAST_TTL    255  /* required by mDNS (RFC 6762) */
#define POLL_PERIOD_MS   2    /* INTn pin is not used */
#define WORK_PERIOD_MS   5    /* INTn pin is used, but the chip must be asked (free space, closing) */
#define IRQ_GUARD_MS     100  /* INTn pin is used (lost interrupt) */
#define CLOSE_TIMEOUT_MS 5000 /* connection closed in the background */
#define NO_HW            (-1)

#define CHIP_SOCKET(n) (1U << (n))

/*==============================================================================
  Local object types
==============================================================================*/
/* socket of class */
typedef struct {
        bool used;
        bool wr_shut; /* sending is finished */
        u8_t type;    /* enum SOCKIF_type */
        u8_t state;   /* enum SOCKIF_state */
        u8_t error;
        u8_t keepalive; /* Sn_KPALVTR */
        i8_t hw;        /* socket of chip */
        u8_t listen;    /* listening sockets of chip (CHIP_SOCKET()) */
        u16_t port;     /* raw socket: protocol */
        u16_t rport;
        u32_t raddr;
        u32_t group;   /* multicast group (0: not joined) */
        u16_t dg_left; /* not read rest of datagram */
} sock_t;

/* socket of chip */
typedef struct {
        i8_t owner;   /* handle */
        bool used;    /* socket is opened */
        bool closing; /* closed in the background (without owner) */
        bool discon;  /* DISCON command sent */
        bool sending; /* SEND command in progress */
        bool wait_tx; /* sender waits for free space */
        bool timeout; /* no response of remote side */
        bool regroup; /* destination registers must be set to the group */
        u32_t group;  /* socket is opened in this multicast group */
        clock_t tclose;
} hw_t;

struct w5500_sockmode {
        ksem_t *sem; /* INTn pin */
        bool irq;
        u8_t irq_line; /* attached line (configuration can be changed when the chip is stopped) */
        u8_t reserved;
        u32_t events;
        SOCKIF_address_t addr;
        SOCKIF_address_t saved; /* address set when the chip was reset */
        sock_t sock[HANDLES];
        hw_t hw[W5500_CHIP_SOCKETS];
};

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void listen_refill(W5500_t *hdl);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(W5500);

/*==============================================================================
  Function definitions
==============================================================================*/
//==============================================================================
/**
 * @brief  Function returns number of sockets selected in configuration.
 * @param  hdl          driver handle
 * @return Number of sockets of chip.
 */
//==============================================================================
static u8_t chip_sockets(W5500_t *hdl)
{
        return hdl->conf.sockets ? hdl->conf.sockets : W5500_CHIP_SOCKETS;
}

//==============================================================================
/**
 * @brief  Function returns size of RX and TX memory of chip socket.
 * @param  hdl          driver handle
 * @param  sock         socket of chip
 * @return Size [KiB] (power of 2).
 */
//==============================================================================
u8_t _w5500_sock_memory(W5500_t *hdl, u8_t sock)
{
        u8_t n = chip_sockets(hdl);
        u8_t kb = W5500_MEMORY_KB;

        while (kb * n > W5500_MEMORY_KB) {
                kb /= 2;
        }

        return (sock < n) ? kb : 0;
}

//==============================================================================
/**
 * @brief  Function reports event of socket.
 * @param  hdl          driver handle
 * @param  s            socket
 */
//==============================================================================
static void set_event(W5500_t *hdl, const sock_t *s)
{
        hdl->sm->events |= SOCKIF_EVENT(s - hdl->sm->sock);

        if (hdl->sm->sem) {
                sys_semaphore_signal(hdl->sm->sem); // event without interrupt of the chip
        }
}

//==============================================================================
/**
 * @brief  Function writes IPv4 address to registers.
 * @param  hdl          driver handle
 * @param  reg          register
 * @param  blk          block
 * @param  addr         address
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int write_addr(W5500_t *hdl, u16_t reg, u8_t blk, u32_t addr)
{
        u8_t b[4] = {addr >> 24, addr >> 16, addr >> 8, addr};
        return _w5500_xfer(hdl, reg, blk, b, NULL, sizeof(b));
}

//==============================================================================
/**
 * @brief  Function checks if address is multicast address.
 * @param  addr         address
 * @return True if multicast.
 */
//==============================================================================
static bool is_multicast(u32_t addr)
{
        return (addr >> 28) == 0xE;
}

//==============================================================================
/**
 * @brief  Function sets destination of chip socket to multicast group. The chip
 *         does not find MAC address of group for data sent by socket opened
 *         without the group, so it is always set here.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 * @param  group        group address
 * @param  port         port
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int write_group(W5500_t *hdl, u8_t n, u32_t group, u16_t port)
{
        u8_t mac[6] = {0x01, 0x00, 0x5E, (group >> 16) & 0x7F, group >> 8, group};

        int err = _w5500_xfer(hdl, Sn_DHAR, BLK_REG(n), mac, NULL, sizeof(mac));
        if (!err) {
                err = write_addr(hdl, Sn_DIPR, BLK_REG(n), group);
        }
        if (!err) {
                err = _w5500_write16(hdl, Sn_DPORT, BLK_REG(n), port);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function reads and clears interrupt flags of chip socket.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int hw_update(W5500_t *hdl, u8_t n)
{
        hw_t *hw = &hdl->sm->hw[n];
        u8_t ir = 0;

        int err = _w5500_read8(hdl, Sn_IR, BLK_REG(n), &ir);
        if (err || !ir) {
                return err;
        }

        err = _w5500_write8(hdl, Sn_IR, BLK_REG(n), ir);

        if (ir & (Sn_IR_SENDOK | Sn_IR_TIMEOUT)) {
                hw->sending = false;
        }

        if (ir & Sn_IR_TIMEOUT) {
                hw->timeout = true;
        }

        if (hw->regroup && !hw->sending) {
                /* registers select received group and group to leave when socket is closed */
                u16_t port = 0;
                err = _w5500_read16(hdl, Sn_PORT, BLK_REG(n), &port);
                if (!err) {
                        err = write_group(hdl, n, hw->group, port);
                }
                hw->regroup = false;
        }

        if (hw->owner >= 0) {
                set_event(hdl, &hdl->sm->sock[hw->owner]);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function opens socket of chip.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 * @param  owner        handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int hw_open(W5500_t *hdl, u8_t n, sock_t *owner)
{
        static const u8_t MODE[] = {
                [SOCKIF_TYPE__STREAM] = Sn_MR_TCP,
                [SOCKIF_TYPE__DATAGRAM] = Sn_MR_UDP,
                [SOCKIF_TYPE__RAW] = Sn_MR_IPRAW,
        };
        static const u8_t STATUS[] = {
                [SOCKIF_TYPE__STREAM] = SOCK_INIT,
                [SOCKIF_TYPE__DATAGRAM] = SOCK_UDP,
                [SOCKIF_TYPE__RAW] = SOCK_IPRAW,
        };

        /* the chip reports the group to routers (IGMP) when socket is opened, so address must be set */
        u32_t group = hdl->sm->addr.address ? owner->group : 0;
        u8_t sr = 0;

        int err = _w5500_write8(hdl, Sn_MR, BLK_REG(n), MODE[owner->type] | (group ? Sn_MR_MULTI : 0));
        if (!err && (owner->type == SOCKIF_TYPE__RAW)) {
                err = _w5500_write8(hdl, Sn_PROTO, BLK_REG(n), owner->port);
        } else if (!err) {
                err = _w5500_write16(hdl, Sn_PORT, BLK_REG(n), owner->port);
        }
        if (!err && group) {
                err = write_group(hdl, n, group, owner->port);
        }
        if (!err) {
                err = _w5500_write8(hdl, Sn_KPALVTR, BLK_REG(n), owner->keepalive);
        }
        if (!err) {
                err = _w5500_write8(hdl, Sn_IR, BLK_REG(n), 0xFF);
        }
        if (!err) {
                err = _w5500_socket_cmd(hdl, n, Sn_CR_OPEN);
        }
        if (!err) {
                err = _w5500_read8(hdl, Sn_SR, BLK_REG(n), &sr);
        }
        if (!err && (sr != STATUS[owner->type])) {
                dev_dbg(hdl, "socket %u not opened (SR %02Xh)", n, sr);
                err = EIO;
        }

        if (!err) {
                hw_t *hw = &hdl->sm->hw[n];
                memset(hw, 0, sizeof(*hw));
                hw->used = true;
                hw->owner = owner - hdl->sm->sock;
                hw->group = group;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function closes socket of chip immediately.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 */
//==============================================================================
static void hw_release(W5500_t *hdl, u8_t n)
{
        _w5500_socket_cmd(hdl, n, Sn_CR_CLOSE);
        _w5500_write8(hdl, Sn_IR, BLK_REG(n), 0xFF);

        memset(&hdl->sm->hw[n], 0, sizeof(hdl->sm->hw[n]));
        hdl->sm->hw[n].owner = SOCKIF_SOCK_NONE;
}

//==============================================================================
/**
 * @brief  Function opens socket of chip again (datagram and raw sockets, not
 *         read data are lost).
 * @param  hdl          driver handle
 * @param  s            socket
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int hw_reopen(W5500_t *hdl, sock_t *s)
{
        i8_t n = s->hw;
        if (n == NO_HW) {
                return ESUCC; // interface is stopped
        }

        hw_release(hdl, n);
        s->dg_left = 0;

        int err = hw_open(hdl, n, s);
        if (err) {
                s->hw = NO_HW;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function finds free socket of chip. When there is no free socket then
 *         the oldest connection which waits only for the end of remote side is
 *         closed.
 * @param  hdl          driver handle
 * @param  reserved     reserved sockets can be used
 * @return Socket of chip or NO_HW.
 */
//==============================================================================
static int hw_find(W5500_t *hdl, bool reserved)
{
        struct w5500_sockmode *sm = hdl->sm;
        int found = NO_HW;
        int oldest = NO_HW;
        size_t free = 0;
        clock_t now = sys_get_uptime_ms();

        for (int i = 0; i < chip_sockets(hdl); i++) {
                hw_t *hw = &sm->hw[i];

                if (!hw->used) {
                        free++;
                        found = (found < 0) ? i : found;

                } else if (hw->closing && hw->discon) {
                        free++;
                        if ((oldest < 0) || (now - hw->tclose > now - sm->hw[oldest].tclose)) {
                                oldest = i;
                        }
                }
        }

        if (free <= (reserved ? 0U : sm->reserved)) {
                return NO_HW;
        }

        if (found < 0) {
                hw_release(hdl, oldest);
                found = oldest;
        }

        return found;
}

//==============================================================================
/**
 * @brief  Function starts closing of connection in the background.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 */
//==============================================================================
static void hw_close(W5500_t *hdl, u8_t n)
{
        hw_t *hw = &hdl->sm->hw[n];
        hw->owner = SOCKIF_SOCK_NONE;
        hw->closing = true;
        hw->tclose = sys_get_uptime_ms();
}

//==============================================================================
/**
 * @brief  Function checks if all data of chip socket were sent and
 *         acknowledged.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 * @param  sent         result
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int hw_is_sent(W5500_t *hdl, u8_t n, bool *sent)
{
        u16_t fsr = 0;

        int err = hw_update(hdl, n);
        if (!err) {
                err = _w5500_read16(hdl, Sn_TX_FSR, BLK_REG(n), &fsr);
        }

        *sent = !hdl->sm->hw[n].sending && (fsr >= _w5500_sock_memory(hdl, n) * 1024U);

        return err;
}

//==============================================================================
/**
 * @brief  Function sends end of connection when all data are sent.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 */
//==============================================================================
static void hw_disconnect(W5500_t *hdl, u8_t n)
{
        hw_t *hw = &hdl->sm->hw[n];
        bool sent = false;

        if (!hw->discon && !hw_is_sent(hdl, n, &sent) && sent) {
                hw->discon = (_w5500_socket_cmd(hdl, n, Sn_CR_DISCON) == ESUCC);
        }
}

//==============================================================================
/**
 * @brief  Function handles work in the background: closing of connections and
 *         waiting for free space.
 * @param  hdl          driver handle
 * @return True if function must be called again.
 */
//==============================================================================
static bool background(W5500_t *hdl)
{
        struct w5500_sockmode *sm = hdl->sm;
        bool work = false;
        bool released = false;

        for (u8_t n = 0; n < W5500_CHIP_SOCKETS; n++) {
                hw_t *hw = &sm->hw[n];

                if (!hw->used) {
                        continue;
                }

                if (hw->closing) {
                        u8_t sr = SOCK_CLOSED;
                        _w5500_read8(hdl, Sn_SR, BLK_REG(n), &sr);

                        bool end = (sr == SOCK_CLOSED) || sys_is_time_expired(hw->tclose, CLOSE_TIMEOUT_MS);

                        if (!end && ((sr == SOCK_UDP) || (sr == SOCK_IPRAW))) {
                                hw_update(hdl, n);
                                end = !hw->sending;
                        } else if (!end) {
                                hw_disconnect(hdl, n);
                        }

                        if (end) {
                                hw_release(hdl, n);
                                released = true;
                        } else {
                                work = true;
                        }

                } else if (hw->owner >= 0) {
                        sock_t *s = &sm->sock[hw->owner];

                        if (hw->wait_tx) {
                                u16_t fsr = 0;
                                _w5500_read16(hdl, Sn_TX_FSR, BLK_REG(n), &fsr);
                                if (fsr > 0) {
                                        hw->wait_tx = false;
                                        set_event(hdl, s);
                                } else {
                                        work = true;
                                }
                        }

                        if (s->wr_shut && !hw->discon) {
                                hw_disconnect(hdl, n);
                                work = true;
                        }
                }
        }

        if (released) {
                listen_refill(hdl);
        }

        return work;
}

//==============================================================================
/**
 * @brief  Function finishes connection of socket, socket of chip is released.
 * @param  hdl          driver handle
 * @param  s            socket
 * @param  error        reason
 */
//==============================================================================
static void connection_end(W5500_t *hdl, sock_t *s, int error)
{
        if (s->hw != NO_HW) {
                hw_release(hdl, s->hw);
                s->hw = NO_HW;
        }

        s->state = SOCKIF_STATE__CLOSED;
        s->error = error;
        set_event(hdl, s);
}

//==============================================================================
/**
 * @brief  Function starts listening on free sockets of chip.
 * @param  hdl          driver handle
 * @param  s            listening socket
 * @return One of errno value (errno.h), EUSERS if there is no socket of chip.
 */
//==============================================================================
static int listen_start(W5500_t *hdl, sock_t *s)
{
        u8_t backlog = hdl->conf.backlog ? hdl->conf.backlog : 1;

        while (__builtin_popcount(s->listen) < backlog) {
                int n = hw_find(hdl, false);
                if (n < 0) {
                        break;
                }

                u8_t sr = 0;
                int err = hw_open(hdl, n, s);
                if (!err) {
                        err = _w5500_socket_cmd(hdl, n, Sn_CR_LISTEN);
                }
                if (!err) {
                        err = _w5500_read8(hdl, Sn_SR, BLK_REG(n), &sr);
                }
                if (err || (sr == SOCK_CLOSED) || (sr == SOCK_INIT)) {
                        hw_release(hdl, n);
                        return err ? err : EIO;
                }

                s->listen |= CHIP_SOCKET(n);
        }

        return s->listen ? ESUCC : EUSERS;
}

//==============================================================================
/**
 * @brief  Function starts listening of sockets that do not have enough sockets
 *         of chip (e.g. a connection was closed).
 * @param  hdl          driver handle
 */
//==============================================================================
static void listen_refill(W5500_t *hdl)
{
        if (!hdl->run || (hdl->sm->addr.address == 0)) {
                return;
        }

        /* the first pass: sockets that do not listen at all */
        for (int pass = 0; pass < 2; pass++) {
                for (size_t i = 0; i < HANDLES; i++) {
                        sock_t *s = &hdl->sm->sock[i];
                        if (s->used && (s->state == SOCKIF_STATE__LISTENING) && (pass || !s->listen)) {
                                listen_start(hdl, s);
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Function stops listening (sockets of chip are released).
 * @param  hdl          driver handle
 * @param  s            listening socket
 */
//==============================================================================
static void listen_stop(W5500_t *hdl, sock_t *s)
{
        for (u8_t n = 0; n < W5500_CHIP_SOCKETS; n++) {
                if (s->listen & CHIP_SOCKET(n)) {
                        hw_release(hdl, n);
                }
        }
        s->listen = 0;
}

//==============================================================================
/**
 * @brief  Function aborts all connections and stops listening, address of
 *         interface can be changed.
 * @param  hdl          driver handle
 */
//==============================================================================
static void abort_connections(W5500_t *hdl)
{
        struct w5500_sockmode *sm = hdl->sm;

        for (size_t i = 0; i < HANDLES; i++) {
                sock_t *s = &sm->sock[i];

                if (s->used && ((s->state == SOCKIF_STATE__CONNECTED) || (s->state == SOCKIF_STATE__CONNECTING))) {
                        connection_end(hdl, s, ECONNRESET); // not a correct end of data
                } else if (s->used && (s->state == SOCKIF_STATE__LISTENING)) {
                        listen_stop(hdl, s);
                }
        }

        for (u8_t n = 0; n < W5500_CHIP_SOCKETS; n++) {
                if (sm->hw[n].used && sm->hw[n].closing) {
                        hw_release(hdl, n);
                }
        }
}

//==============================================================================
/**
 * @brief  Function updates state of connection from the chip.
 * @param  hdl          driver handle
 * @param  s            socket (stream, connecting or connected)
 * @param  sr           status of chip socket
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int update_connection(W5500_t *hdl, sock_t *s, u8_t *sr)
{
        int err = hw_update(hdl, s->hw);
        if (!err) {
                err = _w5500_read8(hdl, Sn_SR, BLK_REG(s->hw), sr);
        }
        if (err) {
                return err;
        }

        if (*sr == SOCK_CLOSED) {
                hw_update(hdl, s->hw); // reason can be set after the first read
                bool timeout = hdl->sm->hw[s->hw].timeout;

                if (s->state == SOCKIF_STATE__CONNECTING) {
                        connection_end(hdl, s, timeout ? ETIME : ECONNREFUSED);
                } else {
                        u16_t size = 0;
                        err = _w5500_read16(hdl, Sn_RX_RSR, BLK_REG(s->hw), &size);
                        if (!err && (size == 0)) {
                                connection_end(hdl, s, s->wr_shut && !timeout ? ENOTCONN : ECONNRESET);
                        }
                }

        } else if ((s->state == SOCKIF_STATE__CONNECTING) && ((*sr == SOCK_ESTABLISHED) || (*sr == SOCK_CLOSE_WAIT))) {
                s->state = SOCKIF_STATE__CONNECTED;
                set_event(hdl, s);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function opens socket.
 * @param  hdl          driver handle
 * @param  open         parameters
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_open(W5500_t *hdl, SOCKIF_open_t *open)
{
        sock_t *s = NULL;
        for (size_t i = 0; !s && (i < HANDLES); i++) {
                if (!hdl->sm->sock[i].used) {
                        s = &hdl->sm->sock[i];
                }
        }

        if (!s) {
                return EUSERS;
        }

        memset(s, 0, sizeof(*s));
        s->hw = NO_HW;
        s->type = open->type;
        s->port = (open->type == SOCKIF_TYPE__RAW) ? open->protocol : open->port;
        s->state = SOCKIF_STATE__CLOSED;
        s->error = ENOTCONN;

        if (open->type != SOCKIF_TYPE__STREAM) {
                if (hdl->run) {
                        int n = hw_find(hdl, open->flags & SOCKIF_OPEN__RESERVED);
                        int err = (n < 0) ? EUSERS : hw_open(hdl, n, s);
                        if (err) {
                                return err;
                        }
                        s->hw = n;
                }
                s->state = SOCKIF_STATE__OPEN;
                s->error = ESUCC;
        }

        s->used = true;
        open->sock = s - hdl->sm->sock;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function closes socket.
 * @param  hdl          driver handle
 * @param  s            socket
 */
//==============================================================================
static void sock_close(W5500_t *hdl, sock_t *s)
{
        if (s->listen) {
                listen_stop(hdl, s);
        }

        if (s->hw != NO_HW) {
                if (s->state == SOCKIF_STATE__CONNECTING) {
                        hw_release(hdl, s->hw);
                } else {
                        hw_close(hdl, s->hw);
                }
        }

        hdl->sm->events &= ~SOCKIF_EVENT(s - hdl->sm->sock);
        memset(s, 0, sizeof(*s));
        s->hw = NO_HW;

        if (hdl->run) {
                background(hdl);
                listen_refill(hdl);
        }

        if (hdl->sm->sem) {
                sys_semaphore_signal(hdl->sm->sem); // closing is continued by thread of wait_event()
        }
}

//==============================================================================
/**
 * @brief  Function starts connection.
 * @param  hdl          driver handle
 * @param  s            socket
 * @param  peer         remote address
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_connect(W5500_t *hdl, sock_t *s, const SOCKIF_peer_t *peer)
{
        const SOCKIF_address_t *a = &hdl->sm->addr;

        if ((s->type != SOCKIF_TYPE__STREAM) || (s->state != SOCKIF_STATE__CLOSED)) {
                return EINVAL;
        }

        if (!hdl->run || (a->address == 0)) {
                return ENONET;
        }

        if (((peer->address & a->mask) != (a->address & a->mask)) && (a->gateway == 0)) {
                return ENXIO;
        }

        int n = hw_find(hdl, false);
        if (n < 0) {
                return EUSERS;
        }

        int err = hw_open(hdl, n, s);
        if (!err) {
                err = write_addr(hdl, Sn_DIPR, BLK_REG(n), peer->address);
        }
        if (!err) {
                err = _w5500_write16(hdl, Sn_DPORT, BLK_REG(n), peer->port);
        }
        if (!err) {
                err = _w5500_socket_cmd(hdl, n, Sn_CR_CONNECT);
        }

        if (!err) {
                s->hw = n;
                s->state = SOCKIF_STATE__CONNECTING;
                s->error = ESUCC;
                s->raddr = peer->address;
                s->rport = peer->port;
        } else {
                hw_release(hdl, n);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function accepts connection.
 * @param  hdl          driver handle
 * @param  s            listening socket
 * @param  acc          new connection
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_accept(W5500_t *hdl, sock_t *s, SOCKIF_accept_t *acc)
{
        if (s->state != SOCKIF_STATE__LISTENING) {
                return EINVAL;
        }

        sock_t *c = NULL;
        for (size_t i = 0; !c && (i < HANDLES); i++) {
                c = hdl->sm->sock[i].used ? NULL : &hdl->sm->sock[i];
        }

        for (u8_t n = 0; c && (n < W5500_CHIP_SOCKETS); n++) {
                if (!(s->listen & CHIP_SOCKET(n))) {
                        continue;
                }

                u8_t sr;
                int err = hw_update(hdl, n);
                if (!err) {
                        err = _w5500_read8(hdl, Sn_SR, BLK_REG(n), &sr);
                }
                if (err) {
                        return err;
                }

                if (sr == SOCK_CLOSED) {
                        /* connection was reset before it was accepted */
                        s->listen &= ~CHIP_SOCKET(n);
                        hw_release(hdl, n);

                } else if ((sr == SOCK_ESTABLISHED) || (sr == SOCK_CLOSE_WAIT)) {
                        u8_t peer[6]; /* address, port */
                        err = _w5500_xfer(hdl, Sn_DIPR, BLK_REG(n), NULL, peer, 4);
                        if (!err) {
                                err = _w5500_xfer(hdl, Sn_DPORT, BLK_REG(n), NULL, peer + 4, 2);
                        }
                        if (err) {
                                return err;
                        }

                        memset(c, 0, sizeof(*c));
                        c->used = true;
                        c->type = SOCKIF_TYPE__STREAM;
                        c->state = SOCKIF_STATE__CONNECTED;
                        c->port = s->port;
                        c->raddr = ((u32_t)peer[0] << 24) | (peer[1] << 16) | (peer[2] << 8) | peer[3];
                        c->rport = (peer[4] << 8) | peer[5];
                        c->hw = n;

                        hdl->sm->hw[n].owner = c - hdl->sm->sock;
                        s->listen &= ~CHIP_SOCKET(n);

                        acc->new_sock = c - hdl->sm->sock;
                        acc->address = c->raddr;
                        acc->port = c->rport;

                        listen_refill(hdl);
                        return ESUCC;
                }
        }

        listen_refill(hdl);

        return EAGAIN;
}

//==============================================================================
/**
 * @brief  Function sends data written to TX memory.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 * @param  end          pointer to the end of data
 * @param  len          size of data
 * @param  cmd          command (Sn_CR_SEND or Sn_CR_SENDMAC)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int transmit_start(W5500_t *hdl, u8_t n, u16_t end, u16_t len, u8_t cmd)
{
        int err = _w5500_write16(hdl, Sn_TX_WR, BLK_REG(n), end);
        if (!err) {
                err = _w5500_socket_cmd(hdl, n, cmd);
        }
        if (!err) {
                hdl->sm->hw[n].sending = true;
                hdl->stats.tx_packets++;
                hdl->stats.tx_bytes += len;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function writes data to TX memory and sends them.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 * @param  buf          data
 * @param  len          size of data (not greater than free space)
 * @param  cmd          command (Sn_CR_SEND or Sn_CR_SENDMAC)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int transmit(W5500_t *hdl, u8_t n, const void *buf, u16_t len, u8_t cmd)
{
        u16_t ptr = 0;

        int err = _w5500_read16(hdl, Sn_TX_WR, BLK_REG(n), &ptr);
        if (!err) {
                err = _w5500_xfer(hdl, ptr, BLK_TX(n), buf, NULL, len);
        }
        if (!err) {
                err = transmit_start(hdl, n, ptr + len, len, cmd);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function sends data.
 * @param  hdl          driver handle
 * @param  s            socket
 * @param  data         data
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_send(W5500_t *hdl, sock_t *s, SOCKIF_data_t *data)
{
        bool tcp = (s->type == SOCKIF_TYPE__STREAM);
        const SOCKIF_address_t *a = &hdl->sm->addr;
        int err;

        if (!tcp && (data->len > MAX_DGRAM)) {
                return EFBIG;
        }

        if (tcp) {
                u8_t sr;
                if (s->state != SOCKIF_STATE__CONNECTED) {
                        return s->error ? s->error : ENOTCONN;
                }
                if (s->wr_shut) {
                        return ENOTCONN;
                }

                err = update_connection(hdl, s, &sr);
                if (!err && (s->state != SOCKIF_STATE__CONNECTED)) {
                        err = s->error;
                } else if (!err && (sr != SOCK_ESTABLISHED) && (sr != SOCK_CLOSE_WAIT)) {
                        err = ECONNRESET;
                }
        } else {
                if (!hdl->run || (s->hw == NO_HW)) {
                        return ENONET;
                }
                err = hw_update(hdl, s->hw);
        }
        if (err) {
                return err;
        }

        /* the next SEND command is allowed when the previous one is finished (event SEND_OK) */
        hw_t *hw = &hdl->sm->hw[s->hw];
        if (hw->sending) {
                return EAGAIN;
        }

        u16_t fsr = 0;
        err = _w5500_read16(hdl, Sn_TX_FSR, BLK_REG(s->hw), &fsr);
        if (err) {
                return err;
        }

        if (tcp ? (fsr == 0) : (fsr < data->len)) {
                hw->wait_tx = true;
                if (hdl->sm->sem) {
                        sys_semaphore_signal(hdl->sm->sem); // chip does not report free space
                }
                return EAGAIN;
        }

        u8_t cmd = Sn_CR_SEND;

        if (!tcp && is_multicast(data->address)) {
                /* datagram is sent without ARP request */
                cmd = Sn_CR_SENDMAC;
                err = _w5500_write8(hdl, Sn_TTL, BLK_REG(s->hw), MULTICAST_TTL);
                if (!err) {
                        err = write_group(hdl, s->hw, data->address, data->port);
                }
                hw->regroup = (hw->group != 0);

        } else if (!tcp) {
                u32_t addr = data->address;
                if (a->address && (addr == (a->address | ~a->mask))) {
                        addr = 0xFFFFFFFF; // broadcast in own network
                }

                if ((addr != 0xFFFFFFFF) && ((addr & a->mask) != (a->address & a->mask)) && (a->gateway == 0)) {
                        return ENXIO;
                }

                err = write_addr(hdl, Sn_DIPR, BLK_REG(s->hw), addr);
                if (!err) {
                        err = _w5500_write16(hdl, Sn_DPORT, BLK_REG(s->hw), data->port);
                }
                hw->regroup = (hw->group != 0);
                hw->timeout = false;
        }

        size_t len = min(data->len, fsr);
        if (!err) {
                err = transmit(hdl, s->hw, data->buf, len, cmd);
        }
        if (!err) {
                data->count = len;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function reads data from RX memory.
 * @param  hdl          driver handle
 * @param  n            socket of chip
 * @param  skip         number of bytes skipped before data
 * @param  buf          buffer
 * @param  len          number of bytes to read
 * @param  drop         number of bytes removed after data
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int read_memory(W5500_t *hdl, u8_t n, u16_t skip, void *buf, u16_t len, u16_t drop)
{
        u16_t ptr = 0;

        int err = _w5500_read16(hdl, Sn_RX_RD, BLK_REG(n), &ptr);
        if (!err && len) {
                err = _w5500_xfer(hdl, ptr + skip, BLK_RX(n), NULL, buf, len);
        }
        if (!err && (skip + len + drop > 0)) {
                err = _w5500_write16(hdl, Sn_RX_RD, BLK_REG(n), ptr + skip + len + drop);
                if (!err) {
                        err = _w5500_socket_cmd(hdl, n, Sn_CR_RECV);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function answers received ICMP echo requests: the chip does not do it
 *         when a raw socket of ICMP is opened. Data are copied from RX to TX
 *         memory.
 * @param  hdl          driver handle
 * @param  s            raw socket
 * @return ESUCC if the first received packet is not echo request, EAGAIN if
 *         request is answered or must wait, otherwise one of errno value.
 */
//==============================================================================
static int answer_echo(W5500_t *hdl, sock_t *s)
{
        if ((s->port != PROTO_ICMP) || (s->hw == NO_HW) || s->dg_left) {
                return ESUCC;
        }

        u8_t n = s->hw;
        u16_t size = 0;
        int err = _w5500_read16(hdl, Sn_RX_RSR, BLK_REG(n), &size);
        if (err || (size < RAW_HEADER + ICMP_HEADER)) {
                return err;
        }

        u8_t buf[32];
        u16_t rd = 0;
        err = _w5500_read16(hdl, Sn_RX_RD, BLK_REG(n), &rd);
        if (!err) {
                err = _w5500_xfer(hdl, rd, BLK_RX(n), NULL, buf, RAW_HEADER + 1);
        }
        if (err || (buf[RAW_HEADER] != ICMP_ECHO)) {
                return err;
        }

        u16_t len = (buf[4] << 8) | buf[5];
        if ((len < ICMP_HEADER) || (len > size - RAW_HEADER)) {
                return ESUCC; // handled by receiver
        }

        if (hdl->sm->hw[n].sending) {
                return EAGAIN; // called again after event of the socket
        }

        u16_t fsr = 0;
        u16_t wr = 0;
        err = _w5500_read16(hdl, Sn_TX_FSR, BLK_REG(n), &fsr);
        if (!err) {
                err = _w5500_read16(hdl, Sn_TX_WR, BLK_REG(n), &wr);
        }
        if (!err) {
                err = _w5500_xfer(hdl, Sn_DIPR, BLK_REG(n), buf, NULL, 4);
        }

        bool answer = (len <= fsr);

        for (u16_t i = 0; !err && answer && (i < len); i += sizeof(buf)) {
                u16_t part = min(len - i, (int)sizeof(buf));
                err = _w5500_xfer(hdl, rd + RAW_HEADER + i, BLK_RX(n), NULL, buf, part);

                if (!err && (i == 0)) {
                        /* type is changed to 0 (echo reply) and checksum is corrected */
                        u32_t sum = ((buf[2] << 8) | buf[3]) + (ICMP_ECHO << 8);
                        sum = (sum & 0xFFFF) + (sum >> 16);
                        buf[0] = 0;
                        buf[2] = sum >> 8;
                        buf[3] = sum;
                }

                if (!err) {
                        err = _w5500_xfer(hdl, wr + i, BLK_TX(n), buf, NULL, part);
                }
        }

        if (!err && answer) {
                err = transmit_start(hdl, n, wr + len, len, Sn_CR_SEND);
        }

        int e = read_memory(hdl, n, RAW_HEADER + len, NULL, 0, 0);

        return err ? err : (e ? e : EAGAIN);
}

//==============================================================================
/**
 * @brief  Function receives datagram.
 * @param  hdl          driver handle
 * @param  s            socket
 * @param  data         buffer
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int recv_datagram(W5500_t *hdl, sock_t *s, SOCKIF_data_t *data)
{
        if (!hdl->run || (s->hw == NO_HW)) {
                return EAGAIN; // interface can be started again
        }

        bool raw = (s->type == SOCKIF_TYPE__RAW);
        u16_t header = raw ? RAW_HEADER : UDP_HEADER;
        u16_t skip = 0;

        if (raw) {
                int err = answer_echo(hdl, s);
                if (err) {
                        return err;
                }
        }

        if (s->dg_left == 0) {
                u16_t size = 0;
                int err = _w5500_read16(hdl, Sn_RX_RSR, BLK_REG(s->hw), &size);
                if (err || (size < header)) {
                        return err ? err : EAGAIN;
                }

                u8_t hdr[UDP_HEADER];
                u16_t ptr = 0;
                err = _w5500_read16(hdl, Sn_RX_RD, BLK_REG(s->hw), &ptr);
                if (!err) {
                        err = _w5500_xfer(hdl, ptr, BLK_RX(s->hw), NULL, hdr, header);
                }
                if (err) {
                        return err;
                }

                u16_t len = (hdr[header - 2] << 8) | hdr[header - 1];
                if (len > size - header) {
                        dev_dbg(hdl, "socket %d: invalid datagram size %u", s->hw, len);
                        hdl->stats.rx_dropped++;
                        err = hw_reopen(hdl, s);
                        return err ? err : EAGAIN;
                }

                s->raddr = ((u32_t)hdr[0] << 24) | (hdr[1] << 16) | (hdr[2] << 8) | hdr[3];
                s->rport = raw ? 0 : ((hdr[4] << 8) | hdr[5]);
                s->dg_left = len;
                skip = header;
        }

        u16_t len = min(data->len, s->dg_left);
        u16_t rest = s->dg_left - len;
        bool keep = (data->flags & SOCKIF_RECV__KEEP) != 0;

        int err = read_memory(hdl, s->hw, skip, data->buf, len, keep ? 0 : rest);
        if (!err) {
                s->dg_left = keep ? rest : 0;
                data->count = len;
                data->address = s->raddr;
                data->port = s->rport;
                hdl->stats.rx_packets++;
                hdl->stats.rx_bytes += len;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function receives data.
 * @param  hdl          driver handle
 * @param  s            socket
 * @param  data         buffer
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_recv(W5500_t *hdl, sock_t *s, SOCKIF_data_t *data)
{
        if (s->type != SOCKIF_TYPE__STREAM) {
                return recv_datagram(hdl, s, data);
        }

        if (s->state != SOCKIF_STATE__CONNECTED) {
                return s->error ? s->error : ENOTCONN;
        }

        /* status is read before size: data received before the end of connection are not lost */
        u8_t sr = 0;
        int err = update_connection(hdl, s, &sr);
        if (err) {
                return err;
        }

        if (s->state != SOCKIF_STATE__CONNECTED) {
                return s->error;
        }

        u16_t size = 0;
        err = _w5500_read16(hdl, Sn_RX_RSR, BLK_REG(s->hw), &size);
        if (err) {
                return err;
        }

        if (size == 0) {
                /* connection is finished by remote side, also after end of own sending (FIN_WAIT) */
                bool open = (sr == SOCK_ESTABLISHED) || (s->wr_shut && (sr != SOCK_CLOSE_WAIT));
                return open ? EAGAIN : ENOTCONN;
        }

        u16_t len = min(data->len, size);
        err = read_memory(hdl, s->hw, 0, data->buf, len, 0);
        if (!err) {
                data->count = len;
                hdl->stats.rx_packets++;
                hdl->stats.rx_bytes += len;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function sets address of interface.
 * @param  hdl          driver handle
 * @param  addr         address
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int set_address(W5500_t *hdl, const SOCKIF_address_t *addr)
{
        if (!hdl->run) {
                return ENONET;
        }

        if (hdl->lost) {
                hdl->sm->saved = *addr;
                return ESUCC;
        }

        bool changed = (addr->address != hdl->sm->addr.address);
        if (changed) {
                abort_connections(hdl);
        }

        int err = write_addr(hdl, REG_GAR, BLK_COMMON, addr->gateway);
        if (!err) {
                err = write_addr(hdl, REG_SUBR, BLK_COMMON, addr->mask);
        }
        if (!err) {
                err = write_addr(hdl, REG_SIPR, BLK_COMMON, addr->address);
        }
        if (!err) {
                hdl->sm->addr = *addr;
                listen_refill(hdl);
        }

        /* multicast groups are joined with the new address */
        for (size_t i = 0; !err && changed && (i < HANDLES); i++) {
                sock_t *s = &hdl->sm->sock[i];
                if (s->used && s->group) {
                        err = hw_reopen(hdl, s);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function joins or leaves multicast group. The group is selected when
 *         socket of chip is opened, so it is opened again.
 * @param  hdl          driver handle
 * @param  s            socket
 * @param  group        group
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int set_group(W5500_t *hdl, sock_t *s, const SOCKIF_group_t *group)
{
        if ((s->type != SOCKIF_TYPE__DATAGRAM) || !is_multicast(group->address)) {
                return EINVAL;
        }

        if (group->join && s->group) {
                return (s->group == group->address) ? EADDRINUSE : ENOSPC;
        }

        if (!group->join && (s->group != group->address)) {
                return ENOENT;
        }

        s->group = group->join ? group->address : 0;

        return hw_reopen(hdl, s);
}

//==============================================================================
/**
 * @brief  Function handles requests of opened socket.
 * @param  hdl          driver handle
 * @param  request      request
 * @param  arg          argument
 * @param  s            socket
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int handle_ioctl(W5500_t *hdl, int request, void *arg, sock_t *s)
{
        switch (request) {
        case IOCTL_SOCKIF__CLOSE:
                sock_close(hdl, s);
                return ESUCC;

        case IOCTL_SOCKIF__CONNECT:
                return sock_connect(hdl, s, arg);

        case IOCTL_SOCKIF__LISTEN: {
                if ((s->type != SOCKIF_TYPE__STREAM) || (s->state != SOCKIF_STATE__CLOSED)) {
                        return EINVAL;
                }

                /* interface without address starts listening when it is configured */
                int err = (hdl->run && hdl->sm->addr.address) ? listen_start(hdl, s) : ESUCC;
                if (!err) {
                        s->state = SOCKIF_STATE__LISTENING;
                        s->error = ESUCC;
                }
                return err;
        }

        case IOCTL_SOCKIF__ACCEPT:
                return sock_accept(hdl, s, arg);

        case IOCTL_SOCKIF__SEND:
                return sock_send(hdl, s, arg);

        case IOCTL_SOCKIF__RECV:
                return sock_recv(hdl, s, arg);

        case IOCTL_SOCKIF__SHUTDOWN:
                if (s->state != SOCKIF_STATE__CONNECTED) {
                        return ENOTCONN;
                }
                if (cast(const SOCKIF_shutdown_t *, arg)->how & SOCKIF_SHUTDOWN__WR) {
                        s->wr_shut = true;
                        background(hdl);
                        if (hdl->sm->sem) {
                                sys_semaphore_signal(hdl->sm->sem);
                        }
                }
                return ESUCC;

        case IOCTL_SOCKIF__GET_SOCKET: {
                SOCKIF_socket_t *st = arg;
                u8_t sr;
                if (s->state == SOCKIF_STATE__CONNECTING) {
                        int err = update_connection(hdl, s, &sr);
                        if (err) {
                                return err;
                        }
                }
                st->state = s->state;
                st->error = s->error;
                st->address = s->raddr;
                st->port = s->rport;
                return ESUCC;
        }

        case IOCTL_SOCKIF__SET_KEEPALIVE:
                if (s->type != SOCKIF_TYPE__STREAM) {
                        return EINVAL;
                }
                /* unit of register is 5 s */
                s->keepalive = min((cast(const SOCKIF_keepalive_t *, arg)->period + 4) / 5, UINT8_MAX);
                return (s->hw != NO_HW) ? _w5500_write8(hdl, Sn_KPALVTR, BLK_REG(s->hw), s->keepalive) : ESUCC;

        case IOCTL_SOCKIF__SET_GROUP:
                return set_group(hdl, s, arg);

        default:
                return EBADRQC;
        }
}

#if __ENABLE_IRQ__ > 0
//==============================================================================
/**
 * @brief  INTn pin of the chip (interrupt).
 * @param  line         EXTI line
 * @param  arg          driver handle
 * @return True if higher priority task was woken.
 */
//==============================================================================
static bool irq_handler(u8_t line, void *arg)
{
        UNUSED_ARG1(line);

        W5500_t *hdl = arg;
        bool woken = false;
        sys_semaphore_signal_from_ISR(hdl->sm->sem, &woken);

        return woken;
}
#endif

//==============================================================================
/**
 * @brief  Function waits for events of sockets.
 * @param  hdl          driver handle
 * @param  ev           timeout and events
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int wait_event(W5500_t *hdl, SOCKIF_event_t *ev)
{
        clock_t tref = sys_get_uptime_ms();

        for (;;) {
                int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                struct w5500_sockmode *sm = hdl->sm;
                if (!sm) {
                        sys_mutex_unlock(hdl->mtx);
                        return EPERM;
                }

                bool work = false;
                bool irq = sm->irq;
                bool active = false;

                if (hdl->run && !hdl->lost) {
                        u8_t sir = 0;
                        err = _w5500_read8(hdl, REG_SIR, BLK_COMMON, &sir);

                        for (u8_t n = 0; !err && (n < W5500_CHIP_SOCKETS); n++) {
                                if (sir & (1 << n)) {
                                        err = hw_update(hdl, n);
                                        i8_t owner = sm->hw[n].owner;
                                        if (!err && (owner >= 0) && (sm->sock[owner].type == SOCKIF_TYPE__RAW)) {
                                                answer_echo(hdl, &sm->sock[owner]);
                                        }
                                }
                        }

                        work = !err && background(hdl);

                        /* event during service: there is no next edge of the pin */
                        active = irq && !err && (_GPIO_DDI_get_pin(hdl->conf.irq_port_idx, hdl->conf.irq_pin_idx) == 0);
                }

                ev->events = sm->events;
                sm->events = 0;

                sys_mutex_unlock(hdl->mtx);

                if (err || ev->events) {
                        return err;
                }

                clock_t elapsed = sys_get_uptime_ms() - tref;
                if (elapsed >= ev->timeout_ms) {
                        return ETIME;
                }

                u32_t left = ev->timeout_ms - elapsed;
                if (irq) {
                        if (!active) {
                                sys_semaphore_wait(sm->sem, min(left, work ? WORK_PERIOD_MS : IRQ_GUARD_MS));
                        }
                } else {
                        sys_sleep_ms(min(left, POLL_PERIOD_MS));
                }
        }
}

//==============================================================================
/**
 * @brief  Function configures started chip (called by _w5500_start()).
 * @param  hdl          driver handle
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _w5500_sock_chip_started(W5500_t *hdl)
{
        struct w5500_sockmode *sm = hdl->sm;

        memset(&sm->addr, 0, sizeof(sm->addr));
        memset(sm->hw, 0, sizeof(sm->hw));
        for (size_t i = 0; i < W5500_CHIP_SOCKETS; i++) {
                sm->hw[i].owner = SOCKIF_SOCK_NONE;
        }

        /* INTn pin is active only when it is used, SIR register does not depend on the mask */
        int err = _w5500_write8(hdl, REG_SIMR, BLK_COMMON, hdl->conf.irq_pin_used ? 0xFF : 0);

        /* datagram sockets are used after restart of interface */
        for (size_t i = 0; !err && (i < HANDLES); i++) {
                sock_t *s = &sm->sock[i];
                if (s->used && (s->type != SOCKIF_TYPE__STREAM)) {
                        int n = hw_find(hdl, true);
                        err = (n < 0) ? EUSERS : hw_open(hdl, n, s);
                        if (!err) {
                                s->hw = n;
                                s->dg_left = 0;
                        }
                }
        }

        if (!err && hdl->conf.irq_pin_used && !sm->irq) {
#if __ENABLE_IRQ__ > 0
                if (!sm->sem) {
                        err = sys_semaphore_create(1, 0, &sm->sem);
                }
                if (!err) {
                        err = _IRQ_DDI_attach(hdl->conf.irq_pin_idx, hdl->conf.irq_port_idx,
                                IRQ_CONFIG__TRIGGER_ON_FALLING_EDGE, irq_handler, hdl);
                        sm->irq = !err;
                        sm->irq_line = hdl->conf.irq_pin_idx;
                }
#else
                dev_dbg(hdl, "IRQ driver is not in the kernel");
                err = ENOTSUP;
#endif
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function releases line of INTn pin.
 * @param  hdl          driver handle
 */
//==============================================================================
static void irq_detach(W5500_t *hdl)
{
#if __ENABLE_IRQ__ > 0
        if (hdl->sm->irq) {
                _IRQ_DDI_detach(hdl->sm->irq_line);
                hdl->sm->irq = false;
        }
#else
        UNUSED_ARG1(hdl);
#endif
}

//==============================================================================
/**
 * @brief  Function releases memory of the socket mode.
 * @param  hdl          driver handle
 */
//==============================================================================
static void sockmode_free(W5500_t *hdl)
{
        irq_detach(hdl);

        if (hdl->sm->sem) {
                sys_semaphore_destroy(hdl->sm->sem);
        }

        sys_free(cast(void **, &hdl->sm));
}

//==============================================================================
/**
 * @brief  Function handles stop of chip (called by _w5500_stop()).
 * @param  hdl          driver handle
 */
//==============================================================================
void _w5500_sock_chip_stopped(W5500_t *hdl)
{
        irq_detach(hdl);
        abort_connections(hdl);

        for (size_t i = 0; i < HANDLES; i++) {
                hdl->sm->sock[i].hw = NO_HW;
        }
        memset(&hdl->sm->addr, 0, sizeof(hdl->sm->addr));
}

//==============================================================================
/**
 * @brief  Function is called when the chip was reset unexpectedly. Address is
 *         kept until the chip is configured again.
 * @param  hdl          driver handle
 */
//==============================================================================
void _w5500_sock_chip_lost(W5500_t *hdl)
{
        hdl->sm->saved = hdl->sm->addr;
        _w5500_sock_chip_stopped(hdl);
}

//==============================================================================
/**
 * @brief  Function is called when the chip is configured after unexpected reset.
 * @param  hdl          driver handle
 */
//==============================================================================
void _w5500_sock_chip_restored(W5500_t *hdl)
{
        SOCKIF_address_t addr = hdl->sm->saved;
        set_address(hdl, &addr);
}

//==============================================================================
/**
 * @brief  Function starts the socket mode.
 * @param  hdl          driver handle (locked)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sockmode_start(W5500_t *hdl)
{
        if (hdl->sm) {
                return EBUSY;
        }

        int err = sys_zalloc(sizeof(*hdl->sm), cast(void **, &hdl->sm));
        if (!err) {
                for (size_t i = 0; i < HANDLES; i++) {
                        hdl->sm->sock[i].hw = NO_HW;
                }

                if (hdl->run && !hdl->lost) {
                        /* change from Ethernet frames without reset: link is not broken */
                        err = _w5500_socket_cmd(hdl, 0, Sn_CR_CLOSE);
                        if (!err) {
                                err = _w5500_set_memory(hdl);
                        }
                        if (!err) {
                                err = _w5500_sock_chip_started(hdl);
                        }
                        if (err) {
                                _w5500_stop(hdl);
                        }
                } else {
                        _w5500_stop(hdl);
                        err = _w5500_start(hdl);
                }

                if (err) {
                        sockmode_free(hdl);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function finishes the socket mode.
 * @param  hdl          driver handle (locked)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sockmode_stop(W5500_t *hdl)
{
        int err = _w5500_stop(hdl);
        if (!err) {
                sockmode_free(hdl);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function handles requests of SOCKIF class (driver is locked).
 * @param  hdl          driver handle
 * @param  request      request
 * @param  arg          argument
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int class_ioctl(W5500_t *hdl, int request, void *arg)
{
        i8_t sock;

        if (request == IOCTL_SOCKIF__START) {
                return sockmode_start(hdl);
        }

        if (request == IOCTL_SOCKIF__GET_INFO) {
                SOCKIF_info_t *info = arg;
                info->sockets = chip_sockets(hdl);
                info->flags = SOCKIF_FLAG__RAW | SOCKIF_FLAG__MULTICAST;
                info->max_dgram = MAX_DGRAM;
                info->rx_bufsize = _w5500_sock_memory(hdl, 0) * 1024;
                return ESUCC;
        }

        if (!hdl->sm) {
                return EPERM;
        }

        switch (request) {
        case IOCTL_SOCKIF__STOP:
                return sockmode_stop(hdl);

        case IOCTL_SOCKIF__SET_ADDRESS:
                return set_address(hdl, arg);

        case IOCTL_SOCKIF__GET_ADDRESS:
                *cast(SOCKIF_address_t *, arg) = hdl->sm->addr;
                return ESUCC;

        case IOCTL_SOCKIF__DHCP:
        case IOCTL_SOCKIF__RESOLVE:
                return ENOTSUP; // done by the stack

        case IOCTL_SOCKIF__RESERVE:
                hdl->sm->reserved = *cast(const u8_t *, arg);
                return ESUCC;

        case IOCTL_SOCKIF__OPEN:
                return sock_open(hdl, arg);

        case IOCTL_SOCKIF__CLOSE:
        case IOCTL_SOCKIF__LISTEN:
                sock = *cast(const i8_t *, arg);
                break;

        case IOCTL_SOCKIF__CONNECT:
                sock = cast(const SOCKIF_peer_t *, arg)->sock;
                break;

        case IOCTL_SOCKIF__ACCEPT:
                sock = cast(const SOCKIF_accept_t *, arg)->sock;
                break;

        case IOCTL_SOCKIF__SEND:
        case IOCTL_SOCKIF__RECV:
                sock = cast(const SOCKIF_data_t *, arg)->sock;
                break;

        case IOCTL_SOCKIF__SHUTDOWN:
                sock = cast(const SOCKIF_shutdown_t *, arg)->sock;
                break;

        case IOCTL_SOCKIF__GET_SOCKET:
                sock = cast(const SOCKIF_socket_t *, arg)->sock;
                break;

        case IOCTL_SOCKIF__SET_KEEPALIVE:
                sock = cast(const SOCKIF_keepalive_t *, arg)->sock;
                break;

        case IOCTL_SOCKIF__SET_GROUP:
                sock = cast(const SOCKIF_group_t *, arg)->sock;
                break;

        default:
                return EBADRQC;
        }

        if ((sock < 0) || (sock >= HANDLES) || !hdl->sm->sock[sock].used) {
                return EBADF;
        }

        return handle_ioctl(hdl, request, arg, &hdl->sm->sock[sock]);
}

//==============================================================================
/**
 * @brief  Function handles requests of SOCKIF class.
 * @param  hdl          driver handle
 * @param  request      request
 * @param  arg          argument
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _w5500_sock_ioctl(W5500_t *hdl, int request, void *arg)
{
        if (request == IOCTL_SOCKIF__WAIT_EVENT) {
                return wait_event(hdl, arg); // driver is not locked when thread waits
        }

        int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
        if (!err) {
                err = class_ioctl(hdl, request, arg);
                sys_mutex_unlock(hdl->mtx);
        }

        return err;
}

#endif /* W5500_SOCKET_MODE */

/*==============================================================================
  End of file
==============================================================================*/
