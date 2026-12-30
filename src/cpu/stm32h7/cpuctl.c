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
#include "stm32h7/cpuctl.h"
#include "kernel/kirqstat.h"
#include "config.h"
#include "kernel/kpanic.h"
#include "kernel/kwrapper.h"
#include "kernel/sysfunc.h"
#include "stm32h7/lib/misc.h"
#include "stm32h7/lib/stm32h7xx_ll_rcc.h"
#include "stm32h7/stm32h7xx.h"
#include "core_cm7.h"
// clang-format on

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
/* Cortex System Control register address */
#define SCB_SysCtrl       (*((__IO uint32_t *)0xE000ED10))
#define SysCtrl_SLEEPDEEP ((uint32_t)0x00000004)

#define AXISRAM_HEAP_START ((void *)&__heap_start)
#define AXISRAM_HEAP_SIZE  ((size_t)&__heap_size)

#define SRAM1_START ((void *)&__ram1_start)
#define SRAM1_SIZE  ((size_t)&__ram1_size)

#define SRAM2_START ((void *)&__ram2_start)
#define SRAM2_SIZE  ((size_t)&__ram2_size)

#define SRAM3_START ((void *)&__ram3_start)
#define SRAM3_SIZE  ((size_t)&__ram3_size)

#define SRAM4_START ((void *)&__ram4_start)
#define SRAM4_SIZE  ((size_t)&__ram4_size)

#define DTCM_START ((void *)&__dtcm_start)
#define DTCM_SIZE  ((size_t)&__dtcm_size)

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

/*
 * MPU Definitions
 */
#define MPU_HFNMI_PRIVDEF_NONE ((uint32_t)0x00000000U)
#define MPU_HARDFAULT_NMI      ((uint32_t)0x00000002U)
#define MPU_PRIVILEGED_DEFAULT ((uint32_t)0x00000004U)
#define MPU_HFNMI_PRIVDEF      ((uint32_t)0x00000006U)

#define MPU_REGION_ENABLE  ((uint8_t)0x01U)
#define MPU_REGION_DISABLE ((uint8_t)0x00U)

#define MPU_INSTRUCTION_ACCESS_ENABLE  ((uint8_t)0x00U)
#define MPU_INSTRUCTION_ACCESS_DISABLE ((uint8_t)0x01U)

#define MPU_ACCESS_SHAREABLE     ((uint8_t)0x01U)
#define MPU_ACCESS_NOT_SHAREABLE ((uint8_t)0x00U)

#define MPU_ACCESS_CACHEABLE     ((uint8_t)0x01U)
#define MPU_ACCESS_NOT_CACHEABLE ((uint8_t)0x00U)

#define MPU_ACCESS_BUFFERABLE     ((uint8_t)0x01U)
#define MPU_ACCESS_NOT_BUFFERABLE ((uint8_t)0x00U)

#define MPU_TEX_LEVEL0 ((uint8_t)0x00U)
#define MPU_TEX_LEVEL1 ((uint8_t)0x01U)
#define MPU_TEX_LEVEL2 ((uint8_t)0x02U)

