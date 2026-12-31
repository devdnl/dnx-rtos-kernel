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
         file: doc/license.txt.


==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
// clang-format off
#include "config.h"
#include "kernel/kirqstat.h"
#include "stm32f4/cpuctl.h"
#include "stm32f4/stm32f4xx.h"
#include "stm32f4/lib/stm32f4xx_rcc.h"
#include "stm32f4/lib/misc.h"
#include "kernel/kwrapper.h"
#include "kernel/kpanic.h"
#include "kernel/sysfunc.h"
#include "core_cm4.h"
// clang-format on

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define SRAM1_HEAP_START ((void *)&__heap_start)
#define SRAM1_HEAP_SIZE  ((size_t)&__heap_size)

#define SRAM2_START ((void *)&__ram2_start)
#define SRAM2_SIZE  ((size_t)&__ram2_size)

#define SRAM3_START ((void *)&__ram3_start)
#define SRAM3_SIZE  ((size_t)&__ram3_size)

#define CCM_START ((void *)&__ccm_start)
#define CCM_SIZE  ((size_t)&__ccm_size)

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
void get_registers_from_stack(uint32_t *stack_address, int cause);

/*==============================================================================
  Local object definitions
==============================================================================*/
extern void *__heap_start;
extern void *__heap_size;
extern void *__ram2_start;
extern void *__ram2_size;
extern void *__ram3_start;
extern void *__ram3_size;
extern void *__ccm_start;
extern void *__ccm_size;

static _mm_region_t sram1;
static _mm_region_t sram2;
static _mm_region_t sram3;
static _mm_region_t ccm;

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

        /* enable FPU */
        SCB->CPACR |= ((3 << 20) | (3 << 22));

#if __CPU_DISABLE_INTER_OF_MCYCLE_INSTR__ == _YES_
        /* disable interrupting multi-cycle instructions */
        SCnSCB->ACTLR |= SCnSCB_ACTLR_DISMCYCINT_Msk;
#endif

        /* enable sleep on idle debug */
        SET_BIT(DBGMCU->CR, DBGMCU_CR_DBG_SLEEP);

#if (__OS_MONITOR_CPU_LOAD__ > 0)
        _cpuctl_init_CPU_load_counter();
#endif

#if _CPUCTL_STACK_GUARD_SIZE > 0
        _stack_guard_init();
#endif

        _mm_register_region(&sram1, SRAM1_HEAP_START, SRAM1_HEAP_SIZE, _MM_FLAG__DMA, __CPU_SRAM1_NAME__);
        _mm_register_region(&sram2, SRAM2_START, SRAM2_SIZE, _MM_FLAG__DMA, __CPU_SRAM2_NAME__);
        _mm_register_region(&sram3, SRAM3_START, SRAM3_SIZE, _MM_FLAG__DMA, __CPU_SRAM3_NAME__);

        if (CCM_SIZE > 0) {
                _mm_register_region(&ccm, CCM_START, CCM_SIZE, 0, __CPU_CCM_NAME__);
        }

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
#if defined(RCC_CSR_BORRSTF) /* not defined for STM32F412, STM32F413, STM32F423 */
        if (CSR & RCC_CSR_BORRSTF) {
                printk("  BOR reset");
        }
#endif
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
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk | SCB_SCR_SLEEPONEXIT_Msk);
                __WFI();
                err = 0;
                break;

        case low_power_mode__stop_reg_on:
                SET_BIT(RCC->APB1ENR, RCC_APB1ENR_PWREN);
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPONEXIT_Msk);
                SET_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk);
                CLEAR_BIT(PWR->CR, PWR_CR_PDDS | PWR_CR_LPDS);
                SET_BIT(PWR->CR, PWR_CR_CWUF | PWR_CR_CSBF);

                if (RCC->APB2ENR & RCC_APB2ENR_SYSCFGEN) {
                        WRITE_REG(EXTI->PR, UINT32_MAX);
                }

                if ((RCC->BDCR & RCC_BDCR_RTCEN)) {
                        CLEAR_BIT(RTC->ISR, RTC_ISR_ALRAF | RTC_ISR_ALRBF);
                }

                __WFI();
                err = 0;
                break;

        case low_power_mode__stop_reg_off:
                SET_BIT(RCC->APB1ENR, RCC_APB1ENR_PWREN);
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPONEXIT_Msk);
                SET_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk);
                CLEAR_BIT(PWR->CR, PWR_CR_PDDS);
                SET_BIT(PWR->CR, PWR_CR_CWUF | PWR_CR_CSBF);

                if (RCC->APB2ENR & RCC_APB2ENR_SYSCFGEN) {
                        WRITE_REG(EXTI->PR, UINT32_MAX);
                }

                if ((RCC->BDCR & RCC_BDCR_RTCEN)) {
                        CLEAR_BIT(RTC->ISR, RTC_ISR_ALRAF | RTC_ISR_ALRBF);
                }

                __WFI();
                err = 0;
                break;

        case low_power_mode__standby:
                SET_BIT(RCC->APB1ENR, RCC_APB1ENR_PWREN);
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPONEXIT_Msk);
                SET_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk);
                SET_BIT(PWR->CR, PWR_CR_PDDS | PWR_CR_CWUF | PWR_CR_CSBF);

                if (RCC->APB2ENR & RCC_APB2ENR_SYSCFGEN) {
                        WRITE_REG(EXTI->PR, UINT32_MAX);
                }

                if ((RCC->BDCR & RCC_BDCR_RTCEN)) {
                        CLEAR_BIT(RTC->ISR, RTC_ISR_ALRAF | RTC_ISR_ALRBF);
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
        SysTick_Config((freq.HCLK_Frequency / (u32_t)__OS_TASK_SCHED_FREQ__) - 1);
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
        u32_t ticks = ((u64_t)microseconds * SysTick->LOAD * __OS_TASK_SCHED_FREQ__) / 1000000;

        while (ticks > 0) {
                i32_t now = SysTick->VAL;

                if (now - ticks > 0) {
                        while (SysTick->VAL > (u32_t)(now - ticks)) {
                                ;
                        }
                        ticks = 0;
                } else {
                        while (SysTick->VAL <= (u32_t)now) {
                                ;
                        }
                        ticks -= now;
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
void HardFault_Handler(void)
{
        // stack overflow of thread
        _STACK_GUARD_EXCEPTION_ENTRY();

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
        // stack overflow of thread
        _STACK_GUARD_EXCEPTION_ENTRY();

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
