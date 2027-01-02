/*==============================================================================
File     rp23xx_vectors.c

Author   Daniel Zorychta

Brief    RP20xx vectors.

         Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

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
#include "config.h"
#include "kernel/ksymtab.h"
#include "kernel/kvectors.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"

/** define weak assign to the default function */
#define WEAK_DEFAULT __attribute__((interrupt, weak, alias("__Default_Handler")))

/*============================================================================*/
/**
 * \brief Default interrupt handler.
 * \details Default interrupt handler, used for interrupts that don't have their
 * own handler defined.
 */
/*============================================================================*/
void __Default_Handler(void) __attribute__((interrupt));
void __Default_Handler(void)
{
#if defined(_KIRQ_SHARED_DISPATCH)
        /* shared interrupts of kernel drivers and interrupts of drvset partition (kernel/kirq.c) */
        if (_irq_shared_dispatch()) {
                return;
        }
#endif
        while (1) {
                __asm volatile("nop");
        }
}

/*==============================================================================
Assign all unused interrupts to the default handler
==============================================================================*/
WEAK_DEFAULT void NMI_Handler(void);
WEAK_DEFAULT void HardFault_Handler(void);
WEAK_DEFAULT void MemManage_Handler(void);
WEAK_DEFAULT void BusFault_Handler(void);
WEAK_DEFAULT void UsageFault_Handler(void);
WEAK_DEFAULT void SecureFault_Handler(void);
WEAK_DEFAULT void SVC_Handler(void);
WEAK_DEFAULT void DebugMon_Handler(void);
WEAK_DEFAULT void PendSV_Handler(void);
WEAK_DEFAULT void SysTick_Handler(void);
WEAK_DEFAULT void TIMER0_IRQ_0_IRQHandler(void);
WEAK_DEFAULT void TIMER0_IRQ_1_IRQHandler(void);
WEAK_DEFAULT void TIMER0_IRQ_2_IRQHandler(void);
WEAK_DEFAULT void TIMER0_IRQ_3_IRQHandler(void);
WEAK_DEFAULT void TIMER1_IRQ_0_IRQHandler(void);
WEAK_DEFAULT void TIMER1_IRQ_1_IRQHandler(void);
WEAK_DEFAULT void TIMER1_IRQ_2_IRQHandler(void);
WEAK_DEFAULT void TIMER1_IRQ_3_IRQHandler(void);
WEAK_DEFAULT void PWM_IRQ_WRAP_0_IRQHandler(void);
WEAK_DEFAULT void PWM_IRQ_WRAP_1_IRQHandler(void);
WEAK_DEFAULT void DMA_IRQ_0_IRQHandler(void);
WEAK_DEFAULT void DMA_IRQ_1_IRQHandler(void);
WEAK_DEFAULT void DMA_IRQ_2_IRQHandler(void);
WEAK_DEFAULT void DMA_IRQ_3_IRQHandler(void);
WEAK_DEFAULT void USBCTRL_IRQ_IRQHandler(void);
WEAK_DEFAULT void PIO0_IRQ_0_IRQHandler(void);
WEAK_DEFAULT void PIO0_IRQ_1_IRQHandler(void);
WEAK_DEFAULT void PIO1_IRQ_0_IRQHandler(void);
WEAK_DEFAULT void PIO1_IRQ_1_IRQHandler(void);
WEAK_DEFAULT void PIO2_IRQ_0_IRQHandler(void);
WEAK_DEFAULT void PIO2_IRQ_1_IRQHandler(void);
WEAK_DEFAULT void IO_IRQ_BANK0_IRQHandler(void);
WEAK_DEFAULT void IO_IRQ_BANK0_NS_IRQHandler(void);
WEAK_DEFAULT void IO_IRQ_QSPI_IRQHandler(void);
WEAK_DEFAULT void IO_IRQ_QSPI_NS_IRQHandler(void);
WEAK_DEFAULT void SIO_IRQ_FIFO_IRQHandler(void);
WEAK_DEFAULT void SIO_IRQ_BELL_IRQHandler(void);
WEAK_DEFAULT void SIO_IRQ_FIFO_NS_IRQHandler(void);
WEAK_DEFAULT void SIO_IRQ_BELL_NS_IRQHandler(void);
WEAK_DEFAULT void SIO_IRQ_MTIMECMP_IRQHandler(void);
WEAK_DEFAULT void CLOCKS_IRQ_IRQHandler(void);
WEAK_DEFAULT void SPI0_IRQ_IRQHandler(void);
WEAK_DEFAULT void SPI1_IRQ_IRQHandler(void);
WEAK_DEFAULT void UART0_IRQ_IRQHandler(void);
WEAK_DEFAULT void UART1_IRQ_IRQHandler(void);
WEAK_DEFAULT void ADC_IRQ_FIFO_IRQHandler(void);
WEAK_DEFAULT void I2C0_IRQ_IRQHandler(void);
WEAK_DEFAULT void I2C1_IRQ_IRQHandler(void);
WEAK_DEFAULT void OTP_IRQ_IRQHandler(void);
WEAK_DEFAULT void TRNG_IRQ_IRQHandler(void);
WEAK_DEFAULT void PROC0_IRQ_CTI_IRQHandler(void);
WEAK_DEFAULT void PROC1_IRQ_CTI_IRQHandler(void);
WEAK_DEFAULT void PLL_SYS_IRQ_IRQHandler(void);
WEAK_DEFAULT void PLL_USB_IRQ_IRQHandler(void);
WEAK_DEFAULT void POWMAN_IRQ_POW_IRQHandler(void);
WEAK_DEFAULT void POWMAN_IRQ_TIMER_IRQHandler(void);
WEAK_DEFAULT void SPARE_IRQ_0_IRQHandler(void);
WEAK_DEFAULT void SPARE_IRQ_1_IRQHandler(void);
WEAK_DEFAULT void SPARE_IRQ_2_IRQHandler(void);
WEAK_DEFAULT void SPARE_IRQ_3_IRQHandler(void);
WEAK_DEFAULT void SPARE_IRQ_4_IRQHandler(void);
WEAK_DEFAULT void SPARE_IRQ_5_IRQHandler(void);