#define MPU_REGION_SIZE_32B    ((uint8_t)0x04U)
#define MPU_REGION_SIZE_64B    ((uint8_t)0x05U)
#define MPU_REGION_SIZE_128B   ((uint8_t)0x06U)
#define MPU_REGION_SIZE_256B   ((uint8_t)0x07U)
#define MPU_REGION_SIZE_512B   ((uint8_t)0x08U)
#define MPU_REGION_SIZE_1KiB   ((uint8_t)0x09U)
#define MPU_REGION_SIZE_2KiB   ((uint8_t)0x0AU)
#define MPU_REGION_SIZE_4KiB   ((uint8_t)0x0BU)
#define MPU_REGION_SIZE_8KiB   ((uint8_t)0x0CU)
#define MPU_REGION_SIZE_16KiB  ((uint8_t)0x0DU)
#define MPU_REGION_SIZE_32KiB  ((uint8_t)0x0EU)
#define MPU_REGION_SIZE_64KiB  ((uint8_t)0x0FU)
#define MPU_REGION_SIZE_128KiB ((uint8_t)0x10U)
#define MPU_REGION_SIZE_256KiB ((uint8_t)0x11U)
#define MPU_REGION_SIZE_512KiB ((uint8_t)0x12U)
#define MPU_REGION_SIZE_1MiB   ((uint8_t)0x13U)
#define MPU_REGION_SIZE_2MiB   ((uint8_t)0x14U)
#define MPU_REGION_SIZE_4MiB   ((uint8_t)0x15U)
#define MPU_REGION_SIZE_8MiB   ((uint8_t)0x16U)
#define MPU_REGION_SIZE_16MiB  ((uint8_t)0x17U)
#define MPU_REGION_SIZE_32MiB  ((uint8_t)0x18U)
#define MPU_REGION_SIZE_64MiB  ((uint8_t)0x19U)
#define MPU_REGION_SIZE_128MiB ((uint8_t)0x1AU)
#define MPU_REGION_SIZE_256MiB ((uint8_t)0x1BU)
#define MPU_REGION_SIZE_512MiB ((uint8_t)0x1CU)
#define MPU_REGION_SIZE_1GiB   ((uint8_t)0x1DU)
#define MPU_REGION_SIZE_2GiB   ((uint8_t)0x1EU)
#define MPU_REGION_SIZE_4GiB   ((uint8_t)0x1FU)

#define MPU_REGION_NO_ACCESS   ((uint8_t)0x00U)
#define MPU_REGION_PRIV_RW     ((uint8_t)0x01U)
#define MPU_REGION_PRIV_RW_URO ((uint8_t)0x02U)
#define MPU_REGION_FULL_ACCESS ((uint8_t)0x03U)
#define MPU_REGION_PRIV_RO     ((uint8_t)0x05U)
#define MPU_REGION_PRIV_RO_URO ((uint8_t)0x06U)

#define MPU_REGION_NUMBER0 ((uint8_t)0x00U)
#define MPU_REGION_NUMBER1 ((uint8_t)0x01U)
#define MPU_REGION_NUMBER2 ((uint8_t)0x02U)
#define MPU_REGION_NUMBER3 ((uint8_t)0x03U)
#define MPU_REGION_NUMBER4 ((uint8_t)0x04U)
#define MPU_REGION_NUMBER5 ((uint8_t)0x05U)
#define MPU_REGION_NUMBER6 ((uint8_t)0x06U)
#define MPU_REGION_NUMBER7 ((uint8_t)0x07U)

#define SDRAM_BANKS 2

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

typedef struct {
        uint8_t enable;             /*!< Specifies the status of the region.*/
        uint8_t number;             /*!< Specifies the number of the region to protect.*/
        uint32_t base_address;      /*!< Specifies the base address of the region to protect.*/
        uint8_t size;               /*!< Specifies the size of the region to protect.*/
        uint8_t sub_region_disable; /*!< Specifies the number of the subregion protection to disable.*/
        uint8_t type_ext_field;     /*!< Specifies the TEX field level.*/
        uint8_t access_permission;  /*!< Specifies the region access permission type.*/
        uint8_t disable_exec;       /*!< Specifies the instruction access status.*/
        uint8_t is_shareable;       /*!< Specifies the shareability status of the protected region.*/
        uint8_t is_cacheable;       /*!< Specifies the cacheable status of the region protected.*/
        uint8_t is_bufferable;      /*!< Specifies the bufferable status of the protected region.*/
} MPU_region_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
void get_registers_from_stack(uint32_t *stack_address, int cause);

static void MPU_disable(void);
static void MPU_enable(uint32_t MPU_Control);
static void MPU_conf_region(MPU_region_t *mpu_region);
static uint8_t MPU_blk_to_region_size(uint32_t size);
static uint32_t MPU_region_size_to_blk(uint32_t size);

