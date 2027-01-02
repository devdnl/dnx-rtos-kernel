/*==============================================================================
@file    cpuctl.c

@author  Daniel Zorychta

@brief   This file support CPU control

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


==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
// clang-format off
#include "rp23xx/cpuctl.h"
#include "config.h"
#include "kernel/kirqstat.h"
#include "kernel/kpanic.h"
#include "kernel/kwrapper.h"
#include "kernel/sysfunc.h"
#include "core_cm33.h"
#include "misc/misc.h"
#include "hardware/regs/addressmap.h"
#include "hardware/regs/sio.h"
#include "hardware/regs/m33.h"
#include "hardware/regs/watchdog.h"
#include "hardware/regs/psm.h"
#include "hardware/regs/resets.h"
#include "hardware/regs/powman.h"
#include "hardware/structs/powman.h"
#include "hardware/structs/watchdog.h"
#include "hardware/structs/psm.h"
#include "hardware/structs/resets.h"
#include "hardware/structs/xip.h"
#include "hardware/structs/timer.h"
// clang-format on

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define SRAM_HEAP_START ((void *)&__heap_start)
#define SRAM_HEAP_SIZE  ((size_t)&__heap_size)

// Memory Management Fault Status Register
#define NVIC_MFSR (*(volatile unsigned char *)(0xE000ED28u))

// Bus Fault Status Register
#define NVIC_BFSR (*(volatile unsigned char *)(0xE000ED29u))

// Usage Fault Status Register
#define NVIC_UFSR (*(volatile unsigned short *)(0xE000ED2Au))

// Hard Fault Status Register
#define NVIC_HFSR (*(volatile unsigned int *)(0xE000ED2Cu))

// Debug Fault Status Register
#define NVIC_DFSR (*(volatile unsigned int *)(0xE000ED30u))

// MemManage Fault Address Register
#define NVIC_MFAR (*(volatile unsigned int *)(0xE000ED34u))

// Bus Fault Manage Address Register
#define NVIC_BFAR (*(volatile unsigned int *)(0xE000ED38u))

// Auxiliary Fault Status Register
#define NVIC_AFSR (*(volatile unsigned int *)(0xE000ED3Cu))

// Entry of the fault handler: address of the exception frame and cause are passed to get_registers_from_stack()
#define EXCEPTION_ENTRY(cause)                           \
        __asm volatile("tst   lr, #4                 \n" \
                       "ite   eq                     \n" \
                       "mrseq r0, msp                \n" \
                       "mrsne r0, psp                \n" \
                       "movs  r1, #" #cause "        \n" \
                       "b     get_registers_from_stack \n")

/*==============================================================================
  Local types, enums definitions
==============================================================================*/
typedef struct {
        uint32_t R0;
        uint32_t R1;
        uint32_t R2;
        uint32_t R3;
        uint32_t R12;
        uint32_t LR;   // Link register.
        uint32_t PC;   // Program counter.
        uint32_t PSR;  // Program status register.
        uint32_t MFSR; // Memory Management Fault Status Register.
        uint32_t BFSR; // Bus Fault Status Register.
        uint32_t UFSR; // Usage Fault Status Register.
        uint32_t HFSR; // Hard Fault Status Register.
        uint32_t DFSR; // Debug Fault Status Register.
        uint32_t BFAR; // Bus Fault Manage Address Register.
        uint32_t AFSR; // Auxiliary Fault Status Register.
        uint32_t MFAR; // MemManage Fault Address Register
} reg_dump_t;

#if _CPUCTL_CORE_NUM > 1
typedef enum {
        multicore_cmd__update_systick_frequency = 0x7a1aea11,
} multicore_cmd_t;
#endif

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void start_system_timer(void);
void get_registers_from_stack(uint32_t *stack_address, int cause);

/*==============================================================================
  Local object definitions
==============================================================================*/
extern void *__heap_start;
extern void *__heap_size;

