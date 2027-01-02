/*==============================================================================
@file    hostsock.c

@author  Daniel Zorychta

@brief   Sockets of the host operating system for the POSIX simulator (HOSTNET driver).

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

/*
 * NOTE: the file uses host headers, see host.c.
 */

/*==============================================================================
  Include files
==============================================================================*/
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include "FreeRTOS.h"
#include "task.h"
#include "host.h"

/*==============================================================================
  Local macros
==============================================================================*/
/* host library is used in critical section (see host.h) */
#define lock()   vPortEnterCritical()
#define unlock() vPortExitCritical()

/*==============================================================================
  Local object types
==============================================================================*/
enum resolver_state {
        RESOLVER_IDLE,
        RESOLVER_BUSY,
        RESOLVER_READY,
};

/*==============================================================================
  Local objects
==============================================================================*/
/* name resolving is blocking, so it is done by a host thread (one name at a time) */
static struct {
        pthread_mutex_t mtx;
        enum resolver_state state;
        char name[256];
        uint32_t addr; /* 0: name is unknown */
} resolver = {.mtx = PTHREAD_MUTEX_INITIALIZER};

/*==============================================================================
  Function definitions
==============================================================================*/
//==============================================================================
/**
 * @brief  Convert errno to result of functions.
 *
 * @param  err          errno
 *
 * @return Negative error.
 */
//==============================================================================
static int result(int err)
{
        switch (err) {
        case EAGAIN:
        case EINTR:
        case EINPROGRESS:
        case ENOBUFS:
                return -_HOST_SOCK_EAGAIN;
        case ECONNREFUSED:
                return -_HOST_SOCK_EREFUSED;
        case ECONNRESET:
        case EPIPE:
                return -_HOST_SOCK_ERESET;
        case ETIMEDOUT:
                return -_HOST_SOCK_ETIMEOUT;
        case EHOSTUNREACH:
        case ENETUNREACH:
        case ENETDOWN:
        case EADDRNOTAVAIL:
                return -_HOST_SOCK_EUNREACH;
        case EADDRINUSE:
                return -_HOST_SOCK_EINUSE;
        case EACCES:
        case EPERM:
                return -_HOST_SOCK_EACCES;
        case EMSGSIZE:
                return -_HOST_SOCK_EMSGSIZE;
        case EMFILE:
        case ENFILE:
                return -_HOST_SOCK_EMFILE;
        default:
                return -_HOST_SOCK_EOTHER;
        }
}

//==============================================================================
/**
 * @brief  Create socket address.
 *
 * @param  addr         IPv4 address
 * @param  port         port
 *
 * @return Address.
 */
//==============================================================================
static struct sockaddr_in make_addr(uint32_t addr, uint16_t port)
{
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(addr);
        sa.sin_port = htons(port);
        return sa;
}

//==============================================================================
/**
 * @brief  Set size of socket buffers.
 *
 * @param  fd           socket
 * @param  size         size [B]
 */
//==============================================================================
static void set_buffers(int fd, int size)
{
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
}

//==============================================================================
/**
 * @brief  Open socket.
 *
 * @param  stream       TCP (true) or UDP
 * @param  bufsize      size of socket buffers [B]
 *
 * @return Socket or error.
 */
//==============================================================================
int _host_sock_open(bool stream, int bufsize)
{
        lock();
        int fd = socket(AF_INET, (stream ? SOCK_STREAM : SOCK_DGRAM) | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) {
                fd = result(errno);
        } else {
                int on = 1;
                set_buffers(fd, bufsize);
                if (stream) {
                        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
                        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
                } else {
                        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
                }
        }
        unlock();

        return fd;
}

//==============================================================================
/**
 * @brief  Open ICMP socket. Unprivileged ping socket is used (range of groups:
 *         net.ipv4.ping_group_range), or raw socket if the host does not allow
 *         it.
 *
 * @return Socket or error.
 */
//==============================================================================
int _host_sock_open_icmp(void)
{
        lock();
        int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP);
        if (fd < 0) {
                fd = socket(AF_INET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP);
        }
        if (fd < 0) {
                fd = result(errno);
        }
        unlock();

        return fd;
}

//==============================================================================
/**
 * @brief  Bind socket.
 *
 * @param  fd           socket
 * @param  addr         address (0: any)
 * @param  port         port
 *
 * @return 0 or error.
 */
