/*==============================================================================
@file    process.h

@author  Daniel Zorychta

@brief   This file support processes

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

#ifndef _PROCESS_H_
#define _PROCESS_H_

#ifdef __DNX_MODULE__
#error "Kernel internal header. Drivers include drivers/driver.h, file systems include fs/fs.h."
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "config.h"
#include "fs/vfs.h"
#include "kernel/sysapi.h"
#include "kernel/ktypes.h"

/*==============================================================================
  Exported symbolic constants/macros
==============================================================================*/
#define _PROCESS_EXIT_FLAG(tid) (1 << (tid))

/* exit flag of each thread is a bit of FreeRTOS event group (24 usable bits) */
#if __OS_PROCESS_MAX_THREADS__ > 24
#error "__OS_PROCESS_MAX_THREADS__ cannot be greater than 24."
#endif

/*
 * Threads of kernel process (drivers, kworker): no exit flags (threads are
 * never joined), limit is set by thread ID (UINT8_MAX is not valid ID).
 */
#define _PROCESS_KERNEL_MAX_THREADS 255

/* number of thread slots in one block of thread table */
#define _PROCESS_TASK_CHUNK 8

/** Exit status of killed process (POSIX shell: 128 + SIGKILL), the same as PROCESS_STATUS_KILLED in libc. */
#define _PROCESS_STATUS_KILLED 137

/* file mode creation mask of the first process */
#define _PROCESS_DEFAULT_UMASK 0022

/* program flags (_program_entry_t::flags) */
#define _PROGRAM_FLAG_PRIVILEGED (1 << 0) //!< program runs as root (effective IDs 0), e.g. sudo

/*==============================================================================
  Exported types, enums definitions
==============================================================================*/
/** KERNELSPACE: process descriptor */
typedef struct _process _process_t;

/** KERNELSPACE: thread descriptor */
typedef struct _thread _thread_t;

typedef struct {
        const char *name;           //!< program name
        const size_t *globals_size; //!< size of program global variables
        const size_t *stack_size;   //!< stack size of main thread [B]
        const char ***pref_ram;     //!< preffered application RAM
        const uint32_t *flags;      //!< program flags (_PROGRAM_FLAG_*)
        process_func_t main;        //!< program main function
        int16_t stack_percent;      //!< change of stack size of all threads [%] (0: no change)
        int16_t stack_offset;       //!< change of stack size of all threads [B] (0: no change)
} _program_entry_t;

typedef struct {
        const uint32_t magic;
        const uint32_t number_of_programs;
        const void *data_init_start;
        void *data_start;
        const uint32_t data_size;
        void *bss_start;
        const uint32_t bss_size;
        const _program_entry_t program_entry[];
} _program_table_desc_t;

typedef struct dchain {
        struct dchain *next;
        res_header_t *resource[16];
} dchain_t;

typedef struct {
        task_t *task;                     //!< task
        u32_t timecnt[_CPUCTL_CORE_NUM];  //!< counter used to calculate CPU load
        int status;                       //!< thread exit status
        int errnov;                       //!< thread error number
        u16_t CPU_load[_CPUCTL_CORE_NUM]; //!< CPU load
        u16_t syscalls_per_sec;           //!< syscalls/s
        u16_t syscalls_ctr;               //!< syscall counter
        u16_t stack_depth;                //!< stack depth [levels] (with space for context and kernel)
        bool kernelspace;                 //!< execution in kernel space
        tid_t id;                         //!< thread id
        u8_t curr_syscall;                //!< current syscall
        bool running;                     //!< thread is running
        bool kill;                        //!< thread kill requested
        bool detached;                    //!< thread is released at exit (cannot be joined)
        bool zombie;                      //!< finished thread, slot is reserved until join
        void *start_args;                 //!< task arguments (released by task or with not started task)
#if __OS_ENABLE_PERMISSIONS__ == _YES_
        uid_t uid;  //!< effective user ID of thread (access checks)
        gid_t gid;  //!< effective group ID of thread (access checks)
        uid_t ruid; //!< real user ID of thread (user that started the process)
        gid_t rgid; //!< real group ID of thread
#endif
} task_data_t;