/*==============================================================================
  Local object definitions
==============================================================================*/
extern void *__heap_start;
extern void *__heap_size;
extern void *__ram1_start;
extern void *__ram1_size;
extern void *__ram2_start;
extern void *__ram2_size;
extern void *__ram3_start;
extern void *__ram3_size;
extern void *__ram4_start;
extern void *__ram4_size;
extern void *__dtcm_start;
extern void *__dtcm_size;

static _mm_region_t axisram;
static _mm_region_t sram1;
static _mm_region_t sram2;
static _mm_region_t sram3;
static _mm_region_t sram4;
static _mm_region_t dtcm;

static u8_t sdram_mpu_region; //!< first MPU region of SDRAM banks

// Variable is used to prevent reseting last RAM cell at reset cycle. Variable
// is written just before restart procedure.
static volatile uint32_t cpuctl_dummy;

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
        SET_BIT(DBGMCU->CR, DBGMCU_CR_DBG_SLEEPD1);

#if (__OS_MONITOR_CPU_LOAD__ > 0)
        _cpuctl_init_CPU_load_counter();
#endif

        /*
         * NOTE:
         * SRAM1, SRAM2, SRAM3 and SRAM4 are generally used by drivers. In this
         * case MPU disables cache functionality in this regions. Regions shall not
         * be shareable: exclusive access (LDREX/STREX) to shareable memory needs
         * global monitor, which is not implemented (bus fault). DMA coherency
         * does not depend on this attribute.
         */
        MPU_disable();
        MPU_region_t mpu;
        mpu.enable = MPU_REGION_ENABLE;
        mpu.access_permission = MPU_REGION_FULL_ACCESS;
        mpu.disable_exec = MPU_INSTRUCTION_ACCESS_ENABLE;
        mpu.type_ext_field = MPU_TEX_LEVEL1;
        mpu.is_bufferable = MPU_ACCESS_NOT_BUFFERABLE;
        mpu.is_cacheable = MPU_ACCESS_NOT_CACHEABLE;
        mpu.is_shareable = MPU_ACCESS_NOT_SHAREABLE;
        mpu.sub_region_disable = 0;
        uint8_t mpu_region = 0;

        u32_t dma_cache = _MM_FLAG__DMA | _MM_FLAG__CACHE;

        _mm_register_region(&axisram, AXISRAM_HEAP_START, AXISRAM_HEAP_SIZE, dma_cache, __CPU_AXISRAM_NAME__);

        if (DTCM_SIZE > 0) {
                _mm_register_region(&dtcm, DTCM_START, DTCM_SIZE, 0, __CPU_DTCM_NAME__);
        }

        if (SRAM1_SIZE > 0) {
                SET_BIT(RCC->AHB2ENR, RCC_AHB2ENR_SRAM1EN);
                _mm_register_region(&sram1, SRAM1_START, SRAM1_SIZE, dma_cache, __CPU_SRAM1_NAME__);

                mpu.base_address = (uint32_t)SRAM1_START;
                mpu.size = MPU_blk_to_region_size(SRAM1_SIZE);
                mpu.number = mpu_region++;
                MPU_conf_region(&mpu);
        }

        if (SRAM2_SIZE > 0) {
                SET_BIT(RCC->AHB2ENR, RCC_AHB2ENR_SRAM2EN);
                _mm_register_region(&sram2, SRAM2_START, SRAM2_SIZE, dma_cache, __CPU_SRAM2_NAME__);

                mpu.base_address = (uint32_t)SRAM2_START;
                mpu.size = MPU_blk_to_region_size(SRAM2_SIZE);
                mpu.number = mpu_region++;
                MPU_conf_region(&mpu);
        }

        if (SRAM3_SIZE > 0) {
                SET_BIT(RCC->AHB2ENR, RCC_AHB2ENR_SRAM3EN);
                _mm_register_region(&sram3, SRAM3_START, SRAM3_SIZE, dma_cache, __CPU_SRAM3_NAME__);

                mpu.base_address = (uint32_t)SRAM3_START;
                mpu.size = MPU_blk_to_region_size(SRAM3_SIZE);
                mpu.number = mpu_region++;
                MPU_conf_region(&mpu);
        }

        if (SRAM4_SIZE > 0) {
                /*
                 * As shown in Figure 60, FLASH, AXISRAM, SRAM4, ITCM, DTCM1 and DTCM2 are
                 * implicitly allocated to the CPU. As a result, there is no enable bit
                 * allowing the CPU to allocate these memories.
                 */
                _mm_register_region(&sram4, SRAM4_START, SRAM4_SIZE, dma_cache, __CPU_SRAM4_NAME__);

                mpu.base_address = (uint32_t)SRAM4_START;
                mpu.size = MPU_blk_to_region_size(SRAM4_SIZE);
                mpu.number = mpu_region++;
                MPU_conf_region(&mpu);
        }

        /*
         * SDRAM regions (one per bank) are configured by EMI driver, which knows
         * the size of memory. Until then SDRAM address space is Device memory
         * (default memory map), so it is not accessed speculatively.
         */
        sdram_mpu_region = mpu_region;
        mpu.enable = MPU_REGION_DISABLE;
        for (int i = 0; i < SDRAM_BANKS; i++) {
                mpu.number = mpu_region++;
                MPU_conf_region(&mpu);
        }

        MPU_enable(MPU_PRIVILEGED_DEFAULT);

