/*=========================================================================*//**
@file    usb_rp2040.c

@author  Daniel Zorychta

@brief   USB controller of RP2040: clock, timer and interrupt. Transfers are handled
         by USB stack (hcd_rp2040.c), functions of Pico SDK used by the stack: compat.

@note    Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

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


*//*==========================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "usb_rp2040.h"
#include "tusb.h"
#include "kernel/kwrapper.h"
#include "rp20xx/misc/misc.h"
#include "rp20xx/cpuctl.h"
#include "core_cm0plus.h"
#include "hardware/irq.h"
#include "hardware/resets.h"
#include "hardware/timer.h"
#include "hardware/structs/watchdog.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define USB_CLOCK_HZ 48000000
#define MHZ          1000000

/* interrupt is handled by one core: each core has own interrupt controller */
#define IRQ_CORE_MASK 0x1

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int start_timer(void);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(USB);

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function checks clock of the controller and starts microsecond timer
 *         used by USB stack.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USB_RP2040__init(void)
{
        const u32_t clock = clocks__get_clk_usb_frequency();

        if (clock != USB_CLOCK_HZ) {
                dev_dbg2(0, 0, "clock of USB is %lu Hz (48 MHz required, CLK configuration)", (unsigned long)clock);
                return ENODEV;
        }

        return start_timer();
}

//==============================================================================
/**
 * @brief  Function disables the controller.
 */
//==============================================================================
void _USB_RP2040__release(void)
{
        irq_set_enabled(USBCTRL_IRQ, false);
        reset_block(RESETS_RESET_USBCTRL_BITS);
}

//==============================================================================
/**
 * @brief  Function starts the timer (1 MHz clock from the watchdog tick generator)
 *         if it is not started.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int start_timer(void)
{
        if (!(watchdog_hw->tick & WATCHDOG_TICK_ENABLE_BITS)) {
                const u32_t cycles = clocks__get_clk_ref_frequency() / MHZ;

                if ((cycles == 0) || (cycles > WATCHDOG_TICK_CYCLES_BITS)) {
                        dev_dbg2(0, 0, "incorrect reference clock");
                        return ENODEV;
                }

                watchdog_hw->tick = cycles | WATCHDOG_TICK_ENABLE_BITS;
        }

        unreset_block_wait(RESETS_RESET_TIMER_BITS);

        /* USB stack waits in loops for this timer */
        const u32_t start = time_us_32();
        sys_sleep_ms(2);

        if (time_us_32() == start) {
                dev_dbg2(0, 0, "timer does not work");
                return ENODEV;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function enables or disables interrupt of the controller (called by
 *         USB stack from thread). The interrupt is always handled by the core 0.
 *
 * @param  num          interrupt number
 * @param  enabled      true: enable
 */
//==============================================================================
void irq_set_enabled(uint num, bool enabled)
{
        UNUSED_ARG1(num);

        const UBaseType_t cores = vTaskCoreAffinityGet(NULL);
        _task_pin_core(NULL, IRQ_CORE_MASK);

        /* the thread is moved to the other core by the context switch */
        while (_cpuctl_get_cpu_id() != 0) {
                sys_sleep_ms(1);
        }

        if (enabled) {
                NVIC_SetPriority(USBCTRL_IRQ_IRQn, __CPU_DEFAULT_IRQ_PRIORITY__);
                NVIC_ClearPendingIRQ(USBCTRL_IRQ_IRQn);
                NVIC_EnableIRQ(USBCTRL_IRQ_IRQn);
        } else {
                NVIC_DisableIRQ(USBCTRL_IRQ_IRQn);
        }

        _task_pin_core(NULL, cores);
}

//==============================================================================
/**
 * @brief  Function called by USB stack when its internal state is incorrect.
 *
 * @param  file         source file
 * @param  line         line number
 */
//==============================================================================
void _USB_RP2040__panic(const char *file, int line)
{
        UNUSED_ARG2(file, line);
        sys_assert_msg(false, "USB stack: incorrect state");
}

//==============================================================================
/**
 * @brief  Interrupt of USB controller.
 */
//==============================================================================
void USBCTRL_IRQ_IRQHandler(void)
{
#if CFG_TUH_ENABLED
        tuh_int_handler(0);
#endif
}

/*==============================================================================
  End of file
==============================================================================*/
