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
Supported devices (connected directly to the port, USB hubs are not supported):
\li disks (mass storage: pendrives, card readers),
\li serial ports: CDC-ACM (e.g. other board with dnx RTOS, ST-Link), adapters
    FTDI, CP210x, CH340/CH341, PL2303,
\li keyboards (also barcode and RFID readers which work as a keyboard) and mice,
\li gamepads, joysticks and steering wheels of HID class, gamepads with Xbox 360
    protocol (XInput; not wireless controllers of Microsoft and not Xbox One).

A device with several functions (e.g. receiver of wireless keyboard and mouse)
can use all of them at the same time.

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
| 1..       | Serial ports, @ref USBH_MINOR__SERIAL (0..) |
| 17        | Keyboard (all keyboards of the device), @ref USBH_MINOR__KEYBOARD |
| 18        | Mouse (all mice of the device), @ref USBH_MINOR__MOUSE |
| 19..      | Gamepads, @ref USBH_MINOR__GAMEPAD (0..3) |
| 33..      | Disks (logical units of mass storage), @ref USBH_MINOR__MSC (0..) |

A pendrive is disk 0, slots of a card reader are disks 0, 1, ... An adapter with
one serial port is port 0. Disks are block devices, other ones are character
devices.

\subsubsection drv-usbh-ddesc-numres Numeration restrictions
Device 0 must be initialized first and released last. Number of disks, serial
ports and HID interfaces is limited by configuration flags of the driver.
Keyboard, mouse and gamepads exist when the number of HID interfaces is greater than 0 (a
receiver of wireless keyboard and mouse can have 3 interfaces). Interfaces above
the limit do not work, the driver writes a warning to the kernel log.

\subsection drv-usbh-ddesc-init Driver initialization
The port works when device 0 is configured. Other devices can be initialized
without connected USB device:
@code
driver_init("USBH", 0, 0, "/dev/usbh", "port=hs");
driver_init("USBH", 0, USBH_MINOR__SERIAL(0), "/dev/ttyUSB0", "baud=115200");
driver_init("USBH", 0, USBH_MINOR__KEYBOARD, "/dev/usbkbd", NULL);
driver_init("USBH", 0, USBH_MINOR__MOUSE, "/dev/usbmouse", NULL);
driver_init("USBH", 0, USBH_MINOR__GAMEPAD(0), "/dev/usbpad0", NULL);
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
configuration string. Each configuration switches off and on the port. Serial
ports and the keyboard have own configuration (@ref
IOCTL_USBH__SET_SERIAL_CONFIG, @ref IOCTL_USBH__SET_KEYBOARD_CONFIG or
configuration string), it is used also for devices connected later. Disks, the
mouse and gamepads are not configured.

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
IOCTL_DEVICE__CONFIGURE_STR.

Device 0, all keys are set by each configuration (not given: value of column
Omitted):

| Key            | Value  | Omitted  | Description |
|----------------|--------|----------|-------------|
| `port`         | text   | fs       | Peripheral: `fs` (OTG FS), `hs` (OTG HS) |
| `vbus_port`    | number | not used | GPIO port index of VBUS switch, used with vbus_pin |
| `vbus_pin`     | number | not used | GPIO pin index of VBUS switch |
| `vbus_low`     | bool   | 0        | VBUS switch is enabled by low level |
| `phy_rst_port` | number | not used | GPIO port index of ULPI PHY reset (STM32), used with phy_rst_pin |
| `phy_rst_pin`  | number | not used | GPIO pin index of ULPI PHY reset |
| `phy_rst_low`  | bool   | 0        | ULPI PHY is reset by low level |

Serial port, not given keys keep current values:

| Key         | Value                                  | Initial | Description |
|-------------|----------------------------------------|---------|-------------|
| `baud`      | number                                 | 115200  | Baud rate [bps] |
| `data_bits` | number                                 | 8       | Data bits (5..8) |
| `parity`    | `off`, `odd`, `even`, `mark`, `space`  | off     | Parity |
| `stop_bits` | `1`, `1.5`, `2`                        | 1       | Stop bits |
| `dtr`       | bool                                   | 1       | State of DTR when the adapter is connected |
| `rts`       | bool                                   | 1       | State of RTS when the adapter is connected |

Keyboard, not given keys keep current values:

