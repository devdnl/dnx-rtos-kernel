/*==============================================================================
@file    printk.c

@author  Daniel Zorychta

@brief   Kernel print support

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

/*==============================================================================
  Include files
==============================================================================*/
#include <stddef.h>
#include <string.h>
#include "kernel/kwrapper.h"
#include "kernel/printk.h"
#include "config.h"
#include "fs/vfs.h"
#include "mm/mm.h"
#include "lib/misc.h"
#include "lib/vsnprintf.h"
#include "kernel/errno.h"

#if (__OS_SYSTEM_MSG_ENABLE__ > 0)

/*==============================================================================
  Local macros
==============================================================================*/
/** size of record header (timestamp and message length) */
#define RECORD_HEADER_SIZE (sizeof(u64_t) + sizeof(u16_t))

/** size of log buffer used from system start, not smaller than two longest records */
#define LOG_SIZE max(__OS_SYSTEM_LOG_SIZE__, 2 * (__OS_SYSTEM_MSG_COLS__ + RECORD_HEADER_SIZE))

/** size of log buffer in the selected memory region */
#define LOG_REGION_SIZE max(__OS_SYSTEM_LOG_REGION_SIZE__, LOG_SIZE)

/** log buffer and its size; constants when memory region is not selected */
#define LOG_BUF      (_PRINTK_LOG_IN_REGION ? printk_buf.dynamic : printk_buf.fixed)
#define LOG_BUF_SIZE (_PRINTK_LOG_IN_REGION ? printk_buf.size : LOG_SIZE)

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        u64_t last_timestamp_os;
        u64_t last_timestamp;
        u64_t read_timestamp; //!< timestamp of the last read message
        size_t read_pos;      //!< position of record after the last read message
        bool read_valid;      //!< read_timestamp and read_pos are valid
        size_t tail;          //!< position of the oldest record
        size_t used;          //!< number of used bytes
        char line[__OS_SYSTEM_MSG_COLS__];
} printk_log_t;

/*
 * Log buffer: static, or allocated from heap when the log is moved to the memory
 * region selected by configuration.
 */
typedef struct {
        char *dynamic;
        size_t size;
        bool moved;
        char fixed[_PRINTK_LOG_IN_REGION ? 1 : LOG_SIZE];
} printk_buf_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/
static printk_log_t printk_log;
static printk_buf_t printk_buf;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  External objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Return position in circular buffer moved forward.
 *
 * @param  pos          position
 * @param  n            number of bytes (not bigger than buffer size)
 *
 * @return New position.
 */
//==============================================================================
static size_t move_pos(size_t pos, size_t n)
{
        pos += n;
        return (pos >= LOG_BUF_SIZE) ? (pos - LOG_BUF_SIZE) : pos;
}

//==============================================================================
/**
 * @brief  Write data to circular buffer.
 *
 * @param  pos          position
 * @param  src          source
 * @param  n            number of bytes
 *
 * @return Position after written data.
 */
//==============================================================================
static size_t write_buf(size_t pos, const void *src, size_t n)
{
        size_t part = min(n, LOG_BUF_SIZE - pos);
        memcpy(&LOG_BUF[pos], src, part);
        memcpy(&LOG_BUF[0], cast(const char *, src) + part, n - part);
        return move_pos(pos, n);
}

//==============================================================================
/**
 * @brief  Read data from circular buffer.
 *
 * @param  pos          position
 * @param  dst          destination
 * @param  n            number of bytes
 *
 * @return Position after read data.
 */
//==============================================================================
static size_t read_buf(size_t pos, void *dst, size_t n)
{
        size_t part = min(n, LOG_BUF_SIZE - pos);
        memcpy(dst, &LOG_BUF[pos], part);
        memcpy(cast(char *, dst) + part, &LOG_BUF[0], n - part);
        return move_pos(pos, n);
}

//==============================================================================
/**
 * @brief  Remove the oldest record.
 */
//==============================================================================
static void remove_oldest_record(void)
{
        u16_t len;
        read_buf(move_pos(printk_log.tail, sizeof(u64_t)), &len, sizeof(len));

        if (printk_log.read_pos == printk_log.tail) {
                printk_log.read_valid = false;
        }

        printk_log.tail = move_pos(printk_log.tail, RECORD_HEADER_SIZE + len);
        printk_log.used -= RECORD_HEADER_SIZE + len;
}

//==============================================================================
/**
 * @brief  Allocate log buffer used from system start. Function is called when
 *         the first memory region is registered. Function does nothing when the
 *         buffer is static or already exists.
 */
//==============================================================================
void _printk_alloc_buffer(void)
{
        if (_PRINTK_LOG_IN_REGION and not printk_buf.dynamic) {
                void *buf = NULL;
                if (_kmalloc(_MM_KRN, LOG_SIZE, 0, NULL, 0, 0, &buf) == ESUCC) {
                        printk_buf.size = LOG_SIZE;
                        printk_buf.dynamic = buf;
                }
        }
}

//==============================================================================
/**
 * @brief  Move log to the memory region selected by configuration. Function is
 *         called when memory region is registered. Buffer used so far is
 *         released. When there is no free memory in the region then the log
 *         stays in the current buffer (next region of the same name is tried).
 *
 * @param  name         name of registered region
 */
