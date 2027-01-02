/*==============================================================================
File     wireguard-platform.h

Author   Daniel Zorychta

Brief    Platform interface of the WireGuard protocol implementation.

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

#ifndef _WIREGUARD_PLATFORM_H_
#define _WIREGUARD_PLATFORM_H_

/*==============================================================================
  Include files
==============================================================================*/
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** Number of peers (array in the device object). */
#define WIREGUARD_MAX_PEERS __WIREGUARD_MAX_PEERS__

/** Allowed source networks of one peer. */
#define WIREGUARD_MAX_SRC_IPS 1

/** Limit of accepted handshake initiations of one peer. */
#define MAX_INITIATIONS_PER_SECOND 2

/*==============================================================================
  Exported functions
==============================================================================*/
extern uint32_t wireguard_sys_now(void);
extern void wireguard_random_bytes(void *bytes, size_t size);
extern void wireguard_tai64n_now(uint8_t *output);
extern bool wireguard_is_under_load(void);

extern uint32_t _wg_platform_random_errors(void);
extern void _wg_platform_set_under_load(bool under_load);

#ifdef __cplusplus
}
#endif

#endif /* _WIREGUARD_PLATFORM_H_ */
/*==============================================================================
  End of file
==============================================================================*/
