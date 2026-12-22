/*=========================================================================*//**
@file    usbd_lld_fs.c

@author  Daniel Zorychta

@brief   USB device driver: USB FS peripheral (STM32F102, STM32F103).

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
#include "../usbd_lld.h"
#include "tusb.h"
#include "compat/stm32f1xx.h"
#include "stm32f1/lib/stm32f10x_rcc.h"
#include "gpio/gpio_ddi.h"

/* STM32F102/F103 (USB FS), STM32F105/F107 have OTG FS: usbd_lld_otg.c */
#if defined(TUP_USBIP_FSDEV)

/*==============================================================================
  Local macros
==============================================================================*/
#define ENDPOINTS   7
#define UID_ADDRESS 0x1FFFF7E8

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(USBD);

static struct {
        bool used;
        bool active_low;
        u8_t port_idx;
        u8_t pin_idx;
} pullup;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function prepares the peripheral (clock, interrupt priority).
 *
 * @param  cfg          configuration of device
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USBD_LLD__init(const USBD_config_t *cfg, u8_t *rhport)
{
        /* USB and CAN1 have common memory and interrupts */
        if (RCC->APB1ENR & RCC_APB1ENR_CAN1EN) {
                dev_dbg2(0, 0, "CAN1 is used");
                return EADDRINUSE;
        }

        *rhport = 0;

        pullup.used = cfg->pullup_used;
        pullup.active_low = cfg->pullup_active_low;
        pullup.port_idx = cfg->pullup_port_idx;
        pullup.pin_idx = cfg->pullup_pin_idx;

        _USBD_LLD__connect(false);

        SET_BIT(RCC->APB1RSTR, RCC_APB1RSTR_USBRST);
        CLEAR_BIT(RCC->APB1RSTR, RCC_APB1RSTR_USBRST);
        SET_BIT(RCC->APB1ENR, RCC_APB1ENR_USBEN);

        NVIC_SetPriority(USB_HP_CAN1_TX_IRQn, _CPU_IRQ_SAFE_PRIORITY_);
        NVIC_SetPriority(USB_LP_CAN1_RX0_IRQn, _CPU_IRQ_SAFE_PRIORITY_);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function disables the peripheral.
 */
//==============================================================================
void _USBD_LLD__release(void)
{
        NVIC_DisableIRQ(USB_HP_CAN1_TX_IRQn);
        NVIC_DisableIRQ(USB_LP_CAN1_RX0_IRQn);
        SET_BIT(RCC->APB1RSTR, RCC_APB1RSTR_USBRST);
        CLEAR_BIT(RCC->APB1RSTR, RCC_APB1RSTR_USBRST);
        CLEAR_BIT(RCC->APB1ENR, RCC_APB1ENR_USBEN);
}

//==============================================================================
/**
 * @brief  Function connects or disconnects the device: pull-up of DP line is
 *         external, it can be controlled by GPIO.
 *
 * @param  connect      true: connect
 */
//==============================================================================
void _USBD_LLD__connect(bool connect)
{
        if (pullup.used) {
                if (connect != pullup.active_low) {
                        _GPIO_DDI_set_pin(pullup.port_idx, pullup.pin_idx);
                } else {
                        _GPIO_DDI_clear_pin(pullup.port_idx, pullup.pin_idx);
                }
        }
}

//==============================================================================
/**
 * @brief  Function returns number of endpoint numbers of the port (without 0).
 *
 * @param  port         port (not used)
 *
 * @return Number of endpoints.
 */
//==============================================================================
u8_t _USBD_LLD__get_endpoints(USBD_port_t port)
{
        UNUSED_ARG1(port);

        return ENDPOINTS;
}

//==============================================================================
/**
 * @brief  Function checks if device can work at high speed.
 *
 * @param  cfg          configuration of device (not used)
 *
 * @return Always false.
 */
//==============================================================================
bool _USBD_LLD__is_high_speed(const USBD_config_t *cfg)
{
        UNUSED_ARG1(cfg);

        return false;
}

//==============================================================================
/**
 * @brief  Function sets maximal speed of the peripheral.
 *
 * @param  cfg          configuration of device
 */
//==============================================================================
void _USBD_LLD__set_speed(const USBD_config_t *cfg)
{
        UNUSED_ARG1(cfg);
}

//==============================================================================
/**
 * @brief  Function returns unique ID of CPU.
 *
 * @param  uid          96-bit ID
 */
//==============================================================================
void _USBD_LLD__get_uid(u32_t uid[3])
{
        const volatile u32_t *src = (const volatile u32_t *)UID_ADDRESS;

        for (int i = 0; i < 3; i++) {
                uid[i] = src[i];
        }
}

//==============================================================================
/**
 * @brief  Function returns clock of the core.
 *
 * @return Frequency [Hz].
 */
//==============================================================================
unsigned long _USBD_LLD__get_core_clock(void)
{
        LL_RCC_ClocksTypeDef freq;
        LL_RCC_GetSystemClocksFreq(&freq);

        return freq.HCLK_Frequency;
}

//==============================================================================
/**
 * @brief  Interrupt of USB (double buffered and isochronous endpoints).
 */
//==============================================================================
void USB_HP_CAN1_TX_IRQHandler(void)
{
        tud_int_handler(0);
}

//==============================================================================
/**
 * @brief  Interrupt of USB.
 */
//==============================================================================
void USB_LP_CAN1_RX0_IRQHandler(void)
{
        tud_int_handler(0);
}

#endif /* TUP_USBIP_FSDEV */

/*==============================================================================
  End of file
==============================================================================*/
