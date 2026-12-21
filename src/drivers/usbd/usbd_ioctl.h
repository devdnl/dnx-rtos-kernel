/*==============================================================================
File    usbd_ioctl.h

Author  Daniel Zorychta

Brief   USB device driver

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
@defgroup drv-usbd USBD Driver

\section drv-usbd-desc Description
Driver handles USB device. Enumeration, descriptors and USB classes are
handled by the kernel (TinyUSB stack, directory drivers/usbd/tinyusb),
programs use ordinary device files:
\li virtual serial ports (CDC ACM) that can be used in the same way as UART
    (e.g. console of TTY driver),
\li HID devices (mouse, keyboard, raw data).

All selected functions create one composite device.

\section drv-usbd-sup-arch Supported architectures
\li stm32f1 (STM32F102, STM32F103: USB FS)
\li stm32f4, stm32f7, stm32h7 (OTG FS, OTG HS)
\li posix (simulator, USB/IP protocol, option --usbip)

\section drv-usbd-ddesc Details
\subsection drv-usbd-ddesc-num Meaning of major and minor numbers
Major number is always 0 (one USB device in the system). Minor number selects
function:

| Minor     | Function |
|-----------|----------|
| 0         | USB device: configuration and state |
| 1..       | Virtual serial ports, @ref USBD_MINOR__CDC (0..) |
| 17..      | HID interfaces, @ref USBD_MINOR__HID (0..) |

\subsubsection drv-usbd-ddesc-numres Numeration restrictions
Device 0 must be initialized first and released last. Number of ports and
HID interfaces is limited by configuration flags of the driver.

\subsection drv-usbd-ddesc-init Driver initialization
The device is visible for the host when device 0 is configured:
@code
driver_init("USBD", 0, 0, "/dev/usbd", "port=hs,cdc=1");
driver_init("USBD", 0, USBD_MINOR__CDC(0), "/dev/ttyACM0", NULL);
@endcode

Second terminal of the system on the virtual serial port:
@code
driver_init("TTY", 1, 0, "/dev/tty10", "input_file=/dev/ttyACM0,output_file=/dev/ttyACM0");
@endcode

\subsection drv-usbd-ddesc-release Driver release
@code
driver_release("USBD", 0, USBD_MINOR__CDC(0));
driver_release("USBD", 0, 0);
@endcode

\subsection drv-usbd-ddesc-cfg Driver configuration
Device 0 is configured by @ref IOCTL_USBD__CONFIGURE request or by
configuration string. Each configuration disconnects the device and connects
it again with new descriptors. Other devices are not configured.

Pins of USB (alternate functions) and clock are configured by GPIO and CLK
drivers. Full speed PHY (also of OTG HS peripheral) requires 48 MHz clock.
Pins of USB:
\li port `fs`: PA11 (DM), PA12 (DP),
\li port `hs`, high speed enabled in driver configuration: ULPI PHY (e.g.
    USB3320); STM32F723, F730, F733: PHY of the microcontroller,
\li port `hs`, high speed disabled in driver configuration: PB14 (DM), PB15
    (DP), full speed PHY of the microcontroller.

Number of functions is limited by endpoints of the peripheral: a serial port
uses 2 endpoint numbers, HID interface uses 1. Available are: 7 (stm32f1), 3
(OTG FS of stm32f4), 5 (OTG FS of stm32f7, OTG HS of stm32f4), 8 (OTG HS of
stm32f7, stm32h7). OTG HS of stm32f4 cannot be used when the USBH driver is
enabled. USB of stm32f1 cannot be used with CAN1 (shared memory).

\subsection drv-usbd-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_USBD__CONFIGURE_STR, program `modprobe -c`) is
a list of `key=value` pairs separated by commas, values are described in @ref
IOCTL_DEVICE__CONFIGURE_STR. All keys are set by each configuration (not given:
value of column Omitted).

| Key            | Value  | Omitted    | Description |
|----------------|--------|------------|-------------|
| `port`         | text   | fs         | Peripheral: `fs` (OTG FS), `hs` (OTG HS), not used by stm32f1 |
| `speed`        | text   | high       | Maximal speed of port `hs` with high speed PHY: `high`, `full` (12 Mbps by the same PHY, e.g. for tests or poor cable), other ports always work at full speed |
| `cdc`          | number | 0          | Number of virtual serial ports |
| `hid0`         | text   | none       | HID interface 0: `none`, `mouse`, `keyboard`, `raw` (64-byte reports) |
| `hid1`         | text   | none       | HID interface 1 |
| `vid`          | number | 0x1209     | Vendor ID |
| `pid`          | number | 0x0001     | Product ID |
| `release`      | number | 0x0100     | Release of device (BCD) |
| `manufacturer` | text   | dnx RTOS   | Manufacturer name (ASCII, max. 31 characters) |
| `product`      | text   | USB device | Product name (ASCII, max. 31 characters) |
| `serial`       | text   | CPU ID     | Serial number (ASCII, max. 31 characters) |
| `power_ma`     | number | 100        | Maximal current taken from the bus [mA] |
| `self_powered` | bool   | 0          | Device has own power supply |
| `vbus_sense`   | bool   | 0          | OTG peripherals: detection of connection by VBUS pin |
| `pullup_port`  | number | not used   | stm32f1: GPIO port index of DP pull-up control, used with pullup_pin |
| `pullup_pin`   | number | not used   | stm32f1: GPIO pin index of DP pull-up control |
| `pullup_low`   | bool   | 0          | stm32f1: pull-up is enabled by low level |

Default vid and pid are test numbers (pid.codes), products need own numbers.

@code
modprobe -i USBD 0 0 /dev/usbd -c port=hs,cdc=1,hid0=mouse
modprobe -i USBD 0 1 /dev/ttyACM0
modprobe -i USBD 0 17 /dev/usbhid0
@endcode

\subsection drv-usbd-ddesc-write Data write
Serial port: data is sent to the host. When no program of the host uses the
port (DTR not set) or USB is disconnected, data is lost and the write does not
wait (as on UART without receiver). When the port is open but the host does
not read, write waits for space in the buffer.

HID: one write sends one report (not longer than the report of selected type,
missing bytes are 0): @ref USBD_HID_mouse_report_t, @ref
USBD_HID_keyboard_report_t or 64 bytes of data. ENOTCONN error is reported
when the device is not configured by the host.

\subsection drv-usbd-ddesc-read Data read
Serial port: received data. The host is stopped when the buffer is full (data is
not lost).

HID: one read returns one report of the host (keyboard: 1 byte with state
of LEDs, raw: 64 bytes). A few last reports are stored.

@{
*/