#if _CPUCTL_STACK_GUARD_SIZE > 0
        _stack_guard_init();
#endif

        if (__CPU_ICACHE_ENABLE__) {
                _ISR_disable();
                SCB_InvalidateICache();
                SCB_EnableICache();
                _ISR_enable();
                printk("CPU: ICACHE enabled");
        }

        if (__CPU_DCACHE_ENABLE__) {
                _ISR_disable();

                SCB_InvalidateDCache();

                /*
                 * Note. This flag enabled force write-through policy for all
                 *       the writes. Soluction 4 according ST's document AN4839.
                 */
                SCB->CACR |= SCB_CACR_FORCEWT_Msk;
                printk("CPU: Enabled DCACHE write-through");

                SCB_EnableDCache();

                _ISR_enable();
                printk("CPU: DCACHE enabled");
        }

        static const char *FPU_TYPE[] = {"none", "single", "double"};
        printk("CPU: FPU type %s", FPU_TYPE[SCB_GetFPUType()]);

#if __CPU_SHOW_AND_CLEAR_RESET_SOURCE__
        u32_t RSR = RCC->RSR;
        SET_BIT(RCC->RSR, RCC_RSR_RMVF);
        printk("Reset source:");
        if (RSR & (1 << 31)) {
                printk("  Illegal D2 DStandby or CPU2 Cstop");
        }
        if (RSR & (1 << 30)) {
                printk("  Illegal D1 DStandby or CPU1 Cstop");
        }
        if (RSR & (1 << 29)) {
                printk("  Window Watchdog CPU2 reset");
        }
        if (RSR & (1 << 28)) {
                printk("  Window Watchdog CPU1 reset");
        }
        if (RSR & (1 << 27)) {
                printk("  Watchdog CPU2 reset");
        }
        if (RSR & (1 << 26)) {
                printk("  Watchdog CPU1 reset");
        }
        if (RSR & (1 << 25)) {
                printk("  Software CPU2 reset");
        }
        if (RSR & (1 << 24)) {
                printk("  Software CPU1 reset");
        }
        if (RSR & RCC_RSR_PORRSTF) {
                printk("  POR reset");
        }
        if (RSR & RCC_RSR_PINRSTF) {
                printk("  Pin reset");
        }
        if (RSR & RCC_RSR_BORRSTF) {
                printk("  BOR reset");
        }
        if (RSR & (1 << 20)) {
                printk("  D2 power switch reset");
        }
        if (RSR & (1 << 19)) {
                printk("  D1 power switch reset");
        }
        if (RSR & (1 << 18)) {
                printk("  CPU2 reset");
        }
        if (RSR & (1 << 17)) {
                printk("  CPU1 reset");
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
        _cpuctl_clean_dcache();
        cpuctl_dummy = 0xAABBCCDD;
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
        case low_power_mode__csleep:
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk | SCB_SCR_SLEEPONEXIT_Msk);
                __WFI();
                err = 0;
                break;

        case low_power_mode__cstop:
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPONEXIT_Msk);
                SET_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk);
                // TODO All CPU EXTI Wakeup sources are cleared.
                __WFI();
                err = 0;
                break;

        case low_power_mode__dstop:
                CLEAR_BIT(SCB->SCR, SCB_SCR_SLEEPONEXIT_Msk);
                SET_BIT(SCB->SCR, SCB_SCR_SLEEPDEEP_Msk);
                // TODO fix mode entry
                __WFI();
                err = 0;
                break;

        case low_power_mode__stop:
                // TODO
                err = ENOTSUP;
                break;

        case low_power_mode__dstandby:
                // TODO
                err = ENOTSUP;
                break;

        case low_power_mode__standby:
                // TODO
                err = ENOTSUP;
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
        SysTick_Config((freq.SYSCLK_Frequency / (u32_t)__OS_TASK_SCHED_FREQ__) - 1);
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

