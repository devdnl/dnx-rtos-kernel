/*==============================================================================
@file    hostnet.c

@author  Daniel Zorychta

@brief   Hardware sockets emulated by sockets of the host (POSIX simulator).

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

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "posix/host/host.h"
#include "../hostnet_ioctl.h"
#include "../../class/ethif/ethif_cfgstr.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define MUTEX_TIMEOUT      _WAIT_FOREVER_MS
#define POLL_PERIOD_MS     1
#define DEFAULT_SOCKETS    8
#define BUF_SIZE           2048 /* the same as W5500 (8 sockets) */
#define DGRAM_BUF_SIZE     16384
#define MAX_DGRAM          1472
#define PORT_DYNAMIC_FIRST 49152
#define LOOPBACK           0x7F000001UL
#define PROTO_ICMP         1

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        int fd; /* socket of host */
        bool used;
        enum SOCKIF_type type;
        enum SOCKIF_state state;
        int error;
        u16_t port;
        u32_t raddr;
        u16_t rport;
        u32_t own;    /* raw socket: own address used as destination */
        u32_t group;  /* multicast group (0: not joined) */
        u8_t wait;    /* events awaited by stack (_HOST_SOCK_POLL_*) */
        u8_t *dgram;  /* datagram that is read in parts (SOCKIF_RECV__KEEP) */
        u16_t dg_len; /* size of not read part */
        u16_t dg_pos; /* position of not read part */
} sock_t;

