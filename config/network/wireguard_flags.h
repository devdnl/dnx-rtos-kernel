/*==============================================================================
@file    wireguard_flags.h

@author  Daniel Zorychta

@brief   This file contains configuration of WireGuard.
         Hybrid file: included both by Make and CC.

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

#ifndef _WIREGUARD_FLAGS_H_
#define _WIREGUARD_FLAGS_H_

/*--
this:SetTitle("Home > Network > WireGuard", "WireGuard VPN configuration.")
++*/

/*--
this:AddWidget("Spinbox", 1, 64, "Max number of peers")
this:SetToolTip("Number of devices that can be configured. Each peer needs about 0.8 KiB of RAM "..
                "when the interface is configured.")
--*/
#define __WIREGUARD_MAX_PEERS__ 4

/*--
this:AddWidget("Spinbox", 2, 64, "Queue length [packets]")
this:SetToolTip("Number of packets waiting for encryption and (separately) for decryption. "..
                "Each waiting packet needs up to 1.5 KiB of RAM. Bigger queue gives better speed.")
--*/
#define __WIREGUARD_QUEUE_LENGTH__ 8

/*--
this:AddWidget("Combobox", "Thread stack size")
this:AddItem("2 KiB", "_STACK_SIZE_2K")
this:AddItem("3 KiB", "_STACK_SIZE_3K")
this:AddItem("4 KiB", "_STACK_SIZE_4K")
this:SetToolTip("Stack of the thread that handles cryptography and received packets.")
--*/
#define __WIREGUARD_THREAD_STACKSIZE__ _STACK_SIZE_2K

#endif /* _WIREGUARD_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
