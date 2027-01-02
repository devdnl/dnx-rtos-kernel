/*==============================================================================
File    stm32fxxx_hal_qspi_def.h

Author  Daniel Zorychta

Brief   QSPI HAL definitions.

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

/**
@defgroup SRC_SYSTEM_DRIVERS_QSPI_STM32FX_STM32FXXX_HAL_QSPI_DEF_H_
SRC_SYSTEM_DRIVERS_QSPI_STM32FX_STM32FXXX_HAL_QSPI_DEF_H_

Detailed Doxygen description.
*/
/**@{*/

#pragma once

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"

#if defined(ARCH_stm32f4)
#include "stm32f4/stm32f4xx.h"
#include "stm32f4/dma_ddi.h"
#include "stm32f4/lib/misc.h"
#elif defined(ARCH_stm32f7)
#include "stm32f7/stm32f7xx.h"
#include "stm32f7/dma_ddi.h"
#include "stm32f7/lib/misc.h"
#elif defined(ARCH_stm32h7)
#include "stm32h7/stm32h7xx.h"
#include "stm32h7/dma_ddi.h"
#include "stm32h7/lib/misc.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(ARCH_stm32f4) || defined(ARCH_stm32f7) || defined(ARCH_stm32h7)
#if defined(QUADSPI)

/*==============================================================================
  Exported macros
==============================================================================*/
#define HAL_QSPI_MODULE_ENABLED

/* macros not defined in the misc.h of all families */
#ifndef __HAL_LOCK
#define __HAL_UNLOCK(hqspi) (hqspi->Lock = HAL_UNLOCKED)
#define __HAL_LOCK(hqspi)   (hqspi->Lock = HAL_LOCKED)
#endif

#ifndef HAL_MAX_DELAY
#define HAL_MAX_DELAY _WAIT_FOREVER_MS
#endif

/*==============================================================================
  Exported object types
==============================================================================*/

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/

/*==============================================================================
  Exported inline functions
==============================================================================*/

#endif
#endif

#ifdef __cplusplus
}
#endif

/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
