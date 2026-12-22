/*=========================================================================*//**
@file    usb_otg.c

@author  Daniel Zorychta

@brief   USB OTG peripherals of STM32 (Synopsys DWC2): clocks, power, PHY and
         interrupts. Common part of USB device and USB host drivers.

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
#include "../usb_otg.h"
#include "tusb.h"

#if (__CPU_ARCH__ == stm32f1)
#include "usb/stm32fx/compat/stm32f1xx.h"
#include "stm32f1/lib/stm32f10x_rcc.h"
#elif (__CPU_ARCH__ == stm32f4)
#include "stm32f4/stm32f4xx.h"
#include "stm32f4/lib/stm32f4xx_rcc.h"
#elif (__CPU_ARCH__ == stm32f7)
#include "stm32f7/stm32f7xx.h"
#include "stm32f7/lib/stm32f7xx_ll_rcc.h"
#elif (__CPU_ARCH__ == stm32h7)
#include "stm32h7/stm32h7xx.h"
#include "stm32h7/lib/stm32h7xx_ll_rcc.h"
#endif

//==============================================================================
/**
 * @brief  Function returns clock of the bus used by the peripheral (HCLK).
 *         Called also by USB stack (SystemCoreClock of tusb_config.h).
 *
 * @return Frequency [Hz].
 */
//==============================================================================
unsigned long _USB__get_core_clock(void)
{
        LL_RCC_ClocksTypeDef freq;
        LL_RCC_GetSystemClocksFreq(&freq);

        return freq.HCLK_Frequency;
}

/* STM32F1: only connectivity line (F105, F107), other devices have USB FS (fsdev) */
#if (__CPU_ARCH__ != stm32f1) || defined(TUP_USBIP_DWC2)

#include "portable/synopsys/dwc2/dwc2_type.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define PHY_TIMEOUT_MS 50
#define USB_CLOCK_HZ   48000000

/* port numbers of TinyUSB: controller table of dwc2_stm32.h */
#define RHPORT_FS 0
#if defined(USB_OTG_FS_PERIPH_BASE) || (__CPU_ARCH__ == stm32h7)
#define RHPORT_HS 1
#else
#define RHPORT_HS 0
#endif

#if defined(USB_OTG_FS_PERIPH_BASE)
#define HAVE_FS 1
#else
#define HAVE_FS 0
#endif

/* OTG HS of STM32F4 is used by the USB host driver (ST library, not TinyUSB) */
#if defined(USB_OTG_HS_PERIPH_BASE) && !((__CPU_ARCH__ == stm32f4) && (__ENABLE_USBH__))
#define HAVE_HS 1
#else
#define HAVE_HS 0
#endif

/* clocks of peripherals */
#if (__CPU_ARCH__ == stm32f1)
#define FS_ENR  RCC->AHBENR
#define FS_RSTR RCC->AHBRSTR
#define FS_EN   RCC_AHBENR_OTGFSEN
#define FS_RST  RCC_AHBRSTR_OTGFSRST
#elif (__CPU_ARCH__ == stm32h7)
#define HS_ENR       RCC->AHB1ENR
#define HS_LPENR     RCC->AHB1LPENR
#define HS_RSTR      RCC->AHB1RSTR
#define HS_EN        RCC_AHB1ENR_USB1OTGHSEN
#define HS_ULPI_EN   RCC_AHB1ENR_USB1OTGHSULPIEN
#define HS_LPEN      RCC_AHB1LPENR_USB1OTGHSLPEN
#define HS_ULPI_LPEN RCC_AHB1LPENR_USB1OTGHSULPILPEN
#define HS_RST       RCC_AHB1RSTR_USB1OTGHSRST
#define FS_ENR       RCC->AHB1ENR
#define FS_LPENR     RCC->AHB1LPENR
#define FS_RSTR      RCC->AHB1RSTR
#define FS_EN        RCC_AHB1ENR_USB2OTGFSEN
#define FS_LPEN      RCC_AHB1LPENR_USB2OTGFSLPEN
#define FS_RST       RCC_AHB1RSTR_USB2OTGFSRST
#else
#define HS_ENR       RCC->AHB1ENR
#define HS_LPENR     RCC->AHB1LPENR
#define HS_RSTR      RCC->AHB1RSTR
#define HS_EN        RCC_AHB1ENR_OTGHSEN
#define HS_ULPI_EN   RCC_AHB1ENR_OTGHSULPIEN
#define HS_LPEN      RCC_AHB1LPENR_OTGHSLPEN
#define HS_ULPI_LPEN RCC_AHB1LPENR_OTGHSULPILPEN
#define HS_RST       RCC_AHB1RSTR_OTGHRST
#define FS_ENR       RCC->AHB2ENR
#define FS_LPENR     RCC->AHB2LPENR
#define FS_RSTR      RCC->AHB2RSTR
#define FS_EN        RCC_AHB2ENR_OTGFSEN
#define FS_LPEN      RCC_AHB2LPENR_OTGFSLPEN
#define FS_RST       RCC_AHB2RSTR_OTGFSRST
#endif