typedef struct {
        kmtx_t *mtx;
        ETHIF_config_t eth;
        SOCKIF_address_t addr;
        bool configured;
        bool run;
        bool sockmode;
        bool dhcp;
        bool public;
        u8_t sockets;
        u8_t reserved;
        u16_t port_offset;
        u32_t events;
        sock_t sock[SOCKIF_MAX_SOCKETS];
} hostnet_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int configure_str(hostnet_t *hdl, const char *str);
static int ethif_ioctl(hostnet_t *hdl, int request, void *arg);
static int sockif_ioctl(hostnet_t *hdl, int request, void *arg);
static int wait_event(hostnet_t *hdl, SOCKIF_event_t *ev);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(HOSTNET);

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
API_MOD_INIT(HOSTNET, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        UNUSED_ARG1(major);

        if (minor != 0) {
                return ENODEV;
        }

        int err = sys_zalloc(sizeof(hostnet_t), device_handle);
        if (!err) {
                hostnet_t *hdl = *device_handle;
                hdl->sockets = DEFAULT_SOCKETS;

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
API_MOD_RELEASE(HOSTNET, void *device_handle)
{
        hostnet_t *hdl = device_handle;

        if (hdl->sockmode) {
                return EBUSY;
        }

        sys_mutex_destroy(hdl->mtx);

        return sys_free(&device_handle);
}

//==============================================================================
/**
 * @brief Open device.
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           flags                  file operation flags
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_OPEN(HOSTNET, void *device_handle, u32_t flags)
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
API_MOD_CLOSE(HOSTNET, void *device_handle, bool force)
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
API_MOD_WRITE(HOSTNET, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG6(device_handle, src, count, fpos, wrcnt, mode);
        return ENOTSUP;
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
API_MOD_READ(HOSTNET, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG6(device_handle, dst, count, fpos, rdcnt, mode);
        return ENOTSUP;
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
API_MOD_IOCTL(HOSTNET, void *device_handle, int request, void *arg)
{
        hostnet_t *hdl = device_handle;

        bool no_arg = (request == IOCTL_ETHIF__START) || (request == IOCTL_ETHIF__STOP) ||
                (request == IOCTL_SOCKIF__START) || (request == IOCTL_SOCKIF__STOP);

        if (!arg && !no_arg) {
                return EINVAL;
        }

        if (request == IOCTL_SOCKIF__WAIT_EVENT) {
                return wait_event(hdl, arg); // device is not locked when thread waits
        }

        int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
        if (!err) {
                err = ethif_ioctl(hdl, request, arg);
                if (err == EBADRQC) {
                        err = sockif_ioctl(hdl, request, arg);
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
API_MOD_FLUSH(HOSTNET, void *device_handle)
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
API_MOD_STAT(HOSTNET, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);
        device_stat->st_size = 0;
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function converts result of host function to errno.
 * @param  r            result (not negative: success)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int host_errno(int r)
{
        static const u8_t ERR[] = {
                [_HOST_SOCK_EAGAIN] = EAGAIN,
                [_HOST_SOCK_EREFUSED] = ECONNREFUSED,
                [_HOST_SOCK_ERESET] = ECONNRESET,
                [_HOST_SOCK_ETIMEOUT] = ETIME,
                [_HOST_SOCK_EUNREACH] = ENXIO,
                [_HOST_SOCK_EINUSE] = EADDRINUSE,
                [_HOST_SOCK_EACCES] = EACCES,
                [_HOST_SOCK_EMSGSIZE] = EFBIG,
                [_HOST_SOCK_EMFILE] = EUSERS,
                [_HOST_SOCK_EOTHER] = EIO,
        };

        return (r >= 0) ? ESUCC : ERR[-r];
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_HOSTNET__CONFIGURE_STR)
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int configure_str(hostnet_t *hdl, const char *str)
{
        int sockets = sys_opt_get_int(str, "sockets", hdl->sockets);
        int offset = sys_opt_get_int(str, "port_offset", hdl->port_offset);

        if ((sockets < 1) || (sockets > (int)SOCKIF_MAX_SOCKETS) || (offset < 0) || (offset > UINT16_MAX)) {
                return EINVAL;
        }

        if (ETHIF_config_from_str(&hdl->eth, &hdl->configured, str) < 0) {
                return EINVAL;
        }

        if (hdl->sockmode && (sockets != hdl->sockets)) {
                return EBUSY;
        }

        hdl->sockets = sockets;
        hdl->port_offset = offset;
        hdl->public = sys_opt_get_bool(str, "public", hdl->public);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function reports events of socket.
 * @param  hdl          device handle
 * @param  s            socket
 */
//==============================================================================
static void set_event(hostnet_t *hdl, sock_t *s)
{
        hdl->events |= SOCKIF_EVENT(s - hdl->sock);
}

//==============================================================================
/**
 * @brief  Function closes stream socket (connection is finished).
 * @param  hdl          device handle
 * @param  s            socket
 * @param  error        reason
 */
//==============================================================================
static void connection_end(hostnet_t *hdl, sock_t *s, int error)
{
        if (s->fd >= 0) {
                _host_sock_close(s->fd);
                s->fd = -1;
        }

        s->state = SOCKIF_STATE__CLOSED;
        s->error = error;
        s->wait = 0;
        set_event(hdl, s);
}

//==============================================================================
/**
 * @brief  Function aborts all connections.
 * @param  hdl          device handle
 */
//==============================================================================
static void abort_connections(hostnet_t *hdl)
{
        for (size_t i = 0; i < SOCKIF_MAX_SOCKETS; i++) {
                sock_t *s = &hdl->sock[i];
                if (s->used && ((s->state == SOCKIF_STATE__CONNECTED) || (s->state == SOCKIF_STATE__CONNECTING))) {
                        connection_end(hdl, s, ECONNRESET); // not a correct end of data
                }
        }
}

//==============================================================================
/**
 * @brief  Function releases socket.
 * @param  hdl          device handle
 * @param  s            socket
 */
//==============================================================================
static void sock_free(hostnet_t *hdl, sock_t *s)
{
        if (s->fd >= 0) {
                _host_sock_close(s->fd); // data are sent by the host in the background
        }

        if (s->dgram) {
                sys_free(cast(void **, &s->dgram));
        }

        hdl->events &= ~SOCKIF_EVENT(s - hdl->sock);
        memset(s, 0, sizeof(*s));
        s->fd = -1;
}

//==============================================================================
/**
 * @brief  Function handles requests of ETHIF class.
 * @param  hdl          device handle
 * @param  request      request
 * @param  arg          argument
 * @return One of errno value (errno.h), EBADRQC: other request.
 */
//==============================================================================
static int ethif_ioctl(hostnet_t *hdl, int request, void *arg)
{
        switch (request) {
        case IOCTL_HOSTNET__CONFIGURE_STR:
                return configure_str(hdl, arg);

        case IOCTL_ETHIF__CONFIGURE:
                hdl->eth = *cast(const ETHIF_config_t *, arg);
                hdl->configured = true;
                return ESUCC;

        case IOCTL_ETHIF__START:
                if (!hdl->configured) {
                        return EPERM;
                }
                hdl->run = true;
                return ESUCC;

        case IOCTL_ETHIF__STOP:
                hdl->run = false;
                hdl->dhcp = false;
                memset(&hdl->addr, 0, sizeof(hdl->addr));
                abort_connections(hdl);
                return ESUCC;

        case IOCTL_ETHIF__GET_STATUS: {
                ETHIF_status_t *st = arg;
                memset(st, 0, sizeof(*st));
                memcpy(st->MAC, hdl->eth.MAC, sizeof(st->MAC));
                st->state = hdl->run ? ETHIF_STATE__READY : ETHIF_STATE__RESET;
                st->link_status = hdl->run ? ETHIF_LINK_STATUS__CONNECTED : ETHIF_LINK_STATUS__DISCONNECTED;
                st->speed = ETHIF_SPEED__100Mbps;
                st->duplex = ETHIF_DUPLEX__FULL;
                st->configured = hdl->configured;
                return ESUCC;
        }

        default:
                return EBADRQC;
        }
}

//==============================================================================
/**
 * @brief  Function selects port of host.
 * @param  hdl          device handle
 * @param  port         port of system
 * @return Port of host.
 */
//==============================================================================
static u16_t host_port(hostnet_t *hdl, u16_t port)
{
        return (port < PORT_DYNAMIC_FIRST) ? (port + hdl->port_offset) : port;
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
 * @brief  Function selects destination of host.
 * @param  hdl          device handle
 * @param  addr         destination of system
 * @param  port         destination port of system, changed to port of host
 * @return Address of host.
 */
//==============================================================================
static u32_t host_destination(hostnet_t *hdl, u32_t addr, u16_t *port)
{
        /* system connects to itself */
        if (((addr >> 24) == 127) || (addr && (addr == hdl->addr.address))) {
                *port = host_port(hdl, *port);
                return LOOPBACK;
        }

        /* multicast stays in the host */
        if (is_multicast(addr) && !hdl->public) {
                *port = host_port(hdl, *port);
        }

        return addr;
}

//==============================================================================
/**
 * @brief  Function converts source port of host to port of system.
 * @param  hdl          device handle
 * @param  addr         source address
 * @param  port         source port of host
 * @return Port of system.
 */
//==============================================================================
static u16_t source_port(hostnet_t *hdl, u32_t addr, u16_t port)
{
        bool own = (addr >> 24) == 127;
        return (own && (port >= hdl->port_offset) && (port < PORT_DYNAMIC_FIRST)) ? (port - hdl->port_offset) : port;
}

//==============================================================================
/**
 * @brief  Function binds socket to its port.
 * @param  hdl          device handle
 * @param  s            socket
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int bind_port(hostnet_t *hdl, sock_t *s)
{
        if (s->group) {
                return host_errno(_host_sock_bind_group(s->fd, host_port(hdl, s->port), s->group, !hdl->public));
        }

        // dynamic port is used to communicate with any host
        bool any = hdl->public || (s->port >= PORT_DYNAMIC_FIRST);
        return host_errno(_host_sock_bind(s->fd, any ? 0 : LOOPBACK, host_port(hdl, s->port)));
}

//==============================================================================
/**
 * @brief  Function opens and binds datagram socket of host.
 * @param  hdl          device handle
 * @param  s            socket
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int open_datagram(hostnet_t *hdl, sock_t *s)
{
        s->fd = _host_sock_open(false, DGRAM_BUF_SIZE);
        if (s->fd < 0) {
                int err = host_errno(s->fd);
                s->fd = -1;
                return err;
        }

        if (!hdl->public) {
                _host_sock_multicast_local(s->fd);
        }

        return bind_port(hdl, s);
}

//==============================================================================
/**
 * @brief  Function joins or leaves multicast group. Socket of host is opened
 *         again, because the group is received by other address.
 * @param  hdl          device handle
 * @param  s            socket
 * @param  group        group
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int set_group(hostnet_t *hdl, sock_t *s, const SOCKIF_group_t *group)
{
        if ((s->type != SOCKIF_TYPE__DATAGRAM) || !is_multicast(group->address)) {
                return EINVAL;
        }

        if (group->join && s->group) {
                return (s->group == group->address) ? EADDRINUSE : ENOSPC; // one group as in W5500
        }

        if (!group->join && (s->group != group->address)) {
                return ENOENT;
        }

        _host_sock_close(s->fd);
        s->group = group->join ? group->address : 0;
        s->dg_len = 0;
        s->wait = _HOST_SOCK_POLL_RX;

        int err = open_datagram(hdl, s);
        if (err && group->join) {
                if (s->fd >= 0) {
                        _host_sock_close(s->fd);
                }
                s->group = 0;
                open_datagram(hdl, s);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function finds free socket.
 * @param  hdl          device handle
 * @param  reserved     reserved sockets can be used
 * @return Socket or NULL.
 */
//==============================================================================
static sock_t *find_free(hostnet_t *hdl, bool reserved)
{
        sock_t *found = NULL;
        size_t free = 0;

        for (size_t i = 0; i < hdl->sockets; i++) {
                if (!hdl->sock[i].used) {
                        free++;
                        found = found ? found : &hdl->sock[i];
                }
        }

        return (free > (reserved ? 0U : hdl->reserved)) ? found : NULL;
}

//==============================================================================
/**
 * @brief  Function opens socket.
 * @param  hdl          device handle
 * @param  open         parameters
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_open(hostnet_t *hdl, SOCKIF_open_t *open)
{
        sock_t *s = find_free(hdl, open->flags & SOCKIF_OPEN__RESERVED);
        if (!s) {
                return EUSERS;
        }

        if ((open->type == SOCKIF_TYPE__RAW) && (open->protocol != PROTO_ICMP)) {
                return ENOTSUP;
        }

        if (open->type != SOCKIF_TYPE__DATAGRAM) {
                int fd = (open->type == SOCKIF_TYPE__RAW) ? _host_sock_open_icmp() : _host_sock_open(true, BUF_SIZE);
                if (fd < 0) {
                        return host_errno(fd);
                }
                s->fd = fd;
        }

        s->type = open->type;
        s->port = open->port;
        s->state = SOCKIF_STATE__CLOSED;
        s->error = ENOTCONN;

        if (open->type != SOCKIF_TYPE__STREAM) {
                int err = (open->type == SOCKIF_TYPE__DATAGRAM) ? open_datagram(hdl, s) : ESUCC;
                if (err) {
                        sock_free(hdl, s);
                        return err;
                }
                s->state = SOCKIF_STATE__OPEN;
                s->error = ESUCC;
                s->wait = _HOST_SOCK_POLL_RX;
        }

        s->used = true;
        open->sock = s - hdl->sock;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function updates state of connecting socket.
 * @param  hdl          device handle
 * @param  s            socket
 */
//==============================================================================
static void update_connecting(hostnet_t *hdl, sock_t *s)
{
        int err = host_errno(_host_sock_connect_result(s->fd));
        if (!err) {
                s->state = SOCKIF_STATE__CONNECTED;
                s->error = ESUCC;
                s->wait = _HOST_SOCK_POLL_RX;
                set_event(hdl, s);

        } else if (err != EAGAIN) {
                connection_end(hdl, s, err);
        }
}

//==============================================================================
/**
 * @brief  Function accepts connection.
 * @param  hdl          device handle
 * @param  s            listening socket
 * @param  acc          new connection
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_accept(hostnet_t *hdl, sock_t *s, SOCKIF_accept_t *acc)
{
        if (s->state != SOCKIF_STATE__LISTENING) {
                return EINVAL;
        }

        s->wait |= _HOST_SOCK_POLL_RX;

        sock_t *n = find_free(hdl, false);
        if (!n) {
                return EAGAIN; // connection waits in the host
        }

        int fd = _host_sock_accept(s->fd, &acc->address, &acc->port, BUF_SIZE);
        if (fd < 0) {
                return host_errno(fd);
        }

        n->fd = fd;
        n->used = true;
        n->type = SOCKIF_TYPE__STREAM;
        n->state = SOCKIF_STATE__CONNECTED;
        n->port = s->port;
        n->raddr = acc->address;
        n->rport = acc->port;
        n->wait = _HOST_SOCK_POLL_RX;
        acc->new_sock = n - hdl->sock;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function sends data.
 * @param  hdl          device handle
 * @param  s            socket
 * @param  data         data
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_send(hostnet_t *hdl, sock_t *s, SOCKIF_data_t *data)
{
        u32_t addr = 0;
        u16_t port = 0;

        if (s->type != SOCKIF_TYPE__STREAM) {
                if (data->len > MAX_DGRAM) {
                        return EFBIG;
                }
                port = data->port;
                addr = host_destination(hdl, data->address, &port);
                s->own = (addr == LOOPBACK) ? data->address : 0;

        } else if (s->state != SOCKIF_STATE__CONNECTED) {
                return s->error ? s->error : ENOTCONN;
        }

        int r = (s->type == SOCKIF_TYPE__RAW) ? _host_sock_send_icmp(s->fd, data->buf, data->len, addr)
                                              : _host_sock_send(s->fd, data->buf, data->len, addr, port);
        if (r >= 0) {
                data->count = r;
                return ESUCC;
        }

        int err = host_errno(r);
        if (err == EAGAIN) {
                s->wait |= _HOST_SOCK_POLL_TX;
        } else if (s->type == SOCKIF_TYPE__STREAM) {
                connection_end(hdl, s, err);
        } else if (err == ECONNREFUSED) {
                data->count = data->len; // ICMP response to previous datagram
                err = ESUCC;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function receives datagram.
 * @param  hdl          device handle
 * @param  s            socket
 * @param  data         buffer
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int recv_datagram(hostnet_t *hdl, sock_t *s, SOCKIF_data_t *data)
{
        if (!s->dgram) {
                int err = sys_malloc(MAX_DGRAM, cast(void **, &s->dgram));
                if (err) {
                        return err;
                }
        }

        if (s->dg_len == 0) {
                bool raw = (s->type == SOCKIF_TYPE__RAW);
                int r = raw ? _host_sock_recv_icmp(s->fd, s->dgram, MAX_DGRAM, &s->raddr)
                            : _host_sock_recv(s->fd, s->dgram, MAX_DGRAM, &s->raddr, &s->rport);
                if (r < 0) {
                        int err = host_errno(r);
                        s->wait |= _HOST_SOCK_POLL_RX;
                        return (err == ECONNREFUSED) ? EAGAIN : err;
                }
                s->rport = raw ? 0 : source_port(hdl, s->raddr, s->rport);
                if (raw && s->own && (s->raddr == LOOPBACK)) {
                        s->raddr = s->own;
                }
                s->dg_len = r;
                s->dg_pos = 0;
        }

        size_t n = min(data->len, s->dg_len);
        memcpy(data->buf, s->dgram + s->dg_pos, n);
        data->count = n;
        data->address = s->raddr;
        data->port = s->rport;

        s->dg_pos += n;
        s->dg_len = (data->flags & SOCKIF_RECV__KEEP) ? (s->dg_len - n) : 0;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function receives data.
 * @param  hdl          device handle
 * @param  s            socket
 * @param  data         buffer
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_recv(hostnet_t *hdl, sock_t *s, SOCKIF_data_t *data)
{
        if (s->type != SOCKIF_TYPE__STREAM) {
                return recv_datagram(hdl, s, data);
        }

        if (s->state != SOCKIF_STATE__CONNECTED) {
                return s->error ? s->error : ENOTCONN;
        }

        u32_t addr;
        u16_t port;
        int r = _host_sock_recv(s->fd, data->buf, data->len, &addr, &port);
        if (r > 0) {
                data->count = r;
                return ESUCC;
        }

        if (r == 0) {
                return ENOTCONN; // remote side finished sending
        }

        int err = host_errno(r);
        if (err == EAGAIN) {
                s->wait |= _HOST_SOCK_POLL_RX;
        } else {
                connection_end(hdl, s, err);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function handles requests of opened socket.
 * @param  hdl          device handle
 * @param  request      request
 * @param  arg          argument
 * @param  s            socket
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sock_ioctl(hostnet_t *hdl, int request, void *arg, sock_t *s)
{
        if (request == IOCTL_SOCKIF__CLOSE) {
                sock_free(hdl, s);
                return ESUCC;
        }

        if (request == IOCTL_SOCKIF__GET_SOCKET) {
                SOCKIF_socket_t *st = arg;
                if (s->state == SOCKIF_STATE__CONNECTING) {
                        update_connecting(hdl, s);
                }
                st->state = s->state;
                st->error = s->error;
                st->address = s->raddr;
                st->port = s->rport;
                return ESUCC;
        }

        switch (request) {
        case IOCTL_SOCKIF__CONNECT: {
                const SOCKIF_peer_t *peer = arg;

                if (!hdl->run) {
                        return ENONET;
                }

                if ((s->type != SOCKIF_TYPE__STREAM) || (s->state != SOCKIF_STATE__CLOSED) || (s->fd < 0)) {
                        return EINVAL;
                }

                // local port of connection is selected by the host
                u16_t port = peer->port;
                u32_t addr = host_destination(hdl, peer->address, &port);

                int err = host_errno(_host_sock_connect(s->fd, addr, port));
                if (!err) {
                        s->raddr = peer->address;
                        s->rport = peer->port;
                        s->state = SOCKIF_STATE__CONNECTING;
                        s->error = ESUCC;
                        s->wait = _HOST_SOCK_POLL_TX;
                }
                return err;
        }

        case IOCTL_SOCKIF__LISTEN: {
                if ((s->type != SOCKIF_TYPE__STREAM) || (s->state != SOCKIF_STATE__CLOSED) || (s->fd < 0)) {
                        return EINVAL;
                }

                int err = bind_port(hdl, s);
                if (!err) {
                        err = host_errno(_host_sock_listen(s->fd));
                }
                if (!err) {
                        s->state = SOCKIF_STATE__LISTENING;
                        s->error = ESUCC;
                        s->wait = _HOST_SOCK_POLL_RX;
                }
                return err;
        }

        case IOCTL_SOCKIF__ACCEPT:
                return sock_accept(hdl, s, arg);

        case IOCTL_SOCKIF__SEND:
                return hdl->run ? sock_send(hdl, s, arg) : ENONET;

        case IOCTL_SOCKIF__RECV:
                return sock_recv(hdl, s, arg);

        case IOCTL_SOCKIF__SHUTDOWN: {
                const SOCKIF_shutdown_t *sh = arg;
                if (s->state != SOCKIF_STATE__CONNECTED) {
                        return ENOTCONN;
                }
                _host_sock_shutdown(s->fd, sh->how & SOCKIF_SHUTDOWN__RD, sh->how & SOCKIF_SHUTDOWN__WR);
                return ESUCC;
        }

        case IOCTL_SOCKIF__SET_KEEPALIVE: {
                const SOCKIF_keepalive_t *ka = arg;
                if ((s->type != SOCKIF_TYPE__STREAM) || (s->fd < 0)) {
                        return EINVAL;
                }
                return host_errno(_host_sock_keepalive(s->fd, ka->period));
        }

        case IOCTL_SOCKIF__SET_GROUP:
                return set_group(hdl, s, arg);

        default:
                return EBADRQC;
        }
}

//==============================================================================
/**
 * @brief  Function handles requests of SOCKIF class.
 * @param  hdl          device handle
 * @param  request      request
 * @param  arg          argument
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int sockif_ioctl(hostnet_t *hdl, int request, void *arg)
{
        i8_t sock = SOCKIF_SOCK_NONE;

        if ((request != IOCTL_SOCKIF__GET_INFO) && (request != IOCTL_SOCKIF__START) && !hdl->sockmode) {
                return EPERM;
        }

        switch (request) {
        case IOCTL_SOCKIF__GET_INFO: {
                SOCKIF_info_t *info = arg;
                info->sockets = hdl->sockets;
                info->flags = SOCKIF_FLAG__DHCP | SOCKIF_FLAG__RESOLVE | SOCKIF_FLAG__LOOPBACK | SOCKIF_FLAG__RAW |
                        SOCKIF_FLAG__MULTICAST;
                info->max_dgram = MAX_DGRAM;
                info->rx_bufsize = BUF_SIZE;
                return ESUCC;
        }

        case IOCTL_SOCKIF__START:
                if (hdl->sockmode) {
                        return EBUSY;
                }
                if (!hdl->configured) {
                        return EPERM;
                }
                for (size_t i = 0; i < SOCKIF_MAX_SOCKETS; i++) {
                        hdl->sock[i].fd = -1;
                }
                memset(&hdl->addr, 0, sizeof(hdl->addr));
                hdl->reserved = 0;
                hdl->events = 0;
                hdl->sockmode = true;
                hdl->run = true;
                return ESUCC;

        case IOCTL_SOCKIF__STOP:
                for (size_t i = 0; i < SOCKIF_MAX_SOCKETS; i++) {
                        if (hdl->sock[i].used) {
                                sock_free(hdl, &hdl->sock[i]);
                        }
                }
                hdl->sockmode = false;
                hdl->run = false;
                return ESUCC;

        case IOCTL_SOCKIF__SET_ADDRESS:
                if (cast(const SOCKIF_address_t *, arg)->address != hdl->addr.address) {
                        abort_connections(hdl);
                }
                hdl->addr = *cast(const SOCKIF_address_t *, arg);
                return ESUCC;

        case IOCTL_SOCKIF__GET_ADDRESS:
                *cast(SOCKIF_address_t *, arg) = hdl->addr;
                return ESUCC;

        case IOCTL_SOCKIF__DHCP:
                hdl->dhcp = *cast(const bool *, arg);
                if (hdl->dhcp) {
                        hdl->addr.address = _host_sock_local_address();
                        hdl->addr.mask = 0xFFFFFF00;
                        hdl->addr.gateway = 0;
                }
                return ESUCC;

        case IOCTL_SOCKIF__RESOLVE: {
                SOCKIF_resolve_t *res = arg;
                return host_errno(_host_sock_resolve(res->name, &res->address));
        }

        case IOCTL_SOCKIF__RESERVE:
                hdl->reserved = *cast(const u8_t *, arg);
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

        if ((sock < 0) || (sock >= (int)SOCKIF_MAX_SOCKETS) || !hdl->sock[sock].used) {
                return EBADF;
        }

        return sock_ioctl(hdl, request, arg, &hdl->sock[sock]);
}

//==============================================================================
/**
 * @brief  Function waits for events of sockets.
 * @param  hdl          device handle
 * @param  ev           timeout and events
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int wait_event(hostnet_t *hdl, SOCKIF_event_t *ev)
{
        clock_t tref = sys_get_uptime_ms();

        for (;;) {
                int err = sys_mutex_lock(hdl->mtx, MUTEX_TIMEOUT);
                if (err) {
                        return err;
                }

                for (size_t i = 0; hdl->run && (i < SOCKIF_MAX_SOCKETS); i++) {
                        sock_t *s = &hdl->sock[i];
                        if (!s->used || (s->fd < 0) || !s->wait) {
                                continue;
                        }

                        int active = _host_sock_poll(s->fd, s->wait);
                        if (active) {
                                // reported once, the next event is reported when stack waits again
                                s->wait &= ~active;
                                if (s->state == SOCKIF_STATE__CONNECTING) {
                                        update_connecting(hdl, s);
                                }
                                set_event(hdl, s);
                        }
                }

                ev->events = hdl->events;
                hdl->events = 0;

                sys_mutex_unlock(hdl->mtx);

                if (ev->events) {
                        return ESUCC;
                }

                if (sys_is_time_expired(tref, ev->timeout_ms)) {
                        return ETIME;
                }

                sys_sleep_ms(POLL_PERIOD_MS);
        }
}

/*==============================================================================
  End of file
==============================================================================*/
