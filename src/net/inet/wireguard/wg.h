/*==============================================================================
File     wg.h

Author   Daniel Zorychta

Brief    WireGuard network interface.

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

#ifndef _WG_H_
#define _WG_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "net/inet/inet.h"
#include "inet_types.h"
#include "lwip/netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** Interface path that selects WireGuard interface. */
#define WG_INTERFACE_PATH "wireguard"

/*==============================================================================
  Exported functions
==============================================================================*/
extern err_t _wg_netif_init(struct netif *netif);
extern int _wg_configure(inet_t *inet, const NETM_INET_wg_config_t *cfg);
extern void _wg_stop(inet_t *inet);
extern int _wg_get_status(inet_t *inet, NETM_INET_wg_status_t *status, size_t peers);

#ifdef __cplusplus
}
#endif

#endif /* _WG_H_ */
/*==============================================================================
  End of file
==============================================================================*/
