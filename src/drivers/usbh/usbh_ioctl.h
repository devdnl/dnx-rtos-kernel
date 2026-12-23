/*==============================================================================
File    usbh_ioctl.h

Author  Daniel Zorychta

Brief   USB Host driver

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
        file: doc/license.txt.

==============================================================================*/

/**
@defgroup drv-usbh USBH Driver

\section drv-usbh-desc Description
Driver handles USB host. Enumeration and USB classes are handled by the kernel
(TinyUSB stack, directory src/usb), programs use ordinary device files.
Supported devices: disks (mass storage: pendrives, card readers) connected
directly to the port (USB hubs are not supported).

\section drv-usbh-sup-arch Supported architectures
\li stm32f1 (only STM32F105, STM32F107: OTG FS)
\li stm32f4, stm32f7, stm32h7 (OTG FS, OTG HS)
\li rpcm0 (RP2040, port `fs`)
\li posix (simulator, USB/IP protocol, option --usbip-attach)

\section drv-usbh-ddesc Details
\subsection drv-usbh-ddesc-num Meaning of major and minor numbers
Major number is always 0 (one USB host in the system). Minor number selects
function:

| Minor     | Function |
|-----------|----------|
| 0         | USB host: configuration and state of the port |
| 33..      | Disks (logical units of mass storage), @ref USBH_MINOR__MSC (0..) |

A pendrive is disk 0, slots of a card reader are disks 0, 1, ...

\subsubsection drv-usbh-ddesc-numres Numeration restrictions
Device 0 must be initialized first and released last. Number of disks is
limited by configuration flag of the driver.

\subsection drv-usbh-ddesc-init Driver initialization
The port works when device 0 is configured. Disks can be initialized without
connected pendrive:
@code
driver_init("USBH", 0, 0, "/dev/usbh", "port=hs");
driver_init("USBH", 0, USBH_MINOR__MSC(0), "/dev/usbdisk0", NULL);
driver_init("PART", 0, 0, "/dev/sda", "path=/dev/usbdisk0,nodes=/dev/sda");
@endcode

\subsection drv-usbh-ddesc-release Driver release
@code
driver_release("USBH", 0, USBH_MINOR__MSC(0));
driver_release("USBH", 0, 0);
@endcode

\subsection drv-usbh-ddesc-cfg Driver configuration
Device 0 is configured by @ref IOCTL_USBH__CONFIGURE request or by
configuration string. Each configuration switches off and on the port. Other
devices are not configured.

Pins of USB (alternate functions), VBUS switch (output) and clock are
configured by GPIO and CLK drivers. Full speed PHY (also of OTG HS peripheral)
requires 48 MHz clock. Pins of USB:
\li port `fs`: PA11 (DM), PA12 (DP),
\li port `hs`, high speed enabled in driver configuration: ULPI PHY (e.g.
    USB3320); STM32F723, F730, F733: PHY of the microcontroller,
\li port `hs`, high speed disabled in driver configuration: PB14 (DM), PB15
    (DP), full speed PHY of the microcontroller,
\li RP2040: dedicated pins of USB.

The host supplies the device (VBUS). Switch controlled by ULPI PHY (output
CPEN) does not need configuration, switch controlled by GPIO is selected by
keys `vbus_port` and `vbus_pin`. ULPI PHY can be reset by GPIO (keys
`phy_rst_port` and `phy_rst_pin`) at start and restart of the port.

A port can be used by one driver: the host or the device (USBD). The host and
the device can work at the same time on different ports.

\subsection drv-usbh-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_USBH__CONFIGURE_STR, program `modprobe -c`) is
a list of `key=value` pairs separated by commas, values are described in @ref
IOCTL_DEVICE__CONFIGURE_STR. All keys are set by each configuration (not given:
value of column Omitted).

| Key            | Value  | Omitted  | Description |
|----------------|--------|----------|-------------|
| `port`         | text   | fs       | Peripheral: `fs` (OTG FS), `hs` (OTG HS) |
| `vbus_port`    | number | not used | GPIO port index of VBUS switch, used with vbus_pin |
| `vbus_pin`     | number | not used | GPIO pin index of VBUS switch |
| `vbus_low`     | bool   | 0        | VBUS switch is enabled by low level |
| `phy_rst_port` | number | not used | GPIO port index of ULPI PHY reset (STM32), used with phy_rst_pin |
| `phy_rst_pin`  | number | not used | GPIO pin index of ULPI PHY reset |
| `phy_rst_low`  | bool   | 0        | ULPI PHY is reset by low level |

@code
modprobe -i USBH 0 0 /dev/usbh -c port=hs
modprobe -i USBH 0 33 /dev/usbdisk0
@endcode

\subsection drv-usbh-ddesc-disk Change of disk
Connected device is found by @ref IOCTL_USBH__GET_STATUS request.

When the disk is disconnected, reads and writes of files opened before finish
with ENOMEDIUM error, also after connection of the next (or the same) disk:
data of mounted file system could be written to other disk. The new disk is
used after:
\li closing of all files of the disk (e.g. unmount of the file system, also of
    partition: PART driver opens the disk only when a partition is in use), or
\li @ref IOCTL_STORAGE__INITIALIZE request (program `storinit`), the disk is
    then accepted also by files opened before.

@code
modprobe -i PART 1 1 /dev/usb1 -c path=/dev/usbdisk0,part=1
mount /dev/usb1 fatfs /mnt
umount /mnt
# disk changed
mount /dev/usb1 fatfs /mnt
@endcode

Failed transfers are repeated by the driver: after reset of the mass storage
and, if it does not help, after restart of the port (VBUS is switched off if it
is controlled by the host). The same disk found after the restart is used
without breaks.

\subsection drv-usbh-ddesc-write Data write
Disks: data is written to the pendrive before the end of the request.

\subsection drv-usbh-ddesc-read Data read
Disks: the same as regular file.

@{
*/

