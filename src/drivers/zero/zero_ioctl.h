/*==============================================================================
File    zero_ioctl.h

Author  Daniel Zorychta

Brief   Zero data device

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
@defgroup drv-zero ZERO Driver

\section drv-zero-desc Description
Driver output zeros (/dev/zero) or works as null device (/dev/null, major
@ref ZERO_MAJOR_NULL): read returns end of file. Written data are dropped.

\section drv-zero-sup-arch Supported architectures
\li noarch

\section drv-zero-ddesc Details
\subsection drv-zero-ddesc-num Meaning of major and minor numbers
Major number selects device: @ref ZERO_MAJOR_NULL (1) is the null device, other
majors are zero devices.

\subsubsection drv-zero-ddesc-numres Numeration restrictions
Minor number is not used and should be set to 0.

\subsection drv-zero-ddesc-init Driver initialization
To initialize driver the following code can be used:

@code
driver_init("ZERO", 0, 0, "/dev/zero", NULL);
@endcode
@code
driver_init("ZERO", 1, 0, "/dev/null", NULL);
@endcode

\subsection drv-zero-ddesc-release Driver release
To release driver the following code can be used:
@code
driver_release("ZERO", 0, 0);
@endcode
@code
driver_release("ZERO", 1, 0);
@endcode

\subsection drv-zero-ddesc-cfg Driver configuration
No driver configuration.

\subsection drv-zero-ddesc-write Data write
Written data are dropped (write always succeeds).

\subsection drv-zero-ddesc-read Data read
Zero device returns zeros, null device returns end of file (0 bytes).

@{
*/

#ifndef _ZERO_IOCTL_H_
#define _ZERO_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** Major number of null device (/dev/null). */
#define ZERO_MAJOR_NULL 1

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

#ifdef __cplusplus
}
#endif

#endif /* _ZERO_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
