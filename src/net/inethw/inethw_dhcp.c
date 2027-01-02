/*==============================================================================
File     inethw_dhcp.c

Author   Daniel Zorychta

Brief    DHCP client of TCP/IP stack based on hardware sockets.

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
 * The client is a state machine executed by the interface thread (interface is
 * locked). Socket and buffer are allocated only when messages are exchanged. If
 * the device has own client then it is only started and its address is read.
 */

/*==============================================================================
  Include files
==============================================================================*/
#include "inethw.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define SERVER_PORT 67
#define CLIENT_PORT 68

#define BUF_SIZE       548 /* minimal size supported by client: IP packet of 576 bytes */
#define MIN_MSG_SIZE   300
#define TIMEOUT_MIN_MS 2000
#define TIMEOUT_MAX_MS 32000
#define RENEW_RETRY_MS 60000
#define LEASE_MAX_S    (20UL * 24 * 3600) /* longer lease is renewed earlier (range of time in ms) */

/* message fields */
#define MSG_OP      0
#define MSG_HTYPE   1
#define MSG_HLEN    2
#define MSG_XID     4
#define MSG_FLAGS   10
#define MSG_CIADDR  12
#define MSG_YIADDR  16
#define MSG_CHADDR  28
#define MSG_MAGIC   236
#define MSG_OPTIONS 240

#define MAGIC          0x63825363
#define FLAG_BROADCAST 0x8000

/* options */
#define OPT_PAD      0
#define OPT_MASK     1
#define OPT_ROUTER   3
#define OPT_DNS      6
#define OPT_HOSTNAME 12
#define OPT_ADDRESS  50
#define OPT_LEASE    51
#define OPT_TYPE     53
#define OPT_SERVER   54
#define OPT_PARAMS   55
#define OPT_MAX_SIZE 57
#define OPT_T1       58
#define OPT_T2       59
#define OPT_END      255

/* message types */
#define TYPE_DISCOVER 1
#define TYPE_OFFER    2
#define TYPE_REQUEST  3
#define TYPE_ACK      5
#define TYPE_NAK      6

/*==============================================================================
  Local object types
==============================================================================*/
struct inethw_dhcp_io {
        INET_socket_t sock;
        u8_t buf[BUF_SIZE];
};

/*==============================================================================
  Function definitions
==============================================================================*/
#if __NETWORK_INETHW_DHCP__ > 0
//==============================================================================
/**
 * @brief  Function releases socket and buffer.
 * @param  inet         interface
 */
//==============================================================================
static void io_close(inethw_t *inet)
{
        if (inet->dhcp.io) {
                INET_socket_destroy(inet, &inet->dhcp.io->sock);
                _inethw_free(cast(void **, &inet->dhcp.io));
        }
}

//==============================================================================
/**
 * @brief  Function allocates socket and buffer.
 * @param  inet         interface
 * @return One of @ref errno value.
 */
