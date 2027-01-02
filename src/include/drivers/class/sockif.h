/*==============================================================================
@file    sockif.h

@author  Daniel Zorychta

@brief   Interface of network devices with hardware sockets (own TCP/IP stack).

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

/**
 * @defgroup drv-class-sockif Hardware sockets interface (SOCKIF)
 *
 * Class of network devices which have own TCP/IP stack and give sockets instead
 * of Ethernet frames (e.g. W5500, modems controlled by AT commands). Devices
 * are used by the network stack net/inethw (INET family, selected in the
 * configuration instead of lwIP). The class describes operations on sockets,
 * not registers of a chip: all differences of devices are hidden in drivers, so
 * a new device needs only a new driver.
 *
 * Rules for drivers:
 *
 * \li The driver also handles requests of ETHIF class (class/ethif.h):
 *     IOCTL_ETHIF__CONFIGURE, IOCTL_ETHIF__START, IOCTL_ETHIF__STOP and
 *     IOCTL_ETHIF__GET_STATUS, so the interface is configured in the same way
 *     as other Ethernet interfaces (netmgr, ifconfig) and the link state and
 *     the MAC address are read by IOCTL_ETHIF__GET_STATUS.
 * \li All requests except of IOCTL_SOCKIF__WAIT_EVENT are non-blocking: when
 *     operation cannot be done now then EAGAIN is returned and the event of
 *     the socket is reported when it is worth to try again. Waiting, timeouts
 *     and wake up of threads are done by the stack.
 * \li Requests are called by many threads at the same time (also when other
 *     thread waits in IOCTL_SOCKIF__WAIT_EVENT).
 * \li Socket ID (0..31) is a number selected by the driver, it does not have
 *     to be a number of socket in the device. The ID can be used again after
 *     IOCTL_SOCKIF__CLOSE.
 * \li Addresses and ports are in host byte order (a.b.c.d is
 *     (a << 24) | (b << 16) | (c << 8) | d).
 * \li Not supported optional request returns ENOTSUP (see flags of
 *     SOCKIF_info_t).
 * \li Listening and datagram sockets stay open when the address is changed or
 *     the interface is stopped and started again (IOCTL_ETHIF__STOP,
 *     IOCTL_ETHIF__START), connections are aborted (ECONNRESET).
 */
/**@{*/

#ifndef _SOCKIF_IOCTL_H_
#define _SOCKIF_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "../ioctl_macros.h"
#include "ethif.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** Maximal number of sockets (range of socket ID). */
#define SOCKIF_MAX_SOCKETS 32U

/** Not existing socket. */
#define SOCKIF_SOCK_NONE (-1)

/** Event of interface (IOCTL_SOCKIF__WAIT_EVENT): events of socket. */
#define SOCKIF_EVENT(sock) (1UL << (sock))

/* Flags of device (SOCKIF_info_t) */
#define SOCKIF_FLAG__DHCP      (1 << 0) /*!< device has DHCP client (IOCTL_SOCKIF__DHCP). */
#define SOCKIF_FLAG__RESOLVE   (1 << 1) /*!< device resolves names (IOCTL_SOCKIF__RESOLVE). */
#define SOCKIF_FLAG__LOOPBACK  (1 << 2) /*!< own address and 127.0.0.0/8 are reachable. */
#define SOCKIF_FLAG__RAW       (1 << 3) /*!< raw sockets (SOCKIF_TYPE__RAW). */
#define SOCKIF_FLAG__MULTICAST (1 << 4) /*!< multicast groups (IOCTL_SOCKIF__SET_GROUP). */

/* Flags of new socket (SOCKIF_open_t) */
#define SOCKIF_OPEN__RESERVED (1 << 0) /*!< reserved socket can be used (IOCTL_SOCKIF__RESERVE). */

/* Flags of received data (SOCKIF_data_t) */
#define SOCKIF_RECV__KEEP (1 << 0) /*!< not read rest of datagram is returned by next request. */

/* Directions of IOCTL_SOCKIF__SHUTDOWN */
#define SOCKIF_SHUTDOWN__RD (1 << 0) /*!< no more receiving. */
#define SOCKIF_SHUTDOWN__WR (1 << 1) /*!< no more sending. */

