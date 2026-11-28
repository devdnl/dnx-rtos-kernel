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
#          Copyright (C) 2019 Daniel Zorychta <daniel.zorychta@gmail.com>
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
# this:SetTitle("Home > Microcontroller > Selection", "Microcontroller configuartion.")
#++*/

#/*-- Flag is set in __CPU_NAME__ event
# this:AddWidget("Value")
#--*/
#define __CPU_FAMILY__ _STM32F10X_MD_

#/*--
# local CPULIST = {{"STM32F100C8xx", "_STM32F10X_MD_VL_"},
#                  {"STM32F100RBxx", "_STM32F10X_MD_VL_"},
#                  {"STM32F100RExx", "_STM32F10X_HD_VL_"},
#                  {"STM32F100VBxx", "_STM32F10X_MD_VL_"},
#                  {"STM32F100ZCxx", "_STM32F10X_HD_VL_"},
#                  {"STM32F101C8xx", "_STM32F10X_MD_"   },
#                  {"STM32F101CBxx", "_STM32F10X_MD_"   },
#                  {"STM32F101R8xx", "_STM32F10X_MD_"   },
#                  {"STM32F101RBxx", "_STM32F10X_MD_"   },
#                  {"STM32F101V8xx", "_STM32F10X_MD_"   },
#                  {"STM32F101VBxx", "_STM32F10X_MD_"   },
#                  {"STM32F103C6xx", "_STM32F10X_LD_"   },
#                  {"STM32F103C8xx", "_STM32F10X_MD_"   },
#                  {"STM32F103CBxx", "_STM32F10X_MD_"   },
#                  {"STM32F103R6xx", "_STM32F10X_LD_"   },
#                  {"STM32F103R8xx", "_STM32F10X_MD_"   },
#                  {"STM32F103RBxx", "_STM32F10X_MD_"   },
#                  {"STM32F103RCxx", "_STM32F10X_HD_"   },
#                  {"STM32F103RDxx", "_STM32F10X_HD_"   },
#                  {"STM32F103RExx", "_STM32F10X_HD_"   },
#                  {"STM32F103RGxx", "_STM32F10X_XL_"   },
#                  {"STM32F103T8xx", "_STM32F10X_MD_"   },
#                  {"STM32F103TBxx", "_STM32F10X_MD_"   },
#                  {"STM32F103V8xx", "_STM32F10X_MD_"   },
#                  {"STM32F103VBxx", "_STM32F10X_MD_"   },
#                  {"STM32F103VCxx", "_STM32F10X_HD_"   },
#                  {"STM32F103VDxx", "_STM32F10X_HD_"   },
#                  {"STM32F103VExx", "_STM32F10X_HD_"   },
#                  {"STM32F103VGxx", "_STM32F10X_XL_"   },
#                  {"STM32F103ZCxx", "_STM32F10X_HD_"   },
#                  {"STM32F103ZExx", "_STM32F10X_HD_"   },
#                  {"STM32F103ZGxx", "_STM32F10X_XL_"   },
#                  {"STM32F105RBxx", "_STM32F10X_CL_"   },
#                  {"STM32F105RCxx", "_STM32F10X_CL_"   },
#                  {"STM32F105VBxx", "_STM32F10X_CL_"   },
#                  {"STM32F105VCxx", "_STM32F10X_CL_"   },
#                  {"STM32F107RCxx", "_STM32F10X_CL_"   },
#                  {"STM32F107VBxx", "_STM32F10X_CL_"   },
#                  {"STM32F107VCxx", "_STM32F10X_CL_"   }}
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
#                break
#            end
#        end
#    end
# )
#--*/
#define __CPU_NAME__ STM32F103TBxx
#/*
__CPU_NAME__=STM32F103TBxx
#*/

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
#define __CPU_IRQ_RTOS_APICALL_PRIORITY_VAL__ 14

#/*--
# this:AddWidget("Combobox", "Default IRQ priority")
# uC.AddPriorityItems(this, true)
#--*/
#define __CPU_DEFAULT_IRQ_PRIORITY__ 14