/*
 * Block of thread table. Data of thread is allocated at first use of its slot
 * and released with process, blocks are added when needed and never moved,
 * so pointers to thread data stay valid (also in context switch hooks).
 */
typedef struct task_chunk {
        struct task_chunk *next;                //!< next block (slots _PROCESS_TASK_CHUNK..)
        task_data_t *task[_PROCESS_TASK_CHUNK]; //!< data of threads (NULL: slot not used yet)
} task_chunk_t;

struct _process {
        res_header_t header;                              //!< resource header
        kflag_t *event;                                   //!< events for exit indicator
        dchain_t desctab;                                 //!< objects accessible by descriptor
        void *globals;                                    //!< address to process's global variables
        void *app_ctx;                                    //!< application context
        res_header_t *res_list;                           //!< list of used resources
        u32_t res_list_size;                              //!< size of resources list
        char *cwd;                                        //!< current working path
        const _program_entry_t *pdata;                    //!< program data
        char **argv;                                      //!< program arguments
        u16_t argc;                                       //!< number of arguments
        pid_t pid;                                        //!< process ID
        pid_t ppid;                                       //!< parent process ID (0: no parent)
        u8_t flag;                                        //!< control flags
        u8_t curr_task;                                   //!< current working task (thread)
        task_t *exit_task;                                //!< task that exited process (destroyed with zombie)
        ksem_t *child_sem;                                //!< finished child indicator (wait for any child)
        volatile bool terminate_requested;                //!< process is asked to finish
#if __OS_ENABLE_PERMISSIONS__ == _YES_
        u16_t umask; //!< file mode creation mask
#endif
        u8_t max_threads;      //!< maximal number of threads
        task_data_t main_task; //!< data of main thread (thread 0)
        task_chunk_t tasks;    //!< table of threads (first block)
};

typedef struct appset_table {
        const _program_table_desc_t *table;
        struct appset_table *next;
} appset_table_t;

typedef struct {
        u32_t CPU_time_accounted;     //!< CPU time already added to tasks
        u32_t CPU_time_second;        //!< CPU time at the start of the current second
        u32_t idle_time;              //!< time of idle task in the current second
        _avg_CPU_load_t avg_CPU_load; //!< avg1sec: 1% = 10, others: 1% = 10 << 16
        u16_t avg_seconds;            //!< number of measured seconds (limited to the longest average)
} CPU_load_t;

/*==============================================================================
  Exported object declarations
==============================================================================*/
#if _CPUCTL_CORE_NUM == 1
extern void *_global;
extern int _errno;
extern void *_app_ctx;
#endif
extern u32_t CPU_time;