#ifndef _USBH_IOCTL_H_
#define _USBH_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"
#include "drivers/class/device/ioctl.h"
#include "drivers/class/storage/ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** Driver provides block devices (S_IFBLK). Marker used by adddriver.sh. */
#define _USBH_BLOCK_DEVICE

/**
 *  @brief  Return manufacturer string.
 *  @param  [RD] usbh_buf_t*
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_USBH__GET_MANUFACTURER_STRING _IOR(USBH, 0x00, usbh_buf_t *)

/**
 *  @brief  Return product string.
 *  @param  [RD] usbh_buf_t*
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_USBH__GET_PRODUCT_STRING _IOR(USBH, 0x01, usbh_buf_t *)

/**
 *  @brief  Return serial string.
 *  @param  [RD] usbh_buf_t*
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_USBH__GET_SERIAL_STRING _IOR(USBH, 0x02, usbh_buf_t *)

/**
 *  @brief  Configure USB host and enable the port (device 0).
 *  @param  [WR] @ref USBH_config_t * configuration
 *  @return On success 0 is returned, otherwise -1 and errno is set (ENODEV:
 *          peripheral does not exist or PHY does not respond, EADDRINUSE: port
 *          is used by USBD driver).
 */
#define IOCTL_USBH__CONFIGURE _IOW(USBH, 0x03, const USBH_config_t *)

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-usbh-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_USBH__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/**
 *  @brief  State of the port and connected device (all devices of the driver).
 *  @param  [RD] @ref USBH_status_t * state
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBH__GET_STATUS _IOR(USBH, 0x04, USBH_status_t *)

/** Minor number of USB host. */
#define USBH_MINOR__HOST 0

/** Minor number of disk of mass storage (0..). */
#define USBH_MINOR__MSC(disk) (33 + (disk))

/** Maximal number of disks of mass storage. */
#define USBH_MSC_MAX 16

/** Size of names in @ref USBH_status_t (with terminating zero). */
#define USBH_STRING_LEN 32

/*==============================================================================
  Exported object types
==============================================================================*/
typedef struct {
        char *ptr;
        size_t len;
} usbh_buf_t;

/**
 * USB peripheral.
 */
typedef enum {
        USBH_PORT__FS, /*!< OTG FS.*/
        USBH_PORT__HS, /*!< OTG HS.*/
} USBH_port_t;

/**
 * Configuration of USB host.
 */
typedef struct {
        USBH_port_t port;          /*!< USB peripheral.*/
        bool vbus_used;            /*!< VBUS switch controlled by GPIO.*/
        bool vbus_active_low;      /*!< VBUS switch is enabled by low level.*/
        u8_t vbus_port_idx;        /*!< Port index of VBUS switch pin.*/
        u8_t vbus_pin_idx;         /*!< Pin index of VBUS switch pin.*/
        bool phy_reset_used;       /*!< Reset of ULPI PHY controlled by GPIO (STM32).*/
        bool phy_reset_active_low; /*!< PHY is reset by low level.*/
        u8_t phy_reset_port_idx;   /*!< Port index of PHY reset pin.*/
        u8_t phy_reset_pin_idx;    /*!< Pin index of PHY reset pin.*/
} USBH_config_t;

/**
 * Speed of connected device.
 */
typedef enum {
        USBH_SPEED__LOW,  /*!< Low speed (1.5 Mbps).*/
        USBH_SPEED__FULL, /*!< Full speed (12 Mbps).*/
        USBH_SPEED__HIGH, /*!< High speed (480 Mbps).*/
} USBH_speed_t;

/**
 * State of the port and connected device.
 */
typedef struct {
        u32_t connections;                  /*!< Number of connected devices from configuration of the port.*/
        u32_t recoveries;                   /*!< Number of restarts of the port caused by errors.*/
        u16_t vid;                          /*!< Vendor ID.*/
        u16_t pid;                          /*!< Product ID.*/
        USBH_speed_t speed;                 /*!< Speed.*/
        u8_t disks;                         /*!< Number of disks (0: not a mass storage).*/
        bool connected;                     /*!< Device is connected and configured (other fields are valid).*/
        char manufacturer[USBH_STRING_LEN]; /*!< Manufacturer name (can be empty).*/
        char product[USBH_STRING_LEN];      /*!< Product name (can be empty).*/
        char serial[USBH_STRING_LEN];       /*!< Serial number (can be empty).*/
} USBH_status_t;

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

#endif /* _USBH_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
