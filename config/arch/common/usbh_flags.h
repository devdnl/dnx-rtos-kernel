/*==============================================================================
File    usbh_flags.h

Author  Daniel Zorychta

Brief   USB Host driver

        MIT License

        Copyright (C) 2026  <daniel.zorychta@gmail.com>

        Permission is hereby granted, free of charge, to any person obtaining
        a copy of this software and associated documentation files (the
        "Software"), to deal in the Software without restriction, including
        without limitation the rights to use, copy, modify, merge, publish,
        distribute, sublicense, and/or sell copies of the Software, and to
        permit persons to whom the Software is furnished to do so, subject to
        the following conditions:

        The above copyright notice and this permission notice shall be included
        in all copies or substantial portions of the Software.

        THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
        OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
        FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
        THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
        OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
        ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
        OTHER DEALINGS IN THE SOFTWARE.

==============================================================================*/

/*
 * NOTE: All flags defined as: __FLAG_NAME__ (with doubled underscore as prefix
 *       and suffix) are exported to the single configuration file
 *       (by using Configtool) when entire project configuration is exported.
 *       All other flag definitions and statements are ignored.
 */

#ifndef _USBH_FLAGS_H_
#define _USBH_FLAGS_H_

/*--
this:SetTitle("Home > Microcontroller > USBH", "The USBH module configuration.")
++*/

/*--
if uC.ARCH ~= "stm32f1" and uC.ARCH ~= "rp20xx" and uC.ARCH ~= "rp23xx" then
    this:AddWidget("Combobox", "High speed")
    this:AddItem("Yes", "_YES_")
    this:AddItem("No", "_NO_")
    this:SetToolTip("OTG HS works at high speed with ULPI PHY (or built-in high speed PHY: STM32F723, F730, F733).\n"..
                    "When disabled OTG HS uses full speed PHY of the microcontroller.")
else
    this:AddWidget("Value")
    this:SetFlagValue("__USBH_HIGH_SPEED__", "_NO_")
end
--*/
#define __USBH_HIGH_SPEED__ _YES_

/*--
this:AddWidget("Spinbox", 0, 4, "Number of hubs")
this:SetToolTip("Hub with more than 4 ports has usually 2 hubs inside.\n"..
                "0: code of hubs is not added, one device is connected directly to the port.")
--*/
#define __USBH_HUBS__ 0

/*--
this:AddWidget("Spinbox", 1, 8, "Number of devices with hubs")
this:SetToolTip("Devices connected at the same time (without hubs). Not used when number of hubs is 0.")
--*/
#define __USBH_DEVICES__ 4

/*--
this:AddWidget("Spinbox", 1, 8, "Number of disks (MSC)")
this:SetToolTip("Logical units of all devices: pendrive has 1, card reader has 1 for each slot.")
--*/
#define __USBH_MSC_DISKS__ 1

/*--
this:AddWidget("Combobox", "Disks selected by identifier")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("A disk can be reserved for one device: vendor, product and serial number\n"..
                "(configuration string of the disk: id=0951:1666:E0D55EA5).")
--*/
#define __USBH_DISK_ID__ _NO_

/*--
this:AddWidget("Spinbox", 0, 4, "Number of serial ports")
this:SetToolTip("CDC-ACM, FTDI, CP210x, CH340/CH341, PL2303.\n"..
                "0: code of serial ports is not added.")
--*/
#define __USBH_SERIAL_PORTS__ 0

/*--
this:AddWidget("Spinbox", 0, 32768, "Receive buffer of serial port")
this:SetToolTip("Buffer should be a power of 2, "..
                "at least 512 bytes at high speed, 64 bytes at full speed.\n"..
                "0: size selected for the microcontroller (STM32F1, RP2040: 256, other: 1024).")
--*/
#define __USBH_SERIAL_RX_BUF_SIZE__ 0

/*--
this:AddWidget("Spinbox", 0, 32768, "Transmit buffer of serial port")
this:SetToolTip("Buffer should be a power of 2.\n"..
                "0: size selected for the microcontroller (STM32F1, RP2040: 256, other: 1024).")
--*/
#define __USBH_SERIAL_TX_BUF_SIZE__ 0

/*--
this:AddWidget("Spinbox", 0, 8, "Number of HID interfaces (keyboards, mice, gamepads)")
this:SetToolTip("A keyboard, a mouse or a gamepad has 1 or 2 interfaces, receiver of wireless keyboard\n"..
                "and mouse has up to 3. Recommended value: 4.\n"..
                "0: code of keyboards, mice and gamepads is not added.")
--*/
#define __USBH_HID_INTERFACES__ 0

#endif /* _USBH_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
