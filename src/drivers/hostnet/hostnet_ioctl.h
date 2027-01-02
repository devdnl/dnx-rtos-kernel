/*==============================================================================
@file    hostnet_ioctl.h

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

/**
@defgroup drv-hostnet HOSTNET Driver

\section drv-hostnet-desc Description
Network device with hardware sockets (class drivers/class/sockif.h) emulated by
sockets of the host operating system, available only in the POSIX simulator. It
is used by the TCP/IP stack based on hardware sockets
(<tt>__ENABLE_TCPIP_HW_SOCKETS__</tt>) to run network programs without hardware
and without TAP interface (root privileges are not needed), and to test the
stack independently of the driver of chip.

\section drv-hostnet-sup-arch Supported architectures
\li posix

\section drv-hostnet-ddesc Details
\subsection drv-hostnet-ddesc-num Meaning of major and minor numbers
Major number selects independent device, minor number must be 0.

\subsection drv-hostnet-ddesc-init Driver initialization
@code
driver_init("HOSTNET", 0, 0, "/dev/eth", NULL);
@endcode

\subsection drv-hostnet-ddesc-release Driver release
@code
driver_release("HOSTNET", 0, 0);
@endcode

\subsection drv-hostnet-ddesc-cfg Driver configuration
The interface is configured as other network interfaces by requests of ETHIF
class (e.g. by netmgr: <tt>path = /dev/eth</tt> in netmgr.conf) and used by
requests of SOCKIF class.

Address 127.0.0.1 and own address of the interface (netmgr.conf) are addresses of
the simulated system; services of the host have the same address 127.0.0.1 (if
`port_offset` is not used) and address of the host in its network. When DHCP is
selected, the interface has the address of the host. Ports are opened only for
the host (127.0.0.1) if key `public` is not set, multicast datagrams stay in the
host too.

Raw sockets support only ICMP (program ping): unprivileged ping socket of the
host is used (sysctl `net.ipv4.ping_group_range`), or raw socket if it is not
allowed (root privileges).

\subsection drv-hostnet-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_HOSTNET__CONFIGURE_STR, program `modprobe -c`)
is a list of `key=value` pairs separated by commas, values are described in @ref
IOCTL_DEVICE__CONFIGURE_STR. Keys not given keep current values. Interface is
configured when MAC address is not zero.

| Key           | Value               | Omitted     | Description |
|---------------|---------------------|-------------|-------------|
| `sockets`     | 1-32                | not changed | number of sockets of the device (default 8, as W5500) |
| `port_offset` | number              | not changed | number added to local ports lower than 49152 (default 0), e.g. 10000: telnetd is available on port 10023 of the host |
| `public`      | bool                | not changed | ports are available also for other hosts (default no) |
| `mac`         | `xx:xx:xx:xx:xx:xx` | not changed | MAC address (hexadecimal bytes), e.g. 02:00:00:00:00:01 |
| `speed`       | `10`, `100`         | not changed | not used, only for compatibility |
| `duplex`      | `half`, `full`      | not changed | not used, only for compatibility |
| `autoneg`     | bool                | not changed | not used, only for compatibility |

@code
modprobe -i HOSTNET 0 0 /dev/eth -c port_offset=10000
@endcode

\subsection drv-hostnet-ddesc-write Data write
Not supported.

\subsection drv-hostnet-ddesc-read Data read
Not supported.

@{
*/

#ifndef _HOSTNET_IOCTL_H_
#define _HOSTNET_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"
#include "drivers/class/device/ioctl.h"
#include "drivers/class/ethif.h"
#include "drivers/class/sockif.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-hostnet-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_HOSTNET__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/*
 * NOTE: other requests are defined in class files: class/ethif.h, class/sockif.h.
 */

#ifdef __cplusplus
}
#endif

#endif /* _HOSTNET_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