/**
 * @brief  Get information about device. Request can be used at any time.
 * @param  [RD] @ref SOCKIF_info_t * information.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__GET_INFO _IOR(SOCKIF, 0xA0, SOCKIF_info_t *)

/**
 * @brief  Switch interface to the socket mode and start it. If the interface
 *         works in the mode of Ethernet frames (IOCTL_ETHIF__START of device
 *         which supports both modes) then this mode is finished. The interface
 *         stays in the socket mode also when it is stopped and started by
 *         IOCTL_ETHIF__STOP and IOCTL_ETHIF__START. Interface starts without
 *         IP address (0.0.0.0).
 * @return On success 0 is returned, otherwise @ref errno: EPERM if the
 *         interface is not configured, EBUSY if the socket mode is used.
 */
#define IOCTL_SOCKIF__START _IO(SOCKIF, 0xA1)

/**
 * @brief  Close all sockets, stop interface and finish the socket mode.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__STOP _IO(SOCKIF, 0xA2)

/**
 * @brief  Set IP address of interface. When the address is changed then
 *         connections are aborted. Address 0.0.0.0 means that the network is
 *         not configured: datagrams can be sent only to the broadcast address
 *         (DHCP client of stack).
 * @param  [WR] const @ref SOCKIF_address_t * address.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__SET_ADDRESS _IOW(SOCKIF, 0xA3, const SOCKIF_address_t *)

/**
 * @brief  Get IP address of interface (set by IOCTL_SOCKIF__SET_ADDRESS or
 *         received by DHCP client of device, 0.0.0.0: not configured).
 * @param  [RD] @ref SOCKIF_address_t * address.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__GET_ADDRESS _IOR(SOCKIF, 0xA4, SOCKIF_address_t *)

/**
 * @brief  Start (true) or stop (false) DHCP client of device (optional,
 *         SOCKIF_FLAG__DHCP). Client works in the background, address is
 *         returned by IOCTL_SOCKIF__GET_ADDRESS.
 * @param  [WR] const bool * client state.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__DHCP _IOW(SOCKIF, 0xA5, const bool *)

/**
 * @brief  Resolve host name by device (optional, SOCKIF_FLAG__RESOLVE).
 *         Request is repeated with the same name until the result is known
 *         (EAGAIN: in progress).
 * @param  [RW] @ref SOCKIF_resolve_t * name and address.
 * @return On success 0 is returned, otherwise @ref errno: ENXIO if name is
 *         unknown.
 */
#define IOCTL_SOCKIF__RESOLVE _IOWR(SOCKIF, 0xA6, SOCKIF_resolve_t *)

/**
 * @brief  Reserve sockets of device: reserved sockets are used only by
 *         sockets opened with SOCKIF_OPEN__RESERVED flag, when there is no
 *         other free socket.
 * @param  [WR] const u8_t * number of reserved sockets (default 0).
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__RESERVE _IOW(SOCKIF, 0xA7, const u8_t *)

/**
 * @brief  Open socket. Datagram socket receives data immediately. Stream
 *         socket must be connected (IOCTL_SOCKIF__CONNECT) or it must listen
 *         (IOCTL_SOCKIF__LISTEN).
 * @param  [RW] @ref SOCKIF_open_t * socket parameters and new socket ID.
 * @return On success 0 is returned, otherwise @ref errno: EUSERS if there is
 *         no free socket, EADDRINUSE if local port is used.
 */
#define IOCTL_SOCKIF__OPEN _IOWR(SOCKIF, 0xA8, SOCKIF_open_t *)

/**
 * @brief  Close socket. Request does not wait: data already accepted by
 *         IOCTL_SOCKIF__SEND are sent and connection is closed in the
 *         background.
 * @param  [WR] const i8_t * socket ID.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__CLOSE _IOW(SOCKIF, 0xA9, const i8_t *)

/**
 * @brief  Start connection of stream socket. Result is read by
 *         IOCTL_SOCKIF__GET_SOCKET after event of the socket.
 * @param  [WR] const @ref SOCKIF_peer_t * socket ID and remote address.
 * @return On success 0 is returned (connection is started), otherwise
 *         @ref errno.
 */
#define IOCTL_SOCKIF__CONNECT _IOW(SOCKIF, 0xAA, const SOCKIF_peer_t *)

/**
 * @brief  Start listening of stream socket on its local port.
 * @param  [WR] const i8_t * socket ID.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__LISTEN _IOW(SOCKIF, 0xAB, const i8_t *)

/**
 * @brief  Accept connection of listening socket. The listening socket still
 *         listens (if device changes the listening socket to the connection
 *         then the driver opens the next one).
 * @param  [RW] @ref SOCKIF_accept_t * listening socket, new socket and its
 *              remote address.
 * @return On success 0 is returned, otherwise @ref errno: EAGAIN if there is
 *         no new connection.
 */
