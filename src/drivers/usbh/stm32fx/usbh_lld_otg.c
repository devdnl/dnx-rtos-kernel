/*=========================================================================*//**
@file    usbh_lld_otg.c

@author  Daniel Zorychta

@brief   USB host driver: hardware layer for OTG peripherals of STM32 (Synopsys
         DWC2). Transfers are handled by USB stack (hcd_dwc2.c), clocks and
         interrupts by usb_otg.c.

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
#include "../usbh_lld.h"
#include "tusb.h"
#include "usb/usb_otg.h"
#include "gpio/gpio_ddi.h"
#include "portable/synopsys/dwc2/dwc2_type.h"

#if !defined(TUP_USBIP_DWC2)
#error "USBH: the microcontroller does not have USB host (STM32F1: only F105 and F107)"
#endif

/*==============================================================================
  Local macros
==============================================================================*/
#define VBUS_OFF_MS  300 /* supply of the device is switched off, also at restart of the port */
#define PHY_RESET_MS 10  /* reset of ULPI PHY and start of its clock */
/* bits of port register cleared by writing 1 (HPRT_ENABLE: port is disabled) */
#define PORT_FLAGS (HPRT_CONN_DETECT | HPRT_ENABLE | HPRT_ENABLE_CHANGE | HPRT_OVER_CURRENT_CHANGE)

/*==============================================================================
  Local object types
==============================================================================*/

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void set_pin(u8_t port_idx, u8_t pin_idx, bool level);
static void set_vbus_pin(bool on);
#if defined(USB_OTG_HS_PERIPH_BASE)
static void set_port_power(dwc2_regs_t *dwc2, bool on);
#endif

/*==============================================================================
  Local objects
==============================================================================*/
static USB_OTG_port_t active_port;
static USBH_config_t config;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function prepares the peripheral (clock, power, PHY).
 *
 * @param  cfg          configuration
 * @param  rhport       port number of USB stack
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
int _USBH_LLD__init(const USBH_config_t *cfg, u8_t *rhport)
{
        config = *cfg;
        active_port = (cfg->port == USBH_PORT__HS) ? USB_OTG_PORT__HS : USB_OTG_PORT__FS;

        const bool hs_phy = TUH_OPT_HIGH_SPEED && (cfg->port == USBH_PORT__HS);

        if (hs_phy && cfg->phy_reset_used) {
                /* also at restart of the port, clock of the PHY is checked below */
                set_pin(cfg->phy_reset_port_idx, cfg->phy_reset_pin_idx, !cfg->phy_reset_active_low);
                sys_sleep_ms(PHY_RESET_MS);
                set_pin(cfg->phy_reset_port_idx, cfg->phy_reset_pin_idx, cfg->phy_reset_active_low);
                sys_sleep_ms(PHY_RESET_MS);
        }

        int err = _USB_OTG__init(active_port, USB_OTG_ROLE__HOST, hs_phy, rhport);
        if (!err) {
                set_vbus_pin(false);

                tuh_configure_param_t param;
                memset(&param, 0, sizeof(param));
                param.dwc2.use_hs_phy = hs_phy;
                tuh_configure(*rhport, TUH_CFGID_DWC2, &param);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function disables VBUS and the peripheral.
 */
//==============================================================================
void _USBH_LLD__release(void)
{
        set_vbus_pin(false);
        _USB_OTG__release(active_port);
}

//==============================================================================
/**
 * @brief  Function enables VBUS of the port: by GPIO and by ULPI PHY.
 */
//==============================================================================
void _USBH_LLD__power_on(void)
{
#if defined(USB_OTG_HS_PERIPH_BASE)
        dwc2_regs_t *dwc2 = (dwc2_regs_t *)USB_OTG_HS_PERIPH_BASE;

        if ((active_port == USB_OTG_PORT__HS) && (dwc2->gusbcfg & GUSBCFG_ULPI_UTMI_SEL)) {
                /*
                 * VBUS is supplied by external switch controlled by the PHY (output CPEN). USB stack
                 * selects the internal supply (charge pump) that does not exist in USB33xx PHYs. The
                 * selection is sent to the PHY when port power is changed.
                 */
                set_port_power(dwc2, false);
                dwc2->gusbcfg |= GUSBCFG_ULPIEVBUSD;
                sys_sleep_ms(VBUS_OFF_MS);
                set_port_power(dwc2, true);
        }
#endif

        set_vbus_pin(true);
}

//==============================================================================
/**
 * @brief  Function controls VBUS switch connected to GPIO (if it is used).
 *
 * @param  on           true: VBUS enabled
 */
//==============================================================================
static void set_vbus_pin(bool on)
{
        if (config.vbus_used) {
                set_pin(config.vbus_port_idx, config.vbus_pin_idx, on != config.vbus_active_low);
        }
}

//==============================================================================
/**
 * @brief  Function sets level of GPIO pin.
 *
 * @param  port_idx     port index
 * @param  pin_idx      pin index
 * @param  level        level
 */
//==============================================================================
static void set_pin(u8_t port_idx, u8_t pin_idx, bool level)
{
        if (level) {
                _GPIO_DDI_set_pin(port_idx, pin_idx);
        } else {
                _GPIO_DDI_clear_pin(port_idx, pin_idx);
        }
}

#if defined(USB_OTG_HS_PERIPH_BASE)
//==============================================================================
/**
 * @brief  Function controls power of the root port.
 *
 * @param  dwc2         peripheral
 * @param  on           true: power enabled
 */
//==============================================================================
static void set_port_power(dwc2_regs_t *dwc2, bool on)
{
        /* flags of the register are cleared (port is disabled) by writing 1 */
        sys_critical_section_begin();
        u32_t hprt = dwc2->hprt & ~(PORT_FLAGS | HPRT_POWER);
        dwc2->hprt = hprt | (on ? HPRT_POWER : 0);
        sys_critical_section_end();
}
#endif

/*==============================================================================
  End of file
==============================================================================*/