| Key            | Value           | Initial | Description |
|----------------|-----------------|---------|-------------|
| `mode`         | `text`, `event` | text    | Data read from the device: characters or pressed and released keys |
| `keymap`       | `us`, `pl`      | us      | Layout of keys in text mode, `pl`: Polish letters with right Alt (UTF-8) |
| `repeat_delay` | number          | 500     | Text mode: time after which pressed key is repeated [ms], 0: not repeated |
| `repeat_ms`    | number          | 40      | Text mode: period of repeated key [ms] |

@code
modprobe -i USBH 0 0 /dev/usbh -c port=hs
modprobe -i USBH 0 33 /dev/usbdisk0
modprobe -i USBH 0 1 /dev/ttyUSB0 -c baud=9600,parity=even
modprobe -c /dev/usbkbd keymap=pl
@endcode

\subsection drv-usbh-ddesc-serial Serial ports
Port configuration is sent to the adapter when it is connected and when it is
changed. The adapter is found by @ref IOCTL_USBH__GET_STATUS request.

Without the adapter data is lost and the write does not wait (as on UART without
receiver), the read waits for the adapter. A port can be used as terminal:
@code
driver_init("TTY", 1, 0, "/dev/tty10", "input_file=/dev/ttyUSB0,output_file=/dev/ttyUSB0");
@endcode

Adapters are recognized by standard vendor and product numbers (CDC-ACM: by
class), adapters with numbers of other manufacturers are not supported.
Hardware flow control is not used.

\subsection drv-usbh-ddesc-keyboard Keyboard
Text mode: read returns the same characters as VT100 terminal sends (Enter: CR,
Backspace: 0x7F, arrows and function keys: escape sequences, left Alt: ESC before
the character), so the keyboard can be input of terminal:
@code
driver_init("TTY", 0, 0, "/dev/tty0", "input_file=/dev/usbkbd,output_file=/dev/ttyS0");
@endcode

Event mode (for graphical interfaces): read returns @ref USBH_keyboard_event_t for
each pressed and released key (also modifier keys), the size of the read must be
a multiple of the event size. Keys pressed when the keyboard is disconnected are
released by the driver.

Caps Lock, Num Lock (initially on) and Scroll Lock are handled by the driver in
both modes, also LEDs of the keyboard.

\subsection drv-usbh-ddesc-mouse Mouse
Read returns @ref USBH_mouse_event_t: movement from the previous event and
pressed buttons. Movements are summed when the program does not read. Tablets
and touch screens (absolute position) are not supported.

Keys and movements are stored only when the device is open.

\subsection drv-usbh-ddesc-gamepad Gamepads
Read returns @ref USBH_gamepad_state_t after each change of the state, the first read
after open returns the current state (also when the gamepad is not connected).
When the program does not read, only the last position of axes is kept, changes
of buttons are stored. The current state can be read at any time by @ref
IOCTL_USBH__GET_GAMEPAD_STATE request (e.g. once for each frame of a game).

Axes are scaled to the range -32767..32767. A released stick is usually not
exactly in the position 0 (use a dead zone), a released analog trigger is usually
in the position -32767. HID does not define names of buttons nor assignment of
axes (e.g. right stick: Z and Rz or Rx and Ry), they depend on the gamepad:
program `usbinput` shows them. Vibrations are not supported.

Assignment of gamepads with Xbox 360 protocol is always the same:

| State      | Xbox 360 gamepad |
|------------|------------------|
| X, Y       | Left stick |
| Rx, Ry     | Right stick |
| Z, Rz      | Left and right trigger (released: -32767) |
| hat        | D-pad |
| Button 1.. | A, B, X, Y, LB, RB, Back, Start, Xbox, left stick, right stick |

Gamepads for many consoles look for the console at connection: they are
disconnected and connected again a few times with other name before they work.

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

Serial ports: the write waits for space in the buffer, flush of the file waits until
data is sent to the adapter.

Keyboard, mouse and gamepads: not supported.

\subsection drv-usbh-ddesc-read Data read
Disks: the same as regular file.

Serial ports, keyboard, mouse and gamepads: the read waits for all requested bytes, less data
is returned in non-blocking and non-strict mode of the file. The serial adapter
is stopped when the buffer is full (data in the adapter can be lost). Characters
of the keyboard are lost when the buffer is full.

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
/** Driver provides block devices (S_IFBLK) from minor number 33 (@ref
 *  USBH_MINOR__MSC). Marker used by adddriver.sh. */