/*==============================================================================
  Exported function prototypes
==============================================================================*/
extern void _process_init(void);
extern void _process_clean_up_killed_processes(void);
extern int _process_create(const char *, const _process_attr_t *, pid_t *);
#if __OS_ENABLE_PERMISSIONS__ == _YES_
extern void _process_get_credentials(uid_t *, gid_t *);
extern void _process_get_real_credentials(uid_t *, gid_t *);
extern int _process_set_credentials(const uid_t *, const gid_t *, bool);
extern mode_t _process_umask(const mode_t *);
extern int _process_get_owner(pid_t, uid_t *);
#endif
extern int _process_kill(pid_t);
extern int _process_kill_timeout(pid_t, u32_t);
extern void _process_suicide(void);
extern void _process_remove_zombie(_process_t *, int *);
extern int _process_wait_child(_process_t *, pid_t *, int *, u32_t);
extern int _process_terminate(pid_t);
extern void _process_exit(_process_t *, int);
extern void _process_abort(_process_t *);
extern const char *_process_get_CWD(_process_t *);
extern int _process_set_CWD(_process_t *, const char *);
extern int _process_register_resource(_process_t *, res_header_t *);
extern int _process_release_resource(_process_t *, res_header_t *, res_type_t);
extern int _process_descriptor_free(_process_t *, int, res_type_t);
extern int _process_descriptor_allocate(_process_t *, int *, res_header_t *, bool);
extern int _process_descriptor_get_resource(_process_t *, int, res_type_t, res_header_t **);
extern const char *_process_get_name(_process_t *);
extern size_t _process_get_count(void);
extern _process_t *_process_get_active(void);
extern int _process_get_pid(_process_t *, pid_t *);
extern int _process_get_event_flags(_process_t *, kflag_t **);
extern int _process_get_priority(pid_t, int *);
extern int _process_get_container(pid_t, _process_t **);
extern int _process_get_stat_seek(size_t, _process_stat_t *);
extern int _process_get_stat_pid(pid_t, _process_stat_t *);
extern int _process_get_pid_cmdline(pid_t pid, char *buf, size_t buf_len);
extern tid_t _process_get_active_thread(_process_t *, bool);
extern pid_t _process_get_active_process_pid(void);
extern bool _process_is_kill_requested(void);
extern u8_t _process_get_max_threads(_process_t *);
extern int _process_thread_kill(_process_t *, tid_t);
extern task_t *_process_thread_get_task(_process_t *, tid_t);
extern int _process_thread_get_stat(pid_t, tid_t, _thread_stat_t *);
extern int _process_thread_pin_to_core(pid_t, tid_t, u32_t);
extern int _process_get_current_core(u8_t *);
extern int _process_thread_exit(int);
extern int _process_thread_join(_process_t *, tid_t, int *, u32_t);
extern bool _process_is_consistent(bool);
extern void _process_get_syscall_context(_process_t **, tid_t *);
extern void _process_set_errno(int err);
extern void _process_get_runtime_context(void ***global, void ***app_ctx, int **errnov);
extern void _process_enter_kernelspace(_process_t *, tid_t, u8_t);
extern void _process_exit_kernelspace(_process_t *, tid_t);
extern bool _process_is_kernelspace(_process_t *, tid_t, bool);
extern u8_t _process_get_curr_syscall(_process_t *, tid_t, bool);
extern void _task_switched_in(void *, void *, void *);
extern void _task_switched_out(void *, void *, void *);
extern void _calculate_CPU_load_from_IRQ(void);
extern int _get_average_CPU_load(_avg_CPU_load_t *);
extern void _task_get_process_container(task_t *, _process_t **, tid_t *);
extern void _task_get_process_container_unprotected(task_t *, _process_t **);
extern int _process_thread_create(_process_t *, thread_func_t, const _thread_attr_t *, void *, tid_t *);
extern const appset_table_t *_process_get_appset_table(void);
extern int _process_appset_attach(const _program_table_desc_t *);
extern int _process_appset_detach(const _program_table_desc_t *);

/*==============================================================================
  Exported inline functions
==============================================================================*/
//==============================================================================
/**
 * @brief  Function returns data of thread. Thread table can be read without
 *         process mutex (also in interrupts), blocks of table are not moved.
 *
 * @param  proc         process
 * @param  tid          thread ID
 *
 * @return Data of thread, NULL if slot was never used.
 */
//==============================================================================
static inline task_data_t *_process_task_data(_process_t *proc, tid_t tid)
{
        if (tid >= proc->max_threads) {
                return NULL;
        }

        task_chunk_t *chunk = &proc->tasks;

        while (tid >= _PROCESS_TASK_CHUNK) {
                chunk = __atomic_load_n(&chunk->next, __ATOMIC_ACQUIRE);
                if (chunk == NULL) {
                        return NULL;
                }

                tid -= _PROCESS_TASK_CHUNK;
        }

        return __atomic_load_n(&chunk->task[tid], __ATOMIC_ACQUIRE);
}

//==============================================================================
/**
 * @brief  Function returns task of thread.
 *
 * @param  proc         process
 * @param  tid          thread ID
 *
 * @return Task of thread, NULL if thread does not exist.
 */
//==============================================================================
static inline task_t *_process_task(_process_t *proc, tid_t tid)
{
        task_data_t *td = _process_task_data(proc, tid);
        return td ? td->task : NULL;
}

#ifdef __cplusplus
}
#endif

#endif /* _PROCESS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
