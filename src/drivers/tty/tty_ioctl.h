/*==============================================================================
@file    tty_ioctl.h

@author  Daniel Zorychta

@brief   This file support TTY ioctl request codes.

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

/**
@defgroup drv-tty TTY Driver

\section drv-tty-desc Description
Driver handles terminal virtual device. Driver creates VT100 virtual terminal.
Driver is necessary to handle user input and output. Each terminal can handle
at least one application. It is possible to connect many application to single
terminal but output may be mixed. In most cases the TTY driver input and output
is UART device.

Device (drivers) connection table
| Grade | Device       | In                  | Out        |
| ----: | :----------- | :------------------ | :----------|
| 0     | UART/file    | -                   | /dev/ttyS0 |
| 1     | TTY driver   | /dev/ttyS0          | /dev/tty0  |
| 2     | Application  | /dev/tty0           | /dev/tty0  |

\section drv-tty-sup-arch Supported architectures
\li Any (noarch)

\section drv-tty-ddesc Details
\subsection drv-tty-ddesc-num Meaning of major and minor numbers
The minor number determines the number of terminal. All terminals share one input/output (configured by any
of them) and one input thread owned by terminal 0.

\subsubsection drv-tty-ddesc-numres Numeration restrictions
Minor number should be used in range from 0 to maximum number of terminals
configured in module options. Terminal 0 must be initialized first and released last.

\subsection drv-tty-ddesc-init Driver initialization
To initialize driver the following code can be used:

@code
driver_init("TTY", 0, 0, "/dev/tty0", NULL);          // terminal 0 (io with e.g. /dev/ttyS0)
driver_init("TTY", 0, 1, "/dev/tty1", NULL);          // terminal 1 (io with e.g. /dev/ttyS0)
driver_init("TTY", 1, 0, "/dev/tty10", NULL);         // terminal 0 (io with e.g. /dev/ttyS1)
driver_init("TTY", 1, 1, "/dev/tty11", NULL);         // terminal 1 (io with e.g. /dev/ttyS1)
@endcode

\subsection drv-tty-ddesc-release Driver release
To release driver the following code can be used:
@code
driver_release("TTY", 0, 1);
driver_release("TTY", 0, 0);
@endcode

\subsection drv-tty-ddesc-cfg Driver configuration
Driver can be configured by using IOCTL_TTY_CONFIGURE request. The configuration
is passed by TTY_config_t type. If input and output paths are the same the
file is opened once in read/write mode, otherwise input is opened read-only
and output write-only.

\subsection drv-tty-ddesc-cfgstr Configuration string
Configuration string (@ref IOCTL_TTY__CONFIGURE_STR, program `modprobe -c`) is a
list of `key=value` pairs separated by commas, values are described in @ref
IOCTL_DEVICE__CONFIGURE_STR. All keys are set by each configuration (not given:
value of column Omitted).

| Key           | Value | Omitted  | Description |
|---------------|-------|----------|-------------|
| `input_file`  | path  | not used | input file of terminal (e.g. /dev/ttyS0) |
| `output_file` | path  | not used | output file of terminal |

@code
modprobe -c /dev/tty0 input_file=/dev/ttyS0,output_file=/dev/ttyS0
@endcode

\subsection drv-tty-ddesc-write Data write
Writing data to device is the same as writing data to regular file.

\subsection drv-tty-ddesc-read Data read
Reading data from device is the same as reading data from regular file.

\subsection drv-tty-ddesc-switch Terminal switching
Terminals can be switched by using F1 - F12 keys (only to initialized
terminals) or by using ioctl() function.

\subsection drv-tty-ddesc-keys Keys in line mode
Keys Arrow Up, Arrow Down, Page Up and Page Down are passed to the reader as
lines VT100_ARROW_UP_STDOUT, VT100_ARROW_DOWN_STDOUT, VT100_PGUP_STDOUT and
VT100_PGDN_STDOUT (e.g. "\033^[5~\n"), the program ignores lines starting with
ESC which it does not handle.

\subsection drv-tty-ddesc-winsize Window size
Size of the screen of connected terminal is read by @ref IOCTL_TTY__GET_WINDOW_SIZE
request: the driver asks the terminal (VT100 cursor position report) and decodes
the answer in the input thread, so a program does not need the raw mode (terminal
switching by function keys works). Terminals which do not answer: ETIME error,
the program uses own default size.
@code
TTY_window_size_t ws;
if (ioctl(fileno(stdout), IOCTL_TTY__GET_WINDOW_SIZE, &ws) != 0) {
        ws.rows = 24;
        ws.cols = 80;
}
@endcode

@{
*/