//==============================================================================
/**
 * @brief  Function invalidates ICACHE.
 */
//==============================================================================
void _cpuctl_invalidate_icache(void)
{
#if __ICACHE_PRESENT && __CPU_ICACHE_ENABLE__
        SCB_InvalidateICache();
#endif
}

//==============================================================================
/**
 * @brief  Function sets MPU region of SDRAM bank according to CPU configuration.
 *         Region covers only physical memory: speculative access to cacheable
 *         area without memory behind shall be avoided.
 *
 * @param  addr         bank address (0xC0000000 or 0xD0000000)
 * @param  size         size of memory (power of 2)
 */
//==============================================================================
void _cpuctl_set_sdram_mpu_region(u32_t addr, size_t size)
{
#if __CPU_SDRAM_EXECUTABLE__ || __CPU_SDRAM_CACHEABLE__ || __CPU_SDRAM_BUFFERABLE__
        MPU_region_t mpu;
        mpu.enable = MPU_REGION_ENABLE;
        mpu.access_permission = MPU_REGION_FULL_ACCESS;
        mpu.disable_exec = __CPU_SDRAM_EXECUTABLE__ ? MPU_INSTRUCTION_ACCESS_ENABLE : MPU_INSTRUCTION_ACCESS_DISABLE;
        mpu.type_ext_field = MPU_TEX_LEVEL1;
        mpu.is_bufferable = __CPU_SDRAM_BUFFERABLE__ ? MPU_ACCESS_BUFFERABLE : MPU_ACCESS_NOT_BUFFERABLE;
        mpu.is_cacheable = __CPU_SDRAM_CACHEABLE__ ? MPU_ACCESS_CACHEABLE : MPU_ACCESS_NOT_CACHEABLE;
        mpu.is_shareable = MPU_ACCESS_NOT_SHAREABLE;
        mpu.sub_region_disable = 0;
        mpu.base_address = addr;
        mpu.size = MPU_blk_to_region_size(size);
        mpu.number = sdram_mpu_region + ((addr >= 0xD0000000) ? 1 : 0);

        /* number of region (MPU->RNR) is also changed by context switch (stack guard) */
        _critical_section_begin();
        __DMB();
        MPU_conf_region(&mpu);
        __DSB();
        __ISB();
        _critical_section_end();
#else
        UNUSED_ARG2(addr, size);
#endif
}

//==============================================================================
/**
 * @brief  Function clean/flush DCACHE.
 */
//==============================================================================
void _cpuctl_clean_dcache(void)
{
#if __DCACHE_PRESENT && __CPU_DCACHE_ENABLE__
        SCB_CleanDCache();
#endif
}

//==============================================================================
/**
 * @brief  Function clean/flush and invalidate/reset DCACHE.
 */
//==============================================================================
void _cpuctl_clean_invalidate_dcache(void)
{
#if __DCACHE_PRESENT && __CPU_DCACHE_ENABLE__
        SCB_CleanInvalidateDCache();
#endif
}

