#/*=============================================================================
# @file    project_flags.h
#
# @author  Daniel Zorychta
#
# @brief   This file contains base project configuration.
#          Hybrid file: included both by Make and CC.
#
# @note    MIT License
#
#          Copyright (C) 2015 Daniel Zorychta <daniel.zorychta@gmail.com>
#
#          Permission is hereby granted, free of charge, to any person obtaining
#          a copy of this software and associated documentation files (the
#          "Software"), to deal in the Software without restriction, including
#          without limitation the rights to use, copy, modify, merge, publish,
#          distribute, sublicense, and/or sell copies of the Software, and to
#          permit persons to whom the Software is furnished to do so, subject to
#          the following conditions:
#
#          The above copyright notice and this permission notice shall be included
#          in all copies or substantial portions of the Software.
#
#          THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
#          OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
#          FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
#          THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
#          OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
#          ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
#          OTHER DEALINGS IN THE SOFTWARE.
#
#
#=============================================================================*/

#/*
#* NOTE: All flags defined as: __FLAG_NAME__ (with doubled underscore as suffix
#*       and prefix) are exported to the single configuration file
#*       (by using Configtool) when entire project configuration is exported.
#*       All other flag definitions and statements are ignored.
#*/


#ifndef _PROJECT_FLAGS_H_
#define _PROJECT_FLAGS_H_

#/*--
# this:SetTitle("Home > Project", "General project configuration.")
#++*/

#/*--
# this:AddWidget("Editline", false, "Project name")
# this:SetToolTip("This is a name of your project. The string is used to generate names of output files.")
#--*/
#define __PROJECT_NAME__ dnx
#/*
__PROJECT_NAME__=dnx
#*/

#/*--
# this:AddWidget("Editline", false, "Toolchain prefix")
# this:SetToolTip("Enter a name of first part of your toolchain's name, example:\n"..
#                 " - Linaro, CodeSourcery: arm-none-eabi-\n"..
#                 " - GCC: $(none)")
#--*/
#define __PROJECT_TOOLCHAIN__ arm-none-eabi-
#/*
none=
__PROJECT_TOOLCHAIN__=arm-none-eabi-
#*/

#// Existing architectures
#define stm32f1 0x16F54349
#define stm32f2 0x2f31e2fc
#define stm32f3 0x483962d4
#define stm32f4 0x8dd787b6
#define stm32f7 0x3cb2ba7c
#define stm32h7 0x56A5cde6
#define rp20xx  0x60b36426
#define rp23xx  0x1f7d92c3
#define posix   0x7a3c51e9
#/*--
# this:AddWidget("Combobox", "CPU architecture")
# this:AddItem("STMicroelectronics STM32F1", "stm32f1")
# this:AddItem("STMicroelectronics STM32F3", "stm32f3")
# this:AddItem("STMicroelectronics STM32F4", "stm32f4")
# this:AddItem("STMicroelectronics STM32F7", "stm32f7")
# this:AddItem("STMicroelectronics STM32H7", "stm32h7")
# this:AddItem("Raspberry Pi RP20xx", "rp20xx")
# this:AddItem("Raspberry Pi RP23xx (ARM)", "rp23xx")
# this:AddItem("POSIX simulator (Linux)", "posix")
#--*/
#define __CPU_ARCH__ stm32f1
#/*
__CPU_ARCH__=stm32f1
#*/

#/*--
# this:AddWidget("Editline", false, "Oscillator frequency [Hz]")
# this:SetToolTip("This is a frequency of a connected to the microcontroller external generator or crystal.")
#--*/
#define __CPU_OSC_FREQ__ 8000000

#/*--
# this:AddWidget("Editline", false, "Terminal UART")
# this:SetToolTip("This value set UART terminal. This is UART major number.")
#--*/
#define __CPU_UART_TERM__ 0

#/*--
# this:AddWidget("Editline", false, "Appset address")
# this:SetToolTip("Address to appset table.\nThe UINT32_MAX (or 0xFFFFFFFF) value means that application table is localized just after OS section.")
#--*/
#define __PROJ_APPSET_TABLE_ADDRESS__ 0x08010000

#/*--
# this:AddWidget("Spinbox", 0, 2147483647, "Appset size [B]")
# this:SetToolTip("Size of the flash partition of the main appset in bytes (the same\n"..
#                 "value as executable size of the appset configuration). It is shown\n"..
#                 "as size of appsetfs with the main appset (df). 0: unknown (also for\n"..
#                 "appset localized just after OS section), the image size is shown.")
#--*/
#define __PROJ_APPSET_TABLE_SIZE__ 0

#endif /* _PROJECT_FLAGS_H_ */
#/*=============================================================================
#  End of file
#=============================================================================*/
