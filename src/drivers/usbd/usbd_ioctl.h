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
        file: LICENSES/LicenseRef-dnx-RTOS.txt.

==============================================================================*/

/**
@defgroup drv-usbd USBD Driver

\section drv-usbd-desc Description
Driver handles USB device. Enumeration, descriptors and USB classes are
handled by the kernel (TinyUSB stack, directory src/usb),
programs use ordinary device files:
\li virtual serial ports (CDC ACM) that can be used in the same way as UART
    (e.g. console of TTY driver),
\li HID devices (mouse, keyboard, raw data),
\li disks (mass storage, MSC): block devices of the system (e.g. partition of
    SD card) are available for the host.

All selected functions create one composite device.

\section drv-usbd-sup-arch Supported architectures
\li stm32f1 (STM32F102, STM32F103: USB FS; STM32F105, STM32F107: OTG FS)
\li stm32f4, stm32f7, stm32h7 (OTG FS, OTG HS)
\li rp20xx, rp23xx (full speed, dedicated USB pins)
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
| 33..      | Disks (logical units of mass storage), @ref USBD_MINOR__MSC (0..) |

\subsubsection drv-usbd-ddesc-numres Numeration restrictions
Device 0 must be initialized first and released last. Number of ports, HID
interfaces and disks is limited by configuration flags of the driver.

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
drivers. Full speed PHY (also of OTG HS peripheral) requires 48 MHz clock
(STM32F105/F107: PLL VCO divided by 3 or 2, checked by the driver). Pins of
USB:
\li port `fs`: PA11 (DM), PA12 (DP),
\li port `hs`, high speed enabled in driver configuration: ULPI PHY (e.g.
    USB3320); STM32F723, F730, F733: PHY of the microcontroller,
\li port `hs`, high speed disabled in driver configuration: PB14 (DM), PB15
    (DP), full speed PHY of the microcontroller.

Number of functions is limited by endpoints of the peripheral: a serial port
uses 2 endpoint numbers, HID interface and mass storage (all disks) use 1. Available are: 7 (STM32F102,
F103), 3 (OTG FS of STM32F105, F107 and stm32f4), 5 (OTG FS of stm32f7, OTG HS
of stm32f4), 8 (OTG HS of stm32f7, stm32h7), 15 (rp20xx, rp23xx). A port used by the
USBH driver cannot be used (EADDRINUSE). USB of STM32F102/F103 cannot be used with CAN1
(shared memory), OTG FS of STM32F105/F107 has own memory.

Functions not enabled in the kernel configuration (serial ports, HID interfaces,
disks) are skipped with a warning in the system log, other functions work (e.g.
console on the serial port when `msc=1` is given and disks are disabled).

OTG FS of STM32F105/F107 requires `vbus_sense=1` and VBUS (5 V of the cable) on
PA9: the peripheral has no override of the session without VBUS, with
`vbus_sense=0` the device is not connected. Boards without VBUS on PA9 need a
wire from VBUS of the connector to PA9 (5 V tolerant pin).

RP2040 and RP2350 have one controller (port `fs`): it works as the device or as the
host (USBH driver). The driver requires 48 MHz clock `clk_usb` (CLK configuration).
RP2040 does not have a unique identifier, so default serial number is the same in
each device: key `serial` should be set when more devices are connected to one host.
RP2040 revisions B0 and B1 (errata RP2040-E5) can be not detected when they are
connected by a hub with other active devices.

\subsection drv-usbd-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_USBD__CONFIGURE_STR, program `modprobe -c`) is
a list of `key=value` pairs separated by commas, values are described in @ref
IOCTL_DEVICE__CONFIGURE_STR. All keys are set by each configuration (not given:
value of column Omitted).

| Key            | Value  | Omitted    | Description |
|----------------|--------|------------|-------------|
| `port`         | text   | fs         | Peripheral: `fs` (OTG FS), `hs` (OTG HS), STM32F1: `fs` |
| `speed`        | text   | high       | Maximal speed of port `hs` with high speed PHY: `high`, `full` (12 Mbps by the same PHY, e.g. for tests or poor cable), other ports always work at full speed |
| `cdc`          | number | 0          | Number of virtual serial ports |
| `hid0`         | text   | none       | HID interface 0: `none`, `mouse`, `keyboard`, `raw` (64-byte reports) |
| `hid1`         | text   | none       | HID interface 1 |
| `msc`          | number | 0          | Number of disks (mass storage) |
| `vid`          | number | 0x1209     | Vendor ID |
| `pid`          | number | 0x0001     | Product ID |
| `release`      | number | 0x0100     | Release of device (BCD) |
| `manufacturer` | text   | dnx RTOS   | Manufacturer name (ASCII, max. 31 characters) |
| `product`      | text   | USB device | Product name (ASCII, max. 31 characters) |
| `serial`       | text   | CPU ID, RP2040: 0 | Serial number (ASCII, max. 31 characters) |
| `power_ma`     | number | 100        | Maximal current taken from the bus [mA] |
| `self_powered` | bool   | 0          | Device has own power supply |
| `vbus_sense`   | bool   | 0          | OTG peripherals: detection of connection by VBUS pin (STM32F105/F107: required) |
| `pullup_port`  | number | not used   | STM32F102/F103: GPIO port index of DP pull-up control, used with pullup_pin |
| `pullup_pin`   | number | not used   | STM32F102/F103: GPIO pin index of DP pull-up control |
| `pullup_low`   | bool   | 0          | STM32F102/F103: pull-up is enabled by low level |

Default vid and pid are test numbers (pid.codes), products need own numbers.

Disks (@ref USBD_MINOR__MSC) are configured by own keys (not set keys are
omitted values):

| Key    | Value | Omitted | Description |
|--------|-------|---------|-------------|
| `file` | text  | none    | Block device file, none or empty: disk is detached (no medium) |
| `ro`   | bool  | 0       | Host can only read the disk |

@code
modprobe -i USBD 0 0 /dev/usbd -c port=hs,cdc=1,hid0=mouse
modprobe -i USBD 0 1 /dev/ttyACM0
modprobe -i USBD 0 17 /dev/usbhid0
@endcode

\subsection drv-usbd-ddesc-msc Disks (mass storage)
Each disk (minor @ref USBD_MINOR__MSC) gives one block device to the host
(any device file, e.g. SD card, partition, memory). The file is attached by
@ref IOCTL_USBD__MSC_ATTACH request or by configuration string of the disk
(keys `file` and `ro`, @ref drv-usbd-ddesc-cfgstr):

@code
modprobe -i USBD 0 0 /dev/usbd -c port=hs,cdc=1,msc=1
modprobe -i USBD 0 33 /dev/usbmsc0 -c file=/dev/sd0p1
modprobe -c /dev/usbmsc0 file=
@endcode

Disk without file is seen by the host as a drive without medium. When the
host ejects the disk (e.g. "safely remove" on Windows, `eject` on Linux) the
file is closed and the disk is detached, @ref USBD_MSC_status_t "ejected" is
set. New file is reported to the host as medium change.

The driver does not check if the file is used by the system: a file system
mounted in the system must not be given to the host, because both sides
cache data of the file system (the file system is destroyed). Unmount the
file system before attach and mount it again after detach (or eject by the
host). Read-only disk can be read by both sides, when the system does not
write the file.

The disk works on 512-byte blocks, the size of the file is rounded down.
Requests of the host are handled by the thread of the USB stack: serial ports
and HID interfaces wait during reading and writing of the disk.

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
of LEDs, @ref USBD_HID_KEYBOARD_LED__CAPS_LOCK etc., raw: 64 bytes). A few
last reports are stored. The current state of LEDs is read by
@ref IOCTL_USBD__GET_KEYBOARD_LEDS.

Keyboard: a key is typed by 2 reports, pressed key (code of HID usage page
0x07, e.g. 0x04 is A, 0x28 is Enter) and released key (zeros). Characters
depend on keyboard layout selected on the host. Example: program usbdevkbd.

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
 *          functions for the peripheral; functions not enabled in the kernel
 *          configuration are skipped).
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

/**
 *  @brief  The last state of LEDs set by the host (keyboard interface). Reports
 *          read from the interface are not changed.
 *  @param  [RD] u8_t * LEDs, @ref USBD_HID_KEYBOARD_LED__CAPS_LOCK etc. (0
 *          before the first report of the host)
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBD__GET_KEYBOARD_LEDS _IOR(USBD, 0x08, u8_t *)

/**
 *  @brief  Attach block device file to the disk (disks of mass storage). The
 *          previous file is detached. The host sees change of medium.
 *  @param  [WR] @ref USBD_MSC_attach_t * file
 *  @return On success 0 is returned, otherwise -1 and errno is set (errors of
 *          file open, EINVAL: file smaller than one block).
 */