//==============================================================================
/**
 * @brief  Function invalidate/reset DCACHE.
 */
//==============================================================================
void _cpuctl_invalidate_dcache(void)
{
#if __DCACHE_PRESENT && __CPU_DCACHE_ENABLE__
        SCB_InvalidateDCache();
#endif
}

//==============================================================================
/**
 * @brief  Function invalidate/reset DCACHE by address.
 *
 * @param  addr         address (must be aligned to 32 bytes)
 * @param  size         size in bytes
 */
//==============================================================================
void _cpuctl_invalidate_dcache_by_addr(void *addr, u32_t size)
{
#if __DCACHE_PRESENT && __CPU_DCACHE_ENABLE__
        SCB_InvalidateDCache_by_Addr(addr, size);
#else
        (void)addr;
        (void)size;
#endif
}

//==============================================================================
/**
 * @brief  Function clean/flush DCACHE by address.
 *
 * @param  addr         address (must be aligned to 32 bytes)
 * @param  size         size in bytes
 */
//==============================================================================
void _cpuctl_clean_dcache_by_addr(void *addr, u32_t size)
{
#if __DCACHE_PRESENT && __CPU_DCACHE_ENABLE__
        SCB_CleanDCache_by_Addr(addr, size);
#else
        (void)addr;
        (void)size;
#endif
}

//==============================================================================
/**
 * @brief  Function clean/flush and invalidate/reset DCACHE by address.
 *
 * @param  addr         address (must be aligned to 32 bytes)
 * @param  size         size in bytes
 */
//==============================================================================
void _cpuctl_clean_invalidate_dcache_by_addr(void *addr, u32_t size)
{
#if __DCACHE_PRESENT && __CPU_DCACHE_ENABLE__
        SCB_CleanInvalidateDCache_by_Addr(addr, size);
#else
        (void)addr;
        (void)size;
#endif
}

//==============================================================================
/**
 * @brief  Disables the MPU
 */
//==============================================================================
static void MPU_disable(void)
{
        /* Make sure outstanding transfers are done */
        __DMB();

        /* Disable fault exceptions */
        SCB->SHCSR &= ~SCB_SHCSR_MEMFAULTENA_Msk;

        /* Disable the MPU and clear the control register*/
        MPU->CTRL = 0;
}

//==============================================================================
/**
 * @brief  Enables the MPU
 * @param  MPU_Control Specifies the control mode of the MPU during hard fault,
 *         NMI, FAULTMASK and privileged access to the default memory
 *         This parameter can be one of the following values:
 *         @arg MPU_HFNMI_PRIVDEF_NONE
 *         @arg MPU_HARDFAULT_NMI
 *         @arg MPU_PRIVILEGED_DEFAULT
 *         @arg MPU_HFNMI_PRIVDEF
 * @retval None
 */
//==============================================================================
static void MPU_enable(uint32_t MPU_Control)
{
        /* Enable the MPU */
        MPU->CTRL = MPU_Control | MPU_CTRL_ENABLE_Msk;

        /* Enable fault exceptions */
        SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk;

        /* Ensure MPU setting take effects */
        __DSB();
        __ISB();
}

//==============================================================================
/**
 * @brief  Initializes and configures the Region and the memory to be protected.
 * @param  MPU_Init Pointer to a MPU_Region_InitTypeDef structure that contains
 *                the initialization and configuration information.
 */