#define _USBH_BLOCK_DEVICE 33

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

/**
 *  @brief  Configure serial port. The configuration is stored and sent to the
 *          adapter (now or when it is connected).
 *  @param  [WR] @ref USBH_serial_config_t * configuration
 *  @return On success 0 is returned, otherwise -1 and errno is set (ENOTSUP:
 *          refused by the adapter, e.g. not supported baud rate, ETIME: no
 *          response).
 */
#define IOCTL_USBH__SET_SERIAL_CONFIG _IOW(USBH, 0x05, const USBH_serial_config_t *)

/**
 *  @brief  Read configuration of serial port.
 *  @param  [RD] @ref USBH_serial_config_t * configuration
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBH__GET_SERIAL_CONFIG _IOR(USBH, 0x06, USBH_serial_config_t *)

/**
 *  @brief  Configure keyboard. Not read data is removed when the mode is changed.
 *  @param  [WR] @ref USBH_keyboard_config_t * configuration
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBH__SET_KEYBOARD_CONFIG _IOW(USBH, 0x07, const USBH_keyboard_config_t *)

/**
 *  @brief  Read configuration of keyboard.
 *  @param  [RD] @ref USBH_keyboard_config_t * configuration
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBH__GET_KEYBOARD_CONFIG _IOR(USBH, 0x08, USBH_keyboard_config_t *)

/**
 *  @brief  Read the current state of gamepad.
 *  @param  [RD] @ref USBH_gamepad_state_t * state
 *  @return On success 0 is returned, otherwise -1 and errno is set.
 */
#define IOCTL_USBH__GET_GAMEPAD_STATE _IOR(USBH, 0x09, USBH_gamepad_state_t *)

/** Minor number of USB host. */
#define USBH_MINOR__HOST 0

/** Minor number of serial port (0..). */
#define USBH_MINOR__SERIAL(port) (1 + (port))

/** Minor number of keyboard. */
#define USBH_MINOR__KEYBOARD 17

/** Minor number of mouse. */
#define USBH_MINOR__MOUSE 18

/** Minor number of gamepad (0..3). */
#define USBH_MINOR__GAMEPAD(pad) (19 + (pad))

/** Minor number of disk of mass storage (0..). */
#define USBH_MINOR__MSC(disk) (33 + (disk))

/** Maximal number of disks of mass storage. */
#define USBH_MSC_MAX 16

/** Maximal number of serial ports. */
#define USBH_SERIAL_MAX 16

/** Modifier keys (@ref USBH_keyboard_event_t). */
#define USBH_KEYBOARD_MOD__LEFT_CTRL   0x01
#define USBH_KEYBOARD_MOD__LEFT_SHIFT  0x02
#define USBH_KEYBOARD_MOD__LEFT_ALT    0x04
#define USBH_KEYBOARD_MOD__LEFT_GUI    0x08
#define USBH_KEYBOARD_MOD__RIGHT_CTRL  0x10
#define USBH_KEYBOARD_MOD__RIGHT_SHIFT 0x20
#define USBH_KEYBOARD_MOD__RIGHT_ALT   0x40
#define USBH_KEYBOARD_MOD__RIGHT_GUI   0x80

/** State of locks (@ref USBH_keyboard_event_t). */
#define USBH_KEYBOARD_LED__NUM_LOCK    0x01
#define USBH_KEYBOARD_LED__CAPS_LOCK   0x02
#define USBH_KEYBOARD_LED__SCROLL_LOCK 0x04

/** Buttons of mouse (@ref USBH_mouse_event_t). */
#define USBH_MOUSE_BUTTON__LEFT    0x01
#define USBH_MOUSE_BUTTON__RIGHT   0x02
#define USBH_MOUSE_BUTTON__MIDDLE  0x04
#define USBH_MOUSE_BUTTON__BACK    0x08
#define USBH_MOUSE_BUTTON__FORWARD 0x10

/** Maximal number of gamepads. */
#define USBH_GAMEPAD_MAX 4

/** Number of axes of gamepad (@ref USBH_gamepad_state_t). */
#define USBH_GAMEPAD_AXES 8

