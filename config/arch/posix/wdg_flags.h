/*==============================================================================
@file    wdg_flags.h

@author  Daniel Zorychta

@brief   WDG module configuration flags (POSIX simulator).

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

#ifndef _WDG_FLAGS_H_
#define _WDG_FLAGS_H_

/*--
this:SetTitle("Home > Microcontroller > WDG", "The WDG module configuration.")
++*/

/*--
this:AddExtraWidget("Label", "WDG_POSIX_INFO", "The watchdog is simulated by the host: the simulator is restarted when the watchdog is not reset on time.")
--*/

/*--
this:AddWidget("Combobox", "Lock device at open")
this:AddItem("No", "_NO_")
this:AddItem("Yes", "_YES_")
--*/
#define __WDG_DEVICE_LOCK_AT_OPEN__ _YES_

/*--
this:AddWidget("Spinbox", 1, 60, "Reset time [s]")
this:SetToolTip("Time in which the watchdog must be reset by the system (IOCTL_WDG__RESET),\n"..
                "otherwise the simulator is restarted. The time can be changed at driver\n"..
                "initialization by the configuration string: reset_time=<seconds>.")
--*/
#define __WDG_RESET_TIME_SEC__ 10

#endif /* _WDG_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
