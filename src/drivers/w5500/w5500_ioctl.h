/*==============================================================================
File    w5500_ioctl.h

Author  Daniel Zorychta

Brief   W5500 SPI Ethernet controller (MACRAW mode)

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
@defgroup drv-w5500 W5500 Driver

\section drv-w5500-desc Description
Driver handles WIZnet W5500 Ethernet controller connected to SPI device file
(SPI mode 0 or 3, up to 80 MHz). The chip works in one of two modes, selected by
the TCP/IP stack of the system (kernel configuration
<tt>__ENABLE_TCPIP_HW_SOCKETS__</tt>):

\li Ethernet frames (lwIP stack): MACRAW mode (socket 0 with all 16 KiB of RX and
    TX memory, MAC filter: frames to the own MAC address, broadcast and
    multicast), the hardware TCP/IP stack of the chip is not used: the driver is
    an Ethernet interface (class ETHIF), as ENC28J60 and ETH drivers. Received
    frames are polled (the interrupt pin is not used).
\li Hardware sockets (stack net/inethw): TCP/IP stack of the chip is used by
    requests of class SOCKIF (class/sockif.h, @ref IOCTL_SOCKIF__START). Data are
    not buffered in RAM of the system. This mode is built only with the
    configuration flag above.

Hardware sockets have limitations of the chip: 8 sockets, one datagram up to 1472
bytes (no IP fragmentation), no loopback. Listening socket uses `backlog` sockets
of the chip: when all of them have a new connection which is not accepted yet
then the next client is refused. Keep alive period has resolution of 5 s (up to
1275 s) and works only after the first data are sent.

Datagram socket can join one multicast group. The group is selected when the
socket of the chip is opened, so it is opened again by join and leave (not read
datagrams are lost). Raw sockets (all protocols except of TCP and UDP) use IPRAW
mode. The chip does not answer ping when a raw socket of ICMP is opened, echo
requests are answered then by the driver and are not returned to the program.

\section drv-w5500-sup-arch Supported architectures
\li Any (noarch)

\section drv-w5500-ddesc Details
\subsection drv-w5500-ddesc-num Meaning of major and minor numbers
Major number selects chip, minor number must be 0.

\subsection drv-w5500-ddesc-init Driver initialization
@code
driver_init("W5500", 0, 0, "/dev/eth0", NULL);
@endcode

\subsection drv-w5500-ddesc-release Driver release
@code
driver_release("W5500", 0, 0);
@endcode

\subsection drv-w5500-ddesc-cfg Driver configuration
The interface is started as other Ethernet interfaces: @ref IOCTL_ETHIF__CONFIGURE
(MAC address, speed, duplex, auto-negotiation), @ref IOCTL_ETHIF__START (e.g.
by netmgr: <tt>path = /dev/eth0</tt> in netmgr.conf). The chip is identified
by version register (ENODEV: no chip) at start.

\subsection drv-w5500-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_W5500__CONFIGURE_STR, program `modprobe -c`) is
a list of `key=value` pairs separated by commas, values are described in @ref
IOCTL_DEVICE__CONFIGURE_STR. Keys of chip are set by each configuration (not
given: value of column Omitted), configuration of chip is possible only when
interface is stopped (EBUSY). Keys of Ethernet interface (@ref
IOCTL_ETHIF__CONFIGURE) not given keep current values, string with only these
keys (without keys of chip) does not change configuration of chip (spi_path is
not required).
Interface is configured when MAC address is not zero.

| Key          | Value               | Omitted     | Description |
|--------------|---------------------|-------------|-------------|
| `spi_path`   | path                | required    | SPI device file of the chip (used at IOCTL_ETHIF__START) |
| `reset_port` | number              | not used    | GPIO port index of RSTn pin (hardware reset at start), used with reset_pin |
| `reset_pin`  | number              | not used    | GPIO pin index of RSTn pin |
| `irq_port`   | number              | not used    | GPIO port index of INTn pin (socket mode), used with irq_pin, needs the IRQ driver |
| `irq_pin`    | number              | not used    | GPIO pin index of INTn pin (EXTI line); without the pin the chip is polled |
| `sockets`    | 1-8                 | 8           | number of sockets (socket mode), memory of the chip is divided between them: 8-5: 2 KiB, 4-3: 4 KiB, 2: 8 KiB, 1: 16 KiB (RX and TX) |
| `backlog`    | 1-8                 | 1           | number of sockets of the chip that wait for connections of one listening socket (socket mode) |
| `mac`        | `xx:xx:xx:xx:xx:xx` | not changed | MAC address (hexadecimal bytes), e.g. 02:00:00:00:00:01 |
| `speed`      | `10`, `100`         | not changed | interface speed [Mbps] |
| `duplex`     | `half`, `full`      | not changed | duplex mode |
| `autoneg`    | bool                | not changed | auto negotiation |

@code
modprobe -i W5500 0 0 /dev/eth0 -c spi_path=/dev/spi-eth,reset_port=1,reset_pin=10
@endcode

\subsection drv-w5500-ddesc-write Data write
Write of the file sends one frame (14..1514 bytes, without FCS).

\subsection drv-w5500-ddesc-read Data read
Read of the file receives one frame (buffer should have
ETHIF_MAX_PACKET_SIZE bytes, longer frames are truncated).

@{
*/

#ifndef _W5500_IOCTL_H_
#define _W5500_IOCTL_H_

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
 * @brief  Configure driver.
 * @param  [WR] @ref W5500_config_t * configuration
 * @return On success 0 is returned, otherwise -1 and @ref errno code is set.
 */
#define IOCTL_W5500__CONFIGURE _IOW(W5500, 0x00, const W5500_config_t *)

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-w5500-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_W5500__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/*
 * NOTE: additional requests are defined in class files: class/ethif.h, class/sockif.h (socket mode).
 */

/*==============================================================================
  Exported object types
==============================================================================*/
/**
 * Driver configuration.
 */
typedef struct {
        const char *spi_path; /*!< SPI device file.*/
        bool reset_pin_used;  /*!< GPIO pin connected to RSTn is used.*/
        u8_t reset_port_idx;  /*!< Port index of RSTn pin (active low).*/
        u8_t reset_pin_idx;   /*!< Pin index of RSTn pin.*/
        bool irq_pin_used;    /*!< GPIO pin connected to INTn is used (socket mode, IRQ driver).*/
        u8_t irq_port_idx;    /*!< Port index of INTn pin (active low).*/
        u8_t irq_pin_idx;     /*!< Pin index of INTn pin (EXTI line).*/
        u8_t sockets;         /*!< Socket mode: number of used sockets 1-8 (0: 8).*/
        u8_t backlog;         /*!< Socket mode: sockets of chip that wait for connections of one
                                   listening socket (0: 1).*/
} W5500_config_t;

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

#endif /* _W5500_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