#/*--
# this:AddWidget("Combobox", "Interruption of Multi-cycle instructions")
# this:AddItem("Enable", "_NO_")
# this:AddItem("Disable", "_YES_")
#--*/
#define __CPU_DISABLE_INTER_OF_MCYCLE_INSTR__ _NO_

#/*--
# this:AddWidget("Combobox", "Show and clear reset source")
# this:AddItem("Disable", "_NO_")
# this:AddItem("Enable", "_YES_")
#--*/
#define __CPU_SHOW_AND_CLEAR_RESET_SOURCE__ _YES_

#/*--
# this:AddWidget("Editline", false, "Interrupt vector position")
#--*/
#define __CPU_VTOR_TAB_POSITION__ 0x08000000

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
# this:AddWidget("Editline", true, "Init stack RAM region name")
# this:SetToolTip('Default: "SRAM". Preffered RAM lists refer to this name.')
#--*/
#define __CPU_INIT_STACK_RAM_NAME__ "SRAM"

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
#define _CPU_START_FREQUENCY_           (8000000UL)
#define _CPU_HEAP_ALIGN_                (4)
#define _CPU_IRQ_RTOS_KERNEL_PRIORITY_  (__CPU_IRQ_RTOS_KERNEL_PRIORITY_VAL__ << 4)
#define _CPU_IRQ_RTOS_APICALL_PRIORITY_ (__CPU_IRQ_RTOS_APICALL_PRIORITY_VAL__ << 4)
#define _CPU_IRQ_SAFE_PRIORITY_         (__CPU_IRQ_RTOS_KERNEL_PRIORITY_VAL__)
#define ARCH_stm32f1
#/*
CPUCONFIG_AFLAGS=-mcpu=cortex-m3 -mthumb -ffast-math -fno-math-errno -mthumb-interwork -DGCC_ARMCM3
CPUCONFIG_CFLAGS=-mcpu=cortex-m3 -mthumb -ffast-math -fno-math-errno -mthumb-interwork -DGCC_ARMCM3
CPUCONFIG_CXXFLAGS=-mcpu=cortex-m3 -mthumb -ffast-math -fno-math-errno -mthumb-interwork -DGCC_ARMCM3
CPUCONFIG_LDFLAGS=-mcpu=cortex-m3 -mthumb -mthumb-interwork -nostartfiles

ifeq ($(__CUSTOM_LD_SCRIPT__), _YES_)
CPUCONFIG_LDFLAGS += -T$(CONFIG_DIR)/$(__CUSTOM_LD_SCRIPT_FILE__)
else
CPUCONFIG_LDFLAGS += -T./src/cpu/stm32f1/ld/$(__CPU_NAME__).ld
endif

#*/

#// current CPU family definitions
#define _STM32F10X_LD_VL_ 0x124024b9
#define _STM32F10X_MD_VL_ 0x05293309
#define _STM32F10X_HD_VL_ 0x9df242be
#define _STM32F10X_LD_    0xcfd6148d
#define _STM32F10X_MD_    0xd1bd0a00
#define _STM32F10X_HD_    0x894592ef
#define _STM32F10X_XL_    0xe09e531d
#define _STM32F10X_CL_    0x570c51ca
#if   (__CPU_FAMILY__ == _STM32F10X_LD_VL_)
#define STM32F10X_LD_VL
#elif (__CPU_FAMILY__ == _STM32F10X_MD_VL_)
#define STM32F10X_MD_VL
#elif (__CPU_FAMILY__ == _STM32F10X_HD_VL_)
#define STM32F10X_HD_VL
#elif (__CPU_FAMILY__ == _STM32F10X_LD_)
#define STM32F10X_LD
#elif (__CPU_FAMILY__ == _STM32F10X_MD_)
#define STM32F10X_MD
#elif (__CPU_FAMILY__ == _STM32F10X_HD_)
#define STM32F10X_HD
#elif (__CPU_FAMILY__ == _STM32F10X_XL_)
#define STM32F10X_XL
#elif (__CPU_FAMILY__ == _STM32F10X_CL_)
#define STM32F10X_CL
#else
#error Wrong CPU family
#endif

#endif /* _CPU_FLAGS_H_ */
#/*=============================================================================
#  End of file
#=============================================================================*/