#if (__CPU_ARCH__ == stm32f4)
#define OTG_HS_IRQ_HANDLER CAN3_SCE_OTG_HS_IRQHandler
#else
#define OTG_HS_IRQ_HANDLER OTG_HS_IRQHandler
#endif

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int enable_usb_power(void);
static int check_usb_clock(void);
#if HAVE_HS
static int check_ulpi_phy(void);
#endif

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(USB);

/* driver using the port, checked by interrupts */
static volatile USB_OTG_role_t port_role[2];

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function checks if the port exists (and is not used by other library).
 *
 * @param  port         port
 *
 * @return If port can be used then true is returned.
 */
//==============================================================================
bool _USB_OTG__is_available(USB_OTG_port_t port)
{
        return ((port == USB_OTG_PORT__FS) && HAVE_FS) || ((port == USB_OTG_PORT__HS) && HAVE_HS);
}

//==============================================================================
/**
 * @brief  Function prepares the peripheral (clock, power, PHY, interrupt priority).
 *         Interrupts are enabled by USB stack.
 *
 * @param  port         port
 * @param  role         driver of the port
 * @param  high_speed   use high speed PHY (port HS)
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USB_OTG__init(USB_OTG_port_t port, USB_OTG_role_t role, bool high_speed, u8_t *rhport)
{
        UNUSED_ARG2(GET_MODULE_NAME(), high_speed);

        if (!_USB_OTG__is_available(port)) {
                return ENODEV;
        }

        sys_critical_section_begin();
        bool used = port_role[port] != USB_OTG_ROLE__NONE;
        if (!used) {
                port_role[port] = role;
        }
        sys_critical_section_end();

        if (used) {
                dev_dbg2(0, 0, "port is used by the other USB driver (device or host)");
                return EADDRINUSE;
        }

        int err = ENODEV;

#if HAVE_FS
        if (port == USB_OTG_PORT__FS) {
                *rhport = RHPORT_FS;

                err = check_usb_clock();
                if (err) {
                        port_role[port] = USB_OTG_ROLE__NONE;
                        return err;
                }

                SET_BIT(FS_ENR, FS_EN);
#if defined(FS_LPEN)
                SET_BIT(FS_LPENR, FS_LPEN);
#endif
                SET_BIT(FS_RSTR, FS_RST);
                CLEAR_BIT(FS_RSTR, FS_RST);

                NVIC_SetPriority(OTG_FS_IRQn, _CPU_IRQ_SAFE_PRIORITY_);

                err = enable_usb_power();
        }
#endif

#if HAVE_HS
        if (port == USB_OTG_PORT__HS) {
                *rhport = RHPORT_HS;

                SET_BIT(HS_ENR, HS_EN);
                SET_BIT(HS_LPENR, HS_LPEN);
                SET_BIT(HS_RSTR, HS_RST);
                CLEAR_BIT(HS_RSTR, HS_RST);

                NVIC_SetPriority(OTG_HS_IRQn, _CPU_IRQ_SAFE_PRIORITY_);

                if (high_speed) {
                        SET_BIT(HS_ENR, HS_ULPI_EN);
                        SET_BIT(HS_LPENR, HS_ULPI_LPEN);
#if defined(RCC_APB2ENR_OTGPHYCEN)
                        /* PHY of the microcontroller */
                        SET_BIT(RCC->APB2ENR, RCC_APB2ENR_OTGPHYCEN);
#endif
#if defined(PWR_CR3_USB33DEN)
                        /* supply of the peripheral, ULPI does not need to wait for it */
                        SET_BIT(PWR->CR3, PWR_CR3_USB33DEN);
#endif
                        err = check_ulpi_phy();
                } else {
                        /* ULPI clock stops the core in the sleep mode when ULPI is not used */
                        CLEAR_BIT(HS_ENR, HS_ULPI_EN);
                        CLEAR_BIT(HS_LPENR, HS_ULPI_LPEN);
                        err = enable_usb_power();
                }
        }