#ifndef _USBD_IOCTL_H_
#define _USBD_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"
#include "drivers/class/device/ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/**
 *  @brief  Configure USB device and connect it to the host (device 0).
 *  @param  [WR] @ref USBD_config_t * configuration
 *  @return On success 0 is returned, otherwise -1 and errno is set (ENODEV:
 *          peripheral does not exist or PHY does not respond, ENOSPC: too many
 *          functions for the peripheral).
 */
#define IOCTL_USBD__CONFIGURE _IOW(USBD, 0x00, const USBD_config_t *)

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-usbd-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_USBD__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/**
 *  @brief  State of USB device (all devices of the driver).
 *  @param  [RD] @ref USBD_status_t * state
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBD__GET_STATUS _IOR(USBD, 0x01, USBD_status_t *)

/**
 *  @brief  Connect device to the host (device 0, only after disconnect,
 *          the device is connected by configuration).
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBD__CONNECT _IO(USBD, 0x02)

/**
 *  @brief  Disconnect device from the host (device 0).
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBD__DISCONNECT _IO(USBD, 0x03)

/**
 *  @brief  State of virtual serial port set by the host (serial ports).
 *  @param  [RD] @ref USBD_CDC_status_t * state
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBD__GET_CDC_STATUS _IOR(USBD, 0x04, USBD_CDC_status_t *)

/** Minor number of USB device. */
#define USBD_MINOR__DEVICE 0

/** Minor number of virtual serial port (0..). */
#define USBD_MINOR__CDC(port) (1 + (port))

/** Minor number of HID interface (0..). */
#define USBD_MINOR__HID(interface) (17 + (interface))

/** Maximal number of HID interfaces. */
#define USBD_HID_MAX 2

/** Size of report of HID interface of type USBD_HID__RAW. */
#define USBD_HID_RAW_REPORT_SIZE 64

/** Buttons of mouse report. */
#define USBD_HID_MOUSE_BUTTON__LEFT   0x01
#define USBD_HID_MOUSE_BUTTON__RIGHT  0x02
#define USBD_HID_MOUSE_BUTTON__MIDDLE 0x04