#if _CPUCTL_STACK_GUARD_SIZE > 0
extern u32_t __main_stack_start;
extern u32_t __core1_stack_start;
#endif

static _mm_region_t sram;

static _cpuctl_xip_stat_t xip_stat;

static volatile reg_dump_t reg_dump __attribute__((section(".noinit")));

/*==============================================================================
  External object definitions
==============================================================================*/
const char *_cpuctl_preferred_APP_RAM[] = {__CPU_PREFFERED_APP_RAM__, NULL};
const char *_cpuctl_preferred_FS_RAM[] = {__CPU_PREFFERED_FS_RAM__, NULL};
const char *_cpuctl_fast_mem[] = {__CPU_PREFFERED_FAST_RAM__, NULL};

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Set CPU safe clock configuration.
 */
//==============================================================================
static void set_safe_clock_configuration(void)
{
        clocks__configure_internal(clk_adc, 0, CLOCKS_CLK_ADC_CTRL_AUXSRC_VALUE_ROSC_CLKSRC_PH,
                1 << CLOCKS_CLK_ADC_DIV_INT_LSB);

        clocks__configure_internal(clk_ref, CLOCKS_CLK_REF_CTRL_SRC_VALUE_ROSC_CLKSRC_PH, 0,
                1 << CLOCKS_CLK_REF_DIV_INT_LSB);

        clocks__configure_internal(clk_usb, 0, CLOCKS_CLK_USB_CTRL_AUXSRC_VALUE_ROSC_CLKSRC_PH,
                1 << CLOCKS_CLK_USB_DIV_INT_LSB);

        clocks__configure_internal(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_ROSC_CLKSRC_PH,
                1 << CLOCKS_CLK_PERI_DIV_INT_LSB);

        clocks__configure_internal(clk_sys, CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLK_REF, 0, 1 << CLOCKS_CLK_SYS_DIV_INT_LSB);
}

//==============================================================================
/**
 * @brief  Configuration of the current core (registers that each core has own).
 *         Function is called by both cores.
 */
//==============================================================================
void _cpuctl_init_core(void)
{
        /* enable FPU, registers are saved when used (lazy stacking) */
        SCB->CPACR |= (3 << 20) | (3 << 22);
        FPU->FPCCR |= FPU_FPCCR_ASPEN_Msk | FPU_FPCCR_LSPEN_Msk;

        /*
         * Exclusive access (ldrex, strex) to SRAM uses the global monitor, which is common for both
         * cores. Without this bit (and without shareable MPU regions) only the local monitor of
         * the core is used, so locks do not work between cores.
         */
        SCnSCB->ACTLR |= M33_ACTLR_EXTEXCLALL_BITS;

#if _CPUCTL_STACK_GUARD_SIZE > 0
        _stack_guard_init_core((_cpuctl_get_cpu_id() == 0) ? &__main_stack_start : &__core1_stack_start);
#endif

        __DSB();
        __ISB();
}

//==============================================================================
/**
 * @brief  Basic (first) CPU/microcontroller configuration. This function is
 *         called before system start.
 *
 * @param  None
 *
 * @return None
 */