#define IOCTL_SOCKIF__ACCEPT _IOWR(SOCKIF, 0xAC, SOCKIF_accept_t *)

/**
 * @brief  Send data. Stream socket: part of data can be accepted (count).
 *         Datagram socket: entire datagram is sent to the given address.
 * @param  [RW] @ref SOCKIF_data_t * data, count is set to number of sent bytes.
 * @return On success 0 is returned, otherwise @ref errno: EAGAIN if there is
 *         no free space, EFBIG if datagram is too big, ENXIO if destination is
 *         not reachable, errors of connection as in SOCKIF_socket_t.
 */
#define IOCTL_SOCKIF__SEND _IOWR(SOCKIF, 0xAD, SOCKIF_data_t *)

/**
 * @brief  Receive data. Stream socket: available data. Datagram socket: single
 *         datagram and its source address, the rest of datagram that is bigger
 *         than buffer is lost if SOCKIF_RECV__KEEP is not set.
 * @param  [RW] @ref SOCKIF_data_t * buffer, count is set to number of received
 *              bytes.
 * @return On success 0 is returned, otherwise @ref errno: EAGAIN if there are
 *         no data, ENOTCONN if connection is finished by remote side and all
 *         data were read, other errors of connection as in SOCKIF_socket_t.
 */
#define IOCTL_SOCKIF__RECV _IOWR(SOCKIF, 0xAE, SOCKIF_data_t *)

/**
 * @brief  Shutdown direction of connection. SOCKIF_SHUTDOWN__WR: data already
 *         accepted are sent before the end of connection is sent to the remote
 *         side, receiving is still possible.
 * @param  [WR] const @ref SOCKIF_shutdown_t * socket ID and directions.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__SHUTDOWN _IOW(SOCKIF, 0xAF, const SOCKIF_shutdown_t *)

/**
 * @brief  Get state of socket.
 * @param  [RW] @ref SOCKIF_socket_t * socket ID and state.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__GET_SOCKET _IOWR(SOCKIF, 0xB0, SOCKIF_socket_t *)

/**
 * @brief  Set period of TCP keep alive packets.
 * @param  [WR] const @ref SOCKIF_keepalive_t * socket ID and period.
 * @return On success 0 is returned, otherwise @ref errno.
 */
#define IOCTL_SOCKIF__SET_KEEPALIVE _IOW(SOCKIF, 0xB1, const SOCKIF_keepalive_t *)

/**
 * @brief  Wait for events of sockets. Event of socket (SOCKIF_EVENT()) is set
 *         when its state is changed, data are received or space for data is
 *         available. Returned events are cleared. The driver also does its work
 *         in the background in this request (e.g. closing of connections), so
 *         it is called in a loop by a thread of the stack.
 * @param  [RW] @ref SOCKIF_event_t * timeout and events.
 * @return On success 0 is returned (events can be 0 also before timeout),
 *         otherwise @ref errno: ETIME if there are no events.
 */
#define IOCTL_SOCKIF__WAIT_EVENT _IOWR(SOCKIF, 0xB2, SOCKIF_event_t *)

/**
 * @brief  Join or leave multicast group (optional, SOCKIF_FLAG__MULTICAST).
 *         Datagram socket receives datagrams sent to the group (port of the
 *         socket) and still receives datagrams sent to the interface address.
 *         Not read datagrams can be lost. The group is kept when the address is
 *         changed or the interface is restarted. Datagrams can be sent to
 *         groups also by sockets that are not joined.
 * @param  [WR] const @ref SOCKIF_group_t * socket ID and group.
 * @return On success 0 is returned, otherwise @ref errno: EADDRINUSE if the
 *         group is already joined, ENOSPC if there are too many groups (device
 *         can support only one group of socket), ENOENT if the group to leave is
 *         not joined.
 */
#define IOCTL_SOCKIF__SET_GROUP _IOW(SOCKIF, 0xB3, const SOCKIF_group_t *)

/*==============================================================================
  Exported object types
==============================================================================*/
/** Type of socket. */
enum SOCKIF_type {
        SOCKIF_TYPE__STREAM,   /*!< TCP. */
        SOCKIF_TYPE__DATAGRAM, /*!< UDP. */
        SOCKIF_TYPE__RAW,      /*!< other protocol (e.g. ICMP), optional (SOCKIF_FLAG__RAW). Works as
                                    datagram socket without ports, data do not contain IP header.
                                    ICMP echo requests are answered by the device or by the driver
                                    and do not have to be received by the socket. */
};