/*==============================================================================
  Exported object types
==============================================================================*/
/**
 * USB peripheral.
 */
typedef enum {
        USBD_PORT__FS, /*!< OTG FS (or the only USB peripheral).*/
        USBD_PORT__HS, /*!< OTG HS.*/
} USBD_port_t;

/**
 * Maximal speed of OTG HS with high speed PHY.
 */
typedef enum {
        USBD_SPEED__HIGH, /*!< High speed (480 Mbps), full speed if the host does not support it.*/
        USBD_SPEED__FULL, /*!< Full speed (12 Mbps) by the same PHY.*/
} USBD_speed_t;

/**
 * Type of HID interface.
 */
typedef enum {
        USBD_HID__NONE,     /*!< Interface not used.*/
        USBD_HID__MOUSE,    /*!< Mouse, @ref USBD_HID_mouse_report_t.*/
        USBD_HID__KEYBOARD, /*!< Keyboard, @ref USBD_HID_keyboard_report_t.*/
        USBD_HID__RAW,      /*!< Vendor data, 64-byte reports in both directions.*/
} USBD_hid_type_t;

/**
 * Configuration of USB device.
 */
typedef struct {
        const char *manufacturer;          /*!< Manufacturer name (ASCII, NULL: default).*/
        const char *product;               /*!< Product name (ASCII, NULL: default).*/
        const char *serial;                /*!< Serial number (ASCII, NULL: CPU ID).*/
        u16_t vid;                         /*!< Vendor ID.*/
        u16_t pid;                         /*!< Product ID.*/
        u16_t release;                     /*!< Release of device (BCD).*/
        u16_t power_ma;                    /*!< Maximal current taken from the bus [mA].*/
        USBD_port_t port;                  /*!< USB peripheral.*/
        USBD_speed_t speed;                /*!< Maximal speed (OTG HS with high speed PHY).*/
        USBD_hid_type_t hid[USBD_HID_MAX]; /*!< HID interfaces.*/
        u8_t cdc;                          /*!< Number of virtual serial ports.*/
        bool self_powered;                 /*!< Device has own power supply.*/
        bool vbus_sense;                   /*!< Connection detected by VBUS pin (OTG).*/
        bool pullup_used;                  /*!< DP pull-up controlled by GPIO (stm32f1).*/
        bool pullup_active_low;            /*!< Pull-up enabled by low level.*/
        u8_t pullup_port_idx;              /*!< Port index of pull-up pin.*/
        u8_t pullup_pin_idx;               /*!< Pin index of pull-up pin.*/
} USBD_config_t;

/**
 * State of USB device.
 */
typedef struct {
        bool connected;  /*!< Host communicates with the device.*/
        bool configured; /*!< Host configured the device (functions can be used).*/
        bool suspended;  /*!< Bus is suspended (also disconnected cable without VBUS sensing).*/
        bool high_speed; /*!< High speed (480 Mbps).*/
} USBD_status_t;

/**
 * State of virtual serial port.
 */
typedef struct {
        u32_t baud;     /*!< Baud rate selected by the host (not used by the driver).*/
        u8_t data_bits; /*!< Data bits.*/
        u8_t parity;    /*!< Parity (0: none, 1: odd, 2: even, 3: mark, 4: space).*/
        u8_t stop_bits; /*!< Stop bits (0: 1, 1: 1.5, 2: 2).*/
        bool connected; /*!< Port is open on the host (DTR), USB is active.*/
        bool rts;       /*!< RTS state.*/
} USBD_CDC_status_t;

/**
 * Report of mouse.
 */
typedef struct {
        u8_t buttons; /*!< Pressed buttons, USBD_HID_MOUSE_BUTTON__*.*/
        i8_t x;       /*!< Movement in X axis.*/
        i8_t y;       /*!< Movement in Y axis.*/
        i8_t wheel;   /*!< Vertical wheel.*/
        i8_t pan;     /*!< Horizontal wheel.*/
} USBD_HID_mouse_report_t;

/**
 * Report of keyboard.
 */
typedef struct {
        u8_t modifier; /*!< Modifier keys (bits: L/R CTRL, SHIFT, ALT, GUI).*/
        u8_t reserved; /*!< Must be 0.*/
        u8_t key[6];   /*!< Codes of pressed keys (HID usage page 0x07).*/
} USBD_HID_keyboard_report_t;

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

#endif /* _USBD_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
