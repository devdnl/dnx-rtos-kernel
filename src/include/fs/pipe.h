/*==============================================================================
@file    pipe.h

@author  Daniel Zorychta

@brief   File support creating of pipies in file systems.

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

#ifndef _PIPE_H_
#define _PIPE_H_

#ifdef __DNX_MODULE__
#error "Kernel internal header. Drivers include drivers/driver.h, file systems include fs/fs.h."
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/

/*==============================================================================
  Exported object types
==============================================================================*/
typedef struct pipe pipe_t;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
extern int _pipe_create(pipe_t **);
extern int _pipe_destroy(pipe_t *);
extern int _pipe_get_length(pipe_t *, size_t *);
extern int _pipe_read(pipe_t *, u8_t *, size_t, size_t *, enum vfs_rd_mode);
extern int _pipe_write(pipe_t *, const u8_t *, size_t, size_t *, enum vfs_wr_mode);
extern int _pipe_close(pipe_t *);
extern int _pipe_clear(pipe_t *);
extern int _pipe_permanent(pipe_t *);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _PIPE_H_ */
/*==============================================================================
  End of file
==============================================================================*/
