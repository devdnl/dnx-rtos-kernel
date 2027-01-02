/*==============================================================================
File     inethw.h

Author   Daniel Zorychta

Brief    TCP/IP stack based on hardware sockets (private definitions).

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

#ifndef _INETHW_H_
#define _INETHW_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "config.h"
#include "kernel/sysfunc.h"
#include "net/inet/inet.h"
#include "drivers/class/sockif.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define _inethw_zalloc(_size, _pptr) _kzalloc(_MM_NET, _size, 0, NULL, _MM_FLAG__DMA, _MM_FLAG__DMA, _pptr)
#define _inethw_free(_pptr)          _kfree(_MM_NET, _pptr)

#if __NETWORK_INETHW_DEBUG_ON__ > 0
#define _inethw_dbg(...) printk("INETHW: " __VA_ARGS__)
#else
#define _inethw_dbg(...)
#endif

/** Number of DNS servers. */
#define INETHW_DNS_SERVERS 2

/*==============================================================================
  Exported object types
==============================================================================*/
/** State of DHCP client. */
enum inethw_dhcp_state {
        INETHW_DHCP__OFF,        //!< DHCP is not used
        INETHW_DHCP__SELECTING,  //!< DISCOVER sent, client waits for OFFER
        INETHW_DHCP__REQUESTING, //!< REQUEST sent, client waits for ACK
        INETHW_DHCP__BOUND,      //!< address received
        INETHW_DHCP__RENEWING,   //!< lease is renewed (address is used)
        INETHW_DHCP__DEVICE,     //!< DHCP client of device is used
};

struct inethw_dhcp_io;

/** DHCP client. */
typedef struct {
        struct inethw_dhcp_io *io; //!< socket and buffer, allocated only when messages are exchanged
        u32_t xid;                 //!< transaction ID
        u32_t server;              //!< server address
        u32_t offered;             //!< offered address
        clock_t tref;              //!< time of the last message
        clock_t tlease;            //!< start time of lease
        u32_t timeout;             //!< timeout of response [ms]
        u32_t t1;                  //!< renew time [ms]
        u32_t t2;                  //!< rebind time [ms]
        u32_t lease;               //!< lease time [ms]
        u8_t state;                //!< state (enum inethw_dhcp_state)
} inethw_dhcp_t;

/** Network interface. */
typedef struct {
        kmtx_t *access;                //!< configuration, list of sockets
        ksem_t *thread_exit;           //!< interface thread is finished
        kfile_t *if_file;              //!< device
        tid_t thread;                  //!< interface thread
        INET_socket_t *sockets;        //!< list of sockets
        SOCKIF_info_t info;            //!< information about device
        SOCKIF_address_t addr;         //!< address of interface
        u32_t dns[INETHW_DNS_SERVERS]; //!< DNS servers (0: not used)
        u32_t seed;                    //!< pseudo-random generator
        uint rx_packets;
        uint tx_packets;
        uint rx_bytes;
        uint tx_bytes;
        inethw_dhcp_t dhcp;
        u8_t MAC[6];
        bool started;    //!< device is in the socket mode
        bool thread_run; //!< interface thread is running
        bool link;       //!< link is connected
        bool configured; //!< interface is up
} inethw_t;

/*==============================================================================
  Exported functions
==============================================================================*/
/* inethw.c */
extern int _inethw_set_address(inethw_t *inet, const SOCKIF_address_t *addr);
extern u32_t _inethw_rand(inethw_t *inet);

/* inethw_dhcp.c */
extern int _inethw_dhcp_start(inethw_t *inet);
extern void _inethw_dhcp_stop(inethw_t *inet);
extern int _inethw_dhcp_renew(inethw_t *inet);
extern void _inethw_dhcp_poll(inethw_t *inet);

/* inethw_dns.c */
extern int _inethw_dns_resolve(inethw_t *inet, const char *name, u32_t *address);

/*==============================================================================
  Exported inline functions
==============================================================================*/
/* values of network byte order in messages */
static inline u16_t _inethw_get16(const u8_t *p)
{
        return (p[0] << 8) | p[1];
}

static inline u32_t _inethw_get32(const u8_t *p)
{
        return ((u32_t)p[0] << 24) | ((u32_t)p[1] << 16) | ((u32_t)p[2] << 8) | p[3];
}

static inline void _inethw_put16(u8_t *p, u16_t v)
{
        p[0] = v >> 8;
        p[1] = v;
}

static inline void _inethw_put32(u8_t *p, u32_t v)
{
        _inethw_put16(p, v >> 16);
        _inethw_put16(p + 2, v);
}

#ifdef __cplusplus
}
#endif

#endif /* _INETHW_H_ */

/*==============================================================================
  End of file
==============================================================================*/