#define IOCTL_USBD__MSC_ATTACH _IOW(USBD, 0x05, const USBD_MSC_attach_t *)

/**
 *  @brief  Detach file of the disk (disks of mass storage). The host sees the
 *          disk without medium.
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBD__MSC_DETACH _IO(USBD, 0x06)

/**
 *  @brief  State of the disk (disks of mass storage).
 *  @param  [RD] @ref USBD_MSC_status_t * state
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBD__GET_MSC_STATUS _IOR(USBD, 0x07, USBD_MSC_status_t *)

/** Minor number of USB device. */
#define USBD_MINOR__DEVICE 0

/** Minor number of virtual serial port (0..). */
#define USBD_MINOR__CDC(port) (1 + (port))

/** Minor number of HID interface (0..). */
#define USBD_MINOR__HID(interface) (17 + (interface))

/** Minor number of disk of mass storage (0..). */
#define USBD_MINOR__MSC(disk) (33 + (disk))

/** Maximal number of disks of mass storage. */
#define USBD_MSC_MAX 16

/** Block size of disks of mass storage. */
#define USBD_MSC_BLOCK_SIZE 512

/** Maximal number of HID interfaces. */
#define USBD_HID_MAX 2

/** Size of report of HID interface of type USBD_HID__RAW. */
#define USBD_HID_RAW_REPORT_SIZE 64