/** State of socket. */
enum SOCKIF_state {
        SOCKIF_STATE__CLOSED,     /*!< stream socket is not connected (see error). */
        SOCKIF_STATE__CONNECTING, /*!< connection in progress. */
        SOCKIF_STATE__CONNECTED,  /*!< connected (also when remote side finished sending). */
        SOCKIF_STATE__LISTENING,  /*!< stream socket waits for connections. */
        SOCKIF_STATE__OPEN,       /*!< datagram or raw socket. */
};

/** Information about device. */
typedef struct {
        u8_t sockets;     /*!< Number of sockets of device.*/
        u8_t flags;       /*!< Flags SOCKIF_FLAG__*.*/
        u16_t max_dgram;  /*!< Maximal size of datagram [B].*/
        u16_t rx_bufsize; /*!< Size of receive buffer of socket [B].*/
} SOCKIF_info_t;

/** Address of interface. */
typedef struct {
        u32_t address; /*!< IPv4 address (0: not configured).*/
        u32_t mask;    /*!< Network mask.*/
        u32_t gateway; /*!< Gateway address (0: not used).*/
} SOCKIF_address_t;

/** Name resolving. */
typedef struct {
        const char *name; /*!< Host name.*/
        u32_t address;    /*!< [out] IPv4 address.*/
} SOCKIF_resolve_t;

/** New socket. */
typedef struct {
        enum SOCKIF_type type; /*!< Socket type.*/
        u16_t port;            /*!< Local port (always set by stack, not used by raw socket).*/
        u8_t protocol;         /*!< IP protocol of raw socket.*/
        u8_t flags;            /*!< Flags SOCKIF_OPEN__*.*/
        i8_t sock;             /*!< [out] Socket ID.*/
} SOCKIF_open_t;

/** Remote address of connection. */
typedef struct {
        u32_t address; /*!< IPv4 address.*/
        u16_t port;    /*!< Port.*/
        i8_t sock;     /*!< Socket ID.*/
} SOCKIF_peer_t;

/** Accepted connection. */
typedef struct {
        u32_t address; /*!< [out] Remote IPv4 address.*/
        u16_t port;    /*!< [out] Remote port.*/
        i8_t sock;     /*!< Listening socket.*/
        i8_t new_sock; /*!< [out] Socket of connection.*/
} SOCKIF_accept_t;

/** Data to send or receive. */
typedef struct {
        void *buf;     /*!< Buffer (not modified by IOCTL_SOCKIF__SEND).*/
        size_t len;    /*!< Size of data or buffer [B].*/
        size_t count;  /*!< [out] Number of sent or received bytes.*/
        u32_t address; /*!< Remote IPv4 address (datagram sockets).*/
        u16_t port;    /*!< Remote port (datagram sockets).*/
        i8_t sock;     /*!< Socket ID.*/
        u8_t flags;    /*!< Flags SOCKIF_RECV__*.*/
} SOCKIF_data_t;

/** Shutdown of connection. */
typedef struct {
        i8_t sock; /*!< Socket ID.*/
        u8_t how;  /*!< Directions SOCKIF_SHUTDOWN__*.*/
} SOCKIF_shutdown_t;

/** State of socket. */
typedef struct {
        i8_t sock;               /*!< Socket ID.*/
        enum SOCKIF_state state; /*!< [out] State.*/
        int error;               /*!< [out] Reason of closed connection: ECONNREFUSED, ETIME (no
                                      answer), ECONNRESET (also interface stopped, address
                                      changed), ENOTCONN (not connected, normal end), 0 if open.*/
        u32_t address;           /*!< [out] Remote IPv4 address of connection.*/
        u16_t port;              /*!< [out] Remote port of connection.*/
} SOCKIF_socket_t;

/** Keep alive configuration. */
typedef struct {
        i8_t sock;    /*!< Socket ID.*/
        u16_t period; /*!< Period [s], 0: disabled. Rounded up to the resolution of device.*/
} SOCKIF_keepalive_t;

/** Multicast group. */
typedef struct {
        u32_t address; /*!< Group address (224.0.0.0/4).*/
        i8_t sock;     /*!< Socket ID.*/
        bool join;     /*!< Join (true) or leave group.*/
} SOCKIF_group_t;

/** Events of interface. */
typedef struct {
        u32_t timeout_ms; /*!< Timeout [ms].*/
        u32_t events;     /*!< [out] Bits SOCKIF_EVENT(socket ID).*/
} SOCKIF_event_t;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _SOCKIF_IOCTL_H_ */

/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