//==============================================================================
static void MPU_conf_region(MPU_region_t *mpu_region)
{
        MPU->RNR = mpu_region->number;

        if (mpu_region->enable) {
                MPU->RBAR = mpu_region->base_address;
                MPU->RASR = ((uint32_t)mpu_region->disable_exec << MPU_RASR_XN_Pos) |
                        ((uint32_t)mpu_region->access_permission << MPU_RASR_AP_Pos) |
                        ((uint32_t)mpu_region->type_ext_field << MPU_RASR_TEX_Pos) |
                        ((uint32_t)mpu_region->is_shareable << MPU_RASR_S_Pos) |
                        ((uint32_t)mpu_region->is_cacheable << MPU_RASR_C_Pos) |
                        ((uint32_t)mpu_region->is_bufferable << MPU_RASR_B_Pos) |
                        ((uint32_t)mpu_region->sub_region_disable << MPU_RASR_SRD_Pos) |
                        ((uint32_t)mpu_region->size << MPU_RASR_SIZE_Pos) |
                        ((uint32_t)mpu_region->enable << MPU_RASR_ENABLE_Pos);

                printk("CPU: DCACHE %s for MPU region %u [%lXh-%lXh]",
                        mpu_region->is_cacheable ? "enabled" : "disabled", mpu_region->number, mpu_region->base_address,
                        mpu_region->base_address + MPU_region_size_to_blk(mpu_region->size) - 1);
        } else {
                MPU->RBAR = 0x00;
                MPU->RASR = 0x00;
        }
}

//==============================================================================
/**
 * @brief  Convert block size to MPU block size.
 *
 * @param  size         block size
 *
 * @return MPU size. Return 0 if block is invalid.
 */
//==============================================================================
static uint8_t MPU_blk_to_region_size(uint32_t size)
{
        switch (size) {
        case 32UL:
                return MPU_REGION_SIZE_32B;
        case 64UL:
                return MPU_REGION_SIZE_64B;
        case 128UL:
                return MPU_REGION_SIZE_128B;
        case 256UL:
                return MPU_REGION_SIZE_256B;
        case 512UL:
                return MPU_REGION_SIZE_512B;
        case 1 * 1024UL:
                return MPU_REGION_SIZE_1KiB;
        case 2 * 1024UL:
                return MPU_REGION_SIZE_2KiB;
        case 4 * 1024UL:
                return MPU_REGION_SIZE_4KiB;
        case 8 * 1024UL:
                return MPU_REGION_SIZE_8KiB;
        case 16 * 1024UL:
                return MPU_REGION_SIZE_16KiB;
        case 32 * 1024UL:
                return MPU_REGION_SIZE_32KiB;
        case 64 * 1024UL:
                return MPU_REGION_SIZE_64KiB;
        case 128 * 1024UL:
                return MPU_REGION_SIZE_128KiB;
        case 256 * 1024UL:
                return MPU_REGION_SIZE_256KiB;
        case 512 * 1024UL:
                return MPU_REGION_SIZE_512KiB;
        case 1 * 1024 * 1024UL:
                return MPU_REGION_SIZE_1MiB;
        case 2 * 1024 * 1024UL:
                return MPU_REGION_SIZE_2MiB;
        case 4 * 1024 * 1024UL:
                return MPU_REGION_SIZE_4MiB;
        case 8 * 1024 * 1024UL:
                return MPU_REGION_SIZE_8MiB;
        case 16 * 1024 * 1024UL:
                return MPU_REGION_SIZE_16MiB;
        case 32 * 1024 * 1024UL:
                return MPU_REGION_SIZE_32MiB;
        case 64 * 1024 * 1024UL:
                return MPU_REGION_SIZE_64MiB;
        case 128 * 1024 * 1024UL:
                return MPU_REGION_SIZE_128MiB;
        case 256 * 1024 * 1024UL:
                return MPU_REGION_SIZE_256MiB;
        case 512 * 1024 * 1024UL:
                return MPU_REGION_SIZE_512MiB;
        case 1024 * 1024 * 1024UL:
                return MPU_REGION_SIZE_1GiB;
        case 2048 * 1024 * 1024UL:
                return MPU_REGION_SIZE_2GiB;
        case 4096 * 1024 * 1024UL:
                return MPU_REGION_SIZE_4GiB;
        default:
                printk("CPU: invalid MPU block size!");
                return 0;
        }
}

//==============================================================================
/**
 * @brief  Convert MPU size to block size.
 *
 * @param  size         MPU size
 *
 * @return Block size. Return 0 if block is invalid.
 */
//==============================================================================
static uint32_t MPU_region_size_to_blk(uint32_t size)
{
        return 1 << (size + 1);
}

/*==============================================================================
  End of file
==============================================================================*/
