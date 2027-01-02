/*=============================================================================
File     inet.h

Author   Daniel Zorychta

Brief    Internet protocol port.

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

/**
@defgroup INET_H_ INET_H_

Detailed Doxygen description.
*/
/**@{*/

#ifndef _INET_H_
#define _INET_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "lib/sys/types.h"
#include "kernel/ktypes.h"
#include "net/netm.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/

/** Number of multicast groups of one socket (IP_ADD_MEMBERSHIP). */
#define INET_MCAST_GROUPS 4

/*==============================================================================
  Exported object types
==============================================================================*/
#if __ENABLE_TCPIP_HW_SOCKETS__ > 0
/** Socket of stack based on hardware sockets (net/inethw). */
typedef struct INET_socket {
        struct INET_socket *next;    //!< list of sockets of interface
        kflag_t *event;              //!< wake up of threads that wait on socket
        uint32_t recv_timeout;       //!< receive timeout [ms]
        uint32_t send_timeout;       //!< send timeout [ms]
        NETM_INET_sockaddr_t remote; //!< address of connected socket
        uint16_t port;               //!< local port, 0: not selected
        uint16_t keep_idle;          //!< keep alive period [s]
        int8_t sock;                 //!< socket of driver (SOCKIF class), -1: not opened
        uint8_t type;                //!< socket type (NETM_socket_type_t)
        uint8_t protocol;            //!< IP protocol of raw socket
        uint8_t error;               //!< pending error (SO_ERROR)
        uint8_t active;              //!< number of threads that use socket
        bool closing;                //!< socket is being destroyed
        bool rd_shut;                //!< receive direction is shut down
        bool wr_shut;                //!< send direction is shut down
        bool connected;              //!< socket is connected (stream) or has default address (datagram)
        bool listening;              //!< socket accepts connections
        bool keepalive;              //!< keep alive is enabled
        bool reserved;               //!< internal socket of stack (DHCP, DNS): reserved socket of device can be used
} INET_socket_t;
#else
/** Socket of lwIP stack (net/inet). */
typedef struct {
        struct netconn *netconn;
        struct netbuf *netbuf_recv;              //!< partially read buffer (receiving side)
        struct netbuf *netbuf_send;              //!< datagram buffer (sending side)
        ksem_t *tx_event;                        //!< signaled when send space is available or connection error occurs
        uint32_t recv_timeout;                   //!< receive timeout [ms]
        uint32_t send_timeout;                   //!< send timeout [ms]
        uint16_t seek;                           //!< read position in netbuf_recv
        uint8_t rx_active;                       //!< number of threads in receiving lwIP calls
        uint8_t tx_active;                       //!< number of threads in other lwIP calls
        bool closing;                            //!< socket is being destroyed
        bool rd_shut;                            //!< receive direction is shut down
        uint32_t mcast_group[INET_MCAST_GROUPS]; //!< joined multicast groups (lwIP order), 0: free
} INET_socket_t;
#endif

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
extern int INET_ifinit(void **, const char *);
extern int INET_ifdeinit(void *);
extern int INET_ifup(void *, const NETM_INET_config_t *, size_t);
extern int INET_ifdown(void *);
extern int INET_ifstatus(void *, NETM_INET_status_t *, size_t);
extern int INET_socket_create(void *, NETM_socket_type_t, u8_t, INET_socket_t *);
extern int INET_socket_destroy(void *, INET_socket_t *);
extern int INET_socket_connect(void *, INET_socket_t *, const NETM_INET_sockaddr_t *, size_t);
extern int INET_socket_disconnect(void *, INET_socket_t *);
extern int INET_socket_shutdown(void *, INET_socket_t *, NETM_shut_t);
extern int INET_socket_bind(void *, INET_socket_t *, const NETM_INET_sockaddr_t *, size_t);
extern int INET_socket_listen(void *, INET_socket_t *);
extern int INET_socket_accept(void *, INET_socket_t *, INET_socket_t *);
extern int INET_socket_recv(void *, INET_socket_t *, void *, size_t, NETM_flags_t, size_t *);
extern int INET_socket_recvfrom(void *, INET_socket_t *, void *, size_t, NETM_flags_t, NETM_INET_sockaddr_t *, size_t,
        size_t *);
extern int INET_socket_send(void *, INET_socket_t *, const void *, size_t, NETM_flags_t, size_t *);
extern int INET_socket_sendto(void *, INET_socket_t *, const void *, size_t, NETM_flags_t, const NETM_INET_sockaddr_t *,
        size_t, size_t *);
extern int INET_gethostbyname(void *, const char *, NETM_INET_sockaddr_t *, size_t);
extern int INET_socket_set_recv_timeout(void *, INET_socket_t *, uint32_t);
extern int INET_socket_setopt(void *, INET_socket_t *, int, int, const void *, size_t);
extern int INET_socket_getopt(void *, INET_socket_t *, int, int, void *, size_t *);
extern int INET_socket_set_send_timeout(void *, INET_socket_t *, uint32_t);
extern int INET_socket_get_recv_timeout(void *, INET_socket_t *, uint32_t *);
extern int INET_socket_get_send_timeout(void *, INET_socket_t *, uint32_t *);
extern int INET_socket_getaddress(void *, INET_socket_t *, NETM_INET_sockaddr_t *, size_t);
extern u16_t INET_hton_u16(u16_t);
extern u32_t INET_hton_u32(u32_t);
extern u64_t INET_hton_u64(u64_t);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _INET_H_ */

/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