/*==============================================================================
Vector table
==============================================================================*/
extern const char __main_stack_end; /* imported main stack end (from linker script) */

void syscall(void);       /* syscall entry (kernel/syscall.c), prototype is not needed here */
void Reset_Handler(void); /* import the address of Reset_Handler()             */

void (*const vectors[_KVECTOR_TABLE_SIZE])(void) __attribute__((section(".vectors"))) = {
        (void (*)(void)) & __main_stack_end, /* Main stack end address  */

        Reset_Handler,       /* -15 Reset Vector, invoked on Power up and warm reset */
        NMI_Handler,         /* -14 Non-maskable interrupt */
        HardFault_Handler,   /* -13 All class of fault */
        MemManage_Handler,   /* -12 MPU mismatch */
        BusFault_Handler,    /* -11 Pre-fetch-, memory access-, other address/memory related fault */
        UsageFault_Handler,  /* -10 Usage fault, i.e. undefined instruction or illegal state transition */
        SecureFault_Handler, /* -9 Security check violation */
        0,                   /* -8 Reserved */
        0,                   /* -7 Reserved */
        0,                   /* -6 Reserved */
        SVC_Handler,         /* -5 System service call via SWI instruction */
        DebugMon_Handler,    /* -4 Debug monitor */
        0,                   /* -3 Reserved */
        PendSV_Handler,      /* -2 Pendable request for system service */
        SysTick_Handler,     /* -1 System tick timer */

        /* RP2350 Specific Interrupts */
        TIMER0_IRQ_0_IRQHandler,     /* 0 TIMER0_IRQ_0 */
        TIMER0_IRQ_1_IRQHandler,     /* 1 TIMER0_IRQ_1 */
        TIMER0_IRQ_2_IRQHandler,     /* 2 TIMER0_IRQ_2 */
        TIMER0_IRQ_3_IRQHandler,     /* 3 TIMER0_IRQ_3 */
        TIMER1_IRQ_0_IRQHandler,     /* 4 TIMER1_IRQ_0 */
        TIMER1_IRQ_1_IRQHandler,     /* 5 TIMER1_IRQ_1 */
        TIMER1_IRQ_2_IRQHandler,     /* 6 TIMER1_IRQ_2 */
        TIMER1_IRQ_3_IRQHandler,     /* 7 TIMER1_IRQ_3 */
        PWM_IRQ_WRAP_0_IRQHandler,   /* 8 PWM_IRQ_WRAP_0 */
        PWM_IRQ_WRAP_1_IRQHandler,   /* 9 PWM_IRQ_WRAP_1 */
        DMA_IRQ_0_IRQHandler,        /* 10 DMA_IRQ_0 */
        DMA_IRQ_1_IRQHandler,        /* 11 DMA_IRQ_1 */
        DMA_IRQ_2_IRQHandler,        /* 12 DMA_IRQ_2 */
        DMA_IRQ_3_IRQHandler,        /* 13 DMA_IRQ_3 */
        USBCTRL_IRQ_IRQHandler,      /* 14 USBCTRL_IRQ */
        PIO0_IRQ_0_IRQHandler,       /* 15 PIO0_IRQ_0 */
        PIO0_IRQ_1_IRQHandler,       /* 16 PIO0_IRQ_1 */
        PIO1_IRQ_0_IRQHandler,       /* 17 PIO1_IRQ_0 */
        PIO1_IRQ_1_IRQHandler,       /* 18 PIO1_IRQ_1 */
        PIO2_IRQ_0_IRQHandler,       /* 19 PIO2_IRQ_0 */
        PIO2_IRQ_1_IRQHandler,       /* 20 PIO2_IRQ_1 */
        IO_IRQ_BANK0_IRQHandler,     /* 21 IO_IRQ_BANK0 */
        IO_IRQ_BANK0_NS_IRQHandler,  /* 22 IO_IRQ_BANK0_NS */
        IO_IRQ_QSPI_IRQHandler,      /* 23 IO_IRQ_QSPI */
        IO_IRQ_QSPI_NS_IRQHandler,   /* 24 IO_IRQ_QSPI_NS */
        SIO_IRQ_FIFO_IRQHandler,     /* 25 SIO_IRQ_FIFO */
        SIO_IRQ_BELL_IRQHandler,     /* 26 SIO_IRQ_BELL */
        SIO_IRQ_FIFO_NS_IRQHandler,  /* 27 SIO_IRQ_FIFO_NS */
        SIO_IRQ_BELL_NS_IRQHandler,  /* 28 SIO_IRQ_BELL_NS */
        SIO_IRQ_MTIMECMP_IRQHandler, /* 29 SIO_IRQ_MTIMECMP */
        CLOCKS_IRQ_IRQHandler,       /* 30 CLOCKS_IRQ */
        SPI0_IRQ_IRQHandler,         /* 31 SPI0_IRQ */
        SPI1_IRQ_IRQHandler,         /* 32 SPI1_IRQ */
        UART0_IRQ_IRQHandler,        /* 33 UART0_IRQ */
        UART1_IRQ_IRQHandler,        /* 34 UART1_IRQ */
        ADC_IRQ_FIFO_IRQHandler,     /* 35 ADC_IRQ_FIFO */
        I2C0_IRQ_IRQHandler,         /* 36 I2C0_IRQ */
        I2C1_IRQ_IRQHandler,         /* 37 I2C1_IRQ */
        OTP_IRQ_IRQHandler,          /* 38 OTP_IRQ */
        TRNG_IRQ_IRQHandler,         /* 39 TRNG_IRQ */
        PROC0_IRQ_CTI_IRQHandler,    /* 40 PROC0_IRQ_CTI */
        PROC1_IRQ_CTI_IRQHandler,    /* 41 PROC1_IRQ_CTI */
        PLL_SYS_IRQ_IRQHandler,      /* 42 PLL_SYS_IRQ */
        PLL_USB_IRQ_IRQHandler,      /* 43 PLL_USB_IRQ */
        POWMAN_IRQ_POW_IRQHandler,   /* 44 POWMAN_IRQ_POW */
        POWMAN_IRQ_TIMER_IRQHandler, /* 45 POWMAN_IRQ_TIMER */
        SPARE_IRQ_0_IRQHandler,      /* 46 SPARE_IRQ_0 */
        SPARE_IRQ_1_IRQHandler,      /* 47 SPARE_IRQ_1 */
        SPARE_IRQ_2_IRQHandler,      /* 48 SPARE_IRQ_2 */
        SPARE_IRQ_3_IRQHandler,      /* 49 SPARE_IRQ_3 */
        SPARE_IRQ_4_IRQHandler,      /* 50 SPARE_IRQ_4 */
        SPARE_IRQ_5_IRQHandler,      /* 51 SPARE_IRQ_5 */

#if __OS_APPSET_MODE__ == 0
        /* syscall entry used by programs (libc) */
        [_KVECTOR_SYSCALL] = syscall,
#endif

#if (__OS_ENABLE_DRVSET__ > 0)
        /* kernel symbol table used by drivers built separately (drvset) */
        [_KVECTOR_KSYMTAB] = (void (*)(void))(const void *)&_ksymtab,
#endif
};

#pragma GCC diagnostic pop

/*==============================================================================
END OF FILE
==============================================================================*/