//==============================================================================
void _cpuctl_init(void)
{
        SCB->VTOR = __CPU_VTOR_TAB_POSITION__;
        _irq_stat_init();

        _cpuctl_init_core();

        set_safe_clock_configuration();

        /* timer is used by delays and by CPU load measurement */
        start_system_timer();

#if (__OS_MONITOR_CPU_LOAD__ > 0)
        _cpuctl_init_CPU_load_counter();
#endif

        _mm_register_region(&sram, SRAM_HEAP_START, SRAM_HEAP_SIZE, _MM_FLAG__DMA, __CPU_SRAM_NAME__);

#if _CPUCTL_STACK_GUARD_SIZE > 0
        printk("CPU: stack guard (stack limit registers)");
#endif

#if __CPU_SHOW_AND_CLEAR_RESET_SOURCE__
        u32_t reset_flags = powman_hw->chip_reset;

        printk("Reset source:");

        /* set only by the watchdog, other flags keep the previous chip reset then */
        if (watchdog_hw->reason & WATCHDOG_REASON_TIMER_BITS) {
                printk("  Watchdog reset");

        } else if (watchdog_hw->reason & WATCHDOG_REASON_FORCE_BITS) {
                printk("  Software reset");

        } else {
                if (reset_flags & (POWMAN_CHIP_RESET_HAD_DP_RESET_REQ_BITS | POWMAN_CHIP_RESET_HAD_RESCUE_BITS)) {
                        printk("  Debug port");
                }

                if (reset_flags & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS) {
                        printk("  Pin reset");
                }

                if (reset_flags & POWMAN_CHIP_RESET_HAD_GLITCH_DETECT_BITS) {
                        printk("  Glitch detector");
                }

                if (reset_flags & POWMAN_CHIP_RESET_HAD_BOR_BITS) {
                        printk("  BOR reset");
                }

                if (reset_flags & POWMAN_CHIP_RESET_HAD_POR_BITS) {
                        printk("  POR reset");
                }
        }
#endif
}

//==============================================================================
/**
 * @brief  This function restart CPU.
 */
//==============================================================================
void _cpuctl_restart_system(void)
{
        set_safe_clock_configuration();

        CLEAR_BIT(watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS);

        /* all except oscillators */
        psm_hw->wdsel = PSM_WDSEL_BITS & ~(PSM_WDSEL_ROSC_BITS | PSM_WDSEL_XOSC_BITS);

        CLEAR_BIT(watchdog_hw->ctrl,
                WATCHDOG_CTRL_PAUSE_DBG0_BITS | WATCHDOG_CTRL_PAUSE_DBG1_BITS | WATCHDOG_CTRL_PAUSE_JTAG_BITS);

        SET_BIT(watchdog_hw->ctrl, WATCHDOG_CTRL_TRIGGER_BITS);

        while (true) {
        }
}

//==============================================================================
/**
 * @brief  This function restart CPU.
 */
//==============================================================================
void _cpuctl_shutdown_system(void)
{
        __disable_irq();

        for (;;) {
                __WFI();
        }
}

//==============================================================================
/**
 * @brief  Start system timer (TIMER0, 1 us), common for both cores. The timer is
 *         clocked by the tick generator, so function must be called after change
 *         of clk_ref.
 */
//==============================================================================
static void start_system_timer(void)
{
        (void)clocks__start_us_tick();

        // done only at the system start, the register is common for both cores
        if (resets_hw->reset & RESETS_RESET_TIMER0_BITS) {
                CLEAR_BIT(resets_hw->reset, RESETS_RESET_TIMER0_BITS);
                while (not(resets_hw->reset_done & RESETS_RESET_TIMER0_BITS)) {
                }
        }
}

//==============================================================================
/**
 * @brief  Start counter used for CPU load measurement: system timer, which is
 *         already started by _cpuctl_init().
 */
//==============================================================================
#if (__OS_MONITOR_CPU_LOAD__ > 0)
void _cpuctl_init_CPU_load_counter(void)
{
        (void)_cpuctl_get_CPU_load_counter_delta();
}
#endif

//==============================================================================
/**
 * @brief  Function return time from the last call of this function (on any
 *         core). Function is called from tick and context switch, both hold the
 *         ISR lock.
 *
 * @return Time in microseconds.
 */
//==============================================================================
#if (__OS_MONITOR_CPU_LOAD__ > 0)
u32_t _cpuctl_get_CPU_load_counter_delta(void)
{
        static u32_t last;

        u32_t now = timer0_hw->timerawl;
        u32_t delta = now - last;
        last = now;

        return delta;
}
#endif

//==============================================================================
/**
 * @brief  Function sleep CPU weakly. All IRQs must be able to wake up CPU.
 *
 * @param  None
 *
 * @return None
 */
//==============================================================================
void _cpuctl_sleep(void)
{
        __WFI();
}

