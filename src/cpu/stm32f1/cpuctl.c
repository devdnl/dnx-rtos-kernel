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
#include "stm32f1/cpuctl.h"
#include "kernel/kirqstat.h"
#include "config.h"
#include "kernel/kpanic.h"
#include "kernel/kwrapper.h"
#include "kernel/sysfunc.h"
#include "stm32f1/lib/misc.h"
#include "stm32f1/lib/stm32f10x_rcc.h"
#include "stm32f1/stm32f10x.h"
#include "core_cm3.h"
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

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void calculate_ticks_per_us(void);
void get_registers_from_stack(uint32_t *stack_address, int cause);

/*==============================================================================
  Local object definitions
==============================================================================*/
extern void *__heap_start;
extern void *__heap_size;

static _mm_region_t sram;

static u32_t ticks_per_us;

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
        NVIC_SetVectorTable(__CPU_VTOR_TAB_POSITION__, 0);
        _irq_stat_init();
        NVIC_PriorityGroupConfig(NVIC_PriorityGroup_4);

#if __CPU_DISABLE_INTER_OF_MCYCLE_INSTR__ == _YES_
        /* disable interrupting multi-cycle instructions */
        SCnSCB->ACTLR |= SCnSCB_ACTLR_DISMCYCINT_Msk;
#endif

        /* enable sleep on idle debug */
        SET_BIT(DBGMCU->CR, DBGMCU_CR_DBG_SLEEP);

#if (__OS_MONITOR_CPU_LOAD__ > 0)
        _cpuctl_init_CPU_load_counter();
#endif

        _mm_register_region(&sram, SRAM_HEAP_START, SRAM_HEAP_SIZE, _MM_FLAG__DMA, __CPU_SRAM_NAME__);

#if __CPU_SHOW_AND_CLEAR_RESET_SOURCE__
        u32_t CSR = RCC->CSR;
        SET_BIT(RCC->CSR, RCC_CSR_RMVF);
        printk("Reset source:");
        if (CSR & RCC_CSR_LPWRRSTF) {
                printk("  Low power reset");
        }
        if (CSR & RCC_CSR_WWDGRSTF) {
                printk("  Window watchdog reset");
        }
        if (CSR & RCC_CSR_IWDGRSTF) {
                printk("  Watchdog reset");
        }
        if (CSR & RCC_CSR_SFTRSTF) {
                printk("  Software reset");
        }
        if (CSR & RCC_CSR_PORRSTF) {
                printk("  POR reset");
        }
        if (CSR & RCC_CSR_PINRSTF) {
                printk("  Pin reset");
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
        NVIC_SystemReset();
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
                __NOP();
        }
}

//==============================================================================
/**
 * @brief  Start counter used for CPU load measurement. Timer should be set
 *         to at least 1MHz and should not overflow until 1 second.
 *
 * @param  None
 *
 * @return None
 */
//==============================================================================
#if (__OS_MONITOR_CPU_LOAD__ > 0)
void _cpuctl_init_CPU_load_counter(void)
{
}
#endif

//==============================================================================
/**
 * @brief  Function return value that was counted from last call of this function.
 *         This function must reset timer after read. Function is called from
 *         IRQs.
 *
 * @param  None
 *
 * @return Timer value for last read (time delta).
 */
//==============================================================================
#if (__OS_MONITOR_CPU_LOAD__ > 0)
u32_t _cpuctl_get_CPU_load_counter_delta(void)
{
        static uint32_t last;
        u32_t period = SysTick->LOAD + 1;
        bool ovf = SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk;
        u32_t val = SysTick->VAL;

        // time from the start of the current period (the flag is set when counter reaches 0)
        u32_t now = val ? (period - val) : 0;

        if (not ovf and (now < last)) {
                // new period started between reads: this read clears the flag
                ovf = SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk;
        }

        u32_t delta = now - last + (ovf ? period : 0);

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
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP | SCB_SCR_SLEEPONEXIT);
                __WFI();
                err = 0;
                break;

        case low_power_mode__stop_reg_on:
                SET_BIT(RCC->APB1ENR, RCC_APB1ENR_PWREN);
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPONEXIT);
                SET_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP);
                CLEAR_BIT(PWR->CR, PWR_CR_PDDS | PWR_CR_LPDS);
                SET_BIT(PWR->CR, PWR_CR_CWUF | PWR_CR_CSBF);

                if (RCC->APB2ENR & RCC_APB2ENR_AFIOEN) {
                        WRITE_REG(EXTI->PR, UINT32_MAX);
                }

                if ((RCC->APB1ENR & (RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN)) ==
                        (RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN)) {
                        CLEAR_BIT(RTC->CRL, RTC_CRL_ALRF);
                }

                __WFI();
                err = 0;
                break;

        case low_power_mode__stop_reg_off:
                SET_BIT(RCC->APB1ENR, RCC_APB1ENR_PWREN);
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPONEXIT);
                SET_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP);
                CLEAR_BIT(PWR->CR, PWR_CR_PDDS);
                SET_BIT(PWR->CR, PWR_CR_CWUF | PWR_CR_CSBF);

                if (RCC->APB2ENR & RCC_APB2ENR_AFIOEN) {
                        WRITE_REG(EXTI->PR, UINT32_MAX);
                }

                if ((RCC->APB1ENR & (RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN)) ==
                        (RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN)) {
                        CLEAR_BIT(RTC->CRL, RTC_CRL_ALRF);
                }

                __WFI();
                err = 0;
                break;

        case low_power_mode__standby:
                SET_BIT(RCC->APB1ENR, RCC_APB1ENR_PWREN);
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPONEXIT);
                SET_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP);
                SET_BIT(PWR->CR, PWR_CR_PDDS | PWR_CR_CWUF | PWR_CR_CSBF);

                if (RCC->APB2ENR & RCC_APB2ENR_AFIOEN) {
                        WRITE_REG(EXTI->PR, UINT32_MAX);
                }

                if ((RCC->APB1ENR & (RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN)) ==
                        (RCC_APB1ENR_PWREN | RCC_APB1ENR_BKPEN)) {
                        CLEAR_BIT(RTC->CRL, RTC_CRL_ALRF);
                }

                __WFI();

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
        return 0;
}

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
        /* update CPU load timer frequency */
