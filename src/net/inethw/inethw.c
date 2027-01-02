/*==============================================================================
File     inethw.c

Author   Daniel Zorychta

Brief    TCP/IP stack (INET family) based on hardware sockets of network device.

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
 * The stack is an implementation of the INET family (functions INET_* called
 * by netm.c) for devices with own TCP/IP stack (drivers of class
 * drivers/class/sockif.h, e.g. W5500). It is built instead of lwIP (net/inet)
 * when __ENABLE_TCPIP_HW_SOCKETS__ is set, applications use the same API.
 *
 * Data are not buffered by the stack: they are transferred by the driver
 * directly between buffer of application and memory of the device. All requests
 * of drivers are non-blocking, threads of applications wait for the event flag
 * of the socket, which is set by the interface thread (network_interface_thread)
 * when the driver reports event.
 *
 * Socket of the device is allocated when it is needed (bind of datagram socket,
 * connect, listen, the first datagram), not by socket_open().
 */

/*==============================================================================
  Include files
==============================================================================*/
#include "inethw.h"
#include "cpuctl.h"
#include "kernel/process.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define SOCK_EVENT_RX (1 << 0)
#define SOCK_EVENT_TX (1 << 1)

#define LINK_POLL_TIME      250
#define GUARD_TIME          1000 /* driver is asked again also without event */
#define THREAD_EXIT_TIMEOUT 5000
#define DHCP_TIMEOUT        5000

#define PORT_DYNAMIC_FIRST 49152

#define INTERFACE_MTU 1500

#define KEEPALIVE_DEFAULT_S 7200

#define IP_HEADER 20

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int network_interface_thread(void *arg);

/*==============================================================================
  Local objects
==============================================================================*/
static const _thread_attr_t if_thread_attr = {
        .priority = _PRIORITY_NORMAL,
        .stack_size = _STACK_SIZE_1K,
        .detached = true,
};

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
 * @brief  Function returns pseudo-random number (ports, transaction IDs).
 * @param  inet         interface
 * @return Number.
 */
//==============================================================================
u32_t _inethw_rand(inethw_t *inet)
{
        u32_t x = inet->seed ^ (sys_get_uptime_ms() * 2654435761U);

        for (size_t i = 0; i < sizeof(inet->MAC); i++) {
                x = (x ^ inet->MAC[i]) * 16777619U;
        }

        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        inet->seed = x + 1;

        return x;
}

//==============================================================================
/**
 * @brief  Function converts errors of drivers to errors reported by lwIP
 *         stack, so programs work in the same way with both stacks.
 * @param  err          error of driver
 * @return One of @ref errno value.
 */
//==============================================================================
static int conv_errno(int err)
{
        switch (err) {
        case ENOTCONN:
        case ETIME:
                return ECONNABORTED;

        case ECONNREFUSED:
                return ECONNRESET;

        case ENONET:
                return ENXIO;

        default:
                return err;
        }
}

//==============================================================================
/**
 * @brief  Function wakes threads that wait on socket.
 * @param  sock         socket
 */
//==============================================================================
static void sock_wake(INET_socket_t *sock)
{
        sys_flag_set(sock->event, SOCK_EVENT_RX | SOCK_EVENT_TX);
}

//==============================================================================
/**
 * @brief  Function starts operation on socket (socket object is not released
 *         until sock_op_end()).
 * @param  sock         socket
 * @return True if operation can be started, false if socket is closing.
 */
//==============================================================================
static bool sock_op_begin(INET_socket_t *sock)
{
        sys_critical_section_begin();
        bool ok = not sock->closing;
        if (ok) {
                sock->active++;
        }
        sys_critical_section_end();

        return ok;
}

//==============================================================================
/**
 * @brief  Function finishes operation started by sock_op_begin().
 * @param  sock         socket
 */
//==============================================================================
static void sock_op_end(INET_socket_t *sock)
{
        sys_critical_section_begin();
        sock->active--;
        sys_critical_section_end();
}

//==============================================================================
/**
 * @brief  Function waits for event of socket.
 * @param  sock         socket
 * @param  event        SOCK_EVENT_RX or SOCK_EVENT_TX
 * @param  tref         start time of operation
 * @param  timeout      timeout of operation (_WAIT_FOREVER_MS is infinite)
 * @return ESUCC if operation should be tried again, ETIME if timeout expired,
 *         ECONNABORTED if socket is closing, ECANCELED if process is killed.
 */
//==============================================================================
static int sock_wait(INET_socket_t *sock, u32_t event, clock_t tref, u32_t timeout)
{
        if (_process_is_kill_requested()) {
                return ECANCELED;
        }

        if (sock->closing) {
                return ECONNABORTED;
        }

        u32_t wait = GUARD_TIME;

        if (timeout < _WAIT_FOREVER_MS) {
                clock_t elapsed = sys_get_uptime_ms() - tref;
                if (elapsed >= timeout) {
                        return ETIME;
                }

                wait = min(wait, timeout - elapsed);
        }

        int err = sys_flag_wait(sock->event, event, wait);

        return (err == ETIME) ? ESUCC : err;
}

//==============================================================================
/**
 * @brief  Function initializes socket object and adds it to the interface.
 * @param  inet         interface
 * @param  sock         socket (zeroed)
 * @param  type         socket type
 * @param  drv_sock     socket of driver (SOCKIF_SOCK_NONE: not opened)
 * @return One of @ref errno value.
 */
