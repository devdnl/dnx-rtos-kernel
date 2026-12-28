/*==============================================================================
@file    inethw_flags.h

@author  Daniel Zorychta

@brief   This file contains configuration of TCP/IP stack based on hardware sockets.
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

#ifndef _INETHW_FLAGS_H_
#define _INETHW_FLAGS_H_

/*--
this:SetTitle("Home > Network > TCP/IP hardware sockets", "Configuration of TCP/IP stack based on hardware sockets.")
++*/

/*--
this:AddWidget("Combobox", "DHCP client")
this:AddItem("Disable", "_NO_")
this:AddItem("Enable", "_YES_")
this:SetToolTip("DHCP client of the stack (devices without own client, e.g. W5500). When DHCP is used then "..
                "one socket of the device is reserved for DHCP and DNS.")
--*/
#define __NETWORK_INETHW_DHCP__ _YES_

/*--
this:AddWidget("Combobox", "DNS client")
this:AddItem("Disable", "_NO_")
this:AddItem("Enable", "_YES_")
this:SetToolTip("DNS client of the stack (devices that do not resolve names, e.g. W5500).")
--*/
#define __NETWORK_INETHW_DNS__ _YES_

/*--
this:AddWidget("Editline", true, "DNS list path")
this:SetToolTip("Set path to DNS server list (static address). Each DNS IP address should be added in separated line.")
--*/
#define __NETWORK_INETHW_DNS_LIST_PATH__ "/etc/dns.conf"

/*--
this:AddWidget("Combobox", "Debug messages")
this:AddItem("Disable", "_NO_")
this:AddItem("Enable", "_YES_")
--*/
#define __NETWORK_INETHW_DEBUG_ON__ _NO_

#endif /* _INETHW_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
