#/*=============================================================================
# @file    cpu_flags.h
#
# @author  Daniel Zorychta
#
# @brief   This file contains CPU configuration flags.
#          Hybrid file: included both by Make and CC.
#
# @note    MIT License
#
#          Copyright (C) 2024 Daniel Zorychta <daniel.zorychta@gmail.com>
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

#ifndef _CPU_FLAGS_H_
#define _CPU_FLAGS_H_

#/*--
# this:SetTitle("Home > Microcontroller > Selection", "Microcontroller configuration.")
#++*/

#/*-- Flag is set in __CPU_NAME__ event
# this:AddWidget("Value")
#--*/
#define __CPU_FAMILY__ _RP2350_

#/*-- Flag is set in __CPU_NAME__ event
# this:AddWidget("Value")
#--*/
#define __LD_SCRIPT__ RP2350
#/*
__LD_SCRIPT__=RP2350
#*/

#/*--
# -- RP2350B and RP2354B (48 pins of GPIO) are not supported yet
# local CPULIST = {
#     {"RP2350A", "_RP2350_", "RP2350"},
#     {"RP2354A", "_RP2354_", "RP2354"}
# }
#
# this:AddWidget("Combobox", "Mirocontroller name")
# for i = 1, #CPULIST do this:AddItem(CPULIST[i][1], CPULIST[i][1]) end
# this:SetEvent("clicked",
#    function()
#        local CPUNAME = this:GetFlagValue("__CPU_NAME__")
#
#        for i = 1, #CPULIST do
#            if CPULIST[i][1] == CPUNAME then
#                this:SetFlagValue("__CPU_FAMILY__", CPULIST[i][2])
#                this:SetFlagValue("__LD_SCRIPT__", CPULIST[i][3])
#                break
#            end
#        end
#    end
# )
#--*/
#define __CPU_NAME__ RP2350A
#/*
__CPU_NAME__=RP2350A
#*/

#/*--
# this:AddWidget("Combobox", "Number of cores used by the system")
# this:AddItem("1", "1")
# this:AddItem("2", "2")
# this:SetToolTip("2: threads are executed by both cores (SMP).\n"..
#                 "1: only core 0 is used, core 1 waits in the bootrom.")
#--*/
#define __CPU_CORES__ 2


#/*
# * NOTE!
# * Any interrupt that uses the FreeRTOS API must be set to the same priority as the
# * RTOS kernel (as configured by the _CPU_IRQ_RTOS_KERNEL_PRIORITY_ macro), or at
# * or below _CPU_IRQ_RTOS_SYSCALL_PRIORITY_ for ports that include this functionality.
# */

#/*--
# this:AddWidget("Combobox", "RTOS Kernel IRQ priority")
# uC.AddPriorityItems(this, true)
#--*/
#define __CPU_IRQ_RTOS_KERNEL_PRIORITY_VAL__ 15

#/*--
# this:AddWidget("Combobox", "Max RTOS API call IRQ priority")
# uC.AddPriorityItems(this, true)
#--*/
#define __CPU_IRQ_RTOS_APICALL_PRIORITY_VAL__ 12

#/*--
# this:AddWidget("Combobox", "Default IRQ priority")
# uC.AddPriorityItems(this, true)
#--*/
#define __CPU_DEFAULT_IRQ_PRIORITY__ 14

#/*--
# this:AddWidget("Combobox", "Show and clear reset source")
# this:AddItem("Disable", "_NO_")
# this:AddItem("Enable", "_YES_")
#--*/
#define __CPU_SHOW_AND_CLEAR_RESET_SOURCE__ _YES_

#/*--
# this:AddWidget("Editline", false, "Interrupt vector position")
#--*/
#define __CPU_VTOR_TAB_POSITION__ 0x10000000

#/*--
# this:AddWidget("Combobox", "Custom linker script")
# this:AddItem("No", "_NO_")
# this:AddItem("Yes", "_YES_")
#--*/
#define __CUSTOM_LD_SCRIPT__ _NO_
#/*
__CUSTOM_LD_SCRIPT__=_NO_
#*/