#endif

        if (err) {
                _USB_OTG__release(port);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function disables the peripheral, the port can be used by other driver.
 *
 * @param  port         port
 */
//==============================================================================
void _USB_OTG__release(USB_OTG_port_t port)
{
#if HAVE_FS
        if (port == USB_OTG_PORT__FS) {
                NVIC_DisableIRQ(OTG_FS_IRQn);
                SET_BIT(FS_RSTR, FS_RST);
                CLEAR_BIT(FS_RSTR, FS_RST);
                CLEAR_BIT(FS_ENR, FS_EN);
        }
#endif

#if HAVE_HS
        if (port == USB_OTG_PORT__HS) {
                NVIC_DisableIRQ(OTG_HS_IRQn);
                SET_BIT(HS_RSTR, HS_RST);
                CLEAR_BIT(HS_RSTR, HS_RST);
                CLEAR_BIT(HS_ENR, HS_EN | HS_ULPI_EN);
#if defined(RCC_APB2ENR_OTGPHYCEN)
                CLEAR_BIT(RCC->APB2ENR, RCC_APB2ENR_OTGPHYCEN);
#endif
        }
#endif

        port_role[port] = USB_OTG_ROLE__NONE;
}

//==============================================================================
/**
 * @brief  Function enables power supply of full speed PHY (STM32H7).
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int enable_usb_power(void)
{
#if defined(PWR_CR3_USB33DEN)
        SET_BIT(PWR->CR3, PWR_CR3_USB33DEN);

        clock_t tref = sys_get_uptime_ms();

        while (!(PWR->CR3 & PWR_CR3_USB33RDY)) {
                if (sys_is_time_expired(tref, PHY_TIMEOUT_MS)) {
                        dev_dbg2(0, 0, "no supply of USB PHY (VDD33USB)");
                        return ENODEV;
                }

                sys_sleep_ms(1);
        }
#endif

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function checks clock of OTG FS (STM32F105/F107: 48 MHz from PLL VCO,
 *         prescaler is set by the CLK driver). Other devices: clock is not checked.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int check_usb_clock(void)
{
#if (__CPU_ARCH__ == stm32f1)
        if ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_PLL) {
                dev_dbg2(0, 0, "PLL is not used: no 48 MHz clock of USB");
                return ENODEV;
        }

        LL_RCC_ClocksTypeDef freq;
        LL_RCC_GetSystemClocksFreq(&freq);

        /* PLL VCO = 2 x PLL clock, prescaler: VCO / 3 or VCO / 2 */
        u32_t usb = (RCC->CFGR & RCC_CFGR_OTGFSPRE) ? freq.SYSCLK_Frequency : (freq.SYSCLK_Frequency * 2) / 3;

        if (usb != USB_CLOCK_HZ) {
                dev_dbg2(0, 0, "clock of USB is %lu Hz (48 MHz required, CLK configuration)", (unsigned long)usb);
                return ENODEV;
        }
#endif

        return ESUCC;
}

#if HAVE_HS
//==============================================================================
/**
 * @brief  Function checks clock of ULPI PHY. Reset of the core is never finished
 *         without this clock, USB stack waits for it without timeout.
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
static int check_ulpi_phy(void)
{
        dwc2_regs_t *dwc2 = (dwc2_regs_t *)USB_OTG_HS_PERIPH_BASE;

        const dwc2_ghwcfg2_t ghwcfg2 = {.value = dwc2->ghwcfg2};
        if (ghwcfg2.hs_phy_type != GHWCFG2_HSPHY_ULPI) {
                return ESUCC; /* PHY of the microcontroller is started by USB stack */
        }

        dwc2->stm32_gccfg &= ~STM32_GCCFG_PWRDWN;
        dwc2->gusbcfg = (dwc2->gusbcfg & ~(GUSBCFG_PHYSEL | GUSBCFG_ULPIEVBUSD | GUSBCFG_ULPIEVBUSI)) |
                GUSBCFG_ULPI_UTMI_SEL;

        clock_t tref = sys_get_uptime_ms();
        bool reset = false;

        for (;;) {
                u32_t grstctl = dwc2->grstctl;

                if (!reset) {
                        if (grstctl & GRSTCTL_AHBIDL) {
                                dwc2->grstctl = grstctl | GRSTCTL_CSRST;
                                reset = true;
                        }

                } else if (!(grstctl & GRSTCTL_CSRST) && (grstctl & GRSTCTL_AHBIDL)) {
                        return ESUCC;
                }

                if (sys_is_time_expired(tref, PHY_TIMEOUT_MS)) {
                        dev_dbg2(0, 0, "no clock of ULPI PHY");
                        return ENODEV;
                }

                sys_sleep_ms(1);
        }
}
#endif

//==============================================================================
/**
 * @brief  Function passes interrupt to the stack of driver which uses the port.
 *
 * @param  port         port
 * @param  rhport       port number of USB stack
 */
//==============================================================================
static inline void handle_irq(USB_OTG_port_t port, u8_t rhport)
{
#if CFG_TUD_ENABLED
        if (port_role[port] == USB_OTG_ROLE__DEVICE) {
                tud_int_handler(rhport);
        }
#endif

#if CFG_TUH_ENABLED
        if (port_role[port] == USB_OTG_ROLE__HOST) {
                tuh_int_handler(rhport);
        }
#endif
}

#if HAVE_FS
//==============================================================================
/**
 * @brief  Interrupt of OTG FS.
 */
//==============================================================================
void OTG_FS_IRQHandler(void)
{
        handle_irq(USB_OTG_PORT__FS, RHPORT_FS);
}
#endif

#if HAVE_HS
//==============================================================================
/**
 * @brief  Interrupt of OTG HS.
 */
//==============================================================================
void OTG_HS_IRQ_HANDLER(void)
{
        handle_irq(USB_OTG_PORT__HS, RHPORT_HS);
}
#endif

#endif /* (__CPU_ARCH__ != stm32f1) || defined(TUP_USBIP_DWC2) */

/*==============================================================================
  End of file
==============================================================================*/