//==============================================================================
static int io_open(inethw_t *inet)
{
        if (inet->dhcp.io) {
                return ESUCC;
        }

        int err = _inethw_zalloc(sizeof(*inet->dhcp.io), cast(void **, &inet->dhcp.io));
        if (err) {
                return err;
        }

        INET_socket_t *sock = &inet->dhcp.io->sock;

        err = INET_socket_create(inet, NETM_SOCKET_TYPE__DATAGRAM, 0, sock);
        if (err) {
                _inethw_free(cast(void **, &inet->dhcp.io));
                return err;
        }

        sock->reserved = true;
        sock->recv_timeout = 0;
        sock->send_timeout = 0;

        NETM_INET_sockaddr_t addr = {.addr = NETM_INET_IPv4_ANY, .port = CLIENT_PORT};
        err = INET_socket_bind(inet, sock, &addr, sizeof(addr));
        if (err) {
                io_close(inet);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function adds 32-bit option to message.
 * @param  p            position in message
 * @param  opt          option
 * @param  val          value
 * @return Position after option.
 */
//==============================================================================
static u8_t *put_option(u8_t *p, u8_t opt, u32_t val)
{
        *p++ = opt;
        *p++ = 4;
        _inethw_put32(p, val);

        return p + 4;
}

//==============================================================================
/**
 * @brief  Function sends message, timeout of response is started.
 * @param  inet         interface
 * @param  type         message type
 */
//==============================================================================
static void send_message(inethw_t *inet, u8_t type)
{
        static const u8_t PARAMS[] = {OPT_MASK, OPT_ROUTER, OPT_DNS, OPT_LEASE, OPT_T1, OPT_T2};

        inethw_dhcp_t *dhcp = &inet->dhcp;

        dhcp->tref = sys_get_uptime_ms();

        int err = io_open(inet);
        if (err) {
                _inethw_dbg("DHCP: socket error %d", err);
                return; // tried again after timeout
        }

        u8_t *msg = dhcp->io->buf;
        memset(msg, 0, BUF_SIZE);

        msg[MSG_OP] = 1;
        msg[MSG_HTYPE] = 1;
        msg[MSG_HLEN] = sizeof(inet->MAC);
        _inethw_put32(msg + MSG_XID, dhcp->xid);
        _inethw_put32(msg + MSG_CIADDR, inet->addr.address);
        memcpy(msg + MSG_CHADDR, inet->MAC, sizeof(inet->MAC));
        _inethw_put32(msg + MSG_MAGIC, MAGIC);

        if (inet->addr.address == 0) {
                // device without address does not receive unicast packets
                _inethw_put16(msg + MSG_FLAGS, FLAG_BROADCAST);
        }

        u8_t *p = msg + MSG_OPTIONS;
        *p++ = OPT_TYPE;
        *p++ = 1;
        *p++ = type;

        if (dhcp->state == INETHW_DHCP__REQUESTING) {
                p = put_option(p, OPT_ADDRESS, dhcp->offered);
                p = put_option(p, OPT_SERVER, dhcp->server);
        }

        *p++ = OPT_MAX_SIZE;
        *p++ = 2;
        _inethw_put16(p, BUF_SIZE + 28);
        p += 2;

        size_t len = min(strlen(__OS_HOSTNAME__), 63U);
        if (len > 0) {
                *p++ = OPT_HOSTNAME;
                *p++ = len;
                memcpy(p, __OS_HOSTNAME__, len);
                p += len;
        }

        *p++ = OPT_PARAMS;
        *p++ = sizeof(PARAMS);
        memcpy(p, PARAMS, sizeof(PARAMS));
        p += sizeof(PARAMS);
        *p++ = OPT_END;

        // the lease is renewed by its server, by any server when it does not respond (rebinding)
        bool unicast = (dhcp->state == INETHW_DHCP__RENEWING) and not sys_is_time_expired(dhcp->tlease, dhcp->t2);

        NETM_INET_sockaddr_t to = {.addr = NETM_INET_IPv4_BROADCAST, .port = SERVER_PORT};
        if (unicast) {
                to.addr = dhcp->server;
        }

        size_t sent;
        err = INET_socket_sendto(inet, &dhcp->io->sock, msg, max(p - msg, MIN_MSG_SIZE), NETM_FLAGS__NONE, &to,
                sizeof(to), &sent);
        if (err) {
                _inethw_dbg("DHCP: send error %d", err);
        }
}

//==============================================================================
/**
 * @brief  Function starts looking for server.
 * @param  inet         interface
 */
//==============================================================================
static void discover(inethw_t *inet)
{
        if (inet->addr.address) {
                SOCKIF_address_t addr = {0};
                _inethw_set_address(inet, &addr);
        }

        inet->dhcp.state = INETHW_DHCP__SELECTING;
        inet->dhcp.xid = _inethw_rand(inet);
        inet->dhcp.timeout = TIMEOUT_MIN_MS;
        send_message(inet, TYPE_DISCOVER);
}

//==============================================================================
/**
 * @brief  Function applies parameters of lease.
 * @param  inet         interface
 * @param  addr         address
 * @param  lease        lease time [s] (0: not given)
 * @param  t1           renew time [s] (0: not given)
 * @param  t2           rebind time [s] (0: not given)
 */
//==============================================================================
static void bound(inethw_t *inet, const SOCKIF_address_t *addr, u32_t lease, u32_t t1, u32_t t2)
{
        inethw_dhcp_t *dhcp = &inet->dhcp;

        lease = (lease == 0) ? LEASE_MAX_S : min(lease, LEASE_MAX_S);
        if ((t2 == 0) or (t2 >= lease)) {
                t2 = lease / 8 * 7;
        }
        if ((t1 == 0) or (t1 >= t2)) {
                t1 = lease / 2;
        }

        dhcp->lease = lease * 1000;
        dhcp->t1 = t1 * 1000;
        dhcp->t2 = t2 * 1000;
        dhcp->tlease = sys_get_uptime_ms();
        dhcp->state = INETHW_DHCP__BOUND;

        io_close(inet);

        if (memcmp(addr, &inet->addr, sizeof(*addr)) != 0) {
                _inethw_set_address(inet, addr);
        }
}

//==============================================================================
/**
 * @brief  Function handles received message.
 * @param  inet         interface
 * @param  len          size of message
 */
//==============================================================================
static void handle_message(inethw_t *inet, size_t len)
{
        inethw_dhcp_t *dhcp = &inet->dhcp;
        const u8_t *msg = dhcp->io->buf;

        if ((len < MSG_OPTIONS) or (msg[MSG_OP] != 2) or (_inethw_get32(msg + MSG_XID) != dhcp->xid) or
                (_inethw_get32(msg + MSG_MAGIC) != MAGIC) or
                (memcmp(msg + MSG_CHADDR, inet->MAC, sizeof(inet->MAC)) != 0)) {
                return;
        }

        SOCKIF_address_t addr = {.address = _inethw_get32(msg + MSG_YIADDR)};
        u32_t server = 0, lease = 0, t1 = 0, t2 = 0;
        u32_t dns[INETHW_DNS_SERVERS] = {0};
        u8_t type = 0;

        for (size_t i = MSG_OPTIONS; (i < len) and (msg[i] != OPT_END);) {
                u8_t opt = msg[i];
                if (opt == OPT_PAD) {
                        i++;
                        continue;
                }

                if ((i + 2 > len) or (i + 2 + msg[i + 1] > len)) {
                        break;
                }

                size_t size = msg[i + 1];
                const u8_t *data = msg + i + 2;
                u32_t val = (size >= 4) ? _inethw_get32(data) : 0;
                i += 2 + size;

                switch (opt) {
                case OPT_TYPE:
                        type = (size > 0) ? data[0] : 0;
                        break;
                case OPT_SERVER:
                        server = val;
                        break;
                case OPT_MASK:
                        addr.mask = val;
                        break;
                case OPT_ROUTER:
                        addr.gateway = val;
                        break;
                case OPT_LEASE:
                        lease = val;
                        break;
                case OPT_T1:
                        t1 = val;
                        break;
                case OPT_T2:
                        t2 = val;
                        break;
                case OPT_DNS:
                        for (size_t n = 0; (n < INETHW_DNS_SERVERS) and ((n + 1) * 4 <= size); n++) {
                                dns[n] = _inethw_get32(data + n * 4);
                        }
                        break;
                default:
                        break;
                }
        }

        if ((type == TYPE_OFFER) and (dhcp->state == INETHW_DHCP__SELECTING) and addr.address and server) {
                dhcp->offered = addr.address;
                dhcp->server = server;
                dhcp->state = INETHW_DHCP__REQUESTING;
                dhcp->timeout = TIMEOUT_MIN_MS;
                send_message(inet, TYPE_REQUEST);

        } else if ((dhcp->state == INETHW_DHCP__REQUESTING) or (dhcp->state == INETHW_DHCP__RENEWING)) {
                if ((type == TYPE_ACK) and addr.address) {
                        if (server) {
                                dhcp->server = server;
                        }
                        memcpy(inet->dns, dns, sizeof(inet->dns));
                        bound(inet, &addr, lease, t1, t2);

                } else if (type == TYPE_NAK) {
                        printk("INET: DHCP address rejected by server");
                        discover(inet);
                }
        }
}

//==============================================================================
/**
 * @brief  Function executes client of stack.
 * @param  inet         interface
 */
//==============================================================================
static void client_poll(inethw_t *inet)
{
        inethw_dhcp_t *dhcp = &inet->dhcp;

        while (dhcp->io) {
                NETM_INET_sockaddr_t from;
                size_t len = 0;
                if (INET_socket_recvfrom(inet, &dhcp->io->sock, dhcp->io->buf, BUF_SIZE, NETM_FLAGS__NONE, &from,
                            sizeof(from), &len) != ESUCC) {
                        break;
                }
                handle_message(inet, len);
        }

        bool timeout = sys_is_time_expired(dhcp->tref, dhcp->timeout);

        switch (dhcp->state) {
        case INETHW_DHCP__SELECTING:
                if (dhcp->timeout == 0) {
                        discover(inet); // the first message (link is connected)
                } else if (timeout) {
                        dhcp->timeout = min(dhcp->timeout * 2, TIMEOUT_MAX_MS);
                        send_message(inet, TYPE_DISCOVER);
                }
                break;

        case INETHW_DHCP__REQUESTING:
                if (timeout) {
                        if (dhcp->timeout < TIMEOUT_MIN_MS * 4) {
                                dhcp->timeout *= 2;
                                send_message(inet, TYPE_REQUEST);
                        } else {
                                discover(inet);
                        }
                }
                break;

        case INETHW_DHCP__BOUND:
                if (sys_is_time_expired(dhcp->tlease, dhcp->t1)) {
                        _inethw_dhcp_renew(inet);
                }
                break;

        case INETHW_DHCP__RENEWING:
                if (sys_is_time_expired(dhcp->tlease, dhcp->lease)) {
                        printk("INET: DHCP lease expired");
                        discover(inet);
                } else if (dhcp->io and sys_is_time_expired(dhcp->tref, TIMEOUT_MIN_MS * 2)) {
                        io_close(inet); // socket is free until the next try
                } else if (timeout) {
                        send_message(inet, TYPE_REQUEST);
                }
                break;

        default:
                break;
        }
}
#endif

//==============================================================================
/**
 * @brief  Function starts DHCP client (interface is locked).
 * @param  inet         interface
 * @return One of @ref errno value.
 */
//==============================================================================
int _inethw_dhcp_start(inethw_t *inet)
{
        memset(inet->dns, 0, sizeof(inet->dns));

        if (inet->info.flags & SOCKIF_FLAG__DHCP) {
                bool on = true;
                int err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__DHCP, &on);
                if (!err) {
                        inet->dhcp.state = INETHW_DHCP__DEVICE;
                }
                return err;
        }

#if __NETWORK_INETHW_DHCP__ > 0
        u8_t reserved = 1;
        int err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__RESERVE, &reserved);
        if (!err) {
                inet->dhcp.timeout = 0;
                inet->dhcp.state = INETHW_DHCP__SELECTING;
        }
        return err;
#else
        return ENOTSUP;
#endif
}