//==============================================================================
void _printk_move_to_region(const char *name)
{
        if (not _PRINTK_LOG_IN_REGION or printk_buf.moved or not isstreq(name, __OS_SYSTEM_LOG_REGION__)) {
                return;
        }

        const char *region[] = {name, NULL};
        void *buf = NULL;
        int err = _kmalloc(_MM_KRN, LOG_REGION_SIZE, 0, region, 0, 0, &buf);
        if (err) {
                _printk("System log not moved to %s (%d)", name, err);
                return;
        }

        void *old_buf;

        _kernel_scheduler_lock();
        {
                /* new buffer is not smaller than the current one */
                if (printk_log.used > 0) {
                        read_buf(printk_log.tail, buf, printk_log.used);
                }

                old_buf = printk_buf.dynamic;
                printk_buf.dynamic = buf;
                printk_buf.size = LOG_REGION_SIZE;
                printk_buf.moved = true;
                printk_log.tail = 0;
                printk_log.read_valid = false;
        }
        _kernel_scheduler_unlock();

        if (old_buf) {
                _kfree(_MM_KRN, &old_buf);
        }

        _printk("System log moved to %s (%u bytes)", name, cast(uint, LOG_REGION_SIZE));
}

//==============================================================================
/**
 * @brief Function send kernel message on terminal
 *
 * @param *format             formated text
 * @param ...                 format arguments
 */
//==============================================================================
void _printk(const char *format, ...)
{
        va_list args;
        va_start(args, format);
        _vprintk(format, args);
        va_end(args);
}

//==============================================================================
/**
 * @brief Function send kernel message on terminal
 *
 * @param *format             formated text
 * @param args                format arguments
 */
//==============================================================================
void _vprintk(const char *format, va_list args)
{
        if (not format) {
                return;
        }

        _kernel_scheduler_lock();
        if (LOG_BUF) {
                int len = _vscnprintf(printk_log.line, sizeof(printk_log.line), format, args);

                if ((len >= 1) and (printk_log.line[len - 1] == '\n')) {
                        printk_log.line[len - 1] = '\0';
                        len--;
                }

                u64_t now_us = _kernel_get_uptime_ms() * 1000;
                if (now_us == printk_log.last_timestamp_os) {
                        printk_log.last_timestamp += 1;
                        now_us = printk_log.last_timestamp;
                } else {
                        printk_log.last_timestamp_os = now_us;
                        printk_log.last_timestamp = now_us;
                }

                const u16_t msg_len = len;
                const size_t record_size = RECORD_HEADER_SIZE + msg_len;

                while ((LOG_BUF_SIZE - printk_log.used) < record_size) {
                        remove_oldest_record();
                }

                size_t pos = move_pos(printk_log.tail, printk_log.used);
                pos = write_buf(pos, &now_us, sizeof(now_us));
                pos = write_buf(pos, &msg_len, sizeof(msg_len));
                write_buf(pos, printk_log.line, msg_len);
                printk_log.used += record_size;
        }
        _kernel_scheduler_unlock();
}

//==============================================================================
/**
 * Function read log message.
 *
 * @param str           destination buffer
 * @param len           destination buffer length
 * @param from_time     log search time starting from system start
 * @param msg_time      current message time from system start
 *
 * @return Number of characters copied to the buffer. 0 if message is empty.
 */
//==============================================================================
size_t _printk_read(char *str, size_t len, const struct timeval *from_time, struct timeval *msg_time)
{
        size_t n = 0;

        if (not str or (len < 2) or not from_time or not msg_time) {
                return n;
        }

        _kernel_scheduler_lock();
        {
                u64_t from_us = (from_time->tv_sec * 1000000ULL) + from_time->tv_usec;

                size_t pos = printk_log.tail;
                size_t left = printk_log.used;

                if (from_us >= printk_log.last_timestamp) {
                        left = 0; // nothing new

                } else if (printk_log.read_valid and (from_us == printk_log.read_timestamp)) {
                        // continue after the last read message, older records are not searched
                        size_t skip = printk_log.read_pos + ((printk_log.read_pos < pos) ? LOG_BUF_SIZE : 0) - pos;
                        pos = printk_log.read_pos;
                        left -= skip;
                }

                while (left > 0) {
                        u64_t timestamp;
                        u16_t msg_len;
                        pos = read_buf(pos, &timestamp, sizeof(timestamp));
                        pos = read_buf(pos, &msg_len, sizeof(msg_len));

                        if (timestamp > from_us) {
                                msg_time->tv_sec = timestamp / 1000000ULL;
                                msg_time->tv_usec = timestamp % 1000000ULL;

                                n = min(len - 1, msg_len);
                                read_buf(pos, str, n);
                                str[n] = '\0';

                                printk_log.read_timestamp = timestamp;
                                printk_log.read_pos = move_pos(pos, msg_len);
                                printk_log.read_valid = true;
                                break;
                        }

                        pos = move_pos(pos, msg_len);
                        left -= RECORD_HEADER_SIZE + msg_len;
                }
        }
        _kernel_scheduler_unlock();

        return n;
}

//==============================================================================
/**
 * Function clear system circular buffer.
 */
//==============================================================================
void _printk_clear(void)
{
        _kernel_scheduler_lock();
        {
                memset(&printk_log, 0, sizeof(printk_log));
        }
        _kernel_scheduler_unlock();
}

#endif

/*==============================================================================
  End of file
==============================================================================*/