//==============================================================================
/**
 * @brief  Function enable low power mode.
 *
 * @param  mode         mode
 *
 * @return One of errno value.
 */
//==============================================================================
int _cpuctl_low_power_mode(int mode)
{
        int err = EINVAL;

        switch (mode) {
        case low_power_mode__sleep:
                err = 0;
                break;

        default:
                break;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Return CPU ID.
 *
 * @return CPU ID.
 */
//==============================================================================
u8_t _cpuctl_get_cpu_id(void)
{
        return (*(uint32_t *)(SIO_BASE + SIO_CPUID_OFFSET));
}

//==============================================================================
/**
 * @brief  Update timers after change of clocks. The tick of the system is generated
 *         by SysTick of core 0, so function must be called by this core.
 */
//==============================================================================
static void update_timers(void)
{
        start_system_timer();
        SysTick_Config(clocks__get_clk_sys_frequency() / (u32_t)__OS_TASK_SCHED_FREQ__);
}

//==============================================================================
/**
 * @brief  Inter-processor FIFO interrupt. Both cores use the same interrupt
 *         number, each core has own FIFO and NVIC.
 */
//==============================================================================
#if _CPUCTL_CORE_NUM > 1
void SIO_IRQ_FIFO_IRQHandler(void)
{
        while (multicore_fifo_rvalid()) {
                uint32_t code = multicore_fifo_pop_blocking();

                if ((code == multicore_cmd__update_systick_frequency) and (_cpuctl_get_cpu_id() == 0)) {
                        update_timers();
                }
        }

        /* And explicitly clear any other IRQ flags. */
        multicore_fifo_clear_irq();

        portYIELD_FROM_ISR(pdTRUE);
}
#endif

//==============================================================================
/**
 * @brief  Function update all system clock after CPU frequency change.
 *         Function must update all devices which base on main clock oscillator.
 *         Function is called after clock/frequency change from clock management driver.
 *
 * @param  None
 *
 * @return None
 */
//==============================================================================
void _cpuctl_update_system_clocks(void)
{
        _critical_section_begin();

        if (_cpuctl_get_cpu_id() == 0) {
                update_timers();
#if _CPUCTL_CORE_NUM > 1
        } else {
                multicore_fifo_push_blocking(multicore_cmd__update_systick_frequency);
#endif
        }

        _critical_section_end();
}

//==============================================================================
/**
 * @brief  Function delay code processing in microseconds.
 *
 * @note   Function should block CPU for specified amount of time.
 * @note   Function should work in critical section and interrupts.
 * @note   Delay is not shorter than requested, it can be longer by 1 us.
 *
 * @param  microseconds         microsecond delay
 */
//==============================================================================
void _cpuctl_delay_us(u16_t microseconds)
{
        if (microseconds > 0) {
                u32_t start = timer0_hw->timerawl;

                while ((timer0_hw->timerawl - start) <= microseconds) {
                }
        }
}

//==============================================================================
/**
 * @brief  Function printout dumped registers.
 */
//==============================================================================
void _cpuctl_print_exception(void)
{
        printk("R0   : %08Xh", reg_dump.R0);
        printk("R1   : %08Xh", reg_dump.R1);
        printk("R2   : %08Xh", reg_dump.R2);
        printk("R3   : %08Xh", reg_dump.R3);
        printk("R12  : %08Xh", reg_dump.R12);
        printk("LR   : %08Xh", reg_dump.LR);
        printk("PC   : %08Xh", reg_dump.PC);
        printk("PSR  : %08Xh", reg_dump.PSR);
        printk("MFSR : %08Xh", reg_dump.MFSR);
        printk("BFSR : %08Xh", reg_dump.BFSR);
        printk("UFSR : %08Xh", reg_dump.UFSR);
        printk("HFSR : %08Xh", reg_dump.HFSR);
        printk("DFSR : %08Xh", reg_dump.DFSR);
        printk("BFAR : %08Xh", reg_dump.BFAR);
        printk("AFSR : %08Xh", reg_dump.AFSR);
        printk("MFAR : %08Xh", reg_dump.MFAR);
}

//==============================================================================
/**
 * @brief  Infinite loop.
 */
//==============================================================================
void _task_infinite_loop(void)
{
        while (true) {
                __asm volatile("nop");
        }
}

//==============================================================================
/**
 * @brief Hard Fault ISR
 */
//==============================================================================
__attribute__((naked)) void HardFault_Handler(void)
{
        _STACK_GUARD_EXCEPTION_ENTRY();
        EXCEPTION_ENTRY(0); // _KERNEL_PANIC_DESC_CAUSE_SEGFAULT
}

//==============================================================================
/**
 * @brief Memory Management failure ISR
 */
//==============================================================================
__attribute__((naked)) void MemManage_Handler(void)
{
        EXCEPTION_ENTRY(2); // _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_1
}

//==============================================================================
/**
 * @brief Bus Fault ISR
 */
//==============================================================================
__attribute__((naked)) void BusFault_Handler(void)
{
        EXCEPTION_ENTRY(3); // _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_2
}

//==============================================================================
/**
 * @brief Usage Fault ISR
 */
//==============================================================================
__attribute__((naked)) void UsageFault_Handler(void)
{
        _STACK_GUARD_EXCEPTION_ENTRY();
        EXCEPTION_ENTRY(4); // _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_3
}

//==============================================================================
/**
 * @brief  Function dump registers stored in stack.
 *
 * @param  stack_address        stack address
 */
//==============================================================================
void get_registers_from_stack(uint32_t *stack_address, int cause)
{
        reg_dump.R0 = stack_address[0];
        reg_dump.R1 = stack_address[1];
        reg_dump.R2 = stack_address[2];
        reg_dump.R3 = stack_address[3];
        reg_dump.R12 = stack_address[4];
        reg_dump.LR = stack_address[5];
        reg_dump.PC = stack_address[6];
        reg_dump.PSR = stack_address[7];
        reg_dump.MFSR = NVIC_MFSR;
        reg_dump.BFSR = NVIC_BFSR;
        reg_dump.UFSR = NVIC_UFSR;
        reg_dump.HFSR = NVIC_HFSR;
        reg_dump.DFSR = NVIC_DFSR;
        reg_dump.BFAR = NVIC_BFAR;
        reg_dump.AFSR = NVIC_AFSR;
        reg_dump.MFAR = NVIC_MFAR;

        /* flags are sticky (cleared by writing 1), the next report shall not contain them */
        SCB->CFSR = SCB->CFSR;
        SCB->HFSR = SCB->HFSR;
        SCB->DFSR = SCB->DFSR;

        _kernel_panic_report_from_exception(cause, stack_address[7] & 0x1FF);
}

//==============================================================================
/**
 * @brief  Function update statistics of flash cache (XIP). Function shall be
 *         called every second, because hardware counters (32 bits, saturating)
 *         are full after less than 1 minute.
 */
//==============================================================================
void _cpuctl_update_xip_stat_from_ISR(void)
{
        u32_t hit = xip_ctrl_hw->ctr_hit;
        u32_t acc = xip_ctrl_hw->ctr_acc;
        xip_ctrl_hw->ctr_hit = 0; // any write clears counter
        xip_ctrl_hw->ctr_acc = 0;

        // counters are not read at the same time
        xip_stat.access_1s = acc;
        xip_stat.miss_1s = (acc > hit) ? (acc - hit) : 0;
        xip_stat.access += xip_stat.access_1s;
        xip_stat.miss += xip_stat.miss_1s;
}

//==============================================================================
/**
 * @brief  Function return statistics of flash cache (XIP).
 *
 * @param  stat         statistics
 */
//==============================================================================
void _cpuctl_get_xip_stat(_cpuctl_xip_stat_t *stat)
{
        _critical_section_begin();
        *stat = xip_stat;
        _critical_section_end();
}

/*==============================================================================
  End of file
==============================================================================*/
