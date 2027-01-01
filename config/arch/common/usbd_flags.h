/*==============================================================================
@file    usbd_flags.h

@author  Daniel Zorychta

@brief   USB-Device module configuration flags.

@note    MIT License

         Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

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
 * NOTE: All flags defined as: __FLAG_NAME__ (with doubled underscore as suffix
 *       and prefix) are exported to the single configuration file
 *       (by using Configtool) when entire project configuration is exported.
 *       All other flag definitions and statements are ignored.
 */

#ifndef _USBD_FLAGS_H_
#define _USBD_FLAGS_H_

/*--
this:SetTitle("Home > Microcontroller > USBD", "The USBD module configuration.")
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
    this:SetFlagValue("__USBD_HIGH_SPEED__", "_NO_")
end
--*/
#define __USBD_HIGH_SPEED__ _YES_

/*--
this:AddWidget("Spinbox", 0, 4, "Number of virtual serial ports (CDC)")
--*/
#define __USBD_CDC_PORTS__ 1

/*--
this:AddWidget("Spinbox", 64, 32768, "Receive buffer of serial port")
this:SetToolTip("Buffer should be a power of 2, at least 512 bytes at high speed.")
--*/
#define __USBD_CDC_RX_BUF_SIZE__ 1024

/*--
this:AddWidget("Spinbox", 64, 32768, "Transmit buffer of serial port")
this:SetToolTip("Buffer should be a power of 2, at least 512 bytes at high speed.")
--*/
#define __USBD_CDC_TX_BUF_SIZE__ 1024

/*--
this:AddWidget("Spinbox", 0, 2, "Number of HID interfaces")
--*/
#define __USBD_HID_INTERFACES__ 1

/*--
this:AddWidget("Spinbox", 0, 4, "Number of disks (MSC)")
this:SetToolTip("Mass storage: block devices of the system (e.g. partition of SD card)\n"..
                "available for the host as disks (logical units of one interface).")
--*/
#define __USBD_MSC_LUNS__ 1

/*--
this:AddWidget("Spinbox", 0, 32768, "Buffer of mass storage")
this:SetToolTip("Data of one read or write of block device, multiple of 512 bytes.\n"..
                "Bigger buffer gives faster transfer.\n"..
                "0: size selected for the microcontroller (STM32F1: 512, RP2040/RP2350: 4096,\n"..
                "STM32F4: 16384, STM32F7/H7: 32768).")
--*/
#define __USBD_MSC_BUF_SIZE__ 0

#endif /* _USBD_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