#/*--
# this:AddWidget("Editline", true, "Custom linker script file path")
# this:SetToolTip("File is relative to configuration directory.")
#--*/
#define __CUSTOM_LD_SCRIPT_FILE__ "./custom_linker_script.ld"
#/*
__CUSTOM_LD_SCRIPT_FILE__="./custom_linker_script.ld"
#*/

#/*--
# this:AddWidget("Editline", true, "SRAM name")
# this:SetToolTip('Default: "SRAM". Preffered RAM lists refer to this name.')
#--*/
#define __CPU_SRAM_NAME__ "SRAM"

#/*--
# this:AddWidget("Editline", false, "Preffered application RAM")
# this:SetToolTip('Default: "SRAM"')
#--*/
#define __CPU_PREFFERED_APP_RAM__ "SRAM"
#/*
__CPU_PREFFERED_APP_RAM__="SRAM"
#*/

#/*--
# this:AddWidget("Editline", false, "Preffered file systems RAM")
# this:SetToolTip('Default: "SRAM"')
#--*/
#define __CPU_PREFFERED_FS_RAM__ "SRAM"
#/*
__CPU_PREFFERED_FS_RAM__="SRAM"
#*/

#/*--
# this:AddWidget("Editline", false, "Preffered fast access RAM")
# this:SetToolTip('Default: "SRAM"')
#--*/
#define __CPU_PREFFERED_FAST_RAM__ "SRAM"
#/*
__CPU_PREFFERED_FAST_RAM__="SRAM"
#*/

#//-----------------------------------------------------------------------------
#// mandatory flags, not configurable
#//-----------------------------------------------------------------------------
#define _CPU_START_FREQUENCY_           (11000000UL)
#define _CPU_HEAP_ALIGN_                (4)
#define _CPU_IRQ_RTOS_KERNEL_PRIORITY_  (__CPU_IRQ_RTOS_KERNEL_PRIORITY_VAL__ << 4)
#define _CPU_IRQ_RTOS_APICALL_PRIORITY_ (__CPU_IRQ_RTOS_APICALL_PRIORITY_VAL__ << 4)
#define _CPU_IRQ_SAFE_PRIORITY_         (__CPU_IRQ_RTOS_KERNEL_PRIORITY_VAL__)
#define ARCH_rp23xx
#/*
CPUCONFIG_AFLAGS=-mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -ffast-math -fno-finite-math-only -fno-math-errno -mthumb-interwork
CPUCONFIG_CFLAGS=-mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -ffast-math -fno-finite-math-only -fno-math-errno -mthumb-interwork -D__DNX_ATOMIC_LDREX_SMP__
CPUCONFIG_CXXFLAGS=-mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -ffast-math -fno-finite-math-only -fno-math-errno -mthumb-interwork -D__DNX_ATOMIC_LDREX_SMP__
CPUCONFIG_LDFLAGS=-mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -mthumb-interwork -nostartfiles

ifeq ($(__CUSTOM_LD_SCRIPT__), _YES_)
CPUCONFIG_LDFLAGS += -T$(CONFIG_DIR)/$(__CUSTOM_LD_SCRIPT_FILE__)
else
CPUCONFIG_LDFLAGS += -T./src/cpu/rp23xx/ld/$(__LD_SCRIPT__).ld
endif

#*/

#// current CPU family definitions
#define _RP2350_ 0x5d1c03b7
#define _RP2354_ 0x2e9a6f41
#if (__CPU_FAMILY__ == _RP2350_) || (__CPU_FAMILY__ == _RP2354_)
#define PICO_RP2350            1
#define PICO_RP2350A           1
#define __CM33_REV             0x0100U
#define __NVIC_PRIO_BITS       4
#define __Vendor_SysTickConfig 0
#define __VTOR_PRESENT         1
#define __MPU_PRESENT          1
#define __FPU_PRESENT          1
#define __FPU_DP               0
#define __DSP_PRESENT          1
#define __SAUREGION_PRESENT    1
#else
#error Wrong CPU family
#endif

#endif /* _CPU_FLAGS_H_ */
#/*=============================================================================
#  End of file
#=============================================================================*/