//==============================================================================
int _host_sock_bind(int fd, uint32_t addr, uint16_t port)
{
        struct sockaddr_in sa = make_addr(addr, port);

        lock();
        int r = (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) ? 0 : result(errno);
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Select loopback interface of the host for sent multicast datagrams.
 *
 * @param  fd           socket
 */
//==============================================================================
void _host_sock_multicast_local(int fd)
{
        struct in_addr lo = {.s_addr = htonl(INADDR_LOOPBACK)};

        lock();
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &lo, sizeof(lo));
        unlock();
}

//==============================================================================
/**
 * @brief  Bind datagram socket and join multicast group. Port can be shared
 *         with other programs of the host.
 *
 * @param  fd           socket (not bound)
 * @param  port         port
 * @param  group        group address
 * @param  local        only loopback interface of the host is used
 *
 * @return 0 or error.
 */
//==============================================================================
int _host_sock_bind_group(int fd, uint16_t port, uint32_t group, bool local)
{
        struct sockaddr_in sa = make_addr(INADDR_ANY, port);
        struct ip_mreq mreq = {
                .imr_multiaddr.s_addr = htonl(group),
                .imr_interface.s_addr = htonl(local ? INADDR_LOOPBACK : INADDR_ANY),
        };
        int on = 1, off = 0;

        lock();
        int r = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        if ((r == 0) && local) {
                r = setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, "lo", 2);
        }
        if (r == 0) {
                r = bind(fd, (struct sockaddr *)&sa, sizeof(sa));
        }
        if (r == 0) {
                r = setsockopt(fd, IPPROTO_IP, IP_MULTICAST_ALL, &off, sizeof(off));
        }
        if (r == 0) {
                r = setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
        }
        r = (r == 0) ? 0 : result(errno);
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Listen on socket.
 *
 * @param  fd           socket
 *
 * @return 0 or error.
 */
