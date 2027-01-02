/*=========================================================================*//**
@file    usb_rp2xxx.c

@author  Daniel Zorychta

@brief   USB controller of RP2040 and RP2350: clock, timer and interrupt. Transfers are handled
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
         file: LICENSES/LicenseRef-dnx-RTOS.txt.


*//*==========================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "usb_rp2xxx.h"
#include "tusb.h"
#include "kernel/kwrapper.h"
#if (__CPU_ARCH__ == rp20xx)
#include "rp20xx/misc/misc.h"
#include "rp20xx/cpuctl.h"
#include "core_cm0plus.h"
#else
#include "rp23xx/misc/misc.h"
#include "rp23xx/cpuctl.h"
#include "core_cm33.h"
#endif
#include "hardware/irq.h"
#include "hardware/resets.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/structs/usb.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define USB_CLOCK_HZ 48000000

/* interrupt is handled by one core: each core has own interrupt controller */
#define IRQ_CORE_MASK 0x1

#if (__CPU_ARCH__ == rp20xx)
#define RESET_TIMER RESETS_RESET_TIMER_BITS
#else
#define RESET_TIMER         RESETS_RESET_TIMER0_BITS
#define USB_SPINLOCK_DEVICE 0 /* not used */
#endif

#define NO_OWNER 0xFF

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int check_clocks(void);
static int start_timer(void);

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(USB);

static volatile USB_RP2XXX_role_t controller_role;

#if CFG_TUD_ENABLED
static struct {
        uint32_t lock;
        volatile u8_t owner; //!< core
        u8_t depth;
} device_lock = {.owner = NO_OWNER};
#endif

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function reserves the controller, checks its clock and starts microsecond timer
 *         used by USB stack.
 *
 * @param  role         driver that uses the controller
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USB_RP2XXX__init(USB_RP2XXX_role_t role)
{
        sys_critical_section_begin();
        const bool used = controller_role != USB_RP2XXX_ROLE__NONE;
        if (!used) {
                controller_role = role;
        }
        sys_critical_section_end();

        if (used) {
                dev_dbg2(0, 0, "controller is used by the other USB driver (device or host)");
                return EADDRINUSE;
        }

#if CFG_TUD_ENABLED
        device_lock.depth = 0;
        device_lock.owner = NO_OWNER;
        usb_spin_unlock(USB_SPINLOCK_DEVICE, &device_lock.lock);
#endif

        const int err = check_clocks();
        if (err) {
                controller_role = USB_RP2XXX_ROLE__NONE;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function checks clock of the controller and starts the timer.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int check_clocks(void)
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
void _USB_RP2XXX__release(void)
{
        irq_set_enabled(USBCTRL_IRQ, false);
        reset_block(RESETS_RESET_USBCTRL_BITS);
        controller_role = USB_RP2XXX_ROLE__NONE;
}

//==============================================================================
/**
 * @brief  Function starts the timer (1 MHz clock from the tick generator)
 *         if it is not started.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int start_timer(void)
{
        if (clocks__start_us_tick() != ESUCC) {
                dev_dbg2(0, 0, "incorrect reference clock");
                return ENODEV;
        }

        unreset_block_wait(RESET_TIMER);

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
void _USB_RP2XXX__panic(const char *file, int line)
{
        UNUSED_ARG2(file, line);
        sys_assert_msg(false, "USB stack: incorrect state");
}

#if CFG_TUD_ENABLED
//==============================================================================
/**
 * @brief  Function locks the device controller driver: between the interrupt handler
 *         (core 0) and threads of both cores. Called with disabled interrupts or from
 *         the handler, calls can be nested.
 */
//==============================================================================
void _USB_RP2XXX__device_lock(void)
{
        const u8_t core = _cpuctl_get_cpu_id();

        if (device_lock.owner != core) {
                usb_spin_lock(USB_SPINLOCK_DEVICE, &device_lock.lock);
                device_lock.owner = core;
        }

        device_lock.depth++;
}

//==============================================================================
/**
 * @brief  Function unlocks the device controller driver.
 */
//==============================================================================
void _USB_RP2XXX__device_unlock(void)
{
        if (--device_lock.depth == 0) {
                device_lock.owner = NO_OWNER;
                usb_spin_unlock(USB_SPINLOCK_DEVICE, &device_lock.lock);
        }
}

//==============================================================================
/**
 * @brief  Interrupt of USB controller in device mode.
 */
//==============================================================================
static void handle_device_IRQ(void)
{
        _USB_RP2XXX__device_lock();

        tud_int_handler(0);

#if defined(PICO_RP2040_USB_DEVICE_UFRAME_FIX)
        /*
         * Errata RP2040-E15: USB stack disables SOF interrupt when bulk IN endpoints are idle. A thread of the other
         * core can start transfer at the same time and wait for SOF, so SOF interrupt is always enabled.
         */
        hw_set_bits(&usb_hw->inte, USB_INTS_DEV_SOF_BITS);
#endif

        _USB_RP2XXX__device_unlock();
}
#endif

//==============================================================================
/**
 * @brief  Interrupt of USB controller.
 */
//==============================================================================
void USBCTRL_IRQ_IRQHandler(void)
{
#if CFG_TUD_ENABLED
        if (controller_role == USB_RP2XXX_ROLE__DEVICE) {
                handle_device_IRQ();
        }
#endif

#if CFG_TUH_ENABLED
        if (controller_role == USB_RP2XXX_ROLE__HOST) {
                tuh_int_handler(0);
        }
#endif
}

/*==============================================================================
  End of file
==============================================================================*/