#if (__OS_MONITOR_CPU_LOAD__ > 0)
        _cpuctl_init_CPU_load_counter();
#endif

        /* update context switch counter frequency */
        _critical_section_begin();
        LL_RCC_ClocksTypeDef freq;
        LL_RCC_GetSystemClocksFreq(&freq);
        SysTick_Config(freq.HCLK_Frequency / (u32_t)__OS_TASK_SCHED_FREQ__);

        calculate_ticks_per_us();

        _critical_section_end();
}

//==============================================================================
/**
 * @brief  Function delay code processing in microseconds.
 *
 * @note   Function should block CPU for specified amount of time.
 * @note   Function should work in critical section and interrupts.
 *
 * @param  microseconds         microsecond delay
 */
//==============================================================================
void _cpuctl_delay_us(u16_t microseconds)
{
        while (microseconds > 0) {

                u32_t ticks = ticks_per_us;

                while (ticks > 0) {
                        __asm volatile("nop");
                        ticks--;
                }

                microseconds--;
        }
}

//==============================================================================
/**
 * @brief  Function calculate number of loop needed to generate 1us delay.
 */
//==============================================================================
static void calculate_ticks_per_us(void)
{
        ticks_per_us = 0;

        u32_t ticks = ((u64_t)250 * SysTick->LOAD * __OS_TASK_SCHED_FREQ__) / 1000000;

        while (SysTick->VAL >= (SysTick->LOAD / 2)) {
                ;
        }

        u32_t target = SysTick->VAL - ticks;

        while (SysTick->VAL > target) {
                ticks_per_us++;
        }

        ticks_per_us /= 185;

        if (ticks_per_us == 0) {
                ticks_per_us = 1;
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
void HardFault_Handler(void)
{
        // remember registers
        __asm volatile("tst lr, #4                   \n"
                       "ite eq                       \n"
                       "mrseq r0, msp                \n"
                       "mrsne r0, psp                \n"
                       "movs r1, #0                  \n" // _KERNEL_PANIC_DESC_CAUSE_SEGFAULT
                       "b get_registers_from_stack   \n");

        // return to infinite loop instead of broken code
        __asm volatile("tst lr, #4                   \n"
                       "ite EQ                       \n"
                       "mrseq r0, msp                \n"
                       "mrsne r0, psp                \n"
                       "ldr r1, =_task_infinite_loop \n"
                       "str r1, [r0, #24]            \n");
}

//==============================================================================
/**
 * @brief Memory Management failure ISR
 */
//==============================================================================
void MemManage_Handler(void)
{
        // remember registers
        __asm volatile("tst lr, #4                   \n"
                       "ite eq                       \n"
                       "mrseq r0, msp                \n"
                       "mrsne r0, psp                \n"
                       "movs r1, #2                  \n" // _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_1
                       "b get_registers_from_stack   \n");

        // return to infinite loop instead of broken code
        __asm volatile("tst lr, #4                   \n"
                       "ite EQ                       \n"
                       "mrseq r0, msp                \n"
                       "mrsne r0, psp                \n"
                       "ldr r1, =_task_infinite_loop \n"
                       "str r1, [r0, #24]            \n");
}

//==============================================================================
/**
 * @brief Bus Fault ISR
 */
//==============================================================================
void BusFault_Handler(void)
{
        // remember registers
        __asm volatile("tst lr, #4                   \n"
                       "ite eq                       \n"
                       "mrseq r0, msp                \n"
                       "mrsne r0, psp                \n"
                       "movs r1, #3                  \n" // _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_2
                       "b get_registers_from_stack   \n");

        // return to infinite loop instead of broken code
        __asm volatile("tst lr, #4                   \n"
                       "ite EQ                       \n"
                       "mrseq r0, msp                \n"
                       "mrsne r0, psp                \n"
                       "ldr r1, =_task_infinite_loop \n"
                       "str r1, [r0, #24]            \n");
}

//==============================================================================
/**
 * @brief Usage Fault ISR
 */
//==============================================================================
void UsageFault_Handler(void)
{
        // remember registers
        __asm volatile("tst lr, #4                   \n"
                       "ite eq                       \n"
                       "mrseq r0, msp                \n"
                       "mrsne r0, psp                \n"
                       "movs r1, #4                  \n" // _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_3
                       "b get_registers_from_stack   \n");

        // return to infinite loop instead of broken code
        __asm volatile("tst lr, #4                   \n"
                       "ite EQ                       \n"
                       "mrseq r0, msp                \n"
                       "mrsne r0, psp                \n"
                       "ldr r1, =_task_infinite_loop \n"
                       "str r1, [r0, #24]            \n");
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

        _kernel_panic_report_from_exception(cause, stack_address[7] & 0x1FF);
}

/*==============================================================================
  End of file
==============================================================================*/