//==============================================================================
/**
 * @brief  Function stops DHCP client (interface is locked).
 * @param  inet         interface
 */
//==============================================================================
void _inethw_dhcp_stop(inethw_t *inet)
{
        if (inet->dhcp.state == INETHW_DHCP__DEVICE) {
                bool on = false;
                sys_ioctl(inet->if_file, IOCTL_SOCKIF__DHCP, &on);
        }

#if __NETWORK_INETHW_DHCP__ > 0
        io_close(inet);

        u8_t reserved = 0;
        sys_ioctl(inet->if_file, IOCTL_SOCKIF__RESERVE, &reserved);
#endif

        inet->dhcp.state = INETHW_DHCP__OFF;
}

//==============================================================================
/**
 * @brief  Function renews lease (interface is locked).
 * @param  inet         interface
 * @return One of @ref errno value.
 */
//==============================================================================
int _inethw_dhcp_renew(inethw_t *inet)
{
#if __NETWORK_INETHW_DHCP__ > 0
        if (inet->dhcp.state == INETHW_DHCP__BOUND) {
                inet->dhcp.state = INETHW_DHCP__RENEWING;
                inet->dhcp.xid = _inethw_rand(inet);
                inet->dhcp.timeout = min(RENEW_RETRY_MS, max(inet->dhcp.lease / 16, TIMEOUT_MIN_MS));
                send_message(inet, TYPE_REQUEST);
        }
#endif

        return (inet->dhcp.state == INETHW_DHCP__OFF) ? ENONET : ESUCC;
}

//==============================================================================
/**
 * @brief  Function executes DHCP client (interface is locked, link is
 *         connected).
 * @param  inet         interface
 */
//==============================================================================
void _inethw_dhcp_poll(inethw_t *inet)
{
        if (inet->dhcp.state == INETHW_DHCP__DEVICE) {
                sys_ioctl(inet->if_file, IOCTL_SOCKIF__GET_ADDRESS, &inet->addr);
                return;
        }

#if __NETWORK_INETHW_DHCP__ > 0
        if (inet->dhcp.state != INETHW_DHCP__OFF) {
                client_poll(inet);
        }
#endif
}

/*==============================================================================
  End of file
==============================================================================*/