//==============================================================================
static int sock_init(inethw_t *inet, INET_socket_t *sock, u8_t type, i8_t drv_sock)
{
        int err = sys_flag_create(&sock->event);
        if (err) {
                return err;
        }

        sock->type = type;
        sock->sock = drv_sock;
        sock->recv_timeout = _WAIT_FOREVER_MS;
        sock->send_timeout = _WAIT_FOREVER_MS;
        sock->keep_idle = KEEPALIVE_DEFAULT_S;

        err = sys_mutex_lock(inet->access, _WAIT_FOREVER_MS);
        if (!err) {
                sock->next = inet->sockets;
                inet->sockets = sock;
                sys_mutex_unlock(inet->access);
        } else {
                sys_flag_destroy(sock->event);
                sock->event = NULL;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function checks if local port is used (interface must be locked).
 *         Accepted connections have port of listening socket and are skipped.
 * @param  inet         interface
 * @param  sock         socket that will use the port
 * @param  port         port
 * @return True if port is used.
 */
//==============================================================================
static bool is_port_used(inethw_t *inet, const INET_socket_t *sock, u16_t port)
{
        for (INET_socket_t *s = inet->sockets; s; s = s->next) {
                if ((s != sock) && (s->type == sock->type) && (s->port == port)) {
                        return true;
                }
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function selects local port of socket (interface must be locked).
 * @param  inet         interface
 * @param  sock         socket
 */
//==============================================================================
static void select_port(inethw_t *inet, INET_socket_t *sock)
{
        if (sock->type == NETM_SOCKET_TYPE__RAW) {
                return;
        }

        while (sock->port == 0) {
                u16_t port = PORT_DYNAMIC_FIRST | (_inethw_rand(inet) & 0x3FFF);
                if (not is_port_used(inet, sock, port)) {
                        sock->port = port;
                }
        }
}

//==============================================================================
/**
 * @brief  Function sets keep alive period of opened stream socket.
 * @param  inet         interface
 * @param  sock         socket
 * @return One of @ref errno value.
 */
//==============================================================================
static int set_keepalive(inethw_t *inet, INET_socket_t *sock)
{
        SOCKIF_keepalive_t ka = {.sock = sock->sock, .period = sock->keepalive ? sock->keep_idle : 0};
        return sys_ioctl(inet->if_file, IOCTL_SOCKIF__SET_KEEPALIVE, &ka);
}

//==============================================================================
/**
 * @brief  Function opens socket of driver if it is not opened.
 * @param  inet         interface
 * @param  sock         socket
 * @return One of @ref errno value.
 */
//==============================================================================
static int drv_open(inethw_t *inet, INET_socket_t *sock)
{
        int err = sys_mutex_lock(inet->access, _WAIT_FOREVER_MS);
        if (err) {
                return err;
        }

        if (sock->sock < 0) {
                select_port(inet, sock);

                static const u8_t TYPE[] = {
                        [NETM_SOCKET_TYPE__RAW] = SOCKIF_TYPE__RAW,
                        [NETM_SOCKET_TYPE__DATAGRAM] = SOCKIF_TYPE__DATAGRAM,
                        [NETM_SOCKET_TYPE__STREAM] = SOCKIF_TYPE__STREAM,
                };

                SOCKIF_open_t open = {
                        .type = TYPE[sock->type],
                        .port = sock->port,
                        .protocol = sock->protocol,
                        .flags = sock->reserved ? SOCKIF_OPEN__RESERVED : 0,
                        .sock = SOCKIF_SOCK_NONE,
                };

                err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__OPEN, &open);
                if (!err) {
                        sock->sock = open.sock;

                        if (sock->keepalive) {
                                set_keepalive(inet, sock);
                        }
                }
        }

        sys_mutex_unlock(inet->access);

        return conv_errno(err);
}

//==============================================================================
/**
 * @brief  Function closes socket of driver.
 * @param  inet         interface
 * @param  sock         socket
 */
//==============================================================================
static void drv_close(inethw_t *inet, INET_socket_t *sock)
{
        i8_t s = SOCKIF_SOCK_NONE;

        if (sys_mutex_lock(inet->access, _WAIT_FOREVER_MS) == ESUCC) {
                s = sock->sock;
                sock->sock = SOCKIF_SOCK_NONE;
                sys_mutex_unlock(inet->access);
        }

        if (s >= 0) {
                sys_ioctl(inet->if_file, IOCTL_SOCKIF__CLOSE, &s);
        }
}

//==============================================================================
/**
 * @brief  Function checks if address is loopback address.
 * @param  addr         address
 * @return True if loopback.
 */
//==============================================================================
static bool is_loopback(NETM_INET_IPv4_t addr)
{
        return NETM_INET_IPv4_a(addr) == 127;
}

//==============================================================================
/**
 * @brief  Function checks if destination address can be used.
 * @param  inet         interface
 * @param  addr         address
 * @return ESUCC, otherwise ENXIO (no route).
 */
//==============================================================================
static int check_route(inethw_t *inet, NETM_INET_IPv4_t addr)
{
        if (is_loopback(addr) or (addr == inet->addr.address)) {
                return ((addr != NETM_INET_IPv4_ANY) and (inet->info.flags & SOCKIF_FLAG__LOOPBACK)) ? ESUCC : ENXIO;
        }

        if ((inet->addr.address == NETM_INET_IPv4_ANY) and (addr != cast(NETM_INET_IPv4_t, NETM_INET_IPv4_BROADCAST))) {
                return ENXIO;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function sets address of interface.
 * @param  inet         interface
 * @param  addr         address
 * @return One of @ref errno value.
 */
//==============================================================================
int _inethw_set_address(inethw_t *inet, const SOCKIF_address_t *addr)
{
        int err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__SET_ADDRESS, addr);
        if (!err) {
                inet->addr = *addr;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function loads list of DNS servers.
 * @param  inet         interface
 */
//==============================================================================
static void load_dns_file(inethw_t *inet)
{
        memset(inet->dns, 0, sizeof(inet->dns));

#if __NETWORK_INETHW_DNS__ > 0
        if (isstrempty(__NETWORK_INETHW_DNS_LIST_PATH__)) {
                return;
        }

        kfile_t *file;
        if (sys_fopen(__NETWORK_INETHW_DNS_LIST_PATH__, O_RDONLY, 0, &file) != ESUCC) {
                printk("INET: no such DNS file: '%s'", __NETWORK_INETHW_DNS_LIST_PATH__);
                return;
        }

        char buf[64];
        size_t len = 0;

        if (sys_fread(buf, sizeof(buf) - 1, &len, file) == ESUCC) {
                buf[len] = '\0';

                const char *line = buf;
                size_t n = 0;

                while (line and (n < INETHW_DNS_SERVERS)) {
                        uint a, b, c, d;
                        if (sys_sscanf(line, "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
                                inet->dns[n++] = NETM_INET_IPv4(a, b, c, d);
                        }

                        line = strchr(line, '\n');
                        line = line ? (line + 1) : NULL;
                }
        }

        sys_fclose(file);
#endif
}

//==============================================================================
/**
 * @brief  Function updates state of link.
 * @param  inet         interface
 */
//==============================================================================
static void update_link(inethw_t *inet)
{
        ETHIF_status_t status;
        bool link = (sys_ioctl(inet->if_file, IOCTL_ETHIF__GET_STATUS, &status) == ESUCC) and
                (status.link_status == ETHIF_LINK_STATUS__CONNECTED);

        if (link) {
                memcpy(inet->MAC, status.MAC, sizeof(inet->MAC));
        }

        if (link != inet->link) {
                inet->link = link;
                printk("INET: Link %s", link ? "connected" : "disconnected");
        }
}

//==============================================================================
/**
 * @brief  Network interface thread: reports events of driver to sockets,
 *         monitors link and serves DHCP client.
 * @param  arg          interface
 * @return Always 0.
 */
//==============================================================================
static int network_interface_thread(void *arg)
{
        inethw_t *inet = arg;

        clock_t tlink = sys_get_uptime_ms() - LINK_POLL_TIME;

        while (inet->thread_run) {
                SOCKIF_event_t ev = {.timeout_ms = LINK_POLL_TIME, .events = 0};

                int err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__WAIT_EVENT, &ev);
                if (err and (err != ETIME)) {
                        sys_sleep_ms(LINK_POLL_TIME); // device does not respond
                }

                if (sys_is_time_expired(tlink, LINK_POLL_TIME)) {
                        tlink = sys_get_uptime_ms();
                        update_link(inet);
                }

                if (sys_mutex_lock(inet->access, _WAIT_FOREVER_MS) == ESUCC) {
                        if (!err and ev.events) {
                                for (INET_socket_t *s = inet->sockets; s; s = s->next) {
                                        if ((s->sock >= 0) and (ev.events & SOCKIF_EVENT(s->sock))) {
                                                sock_wake(s);
                                        }
                                }
                        }

                        if (inet->link) {
                                _inethw_dhcp_poll(inet);
                        }

                        sys_mutex_unlock(inet->access);
                }
        }

        sys_semaphore_signal(inet->thread_exit);

        return 0;
}

//==============================================================================
/**
 * @brief  Function initialize network.
 * @param  ctx          context
 * @param  if_path      interface path
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_ifinit(void **ctx, const char *if_path)
{
        int err = _inethw_zalloc(sizeof(inethw_t), ctx);
        if (err) {
                return err;
        }

        inethw_t *inet = *ctx;

        err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &inet->access);
        if (!err) {
                err = sys_semaphore_create(1, 0, &inet->thread_exit);
        }
        if (!err) {
                err = sys_fopen(if_path, O_RDWR, 0, &inet->if_file);
        }
        if (!err) {
                err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__GET_INFO, &inet->info);
                if (err) {
                        printk("INET: %s does not support hardware sockets", if_path);
                }
        }
        if (!err) {
                err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__START);
                inet->started = !err;
        }
        if (!err) {
                inet->thread_run = true;
                err = sys_thread_create(network_interface_thread, &if_thread_attr, inet, &inet->thread);
                inet->thread_run = !err;
        }

        if (!err) {
                printk("INET (%s): %u hardware sockets, thread ID: %u", if_path, inet->info.sockets, inet->thread);
        } else {
                INET_ifdeinit(inet);
                *ctx = NULL;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function deinitialize network.
 * @param  ctx          context
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_ifdeinit(void *ctx)
{
        inethw_t *inet = ctx;

        if (not inet) {
                return EINVAL;
        }

        if (inet->thread_run) {
                inet->thread_run = false;

                if (sys_semaphore_wait(inet->thread_exit, THREAD_EXIT_TIMEOUT) != ESUCC) {
                        printk("INET: interface thread does not respond, killed");
                        sys_thread_destroy(inet->thread);
                }
        }

        if (inet->started) {
                _inethw_dhcp_stop(inet);
                sys_ioctl(inet->if_file, IOCTL_SOCKIF__STOP);
        }

        if (inet->if_file) {
                sys_fclose(inet->if_file);
        }

        if (inet->thread_exit) {
                sys_semaphore_destroy(inet->thread_exit);
        }

        if (inet->access) {
                sys_mutex_destroy(inet->access);
        }

        return _inethw_free(&ctx);
}

//==============================================================================
/**
 * @brief  Function up the network.
 * @param  ctx          context
 * @param  cfg          configuration structure
 * @param  cfg_size     configuration size
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_ifup(void *ctx, const NETM_INET_config_t *cfg, size_t cfg_size)
{
        inethw_t *inet = ctx;

        if (not inet or not cfg or (cfg_size != sizeof(*cfg))) {
                return EINVAL;
        }

        bool renew = (cfg->mode == NETM_INET_MODE__DHCP_RENEW);
        bool dhcp = renew or (cfg->mode == NETM_INET_MODE__DHCP_START);

        if (not dhcp and (cfg->mode != NETM_INET_MODE__STATIC)) {
                return ENOTSUP;
        }

        int err = sys_mutex_lock(inet->access, _WAIT_FOREVER_MS);
        if (err) {
                return err;
        }

        if (renew) {
                err = inet->configured ? _inethw_dhcp_renew(inet) : ENONET;

        } else if (inet->configured) {
                err = EADDRINUSE;

        } else {
                inet->rx_bytes = 0;
                inet->tx_bytes = 0;
                inet->rx_packets = 0;
                inet->tx_packets = 0;

                if (dhcp) {
                        err = _inethw_dhcp_start(inet);
                } else {
                        load_dns_file(inet);

                        SOCKIF_address_t addr = {
                                .address = cfg->address,
                                .mask = cfg->mask,
                                .gateway = cfg->gateway,
                        };

                        err = _inethw_set_address(inet, &addr);
                }

                inet->configured = !err;
        }

        sys_mutex_unlock(inet->access);

        if (!err and dhcp) {
                // client works in the background when there is no response in this time
                clock_t tref = sys_get_uptime_ms();

                for (;;) {
                        if (inet->addr.address and (inet->dhcp.state != INETHW_DHCP__RENEWING)) {
                                break;
                        }

                        if (sys_is_time_expired(tref, DHCP_TIMEOUT)) {
                                err = ETIME;
                                break;
                        }

                        sys_sleep_ms(50);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function turn down interface. Connections are aborted, listening and
 *         datagram sockets can be used when the interface is up again.
 * @param  ctx          context
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_ifdown(void *ctx)
{
        inethw_t *inet = ctx;

        if (not inet or not inet->configured) {
                return ENONET;
        }

        int err = sys_mutex_lock(inet->access, _WAIT_FOREVER_MS);
        if (!err) {
                _inethw_dhcp_stop(inet);

                SOCKIF_address_t addr = {0};
                _inethw_set_address(inet, &addr);
                inet->addr = addr;
                inet->configured = false;

                sys_mutex_unlock(inet->access);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function returns interface status.
 * @param  ctx          context
 * @param  status       status container
 * @param  status_size  status size (at least)
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_ifstatus(void *ctx, NETM_INET_status_t *status, size_t status_size)
{
        inethw_t *inet = ctx;

        if (status_size < sizeof(*status)) {
                return EINVAL;
        }

        if (not inet) {
                return ENONET;
        }

        memset(status, 0, sizeof(*status));
        memcpy(status->hw_addr, inet->MAC, sizeof(status->hw_addr));
        status->MTU = INTERFACE_MTU;
        status->rx_packets = inet->rx_packets;
        status->rx_bytes = inet->rx_bytes;
        status->tx_packets = inet->tx_packets;
        status->tx_bytes = inet->tx_bytes;

        if (not inet->link) {
                status->state = NETM_INET_STATE__LINK_DISCONNECTED;

        } else if (not inet->configured) {
                status->state = NETM_INET_STATE__NOT_CONFIGURED;

        } else {
                if (inet->dhcp.state == INETHW_DHCP__OFF) {
                        status->state = NETM_INET_STATE__STATIC_IP;
                } else if (inet->addr.address == NETM_INET_IPv4_ANY) {
                        status->state = NETM_INET_STATE__DHCP_CONFIGURING;
                } else {
                        status->state = NETM_INET_STATE__DHCP_CONFIGURED;
                }

                status->address = inet->addr.address;
                status->mask = inet->addr.mask;
                status->gateway = inet->addr.gateway;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function create socket container. Socket of device is not allocated
 *         here.
 * @param  ctx          context
 * @param  type         socket type
 * @param  prot         protocol
 * @param  inet_sock    inet socket
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_create(void *ctx, NETM_socket_type_t type, u8_t prot, INET_socket_t *inet_sock)
{
        inethw_t *inet = ctx;

        if (type >= NETM_SOCKET_TYPE_COUNT) {
                return EINVAL;
        }

        if ((type == NETM_SOCKET_TYPE__RAW) and not(inet->info.flags & SOCKIF_FLAG__RAW)) {
                return ENOTSUP;
        }

        inet_sock->protocol = prot;

        return sock_init(ctx, inet_sock, type, SOCKIF_SOCK_NONE);
}

//==============================================================================
/**
 * @brief  Function destroy created socket. Function can be called when other
 *         thread uses the socket: blocking operations are aborted and the
 *         socket is closed when no thread uses it.
 * @param  ctx          context
 * @param  inet_sock    inet socket to destroy
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_destroy(void *ctx, INET_socket_t *inet_sock)
{
        inethw_t *inet = ctx;

        sys_critical_section_begin();
        inet_sock->closing = true;
        sys_critical_section_end();

        sock_wake(inet_sock);

        for (;;) {
                sys_critical_section_begin();
                bool active = inet_sock->active > 0;
                sys_critical_section_end();

                if (not active) {
                        break;
                }

                sys_sleep_ms(1);
        }

        drv_close(inet, inet_sock);

        if (sys_mutex_lock(inet->access, _WAIT_FOREVER_MS) == ESUCC) {
                for (INET_socket_t **s = &inet->sockets; *s; s = &(*s)->next) {
                        if (*s == inet_sock) {
                                *s = inet_sock->next;
                                break;
                        }
                }
                sys_mutex_unlock(inet->access);
        }

        sys_flag_destroy(inet_sock->event);
        inet_sock->event = NULL;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function connects stream socket and waits for the result.
 * @param  inet         interface
 * @param  sock         socket
 * @param  addr         remote address
 * @return One of @ref errno value.
 */
//==============================================================================
static int connect_stream(inethw_t *inet, INET_socket_t *sock, const NETM_INET_sockaddr_t *addr)
{
        if (sock->connected) {
                return EISCONN;
        }

        if (sock->listening) {
                return EINVAL;
        }

        int err = check_route(inet, addr->addr);
        if (!err) {
                err = drv_open(inet, sock);
        }
        if (err) {
                return err;
        }

        SOCKIF_peer_t peer = {.sock = sock->sock, .address = addr->addr, .port = addr->port};
        err = conv_errno(sys_ioctl(inet->if_file, IOCTL_SOCKIF__CONNECT, &peer));

        clock_t tref = sys_get_uptime_ms();

        while (!err) {
                SOCKIF_socket_t st = {.sock = sock->sock};
                err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__GET_SOCKET, &st);
                if (err) {
                        break;
                }

                if (st.state == SOCKIF_STATE__CONNECTED) {
                        sock->remote = *addr;
                        sock->connected = true;
                        return ESUCC;
                }

                if (st.state == SOCKIF_STATE__CLOSED) {
                        err = conv_errno(st.error ? st.error : ECONNABORTED);
                        break;
                }

                err = sock_wait(sock, SOCK_EVENT_TX, tref, _WAIT_FOREVER_MS);
        }

        // socket of device is not needed, connection can be tried again
        drv_close(inet, sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function connect socket to selected address.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  addr         inet address
 * @param  addr_size    address size
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_connect(void *ctx, INET_socket_t *inet_sock, const NETM_INET_sockaddr_t *addr, size_t addr_size)
{
        if (addr_size != sizeof(*addr)) {
                return EINVAL;
        }

        if (not sock_op_begin(inet_sock)) {
                return ECONNABORTED;
        }

        int err;
        if (inet_sock->type == NETM_SOCKET_TYPE__STREAM) {
                err = connect_stream(ctx, inet_sock, addr);
        } else {
                err = drv_open(ctx, inet_sock);
                if (!err) {
                        sys_critical_section_begin();
                        inet_sock->remote = *addr;
                        inet_sock->connected = true;
                        sys_critical_section_end();
                }
        }

        inet_sock->error = err;
        sock_op_end(inet_sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function disconnect datagram socket from selected address.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_disconnect(void *ctx, INET_socket_t *inet_sock)
{
        UNUSED_ARG1(ctx);

        if (inet_sock->type != NETM_SOCKET_TYPE__DATAGRAM) {
                return EINVAL;
        }

        inet_sock->connected = false;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function shutdown selected socket direction.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  how          shutdown direction
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_shutdown(void *ctx, INET_socket_t *inet_sock, NETM_shut_t how)
{
        inethw_t *inet = ctx;

        if (not sock_op_begin(inet_sock)) {
                return ECONNABORTED;
        }

        int err = ECONNABORTED;

        if ((inet_sock->type == NETM_SOCKET_TYPE__STREAM) and inet_sock->connected) {
                SOCKIF_shutdown_t sh = {
                        .sock = inet_sock->sock,
                        .how = ((how & NETM_SHUT__RD) ? SOCKIF_SHUTDOWN__RD : 0) |
                                ((how & NETM_SHUT__WR) ? SOCKIF_SHUTDOWN__WR : 0),
                };

                sys_critical_section_begin();
                inet_sock->rd_shut |= (how & NETM_SHUT__RD) != 0;
                inet_sock->wr_shut |= (how & NETM_SHUT__WR) != 0;
                sys_critical_section_end();

                err = conv_errno(sys_ioctl(inet->if_file, IOCTL_SOCKIF__SHUTDOWN, &sh));

                sock_wake(inet_sock);
        }

        sock_op_end(inet_sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function bind selected address with socket.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  addr         inet address
 * @param  addr_size    address size
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_bind(void *ctx, INET_socket_t *inet_sock, const NETM_INET_sockaddr_t *addr, size_t addr_size)
{
        inethw_t *inet = ctx;

        if (addr_size != sizeof(*addr)) {
                return EINVAL;
        }

        // device receives data of all its addresses, so other address cannot be selected
        if ((addr->addr != NETM_INET_IPv4_ANY) and (addr->addr != inet->addr.address) and
                not(is_loopback(addr->addr) and (inet->info.flags & SOCKIF_FLAG__LOOPBACK))) {
                return ENXIO;
        }

        if (not sock_op_begin(inet_sock)) {
                return ECONNABORTED;
        }

        int err = sys_mutex_lock(inet->access, _WAIT_FOREVER_MS);
        if (!err) {
                if (inet_sock->port or (inet_sock->sock >= 0)) {
                        err = EINVAL;

                } else if (addr->port and is_port_used(inet, inet_sock, addr->port)) {
                        err = EADDRINUSE;

                } else {
                        if (inet_sock->type != NETM_SOCKET_TYPE__RAW) {
                                inet_sock->port = addr->port;
                                select_port(inet, inet_sock);
                        }

                        // datagrams are received since now
                        if (inet_sock->type != NETM_SOCKET_TYPE__STREAM) {
                                err = drv_open(inet, inet_sock);
                                if (err) {
                                        inet_sock->port = 0;
                                }
                        }
                }

                sys_mutex_unlock(inet->access);
        }

        sock_op_end(inet_sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function listen connection.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_listen(void *ctx, INET_socket_t *inet_sock)
{
        inethw_t *inet = ctx;

        if ((inet_sock->type != NETM_SOCKET_TYPE__STREAM) or inet_sock->connected) {
                return EINVAL;
        }

        if (inet_sock->listening) {
                return ESUCC;
        }

        if (not sock_op_begin(inet_sock)) {
                return ECONNABORTED;
        }

        int err = drv_open(inet, inet_sock);
        if (!err) {
                err = conv_errno(sys_ioctl(inet->if_file, IOCTL_SOCKIF__LISTEN, &inet_sock->sock));
                if (!err) {
                        inet_sock->listening = true;
                } else {
                        drv_close(inet, inet_sock);
                }
        }

        sock_op_end(inet_sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function accept incoming connection.
 * @param  ctx           context
 * @param  inet_sock     listening socket
 * @param  new_inet_sock new socket of accepted connection
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_accept(void *ctx, INET_socket_t *inet_sock, INET_socket_t *new_inet_sock)
{
        inethw_t *inet = ctx;

        if (not inet_sock->listening) {
                return EINVAL;
        }

        if (not sock_op_begin(inet_sock)) {
                return ECONNABORTED;
        }

        clock_t tref = sys_get_uptime_ms();
        SOCKIF_accept_t acc = {.sock = inet_sock->sock, .new_sock = SOCKIF_SOCK_NONE};
        int err;

        while ((err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__ACCEPT, &acc)) == EAGAIN) {
                err = sock_wait(inet_sock, SOCK_EVENT_RX, tref, inet_sock->recv_timeout);
                if (err) {
                        goto finish;
                }
        }

        err = conv_errno(err);
        if (!err) {
                err = sock_init(inet, new_inet_sock, NETM_SOCKET_TYPE__STREAM, acc.new_sock);
                if (!err) {
                        // port stays used by the listening socket
                        new_inet_sock->remote.addr = acc.address;
                        new_inet_sock->remote.port = acc.port;
                        new_inet_sock->connected = true;
                } else {
                        sys_ioctl(inet->if_file, IOCTL_SOCKIF__CLOSE, &acc.new_sock);
                }
        }

finish:
        sock_op_end(inet_sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function receives data (stream) or single datagram.
 * @param  inet         interface
 * @param  sock         socket
 * @param  data         buffer, received data
 * @return One of @ref errno value.
 */
//==============================================================================
static int receive(inethw_t *inet, INET_socket_t *sock, SOCKIF_data_t *data)
{
        bool stream = (sock->type == NETM_SOCKET_TYPE__STREAM);
        int err;

        if (not sock_op_begin(sock)) {
                return ECONNABORTED;
        }

        if (stream and not sock->connected) {
                err = ECONNABORTED;
                goto finish;
        }

        // datagram can be received by not bound socket when something is sent by it
        err = stream ? ESUCC : drv_open(inet, sock);
        if (err) {
                goto finish;
        }

        data->sock = sock->sock;

        clock_t tref = sys_get_uptime_ms();

        for (;;) {
                if (sock->closing or sock->rd_shut) {
                        err = ECONNABORTED;
                        break;
                }

                data->count = 0;
                err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__RECV, data);
                if (!err) {
                        // connected datagram socket receives only from its remote address
                        if (stream or not sock->connected or
                                ((data->address == sock->remote.addr) and
                                        ((data->port == sock->remote.port) or (sock->type == NETM_SOCKET_TYPE__RAW)))) {
                                inet->rx_packets++;
                                inet->rx_bytes += data->count;
                                break;
                        }

                        if (_process_is_kill_requested()) {
                                err = ECANCELED;
                                break;
                        }
                        continue;
                }

                if (err != EAGAIN) {
                        err = conv_errno(err);
                        sock->error = err;
                        break;
                }

                err = sock_wait(sock, SOCK_EVENT_RX, tref, sock->recv_timeout);
                if (err) {
                        break;
                }
        }

finish:
        sock_op_end(sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function receives packet of raw socket. Program receives packet with
 *         IP header as from lwIP stack, but the device returns only data and
 *         source address, so the header is created here (TTL is not known: 0).
 * @param  inet         interface
 * @param  sock         socket
 * @param  data         buffer, received data
 * @return One of @ref errno value.
 */
//==============================================================================
static int receive_raw(inethw_t *inet, INET_socket_t *sock, SOCKIF_data_t *data)
{
        u8_t *buf = data->buf;
        size_t hlen = min(data->len, IP_HEADER);

        data->buf = buf + hlen;
        data->len -= hlen;
        data->flags = 0;

        int err = receive(inet, sock, data);
        if (!err) {
                u8_t ip[IP_HEADER] = {[0] = 0x45, [9] = sock->protocol};
                _inethw_put16(&ip[2], IP_HEADER + data->count);
                _inethw_put32(&ip[12], data->address);
                _inethw_put32(&ip[16], inet->addr.address);

                u32_t sum = 0;
                for (size_t i = 0; i < IP_HEADER; i += 2) {
                        sum += _inethw_get16(&ip[i]);
                }
                sum = (sum & 0xFFFF) + (sum >> 16);
                sum = (sum & 0xFFFF) + (sum >> 16);
                _inethw_put16(&ip[10], ~sum);

                memcpy(buf, ip, hlen);
                data->count += hlen;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function receive incoming data.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  buf          buffer for data
 * @param  len          number of data to receive
 * @param  flags        flags
 * @param  recved       number of received bytes
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_recv(void *ctx, INET_socket_t *inet_sock, void *buf, size_t len, NETM_flags_t flags, size_t *recved)
{
        if (flags & NETM_FLAGS__REWIND) {
                return ENOTSUP; // data are removed from the device when they are read
        }

        SOCKIF_data_t data = {
                .buf = buf,
                .len = len,
                .flags = (flags & NETM_FLAGS__FREEBUF) ? 0 : SOCKIF_RECV__KEEP,
        };

        bool raw = (inet_sock->type == NETM_SOCKET_TYPE__RAW);
        int err = raw ? receive_raw(ctx, inet_sock, &data) : receive(ctx, inet_sock, &data);
        if (!err) {
                *recved = data.count;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function receive data from selected address.
 * @param  ctx                  context
 * @param  inet_sock            socket
 * @param  buf                  buffer for data
 * @param  len                  number of bytes to receive
 * @param  flags                flags
 * @param  sockaddr             socket address
 * @param  sockaddr_size        socket address size
 * @param  recved               number of received bytes
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_recvfrom(void *ctx, INET_socket_t *inet_sock, void *buf, size_t len, NETM_flags_t flags,
        NETM_INET_sockaddr_t *sockaddr, size_t sockaddr_size, size_t *recved)
{
        UNUSED_ARG1(flags);

        if (sockaddr_size != sizeof(*sockaddr)) {
                return EINVAL;
        }

        if (inet_sock->type == NETM_SOCKET_TYPE__STREAM) {
                return EPERM;
        }

        SOCKIF_data_t data = {.buf = buf, .len = len};

        bool raw = (inet_sock->type == NETM_SOCKET_TYPE__RAW);
        int err = raw ? receive_raw(ctx, inet_sock, &data) : receive(ctx, inet_sock, &data);
        if (!err) {
                *recved = data.count;
                sockaddr->addr = data.address;
                sockaddr->port = data.port;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function sends data by connection. Function waits until all data are
 *         accepted by the device.
 * @param  inet         interface
 * @param  sock         socket
 * @param  buf          data
 * @param  len          size of data
 * @param  sent         number of sent bytes
 * @return One of @ref errno value. If part of data was sent then ESUCC is
 *         returned with number of sent bytes.
 */
//==============================================================================
static int send_stream(inethw_t *inet, INET_socket_t *sock, const void *buf, size_t len, size_t *sent)
{
        clock_t tref = sys_get_uptime_ms();
        int err = sock->connected ? ESUCC : ECONNABORTED;

        while (!err and (*sent < len)) {
                if (sock->closing or sock->wr_shut) {
                        err = ECONNABORTED;
                        break;
                }

                SOCKIF_data_t data = {
                        .buf = const_cast(cast(const u8_t *, buf) + *sent),
                        .len = len - *sent,
                        .sock = sock->sock,
                };

                err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__SEND, &data);
                if (!err) {
                        *sent += data.count;

                } else if (err == EAGAIN) {
                        err = sock_wait(sock, SOCK_EVENT_TX, tref, sock->send_timeout);

                } else {
                        err = conv_errno(err);
                        sock->error = err;
                }
        }

        return (*sent > 0) ? ESUCC : err;
}

//==============================================================================
/**
 * @brief  Function sends datagram.
 * @param  inet         interface
 * @param  sock         socket
 * @param  buf          data
 * @param  len          size of data
 * @param  addr         destination address
 * @param  sent         number of sent bytes
 * @return One of @ref errno value.
 */
//==============================================================================
static int send_datagram(inethw_t *inet, INET_socket_t *sock, const void *buf, size_t len,
        const NETM_INET_sockaddr_t *addr, size_t *sent)
{
        if (len > inet->info.max_dgram) {
                return EFBIG;
        }

        int err = check_route(inet, addr->addr);
        if (!err) {
                err = drv_open(inet, sock);
        }

        clock_t tref = sys_get_uptime_ms();

        while (!err) {
                SOCKIF_data_t data = {
                        .buf = const_cast(buf),
                        .len = len,
                        .address = addr->addr,
                        .port = addr->port,
                        .sock = sock->sock,
                };

                err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__SEND, &data);
                if (!err) {
                        *sent = len;
                        break;
                }

                if (err == EAGAIN) {
                        err = sock_wait(sock, SOCK_EVENT_TX, tref, sock->send_timeout);
                } else {
                        err = conv_errno(err);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function send data to connected socket.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  buf          buffer to send
 * @param  len          number of bytes to send
 * @param  flags        flags
 * @param  sent         number of sent bytes
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_send(void *ctx, INET_socket_t *inet_sock, const void *buf, size_t len, NETM_flags_t flags, size_t *sent)
{
        UNUSED_ARG1(flags);

        inethw_t *inet = ctx;

        *sent = 0;

        if (not sock_op_begin(inet_sock)) {
                return ECONNABORTED;
        }

        int err;

        if (inet_sock->type == NETM_SOCKET_TYPE__STREAM) {
                err = send_stream(inet, inet_sock, buf, len, sent);
        } else if (inet_sock->connected) {
                err = send_datagram(inet, inet_sock, buf, len, &inet_sock->remote, sent);
        } else {
                err = ECONNABORTED;
        }

        if (!err) {
                inet->tx_packets++;
                inet->tx_bytes += *sent;
        }

        sock_op_end(inet_sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function send buffer to selected address.
 * @param  ctx                  context
 * @param  inet_sock            socket
 * @param  buf                  buffer to send
 * @param  len                  number of bytes to send
 * @param  flags                flags
 * @param  to_sockaddr          socket address
 * @param  to_sockaddr_size     socket address size
 * @param  sent                 number of sent bytes
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_sendto(void *ctx, INET_socket_t *inet_sock, const void *buf, size_t len, NETM_flags_t flags,
        const NETM_INET_sockaddr_t *to_sockaddr, size_t to_sockaddr_size, size_t *sent)
{
        UNUSED_ARG1(flags);

        inethw_t *inet = ctx;

        if (to_sockaddr_size != sizeof(*to_sockaddr)) {
                return EINVAL;
        }

        *sent = 0;

        if (inet_sock->type == NETM_SOCKET_TYPE__STREAM) {
                return EPERM;
        }

        if (not sock_op_begin(inet_sock)) {
                return ECONNABORTED;
        }

        int err = send_datagram(inet, inet_sock, buf, len, to_sockaddr, sent);
        if (!err) {
                inet->tx_packets++;
                inet->tx_bytes += *sent;
        }

        sock_op_end(inet_sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function resolves name by device.
 * @param  inet         interface
 * @param  name         name
 * @param  address      address
 * @return One of @ref errno value.
 */
//==============================================================================
static int resolve_by_device(inethw_t *inet, const char *name, u32_t *address)
{
        SOCKIF_resolve_t res = {.name = name};
        int err;

        while ((err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__RESOLVE, &res)) == EAGAIN) {
                if (_process_is_kill_requested()) {
                        return ECANCELED;
                }
                sys_sleep_ms(10);
        }

        *address = res.address;

        return err;
}

//==============================================================================
/**
 * @brief  Function gets host address by name.
 * @param  ctx                  context
 * @param  name                 address name
 * @param  sock_addr            received address
 * @param  sock_addr_size       received address size (input)
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_gethostbyname(void *ctx, const char *name, NETM_INET_sockaddr_t *sock_addr, size_t sock_addr_size)
{
        inethw_t *inet = ctx;

        if (sock_addr_size != sizeof(*sock_addr)) {
                return EINVAL;
        }

        if (isstreq(name, "localhost") or isstreq(name, __OS_HOSTNAME__)) {
                sock_addr->addr = NETM_INET_IPv4_LOOPBACK;
                return ESUCC;
        }

        uint a, b, c, d;
        char end;
        if ((sys_sscanf(name, "%u.%u.%u.%u%c", &a, &b, &c, &d, &end) == 4) and (a < 256) and (b < 256) and (c < 256) and
                (d < 256)) {
                sock_addr->addr = NETM_INET_IPv4(a, b, c, d);
                return ESUCC;
        }

        u32_t address = 0;
        int err = (inet->info.flags & SOCKIF_FLAG__RESOLVE) ? resolve_by_device(inet, name, &address)
                                                            : _inethw_dns_resolve(inet, name, &address);
        if (!err) {
                sock_addr->addr = address;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function joins or leaves multicast group (IP_ADD_MEMBERSHIP,
 *         IP_DROP_MEMBERSHIP).
 * @param  inet         interface
 * @param  sock         socket (datagram)
 * @param  mreq         group (the interface is always used)
 * @param  join         join (true) or leave group
 * @return One of @ref errno value.
 */
//==============================================================================
static int socket_membership(inethw_t *inet, INET_socket_t *sock, const NETM_INET_mreq_t *mreq, bool join)
{
        if (not(inet->info.flags & SOCKIF_FLAG__MULTICAST)) {
                return ENOPROTOOPT;
        }

        if ((sock->type != NETM_SOCKET_TYPE__DATAGRAM) or (NETM_INET_IPv4_a(mreq->imr_multiaddr) < 224) or
                (NETM_INET_IPv4_a(mreq->imr_multiaddr) > 239)) {
                return EINVAL;
        }

        if (not sock_op_begin(sock)) {
                return ECONNABORTED;
        }

        int err = drv_open(inet, sock);
        if (!err) {
                SOCKIF_group_t group = {.sock = sock->sock, .address = mreq->imr_multiaddr, .join = join};
                err = sys_ioctl(inet->if_file, IOCTL_SOCKIF__SET_GROUP, &group);
        }

        sock_op_end(sock);

        return err;
}

//==============================================================================
/**
 * @brief  Function sets socket option of INET family.
 * @param  ctx          stack context
 * @param  inet_sock    socket
 * @param  level        option level
 * @param  optname      option name
 * @param  optval       option value
 * @param  optlen       size of value
 * @return One of @ref errno value (ENOPROTOOPT: option not supported).
 */
//==============================================================================
int INET_socket_setopt(void *ctx, INET_socket_t *inet_sock, int level, int optname, const void *optval, size_t optlen)
{
        if ((level == NETM_IPPROTO_IP) and
                ((optname == NETM_IP_ADD_MEMBERSHIP) or (optname == NETM_IP_DROP_MEMBERSHIP))) {
                return (optlen < sizeof(NETM_INET_mreq_t))
                        ? EINVAL
                        : socket_membership(ctx, inet_sock, optval, optname == NETM_IP_ADD_MEMBERSHIP);
        }

        if ((level == NETM_IPPROTO_IP) or (optlen < sizeof(int))) {
                return (level == NETM_IPPROTO_IP) ? ENOPROTOOPT : EINVAL;
        }

        int val = *cast(const int *, optval);
        bool nodelay = (level == NETM_IPPROTO_TCP) and (optname == NETM_TCP_NODELAY);
        bool keepidle = (level == NETM_IPPROTO_TCP) and (optname == NETM_TCP_KEEPIDLE);
        bool keepalive = (level == NETM_SOL_SOCKET) and (optname == NETM_SO_KEEPALIVE);

        if ((level == NETM_SOL_SOCKET) and (optname == NETM_SO_RCVBUF)) {
                return ENOTSUP; // buffers of device are fixed
        }

        if (not nodelay and not keepidle and not keepalive) {
                return ENOPROTOOPT;
        }

        if ((inet_sock->type != NETM_SOCKET_TYPE__STREAM) or (keepidle and (val <= 0))) {
                return EINVAL;
        }

        if (nodelay) {
                return val ? ESUCC : ENOTSUP; // data are sent by device immediately
        }

        if (keepalive) {
                inet_sock->keepalive = val != 0;
        } else {
                inet_sock->keep_idle = min(val, UINT16_MAX);
        }

        return (inet_sock->sock >= 0) ? set_keepalive(ctx, inet_sock) : ESUCC;
}

//==============================================================================
/**
 * @brief  Function gets socket option of INET family.
 * @param  ctx          stack context
 * @param  inet_sock    socket
 * @param  level        option level
 * @param  optname      option name
 * @param  optval       option value (destination)
 * @param  optlen       [in] size of buffer, [out] size of value
 * @return One of @ref errno value (ENOPROTOOPT: option not supported).
 */
//==============================================================================
int INET_socket_getopt(void *ctx, INET_socket_t *inet_sock, int level, int optname, void *optval, size_t *optlen)
{
        inethw_t *inet = ctx;

        if (*optlen < sizeof(int)) {
                return EINVAL;
        }

        bool stream = (inet_sock->type == NETM_SOCKET_TYPE__STREAM);
        int *val = optval;

        if ((level == NETM_SOL_SOCKET) and (optname == NETM_SO_ERROR)) {
                *val = inet_sock->error;
                inet_sock->error = ESUCC;

        } else if ((level == NETM_SOL_SOCKET) and (optname == NETM_SO_RCVBUF)) {
                *val = inet->info.rx_bufsize;

        } else if ((level == NETM_SOL_SOCKET) and (optname == NETM_SO_KEEPALIVE)) {
                if (not stream) {
                        return EINVAL;
                }
                *val = inet_sock->keepalive;

        } else if ((level == NETM_IPPROTO_TCP) and ((optname == NETM_TCP_NODELAY) or (optname == NETM_TCP_KEEPIDLE))) {
                if (not stream) {
                        return EINVAL;
                }
                *val = (optname == NETM_TCP_NODELAY) ? 1 : inet_sock->keep_idle;

        } else {
                return ENOPROTOOPT;
        }

        *optlen = sizeof(int);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function set receive timeout.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  timeout      timeout value in milliseconds (0: no wait,
 *                      _WAIT_FOREVER_MS: infinite)
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_set_recv_timeout(void *ctx, INET_socket_t *inet_sock, uint32_t timeout)
{
        UNUSED_ARG1(ctx);

        inet_sock->recv_timeout = timeout;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function set send timeout.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  timeout      timeout value in milliseconds (0: no wait,
 *                      _WAIT_FOREVER_MS: infinite)
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_set_send_timeout(void *ctx, INET_socket_t *inet_sock, uint32_t timeout)
{
        UNUSED_ARG1(ctx);

        inet_sock->send_timeout = timeout;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function get receive timeout.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  timeout      timeout value in milliseconds
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_get_recv_timeout(void *ctx, INET_socket_t *inet_sock, uint32_t *timeout)
{
        UNUSED_ARG1(ctx);

        *timeout = inet_sock->recv_timeout;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function get send timeout.
 * @param  ctx          context
 * @param  inet_sock    socket
 * @param  timeout      timeout value in milliseconds
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_get_send_timeout(void *ctx, INET_socket_t *inet_sock, uint32_t *timeout)
{
        UNUSED_ARG1(ctx);

        *timeout = inet_sock->send_timeout;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function returns address of socket (remote connection address).
 * @param  ctx                  context
 * @param  inet_sock            socket
 * @param  sockaddr             socket address (address and port)
 * @param  sockaddr_size        socket address size
 * @return One of @ref errno value.
 */
//==============================================================================
int INET_socket_getaddress(void *ctx, INET_socket_t *inet_sock, NETM_INET_sockaddr_t *sockaddr, size_t sockaddr_size)
{
        UNUSED_ARG1(ctx);

        if (sockaddr_size != sizeof(*sockaddr)) {
                return EINVAL;
        }

        if (not inet_sock->connected) {
                return ECONNABORTED;
        }

        *sockaddr = inet_sock->remote;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function convert value for host/network purpose.
 * @param  value        value to convert
 * @return Converted value.
 */
//==============================================================================
u16_t INET_hton_u16(u16_t value)
{
#if _CPUCTL_BYTE_ORDER == _BYTE_ORDER_LITTLE_ENDIAN
        return ((value & 0x00FF) << 8) | ((value & 0xFF00) >> 8);
#elif _CPUCTL_BYTE_ORDER == _BYTE_ORDER_BIG_ENDIAN
        return value;
#else
#error "Not supported endianness!"
#endif
}

//==============================================================================
/**
 * @brief  Function convert value for host/network purpose.
 * @param  value        value to convert
 * @return Converted value.
 */
//==============================================================================
u32_t INET_hton_u32(u32_t value)
{
#if _CPUCTL_BYTE_ORDER == _BYTE_ORDER_LITTLE_ENDIAN
        return ((value & 0x000000FFUL) << 24) | ((value & 0x0000FF00UL) << 8) | ((value & 0x00FF0000UL) >> 8) |
                ((value & 0xFF000000UL) >> 24);
#elif _CPUCTL_BYTE_ORDER == _BYTE_ORDER_BIG_ENDIAN
        return value;
#else
#error "Not supported endianness!"
#endif
}

//==============================================================================
/**
 * @brief  Function convert value for host/network purpose.
 * @param  value        value to convert
 * @return Converted value.
 */
//==============================================================================
u64_t INET_hton_u64(u64_t value)
{
#if _CPUCTL_BYTE_ORDER == _BYTE_ORDER_LITTLE_ENDIAN
        return ((value & 0x00000000000000FFULL) << 56) | ((value & 0x000000000000FF00ULL) << 40) |
                ((value & 0x0000000000FF0000ULL) << 24) | ((value & 0x00000000FF000000ULL) << 8) |
                ((value & 0x000000FF00000000ULL) >> 8) | ((value & 0x0000FF0000000000ULL) >> 24) |
                ((value & 0x00FF000000000000ULL) >> 40) | ((value & 0xFF00000000000000ULL) >> 56);
#elif _CPUCTL_BYTE_ORDER == _BYTE_ORDER_BIG_ENDIAN
        return value;
#else
#error "Not supported endianness!"
#endif
}

/*==============================================================================
  End of file
==============================================================================*/