#ifndef _TTY_IOCTL_H_
#define _TTY_IOCTL_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/ioctl_macros.h"
#include "drivers/class/device/ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/**
 *  @brief  Set TTY configuration
 *  @param  [WR] TTY_config_t * terminal configuration
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__CONFIGURE _IOW(TTY, 0x00, const TTY_config_t *)

/**
 *  @brief  Configure device by configuration string, keys and values:
 *          @ref drv-tty-ddesc-cfgstr.
 *  @param  [WR] const char * configuration string
 *  @return On success 0 is returned, otherwise -1 and @ref errno is set.
 */
#define IOCTL_TTY__CONFIGURE_STR IOCTL_DEVICE__CONFIGURE_STR

/**
 *  @brief  Gets current TTY number.
 *  @param  [RD] int * terminal number
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__GET_CURRENT_TTY _IOR(TTY, 0x01, int *)

/**
 *  @brief  Switch terminal to selected one.
 *  @param  [WR] int * terminal number
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__SWITCH_TTY_TO _IOW(TTY, 0x02, int *)

/**
 *  @brief  Gets number of columns.
 *  @param  [RD] int * number of columns
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__GET_COL _IOR(TTY, 0x03, int *)

/**
 *  @brief  Gets number of rows.
 *  @param  [RD] int * number of rows
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__GET_ROW _IOR(TTY, 0x04, int *)

/**
 *  @brief  Clear screen.
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__CLEAR_SCR _IO(TTY, 0x05)

/**
 *  @brief  Enable terminal echo.
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__ECHO_ON _IO(TTY, 0x06)

/**
 *  @brief  Disable terminal echo.
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__ECHO_OFF _IO(TTY, 0x07)

/**
 *  @brief  Set edit line to specified user's text (string).
 *          Text longer than edit line is truncated.
 *  @param  [WR] const char * string passed to edit line
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__SET_EDITLINE _IOW(TTY, 0x08, const char *)

/**
 *  @brief  Gets number of virtual terminals.
 *  @param  [RD] int * number of virtual terminals
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__GET_NUMBER_OF_TTYS _IOR(TTY, 0x09, int *)

/**
 *  @brief  Refreshes last line.
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__REFRESH_LAST_LINE _IO(TTY, 0x0A)

/**
 *  @brief  Read buffer. Lines are separated by '\n', output is always
 *          terminated by '\0' and truncated if buffer is too small.
 *  @param  [RD, WR] TTY_buffer_t*      buffer descriptor
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__READ_BUFFER _IOWR(TTY, 0x0B, TTY_buffer_t *)

/**
 *  @brief  Enable raw mode. Input bytes are passed to the reader without any
 *          processing: no line editing, no echo, VT100 key sequences and
 *          function keys (no terminal switching) are delivered as they are
 *          received. Read returns as soon as at least one byte is available.
 *          Output is written directly to the terminal, bypassing the screen
 *          buffer (no LF to CR LF conversion, output of a terminal that is
 *          not displayed is dropped). The screen content of a raw terminal is
 *          not restored after terminal switch, the program should redraw it.
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__RAW_MODE_ON _IO(TTY, 0x0C)

/**
 *  @brief  Disable raw mode (restore line mode). Screen buffer is cleared,
 *          the program should clear the screen if needed.
 *  @return On success 0 is returned, otherwise -1.
 */
#define IOCTL_TTY__RAW_MODE_OFF _IO(TTY, 0x0D)

/**
 *  @brief  Gets size of the terminal window (rows and columns of the screen of
 *          the terminal connected to the input and output file, e.g. terminal
 *          emulator on PC). The terminal is asked by VT100 sequence (cursor
 *          position report) when the terminal is displayed and not in raw
 *          mode, the answer is valid for 2 s. Otherwise the last known size is
 *          returned. Unlike IOCTL_TTY__GET_COL and IOCTL_TTY__GET_ROW (sizes
 *          of buffers of the driver) the size is not configured.
 *  @param  [RD] TTY_window_size_t * window size
 *  @return On success 0 is returned, otherwise -1 and errno is set to ETIME
 *          (terminal does not answer, size is unknown).
 */
#define IOCTL_TTY__GET_WINDOW_SIZE _IOR(TTY, 0x0E, TTY_window_size_t *)

/*==============================================================================
  Exported object types
==============================================================================*/
typedef struct {
        const char *input_file;  //!< input file path
        const char *output_file; //!< output file path
} TTY_config_t;

typedef struct {
        char *ptr;   //!< pointer to buffer
        size_t size; //!< [in] buffer size, [out] free bytes left (excluding '\0')
} TTY_buffer_t;

typedef struct {
        int rows; //!< number of rows of terminal screen
        int cols; //!< number of columns of terminal screen
} TTY_window_size_t;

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

#endif /* _TTY_IOCTL_H_ */
/**@}*/
/*==============================================================================
  End of file
==============================================================================*/
