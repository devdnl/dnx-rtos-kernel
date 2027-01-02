/*==============================================================================
File    ethif_cfgstr.h

Author  Daniel Zorychta

Brief   Ethernet interface keys of driver configuration string (ETHIF class).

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

#ifndef _ETHIF_CFGSTR_H_
#define _ETHIF_CFGSTR_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "drivers/class/ethif.h"

/*==============================================================================
  Exported inline functions
==============================================================================*/
//==============================================================================
/**
 * @brief  Function sets Ethernet interface configuration by keys of
 *         configuration string: mac, speed, duplex, autoneg. Keys not given
 *         keep current values.
 *
 * @param  cfg          configuration (input and output)
 * @param  configured   configured flag of interface, set when MAC is given
 * @param  str          configuration string
 *
 * @return Number of keys found (0: none), -1 if value is not correct.
 */
//==============================================================================
static int ETHIF_config_from_str(ETHIF_config_t *cfg, bool *configured, const char *str)
{
        static const char *const SPEED[] = {"10", "100"};
        static const char *const DUPLEX[] = {"half", "full"};

        ETHIF_config_t conf = *cfg;
        int keys = 0;

        char mac[20];
        if (sys_opt_get_str_copy(str, "mac", mac, sizeof(mac))) {
                const char *c = mac;

                for (int i = 0; i < 6; i++) {
                        int byte = 0;

                        for (int n = 0; n < 2; n++, c++) {
                                int d = ((*c >= '0') && (*c <= '9'))   ? (*c - '0')
                                        : ((*c >= 'a') && (*c <= 'f')) ? (*c - 'a' + 10)
                                        : ((*c >= 'A') && (*c <= 'F')) ? (*c - 'A' + 10)
                                                                       : -1;
                                if (d < 0) {
                                        return -1;
                                }

                                byte = (byte << 4) | d;
                        }

                        if (*c != ((i < 5) ? ':' : '\0')) {
                                return -1;
                        }

                        c++;
                        conf.MAC[i] = byte;
                }

                keys++;
        }

        int speed = sys_opt_get_enum(str, "speed", SPEED, ARRAY_SIZE(SPEED), -2);
        int duplex = sys_opt_get_enum(str, "duplex", DUPLEX, ARRAY_SIZE(DUPLEX), -2);
        int autoneg = sys_opt_get_bool(str, "autoneg", -2);

        if ((speed == -1) || (duplex == -1)) {
                return -1;
        }

        if (speed >= 0) {
                conf.speed = speed;
                keys++;
        }

        if (duplex >= 0) {
                conf.duplex = duplex;
                keys++;
        }

        if (autoneg >= 0) {
                conf.auto_negotiation = autoneg;
                keys++;
        }

        *cfg = conf;

        if (keys && (conf.MAC[0] | conf.MAC[1] | conf.MAC[2] | conf.MAC[3] | conf.MAC[4] | conf.MAC[5])) {
                *configured = true;
        }

        return keys;
}

#endif /* _ETHIF_CFGSTR_H_ */
/*==============================================================================
  End of file
==============================================================================*/