/** Buttons of mouse report. */
#define USBD_HID_MOUSE_BUTTON__LEFT   0x01
#define USBD_HID_MOUSE_BUTTON__RIGHT  0x02
#define USBD_HID_MOUSE_BUTTON__MIDDLE 0x04

/** Modifier keys of keyboard report (@ref USBD_HID_keyboard_report_t). */
#define USBD_HID_KEYBOARD_MOD__LEFT_CTRL   0x01
#define USBD_HID_KEYBOARD_MOD__LEFT_SHIFT  0x02
#define USBD_HID_KEYBOARD_MOD__LEFT_ALT    0x04
#define USBD_HID_KEYBOARD_MOD__LEFT_GUI    0x08
#define USBD_HID_KEYBOARD_MOD__RIGHT_CTRL  0x10
#define USBD_HID_KEYBOARD_MOD__RIGHT_SHIFT 0x20
#define USBD_HID_KEYBOARD_MOD__RIGHT_ALT   0x40
#define USBD_HID_KEYBOARD_MOD__RIGHT_GUI   0x80

/** LEDs of keyboard set by the host (byte read from keyboard interface). */
#define USBD_HID_KEYBOARD_LED__NUM_LOCK    0x01
#define USBD_HID_KEYBOARD_LED__CAPS_LOCK   0x02
#define USBD_HID_KEYBOARD_LED__SCROLL_LOCK 0x04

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
        u8_t msc;                          /*!< Number of disks of mass storage.*/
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
 * File of the disk.
 */
typedef struct {
        const char *path; /*!< Block device file.*/
        bool read_only;   /*!< Host can only read the disk.*/
} USBD_MSC_attach_t;

/**
 * State of the disk.
 */
typedef struct {
        u64_t size;     /*!< Size of the disk in bytes (0: no file).*/
        bool attached;  /*!< File is attached.*/
        bool read_only; /*!< Host can only read the disk.*/
        bool ejected;   /*!< Host ejected the disk (file closed, cleared by attach).*/
} USBD_MSC_status_t;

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
        u8_t modifier; /*!< Modifier keys, USBD_HID_KEYBOARD_MOD__*.*/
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
