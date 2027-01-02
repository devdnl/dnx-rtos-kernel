/*=========================================================================*//**
@file    usbd_lld_otg.c

@author  Daniel Zorychta

@brief   USB device driver: OTG peripherals (STM32F105, STM32F107, STM32F4, STM32F7, STM32H7).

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
#include "../usbd_lld.h"
#include "tusb.h"
#include "usb/usb_otg.h"
#include "portable/synopsys/dwc2/dwc2_type.h"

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

/* STM32F1: only connectivity line (F105, F107), other devices: usbd_lld_fs.c */
#if (__CPU_ARCH__ != stm32f1) || defined(TUP_USBIP_DWC2)

/*==============================================================================
  Local macros
==============================================================================*/
#define RECONNECT_MS 10 /* disconnection seen by the host (at least 2.5 us) */

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/
static USB_OTG_port_t active_port;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function prepares the peripheral (clock, power, interrupt priority).
 *
 * @param  cfg          configuration of device
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USBD_LLD__init(const USBD_config_t *cfg, u8_t *rhport)
{
        active_port = (cfg->port == USBD_PORT__HS) ? USB_OTG_PORT__HS : USB_OTG_PORT__FS;

        int err = _USB_OTG__init(active_port, USB_OTG_ROLE__DEVICE, TUD_OPT_HIGH_SPEED, rhport);
        if (!err) {
                tud_configure_param_t param;
                memset(&param, 0, sizeof(param));
                param.dwc2.vbus_sensing = cfg->vbus_sense;
                tud_configure(*rhport, TUD_CFGID_DWC2, &param);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function disables the peripheral.
 */
//==============================================================================
void _USBD_LLD__release(void)
{
        _USB_OTG__release(active_port);
}

//==============================================================================
/**
 * @brief  Function connects or disconnects the device (pull-up is controlled by
 *         USB stack).
 *
 * @param  connect      true: connect
 */
//==============================================================================
void _USBD_LLD__connect(bool connect)
{
        UNUSED_ARG1(connect);
}

//==============================================================================
/**
 * @brief  Function returns number of endpoint numbers of the port (without 0).
 *
 * @param  port         port
 *
 * @return Number of endpoints, 0 when port does not exist.
 */
//==============================================================================
u8_t _USBD_LLD__get_endpoints(USBD_port_t port)
{
        if ((port == USBD_PORT__FS) && _USB_OTG__is_available(USB_OTG_PORT__FS)) {
#if (__CPU_ARCH__ == stm32h7)
                return 8;
#elif (__CPU_ARCH__ == stm32f7)
                return 5;
#elif defined(USB_OTG_FS_MAX_IN_ENDPOINTS)
                return USB_OTG_FS_MAX_IN_ENDPOINTS - 1;
#endif
        }

        if ((port == USBD_PORT__HS) && _USB_OTG__is_available(USB_OTG_PORT__HS)) {
#if (__CPU_ARCH__ == stm32f4) && defined(USB_OTG_HS_MAX_IN_ENDPOINTS)
                return USB_OTG_HS_MAX_IN_ENDPOINTS - 1;
#else
                return 8;
#endif
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Function checks if device can work at high speed.
 *
 * @param  cfg          configuration of device
 *
 * @return If high speed is supported then true is returned.
 */
//==============================================================================
bool _USBD_LLD__is_high_speed(const USBD_config_t *cfg)
{
        return TUD_OPT_HIGH_SPEED && (cfg->port == USBD_PORT__HS) && (cfg->speed == USBD_SPEED__HIGH);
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
#if defined(USB_OTG_HS_PERIPH_BASE)
        if (TUD_OPT_HIGH_SPEED && (cfg->port == USBD_PORT__HS) && !_USBD_LLD__is_high_speed(cfg)) {
                dwc2_regs_t *dwc2 = (dwc2_regs_t *)USB_OTG_HS_PERIPH_BASE;

                /* speed is negotiated after connection: USB stack connected the device at high speed */
                tud_disconnect();
                dwc2->dcfg = (dwc2->dcfg & ~DCFG_DSPD_Msk) | (DCFG_DSPD_FS_HSPHY << DCFG_DSPD_Pos);
                sys_sleep_ms(RECONNECT_MS);
                tud_connect();
        }
#else
        UNUSED_ARG1(cfg);
#endif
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
#if (__CPU_ARCH__ == stm32f1)
        const volatile u32_t *src = (const volatile u32_t *)0x1FFFF7E8;
#else
        const volatile u32_t *src = (const volatile u32_t *)UID_BASE;
#endif

        for (int i = 0; i < 3; i++) {
                uid[i] = src[i];
        }
}

#endif /* (__CPU_ARCH__ != stm32f1) || defined(TUP_USBIP_DWC2) */

/*==============================================================================
  End of file
==============================================================================*/