//==============================================================================
int _host_sock_listen(int fd)
{
        lock();
        int r = (listen(fd, 1) == 0) ? 0 : result(errno);
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Accept connection.
 *
 * @param  fd           listening socket
 * @param  addr         remote address
 * @param  port         remote port
 * @param  bufsize      size of socket buffers [B]
 *
 * @return Socket or error.
 */
//==============================================================================
int _host_sock_accept(int fd, uint32_t *addr, uint16_t *port, int bufsize)
{
        struct sockaddr_in sa;
        socklen_t len = sizeof(sa);

        lock();
        int r = accept4(fd, (struct sockaddr *)&sa, &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (r < 0) {
                r = result(errno);
        } else {
                int on = 1;
                setsockopt(r, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
                set_buffers(r, bufsize);
                *addr = ntohl(sa.sin_addr.s_addr);
                *port = ntohs(sa.sin_port);
        }
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Start connection.
 *
 * @param  fd           socket
 * @param  addr         remote address
 * @param  port         remote port
 *
 * @return 0 (connection is started) or error.
 */
//==============================================================================
int _host_sock_connect(int fd, uint32_t addr, uint16_t port)
{
        struct sockaddr_in sa = make_addr(addr, port);

        lock();
        int r = (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) ? 0 : result(errno);
        unlock();

        return (r == -_HOST_SOCK_EAGAIN) ? 0 : r;
}

//==============================================================================
/**
 * @brief  Get result of connection.
 *
 * @param  fd           socket
 *
 * @return 0 if connected, -_HOST_SOCK_EAGAIN if in progress, otherwise error.
 */
//==============================================================================
int _host_sock_connect_result(int fd)
{
        struct pollfd pfd = {.fd = fd, .events = POLLOUT};
        int err = 0;
        socklen_t len = sizeof(err);

        lock();
        int r = -_HOST_SOCK_EAGAIN;
        if (poll(&pfd, 1, 0) > 0) {
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
                r = err ? result(err) : 0;
        }
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Send data.
 *
 * @param  fd           socket
 * @param  buf          data
 * @param  len          size of data
 * @param  addr         destination address
 * @param  port         destination port (0: connected socket)
 *
 * @return Number of sent bytes or error.
 */
//==============================================================================
int _host_sock_send(int fd, const void *buf, size_t len, uint32_t addr, uint16_t port)
{
        struct sockaddr_in sa = make_addr(addr, port);

        lock();
        ssize_t n = sendto(fd, buf, len, MSG_NOSIGNAL, port ? (struct sockaddr *)&sa : NULL, port ? sizeof(sa) : 0);
        int r = (n >= 0) ? (int)n : result(errno);
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Receive data.
 *
 * @param  fd           socket
 * @param  buf          buffer
 * @param  len          buffer size
 * @param  addr         source address (datagram)
 * @param  port         source port (datagram)
 *
 * @return Number of received bytes (0: end of connection) or error.
 */
//==============================================================================
int _host_sock_recv(int fd, void *buf, size_t len, uint32_t *addr, uint16_t *port)
{
        struct sockaddr_in sa;
        socklen_t salen = sizeof(sa);
        memset(&sa, 0, sizeof(sa));

        lock();
        ssize_t n = recvfrom(fd, buf, len, 0, (struct sockaddr *)&sa, &salen);
        int r = (n >= 0) ? (int)n : result(errno);
        unlock();

        *addr = ntohl(sa.sin_addr.s_addr);
        *port = ntohs(sa.sin_port);

        return r;
}

//==============================================================================
/**
 * @brief  Get type of socket.
 *
 * @param  fd           socket
 *
 * @return SOCK_*
 */
//==============================================================================
static int get_type(int fd)
{
        int type = 0;
        socklen_t len = sizeof(type);
        getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len);
        return type;
}

//==============================================================================
/**
 * @brief  Send ICMP message.
 *
 * @param  fd           ICMP socket
 * @param  buf          ICMP message
 * @param  len          size of message
 * @param  addr         destination address
 *
 * @return Number of sent bytes or error.
 */
//==============================================================================
int _host_sock_send_icmp(int fd, const void *buf, size_t len, uint32_t addr)
{
        struct sockaddr_in sa;
        socklen_t salen = sizeof(sa);
        memset(&sa, 0, sizeof(sa));

        lock();
        if ((get_type(fd) == SOCK_DGRAM) && (len >= 8) && (getsockname(fd, (struct sockaddr *)&sa, &salen) == 0) &&
                (sa.sin_port == 0)) {
                /* the host sets ID of messages to port of ping socket, so ID of program is used as the port */
                sa = make_addr(INADDR_ANY, 0);
                memcpy(&sa.sin_port, (const uint8_t *)buf + 4, sizeof(sa.sin_port));
                bind(fd, (struct sockaddr *)&sa, sizeof(sa));
        }

        sa = make_addr(addr, 0);
        ssize_t n = sendto(fd, buf, len, MSG_NOSIGNAL, (struct sockaddr *)&sa, sizeof(sa));
        int r = (n >= 0) ? (int)n : result(errno);
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Receive ICMP message.
 *
 * @param  fd           ICMP socket
 * @param  buf          buffer for message without IP header
 * @param  len          buffer size
 * @param  addr         source address
 *
 * @return Size of message or error.
 */
//==============================================================================
int _host_sock_recv_icmp(int fd, void *buf, size_t len, uint32_t *addr)
{
        struct sockaddr_in sa;
        uint8_t ip[20]; /* raw socket returns also IP header (the host does not use IP options) */
        struct iovec iov[2] = {{.iov_base = ip, .iov_len = sizeof(ip)}, {.iov_base = buf, .iov_len = len}};
        memset(&sa, 0, sizeof(sa));

        lock();
        bool raw = (get_type(fd) == SOCK_RAW);
        struct msghdr msg = {
                .msg_name = &sa,
                .msg_namelen = sizeof(sa),
                .msg_iov = raw ? iov : &iov[1],
                .msg_iovlen = raw ? 2 : 1,
        };
        ssize_t n = recvmsg(fd, &msg, 0);
        int r = (n >= 0) ? (int)n : result(errno);
        unlock();

        if (raw && (r >= 0)) {
                r = (r > (int)sizeof(ip)) ? (r - (int)sizeof(ip)) : -_HOST_SOCK_EAGAIN;
        }

        *addr = ntohl(sa.sin_addr.s_addr);

        return r;
}

//==============================================================================
/**
 * @brief  Set TCP keep alive.
 *
 * @param  fd           socket
 * @param  period_s     period [s], 0: disabled
 *
 * @return 0 or error.
 */
//==============================================================================
int _host_sock_keepalive(int fd, unsigned period_s)
{
        int on = period_s > 0;
        int val = (int)period_s;

        lock();
        int r = setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
        if ((r == 0) && on) {
                r = setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &val, sizeof(val));
        }
        r = (r == 0) ? 0 : result(errno);
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Shutdown connection.
 *
 * @param  fd           socket
 * @param  rd           receive direction
 * @param  wr           send direction
 */
//==============================================================================
void _host_sock_shutdown(int fd, bool rd, bool wr)
{
        if (rd || wr) {
                lock();
                shutdown(fd, (rd && wr) ? SHUT_RDWR : (rd ? SHUT_RD : SHUT_WR));
                unlock();
        }
}

//==============================================================================
/**
 * @brief  Close socket.
 *
 * @param  fd           socket
 */
//==============================================================================
void _host_sock_close(int fd)
{
        lock();
        close(fd);
        unlock();
}

//==============================================================================
/**
 * @brief  Check events of socket.
 *
 * @param  fd           socket
 * @param  events       events to check (_HOST_SOCK_POLL_*)
 *
 * @return Active events (error of socket: all checked events).
 */
//==============================================================================
int _host_sock_poll(int fd, int events)
{
        struct pollfd pfd = {
                .fd = fd,
                .events = ((events & _HOST_SOCK_POLL_RX) ? POLLIN : 0) | ((events & _HOST_SOCK_POLL_TX) ? POLLOUT : 0),
        };
        int r = 0;

        lock();
        if (poll(&pfd, 1, 0) > 0) {
                if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                        r = events;
                } else {
                        r = ((pfd.revents & POLLIN) ? _HOST_SOCK_POLL_RX : 0) |
                                ((pfd.revents & POLLOUT) ? _HOST_SOCK_POLL_TX : 0);
                }
        }
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Get address of host used for connections with other hosts.
 *
 * @return Address (127.0.0.1 if the host is not connected to a network).
 */
//==============================================================================
uint32_t _host_sock_local_address(void)
{
        /* connect of datagram socket only selects the interface, nothing is sent */
        struct sockaddr_in sa = make_addr(0xC0000201 /* 192.0.2.1, TEST-NET-1 */, 9);
        socklen_t len = sizeof(sa);
        uint32_t addr = INADDR_LOOPBACK;

        lock();
        int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
                if ((connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) &&
                        (getsockname(fd, (struct sockaddr *)&sa, &len) == 0)) {
                        addr = ntohl(sa.sin_addr.s_addr);
                }
                close(fd);
        }
        unlock();

        return addr;
}

//==============================================================================
/**
 * @brief  Thread of name resolving.
 *
 * @param  arg          not used
 *
 * @return NULL
 */
//==============================================================================
static void *resolver_thread(void *arg)
{
        (void)arg;

        struct addrinfo hints;
        struct addrinfo *info = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;

        uint32_t addr = 0;
        if ((getaddrinfo(resolver.name, NULL, &hints, &info) == 0) && info) {
                addr = ntohl(((struct sockaddr_in *)info->ai_addr)->sin_addr.s_addr);
                freeaddrinfo(info);
        }

        pthread_mutex_lock(&resolver.mtx);
        resolver.addr = addr;
        resolver.state = RESOLVER_READY;
        pthread_mutex_unlock(&resolver.mtx);

        return NULL;
}

//==============================================================================
/**
 * @brief  Resolve host name. Function is called until result is known.
 *
 * @param  name         host name
 * @param  addr         address
 *
 * @return 0, -_HOST_SOCK_EAGAIN if in progress, otherwise error.
 */
//==============================================================================
int _host_sock_resolve(const char *name, uint32_t *addr)
{
        int r = -_HOST_SOCK_EAGAIN;

        if (strlen(name) >= sizeof(resolver.name)) {
                return -_HOST_SOCK_EUNREACH;
        }

        lock();
        pthread_mutex_lock(&resolver.mtx);

        if ((resolver.state == RESOLVER_READY) && (strcmp(resolver.name, name) == 0)) {
                resolver.state = RESOLVER_IDLE;
                *addr = resolver.addr;
                r = resolver.addr ? 0 : -_HOST_SOCK_EUNREACH;

        } else if (resolver.state != RESOLVER_BUSY) {
                strcpy(resolver.name, name);
                resolver.state = RESOLVER_BUSY;

                /* signals of the simulator (tick) are handled only by its threads */
                pthread_t thread;
                sigset_t all, old;
                sigfillset(&all);
                pthread_sigmask(SIG_SETMASK, &all, &old);
                int err = pthread_create(&thread, NULL, resolver_thread, NULL);
                pthread_sigmask(SIG_SETMASK, &old, NULL);

                if (err == 0) {
                        pthread_detach(thread);
                } else {
                        resolver.state = RESOLVER_IDLE;
                        r = -_HOST_SOCK_EOTHER;
                }
        }

        pthread_mutex_unlock(&resolver.mtx);
        unlock();

        return r;
}

/*==============================================================================
  End of file
==============================================================================*/
