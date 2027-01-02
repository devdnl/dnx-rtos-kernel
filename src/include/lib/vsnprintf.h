/*==============================================================================
@file    vsnprintf.h

@author  Daniel Zorychta

@brief   Print functions.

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


==============================================================================*/

#ifndef _LIB_VSNPRINTF_H_
#define _LIB_VSNPRINTF_H_

/*==============================================================================
  Include files
==============================================================================*/
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/

/*==============================================================================
  Exported object types
==============================================================================*/

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
extern int _vsnprintf(char *buf, size_t size, const char *format, va_list arg);
extern int _snprintf(char *buf, size_t size, const char *format, ...);
extern int _vscnprintf(char *buf, size_t size, const char *format, va_list arg);
extern int _scnprintf(char *buf, size_t size, const char *format, ...);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _LIB_VSNPRINTF_H_ */
/*==============================================================================
  End of file
==============================================================================*/
