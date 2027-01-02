/*=========================================================================*//**
@file    stm32f1xx.h

@author  Daniel Zorychta

@brief   Header of STM32F1 included by TinyUSB: names used by STM32Cube.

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

#ifndef _STM32F1XX_H_
#define _STM32F1XX_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "stm32f1/stm32f10x.h"

/*==============================================================================
  Exported macros
==============================================================================*/
/* TinyUSB: size of packet memory (512 bytes) and type of the peripheral (USB FS of
 * STM32F102/F103, OTG FS of STM32F105/F107: the same core as in STM32F4) */
#if defined(STM32F10X_CL)
#define STM32F107xC
#define USB_OTG_FS_PERIPH_BASE      0x50000000UL
#define USB_OTG_FS_MAX_IN_ENDPOINTS 4
#elif defined(STM32F10X_LD)
#define STM32F103x6
#elif defined(STM32F10X_MD)
#define STM32F103xB
#elif defined(STM32F10X_HD)
#define STM32F103xE
#elif defined(STM32F10X_XL)
#define STM32F103xG
#endif

#define USB_PMAADDR USB_PMA_BASE

/* bit missing in the header of XL-density devices */
#ifndef RCC_APB1ENR_USBEN
#define RCC_APB1ENR_USBEN 0x00800000U
#endif

/* keyword is not available in the C18 mode of compiler */
#define asm __asm__

#endif /* _STM32F1XX_H_ */

/*==============================================================================
  End of file
==============================================================================*/