/** Directions of hat switch (D-pad) of gamepad (@ref USBH_gamepad_state_t). */
#define USBH_GAMEPAD_HAT__UP    0x01
#define USBH_GAMEPAD_HAT__RIGHT 0x02
#define USBH_GAMEPAD_HAT__DOWN  0x04
#define USBH_GAMEPAD_HAT__LEFT  0x08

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
        u8_t serial_ports;                  /*!< Number of serial ports.*/
        bool keyboard;                      /*!< Device has a keyboard.*/
        bool mouse;                         /*!< Device has a mouse.*/
        u8_t gamepads;                      /*!< Number of gamepads.*/
        bool connected;                     /*!< Device is connected and configured (other fields are valid).*/
        char manufacturer[USBH_STRING_LEN]; /*!< Manufacturer name (can be empty).*/
        char product[USBH_STRING_LEN];      /*!< Product name (can be empty).*/
        char serial[USBH_STRING_LEN];       /*!< Serial number (can be empty).*/
} USBH_status_t;

/**
 * Parity of serial port.
 */
typedef enum {
        USBH_PARITY__OFF,
        USBH_PARITY__ODD,
        USBH_PARITY__EVEN,
        USBH_PARITY__MARK,
        USBH_PARITY__SPACE,
} USBH_parity_t;

/**
 * Stop bits of serial port.
 */
typedef enum {
        USBH_STOP_BITS__1,
        USBH_STOP_BITS__1_5,
        USBH_STOP_BITS__2,
} USBH_stop_bits_t;

/**
 * Configuration of serial port.
 */
typedef struct {
        u32_t baud;                 /*!< Baud rate [bps].*/
        u8_t data_bits;             /*!< Data bits (5..8).*/
        USBH_parity_t parity;       /*!< Parity.*/
        USBH_stop_bits_t stop_bits; /*!< Stop bits.*/
        bool dtr;                   /*!< State of DTR.*/
        bool rts;                   /*!< State of RTS.*/
} USBH_serial_config_t;

/**
 * Data read from keyboard.
 */
typedef enum {
        USBH_KEYBOARD_MODE__TEXT,  /*!< Characters as from VT100 terminal.*/
        USBH_KEYBOARD_MODE__EVENT, /*!< @ref USBH_keyboard_event_t.*/
} USBH_keyboard_mode_t;

/**
 * Layout of keyboard.
 */
typedef enum {
        USBH_KEYMAP__US, /*!< US layout.*/
        USBH_KEYMAP__PL, /*!< US layout, Polish letters with right Alt (UTF-8).*/
} USBH_keymap_t;

/**
 * Configuration of keyboard.
 */
typedef struct {
        USBH_keyboard_mode_t mode; /*!< Data read from keyboard.*/
        USBH_keymap_t keymap;      /*!< Layout (text mode).*/
        u16_t repeat_delay_ms;     /*!< Time after which key is repeated (text mode, 0: not repeated).*/
        u16_t repeat_ms;           /*!< Period of repeated key (text mode).*/
} USBH_keyboard_config_t;

/**
 * Event of keyboard.
 */
typedef struct {
        u8_t key;       /*!< Code of key (HID usage page 0x07, e.g. 0x04: A, 0x28: Enter, 0xE0..0xE7: modifiers).*/
        u8_t modifiers; /*!< Pressed modifier keys, USBH_KEYBOARD_MOD__*.*/
        u8_t locks;     /*!< State of locks, USBH_KEYBOARD_LED__*.*/
        bool pressed;   /*!< true: pressed, false: released.*/
} USBH_keyboard_event_t;

/**
 * Event of mouse.
 */
typedef struct {
        i16_t x;      /*!< Movement to the right.*/
        i16_t y;      /*!< Movement down.*/
        i16_t wheel;  /*!< Vertical wheel (positive: up).*/
        i16_t pan;    /*!< Horizontal wheel (positive: right).*/
        u8_t buttons; /*!< Pressed buttons, USBH_MOUSE_BUTTON__*.*/
} USBH_mouse_event_t;

/**
 * State of gamepad.
 */
typedef struct {
        i16_t axis[USBH_GAMEPAD_AXES]; /*!< X, Y, Z, Rx, Ry, Rz, slider (accelerator), dial (brake): -32767..32767.*/
        u32_t buttons;                 /*!< Pressed buttons, bit 0: button 1.*/
        u8_t hat;                      /*!< Hat switch (D-pad), USBH_GAMEPAD_HAT__*, 0: released.*/
        bool connected;                /*!< Gamepad is connected.*/
} USBH_gamepad_state_t;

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
