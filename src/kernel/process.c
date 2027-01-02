/*==============================================================================
@file    process.c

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

#pragma GCC optimize("O3")

/*==============================================================================
  Include files
==============================================================================*/
#include "kernel/process.h"
#include "fs/vfs.h"
#include "kernel/khooks.h"
#include "kernel/kpanic.h"
#include "kernel/kwrapper.h"
#include "kernel/kworker.h"
#include "kernel/printk.h"
#include "kernel/sysfunc.h"
#include "lib/cast.h"
#include "lib/llist.h"
#include "lib/misc.h"
#include "mm/shm.h"
#include "net/netm.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
// critical section - mutex wait must set to max possible
#define ATOMIC(_mtx)                                                                                              \
        for (int __ = 0; __ == 0;)                                                                                \
                for (int _e = _mutex_lock(_mtx, _WAIT_FOREVER_MS); _e == 0 && __ == 0; _mutex_unlock(_mtx), __++) \
                        for (bool ___ = true; ___; ___ = false)

#define foreach_resource(_v, _l) for (res_header_t *_v = _l; _v; _v = _v->next)

#define foreach_process(_v, _l) for (_process_t *_v = _l; _v; _v = cast(_process_t *, _v->header.next))

#define NO_SYSCALL UINT8_MAX

#define SHEBANGLEN 64

#define APPSET_TABLE_MAGIC 0x34565341

/*
 * Programs started from files of file system (appsetfs): command in path form and program search
 * in directories of __OS_PROGRAM_PATH__ (file returns program entry by IOCTL_VFS__GET_PROGRAM).
 */
#if (__ENABLE_APPSETFS__ == _YES_)
#define PROGRAM_FILES 1
#endif

#if (__OS_SYSTEM_SHEBANG_ENABLE__ > 0) || defined(PROGRAM_FILES)
#define CMD_PATHS 1
#endif

#define is_proc_valid(proc) \
        (_mm_is_object_in_heap(proc) && (proc->header.self == proc) && (proc->header.type == RES_TYPE_PROCESS))

#define is_tid_in_range(proc, tid) (tid < (proc)->max_threads)

/* thread data of existing thread (slot was used) */
#define TD(proc, tid) _process_task_data(proc, tid)

/*
 * Check without heap range search, only for process container read from storage
 * of the calling task (not for pointers received from outside).
 */
#define is_own_proc_valid(proc) \
        ((proc) && ((proc)->header.self == (proc)) && ((proc)->header.type == RES_TYPE_PROCESS))

#define PROC_FLAG_DETACHED (1 << 0)
#define PROC_FLAG_KWORKER  (1 << 1)
#define PROC_FLAG_KILL     (1 << 2)

#define PID_MIN 1
#define PID_MAX 999

/*
 * Descriptor: bits 0..14 index in descriptor table (node * 16 + slot), bit 15
 * shared descriptor, bits 16..30 tag: process tag (descriptor of other process
 * is rejected) or generation of shared descriptor (descriptor of closed object
 * is rejected when slot is used again). Descriptors 0, 1, 2 (stdin, stdout,
 * stderr) are accepted without tag.
 */
#define SHARED_DESCRIPTOR (1 << 15)
#define DESC_INDEX_MASK   0x7FFF
#define DESC_TAG_SHIFT    16
#define DESC_TAG_MASK     0x7FFF
#define DESC_STDIO_COUNT  3

/*==============================================================================
  Local types, enums definitions
==============================================================================*/
typedef struct _prog_data pdata_t;

/* chain of shared descriptor table: tags of descriptors (generation) */
typedef struct {
        dchain_t chain; // must be the first
        u16_t tag[16];
} shared_dchain_t;

typedef struct {
        void *func;
        void (*at_init)(void *);
        void *at_init_ctx;
        void (*at_exit)(void);
        struct _process *proc;
        task_data_t *task_data;
        void *arg;
} task_args_t;

enum {
        STORAGE_IDX_PROC,
        STORAGE_IDX_TASK_DATA,
};

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void process_code(void *mainfn);
static void thread_code(void *args);
static bool suspend_if_out_of_syscall(_process_t *proc, tid_t tid);
static void get_process_container(task_t *taskhdl, _process_t **proc, tid_t *tid);
static void clean_up_killed_processes(void);
static void thread_finish(_process_t *proc, tid_t tid);
static void release_start_args(task_data_t *task_data, bool lock);
static void process_destroy_all_resources(_process_t *proc);
static int resource_destroy(res_header_t *resource);
#if __OS_APPSET_MODE__ != 2
static size_t argument_parse(const char **str, char *dst);
#endif
static int argtab_create(const char *str, u16_t *argc, char **argv[]);
static void argtab_destroy(char **argv);
static int find_program(const char *name, const _program_entry_t **prog);
static int allocate_process_globals(_process_t *proc, size_t app_ctx_size, const _program_entry_t *usrprog);
static _process_t *get_active_process(void);
static int process_apply_attributes(_process_t *proc, const _process_attr_t *attr);
static void process_get_stat(_process_t *proc, _process_stat_t *stat);
static bool process_move_list(_process_t *proc, _process_t **list_from, _process_t **list_to);
static void process_remove_from_list(_process_t *proc, _process_t **list);
static bool process_release(_process_t *proc, task_t *exit_task);
static void process_orphan_children(_process_t *parent);
static int get_pid(pid_t *pid);
static void destroy_all_tasks(_process_t *proc, bool with_zero);
static int task_data_alloc(_process_t *proc, tid_t tid, task_data_t **td);
static void process_free(_process_t *proc);

static bool is_appset_table_valid(const _program_table_desc_t *table);
static bool is_program_entry_known(const _program_entry_t *entry);
static size_t get_stack_size(const _program_entry_t *entry, size_t stack_size);
static int file_ioctl(kfile_t *file, int request, ...);

#if defined(CMD_PATHS)
static bool is_cmd_path(const char *cmd);
#endif

#if __OS_SYSTEM_SHEBANG_ENABLE__ > 0
static int analyze_shebang(_process_t *proc, const char *cmd, char **cmdarg);
#endif

#if defined(PROGRAM_FILES)
static int open_program_path(_process_t *proc, const char *filename, kfile_t **file);
static int open_program_file(_process_t *proc, const char *cmd, kfile_t **file);
static int find_program_in_path(_process_t *proc, const char *name, kfile_t **file);
#endif

/*==============================================================================
  Local object definitions
==============================================================================*/
static pid_t PID_cnt;
static _process_t *active_process_list;
static _process_t *terminate_process_list;
static _process_t *destroy_process_list;
static _process_t *release_process_list;
static _process_t *zombie_process_list;
static _process_t *active_process[_CPUCTL_CORE_NUM];
static kmtx_t *process_mtx;
static shared_dchain_t shared_desctab;
static u16_t shared_desc_tag;
static appset_table_t appset_base;

/* CPU load calculation */
static CPU_load_t CPU_load[_CPUCTL_CORE_NUM];

/*==============================================================================
  Exported object definitions
==============================================================================*/
#if _CPUCTL_CORE_NUM == 1
/* error number */
int _errno = ESUCC;

/* global variables */
void *_global = NULL;

/* Application context */
void *_app_ctx = NULL;
#endif

/* CPU time (modulo 2^32), common for all cores (changed by tick and context switch, on SMP under the ISR lock) */
u32_t CPU_time;

/*==============================================================================
  External object definitions
==============================================================================*/
extern u32_t _uptime_counter_sec;

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Initialize process module.
 */
//==============================================================================
void _process_init(void)
{
        /*
         * Register main program table
         */
#if defined(ARCH_posix) || (__OS_APPSET_MODE__ > 0)
        /* in the POSIX simulator and when appset is linked with kernel */
        extern const _program_table_desc_t _program_table_desc;
        appset_base.table = &_program_table_desc;
#else
        if (__PROJ_APPSET_TABLE_ADDRESS__ == UINT32_MAX) {
                extern void *__text_end;
                appset_base.table = cast(const _program_table_desc_t *const, &__text_end);
        } else {
                appset_base.table = cast(const _program_table_desc_t *const, __PROJ_APPSET_TABLE_ADDRESS__);
        }
#endif

        appset_table_t *at = &appset_base;

        if (at->table->data_init_start and at->table->data_start and at->table->data_size) {
                memcpy(at->table->data_start, at->table->data_init_start, at->table->data_size);
        }

        if (at->table->bss_start and at->table->bss_size) {
                memset(at->table->bss_start, 0, at->table->bss_size);
        }
}

//==============================================================================
/**
 * @brief  Create a new process
 *
 * @param[in]  cmd      command (name + arguments)
 * @param[in]  attr     process attributes (use NULL for default attributes)
 * @param[out] pid      PID of created process (can be NULL)
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_create(const char *cmd, const _process_attr_t *attr, pid_t *pid)
{
        if (!process_mtx) {
                _assert(_mutex_create(KMTX_TYPE_RECURSIVE, &process_mtx) == ESUCC);
        }

        if (!cmd) {
                return ENOENT;
        }

        if (!attr) {
                return EINVAL;
        }

        char *cmdarg = NULL;
        _process_t *proc = NULL;
        task_args_t *task_args = NULL;
        kfile_t *prog_file = NULL;
        UNUSED_ARG1(prog_file);

        int err = _kzalloc(_MM_KRN, sizeof(_process_t), 0, _cpuctl_fast_mem, 0, 0, cast(void **, &proc));
        if (err) {
                return err;
        }

        proc->header.self = proc;
        proc->header.type = RES_TYPE_PROCESS;
        proc->max_threads = __OS_PROCESS_MAX_THREADS__;
        proc->tasks.task[0] = &proc->main_task;

        err = process_apply_attributes(proc, attr);
        if (err) {
                goto finish;
        }

#if defined(CMD_PATHS)
        u8_t level = 8;
        const char *c = cmd;
        while (c && level-- && is_cmd_path(c)) {

#if defined(PROGRAM_FILES)
                /*
                 * NOTE: file with program (appsetfs) stays open until the process
                 *       is created, so the file system cannot be unmounted before
                 *       (the program is protected by the appset table later).
                 */
                if (open_program_file(proc, c, &prog_file) == ESUCC) {
                        break;
                }
#endif

#if __OS_SYSTEM_SHEBANG_ENABLE__ > 0
                char *next = NULL;
                err = analyze_shebang(proc, c, &next);
                if (err) {
                        goto finish;
                }

                if (next == NULL) {
                        // no shebang: current command is the final one
                        break;
                }

                if (cmdarg) {
                        _kfree(_MM_KRN, cast(void **, &cmdarg));
                }

                cmdarg = next;
                c = cmdarg;
#else
                break;
#endif
        }
#endif

#if __OS_APPSET_MODE__ == 2
        /* mini mode: argv[0] is the name of the program (kworker or the application) */
        err = find_program(cmd, &proc->pdata);
        if (err) {
                goto finish;
        }

        err = argtab_create(proc->pdata->name, &proc->argc, &proc->argv);
#else
        err = argtab_create(cmdarg ? cmdarg : cmd, &proc->argc, &proc->argv);
#endif
        if (err) {
                goto finish;
        }

        if (cmdarg) {
                _kfree(_MM_KRN, cast(void **, &cmdarg));
        }

        if (not proc->pdata) {
                err = find_program(proc->argv[0], &proc->pdata);
#if defined(PROGRAM_FILES)
                if (err == ENOENT) {
                        err = find_program_in_path(proc, proc->argv[0], &prog_file);
                }
#endif
                if (err) {
                        goto finish;
                }
        }

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        /* privileged program (e.g. sudo): effective IDs of root, real IDs of creator */
        if (proc->pdata->flags and (*proc->pdata->flags & _PROGRAM_FLAG_PRIVILEGED)) {
                proc->main_task.uid = 0;
                proc->main_task.gid = 0;
        }
#endif

        err = allocate_process_globals(proc, attr->app_ctx_size, proc->pdata);
        if (err) {
                goto finish;
        }

        err = get_pid(&proc->pid);
        if (err) {
                goto finish;
        }

        /*
         * NOTE: process created by the other process has a parent. Only parent
         *       waits for the process, so orphans are not left in the zombie list.
         */
        if (_task_get_handle()) {
                _process_t *parent = _task_get_storage_pointer(_task_get_handle(), STORAGE_IDX_PROC);
                if (is_proc_valid(parent)) {
                        proc->ppid = parent->pid;
                }
        }

        if (proc->pdata->main != _kworker_process) {
                err = _flag_create(&proc->event);
                if (err) {
                        goto finish;
                }
        } else {
                proc->flag |= PROC_FLAG_KWORKER;
                proc->max_threads = _PROCESS_KERNEL_MAX_THREADS;
        }

        err = _kzalloc(_MM_KRN, sizeof(*task_args), 0, _cpuctl_fast_mem, 0, 0, cast(void **, &task_args));
        if (err) {
                goto finish;
        }

        ATOMIC (process_mtx) {
                size_t stack_size = get_stack_size(proc->pdata, *proc->pdata->stack_size);

                proc->main_task.stack_depth = _task_stack_depth(stack_size);
                proc->main_task.kernelspace = (proc->flag & PROC_FLAG_KWORKER);
                proc->main_task.id = 0;
                proc->main_task.syscalls_per_sec = 0;
                proc->main_task.curr_syscall = NO_SYSCALL;
                proc->main_task.kill = false;

                task_args->func = proc->pdata->main;
                task_args->proc = proc;
                task_args->task_data = &proc->main_task;
                task_args->at_init = attr->at_init;
                task_args->at_init_ctx = attr->at_init_ctx;
                task_args->at_exit = attr->at_exit;

                proc->main_task.start_args = task_args;

                err = _task_create(process_code, proc->pdata->name, stack_size, task_args, &proc->main_task.task);
                if (!err) {
                        if (attr) {
                                i16_t priority = min(attr->priority, _PRIORITY_HIGHEST);
                                _task_set_priority(proc->main_task.task, priority);
                        }

                        if (pid) {
                                *pid = proc->pid;
                        }

                        if (active_process_list == NULL) {
                                active_process_list = proc;

                        } else {
                                proc->header.next = cast(res_header_t *, active_process_list);
                                active_process_list = proc;
                        }
                } else {
                        proc->main_task.start_args = NULL;
                }
        }

finish:
        if (err) {
                if (task_args) {
                        _kfree(_MM_KRN, cast(void **, &task_args));
                }

                if (cmdarg) {
                        _kfree(_MM_KRN, cast(void **, &cmdarg));
                }

                if (proc) {
                        process_destroy_all_resources(proc);
                        proc->header.self = NULL;
                        proc->header.type = RES_TYPE_UNKNOWN;
                        process_free(proc);
                }
        }

#if defined(PROGRAM_FILES)
        if (prog_file) {
                _vfs_fclose(prog_file);
        }
#endif

        return err;
}

//==============================================================================
/**
 * Function clean up killed processes. If process has parent then is moved to
 * the zombie list. Only parent can remove zombie process.
 */
//==============================================================================
static __attribute__((noinline)) void clean_up_killed_processes(void)
{
        if (terminate_process_list) {

                int err = _mutex_lock(process_mtx, 5000);
                if (not err) {
                        task_t *self = _task_get_handle();

                        foreach_process (proc, terminate_process_list) {

                                bool running = false;

                                u8_t threads = proc->max_threads;

                                /*
                                 * NOTE: thread state is protected by process mutex
                                 *       (also changed at kernel space boundary).
                                 *       Scheduler lock is not used, because it
                                 *       does not stop the other CPU core.
                                 */
                                for (u8_t tid = 0; (tid < threads) and not running; tid++) {
                                        task_data_t *td = TD(proc, tid);
                                        if (not td or not td->task) {
                                                continue;
                                        }

                                        /*
                                         * NOTE: the calling thread belongs to the killed
                                         *       process (clean up is called on syscall
                                         *       entry). It cannot be suspended or destroyed
                                         *       here, it parks itself at kernel space
                                         *       entry. Process is destroyed later.
                                         */
                                        if (td->task == self) {
                                                running = true;
                                                break;
                                        }

                                        /*
                                         * NOTE: not running thread is already parked
                                         *       (suspended at kernel space boundary).
                                         */
                                        if (not td->running) {
                                                continue;
                                        }

                                        if (not suspend_if_out_of_syscall(proc, tid)) {
                                                running = true;
                                        }
                                }

                                if (not running) {
                                        _printk("PID %u: terminated.", proc->pid);

                                        process_move_list(proc, &terminate_process_list, &destroy_process_list);

                                        // resources are released by kworker
                                        _kworker_wake();
                                }
                        }

                        _mutex_unlock(process_mtx);

                } else {
                        /*
                         * NOTE: process mutex is busy (e.g. other clean up is in
                         *       progress). Clean up is retried at next syscall.
                         */
                }
        }

        /*
         * NOTE: resources (files, dirs, sockets, ...) of killed processes are
         *       released only by kworker and without process mutex. Closing
         *       of a file can block for a long time (e.g. file system mutex or
         *       slow device). If it was done in a syscall of other process,
         *       then that process would be blocked (e.g. top or shell), and if
         *       it was done with process mutex locked then the whole system
         *       would be blocked.
         */
        if (destroy_process_list) {
                _process_t *self_proc = NULL;
                _task_get_process_container_unprotected(_THIS_TASK, &self_proc);

                if (self_proc and (self_proc->flag & PROC_FLAG_KWORKER)) {
                        while (destroy_process_list) {
                                _process_t *proc = NULL;

                                if (_mutex_lock(process_mtx, 5000) != ESUCC) {
                                        // process mutex is busy, clean up is retried later
                                        break;
                                }

                                proc = destroy_process_list;
                                if (proc) {
                                        process_move_list(proc, &destroy_process_list, &release_process_list);
                                }

                                _mutex_unlock(process_mtx);

                                if (proc) {
                                        process_release(proc, NULL);
                                }
                        }
                }
        }
}

//==============================================================================
/**
 * Function clean up killed processes if there are any. Called at each syscall,
 * so the check is done without stack frame of the clean up function.
 */
//==============================================================================
void _process_clean_up_killed_processes(void)
{
        if (terminate_process_list or destroy_process_list) {
                clean_up_killed_processes();
        }
}

//==============================================================================
/**
 * Kill selected process. Kill moves process to the process destroy list. There
 * are releases resources used by process.
 *
 * @param  pid          process ID
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_kill(pid_t pid)
{
        int err = _process_kill_timeout(pid, _WAIT_FOREVER_MS);
        return (err == ESUCC) ? ESUCC : ESRCH;
}

//==============================================================================
/**
 * Kill selected process with process list lock timeout. Kill moves process to
 * the process destroy list. There are releases resources used by process.
 *
 * @param  pid          process ID
 * @param  timeout_ms   process list lock timeout
 *
 * @return One of errno value (ETIME if process list cannot be locked in time).
 */
//==============================================================================
int _process_kill_timeout(pid_t pid, u32_t timeout_ms)
{
        int err = _mutex_lock(process_mtx, timeout_ms);
        if (err) {
                return err;
        }

        err = ESRCH;

        foreach_process (proc, active_process_list) {

                if (proc->pid == pid) {
                        /*
                         * NOTE: process that finishes by itself (exit flag is
                         *       already set) keeps its own exit status.
                         */
                        if (not(proc->flag & PROC_FLAG_KILL)) {
                                proc->main_task.status = _PROCESS_STATUS_KILLED;
                        }

                        proc->flag |= PROC_FLAG_KILL;

                        process_move_list(proc, &active_process_list, &terminate_process_list);
                        err = ESUCC;
                        break;
                }
        }

        if (err) {
                /*
                 * NOTE: kill of process that is finished already (e.g. zombie
                 *       that was not waited for yet) has no effect (as in POSIX).
                 */
                _process_t *const lists[] = {
                        terminate_process_list,
                        destroy_process_list,
                        release_process_list,
                        zombie_process_list,
                };

                for (size_t l = 0; (l < ARRAY_SIZE(lists)) and err; l++) {
                        foreach_process (proc, lists[l]) {
                                if (proc->pid == pid) {
                                        err = ESUCC;
                                        break;
                                }
                        }
                }
        }

        _mutex_unlock(process_mtx);

        if (not err) {
                // kworker finishes and releases killed process
                _kworker_wake();
        }

        return err;
}

//==============================================================================
/**
 * Kill selected process. Kill moves process to the process destroy list. There
 * are releases resources used by process.
 *
 * @param  pid          process ID
 *
 * @return One of errno value.
 */
//==============================================================================
void _process_suicide(void)
{
        _process_t *proc;
        _task_get_process_container(_THIS_TASK, &proc, NULL);

        ATOMIC (process_mtx) {

                proc->flag |= PROC_FLAG_KILL;

                process_move_list(proc, &active_process_list, &terminate_process_list);
        }

        // kworker finishes and releases killed process
        _kworker_wake();
}

//==============================================================================
/**
 * @brief  Function return information of kill process request.
 *
 * @return True: kill requested, false: kill not requsted.
 */
//==============================================================================
bool _process_is_kill_requested(void)
{
        task_t *self = _task_get_handle();
        _process_t *proc = _task_get_storage_pointer(self, STORAGE_IDX_PROC);
        task_data_t *task_data = _task_get_storage_pointer(self, STORAGE_IDX_TASK_DATA);

        /*
         * NOTE: task without process (e.g. kernel helper task) is never killed,
         *       otherwise its waits would be canceled.
         */
        if (not proc) {
                return false;
        }

        return (proc->flag & PROC_FLAG_KILL) or (task_data and task_data->kill);
}

//==============================================================================
/**
 * Function remove zombie process.
 *
 * @param  proc         zombie process object
 * @param  status       program status
 */
//==============================================================================
void _process_remove_zombie(_process_t *proc, int *status)
{
        _assert(is_proc_valid(proc));

        ATOMIC (process_mtx) {
                _process_t *prev = NULL;
                foreach_process (p, zombie_process_list) {
                        if (p == proc) {

                                if (prev) {
                                        prev->header.next = proc->header.next;
                                } else {
                                        zombie_process_list = cast(_process_t *, proc->header.next);
                                }

                                if (status) {
                                        *status = proc->main_task.status;
                                }

                                /*
                                 * NOTE: exit task is suspended or suspends
                                 *       itself after process mutex is unlocked
                                 *       (it does not use any resources).
                                 */
                                if (proc->exit_task) {
                                        _task_destroy(proc->exit_task);
                                        proc->exit_task = NULL;
                                }

                                _flag_destroy(proc->event);
                                process_free(proc);

                                break;
                        } else {
                                prev = p;
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Function waits for any child process of selected process. Finished
 *         child is removed from the zombie list (the same as by wait for
 *         selected process). Detached children cannot be waited for.
 *
 * @param  parent       parent process
 * @param  pid          PID of finished child
 * @param  status       exit status of finished child (can be NULL)
 * @param  timeout_ms   timeout, 0: only check
 *
 * @return One of errno value (ESRCH: no child to wait for, ETIME: timeout).
 */
//==============================================================================
int _process_wait_child(_process_t *parent, pid_t *pid, int *status, u32_t timeout_ms)
{
        if (not is_proc_valid(parent) or not pid) {
                return EINVAL;
        }

        int err = _mutex_lock(process_mtx, _WAIT_FOREVER_MS);
        if (err) {
                return err;
        }

        // semaphore is created only for processes that use this function
        if (not parent->child_sem) {
                err = _semaphore_create(1, 0, &parent->child_sem);
        }

        _mutex_unlock(process_mtx);

        u32_t start = _kernel_get_uptime_ms();

        while (not err) {
                bool found = false;
                bool has_child = false;

                err = _mutex_lock(process_mtx, _WAIT_FOREVER_MS);
                if (err) {
                        break;
                }

                foreach_process (proc, zombie_process_list) {
                        if (proc->ppid == parent->pid) {
                                *pid = proc->pid;
                                _process_remove_zombie(proc, status);
                                found = true;
                                break;
                        }
                }

                _process_t *const lists[] = {
                        active_process_list,
                        terminate_process_list,
                        destroy_process_list,
                        release_process_list,
                        zombie_process_list,
                };

                for (size_t l = 0; (l < ARRAY_SIZE(lists)) and not has_child; l++) {
                        foreach_process (proc, lists[l]) {
                                if ((proc->ppid == parent->pid) and not(proc->flag & PROC_FLAG_DETACHED)) {
                                        has_child = true;
                                        break;
                                }
                        }
                }

                _mutex_unlock(process_mtx);

                if (found) {
                        // wake other waiting thread if there are more finished children
                        _semaphore_signal(parent->child_sem);
                        break;
                }

                if (not has_child) {
                        err = ESRCH;
                        break;
                }

                u32_t wait = _WAIT_FOREVER_MS;
                if (timeout_ms < _WAIT_FOREVER_MS) {
                        u32_t elapsed = cast(u32_t, _kernel_get_uptime_ms()) - start;
                        if (elapsed >= timeout_ms) {
                                err = ETIME;
                                break;
                        }

                        wait = timeout_ms - elapsed;
                }

                err = _semaphore_wait(parent->child_sem, wait);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function asks selected process to finish. Process is not stopped by
 *         the kernel: program checks the request and finishes by itself.
 *
 * @param  pid          process ID
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_terminate(pid_t pid)
{
        int err = _mutex_lock(process_mtx, _WAIT_FOREVER_MS);
        if (err) {
                return err;
        }

        err = ESRCH;

        foreach_process (proc, active_process_list) {
                if (proc->pid == pid) {
                        if (proc->flag & PROC_FLAG_KWORKER) {
                                err = EPERM;
                        } else {
                                proc->terminate_requested = true;
                                err = ESUCC;
                        }
                        break;
                }
        }

        if (err == ESRCH) {
                // the same as kill: finished (not waited yet) process is accepted
                _process_t *const lists[] = {
                        terminate_process_list,
                        destroy_process_list,
                        release_process_list,
                        zombie_process_list,
                };

                for (size_t l = 0; (l < ARRAY_SIZE(lists)) and err; l++) {
                        foreach_process (proc, lists[l]) {
                                if (proc->pid == pid) {
                                        err = ESUCC;
                                        break;
                                }
                        }
                }
        }

        _mutex_unlock(process_mtx);

        return err;
}

//==============================================================================
/**
 * Function exit from process execution. Is called when main() function execute
 * return function or if user call exit() function.
 *
 * @param  proc         process container
 * @param  status       status (exit code)
 */
//==============================================================================
void _process_exit(_process_t *proc, int status)
{
#if __OS_APPSET_MODE__ == 2
        /*
         * Mini mode: the system does nothing without the application, so exit
         * of the application (return from main(), exit(), abort()) restarts
         * system. Data of file systems is synchronized before.
         */
        if (is_proc_valid(proc) and not(proc->flag & PROC_FLAG_KWORKER)) {
                UNUSED_ARG1(status);
                _vfs_sync();
                _cpuctl_restart_system();
        }
#endif

        if (is_proc_valid(proc)) {
                proc->flag |= PROC_FLAG_KILL;

                _task_set_priority(_THIS_TASK, _PRIORITY_NORMAL);

                bool running = false;
                u8_t threads = proc->max_threads;

                /*
                 * NOTE: own thread is found by task handle, because curr_task
                 *       is the last switched in thread of the process and it
                 *       can be other thread (e.g. running on other CPU core).
                 */
                bool release = false;
                tid_t self_tid = proc->curr_task;
                task_t *self = _task_get_handle();
                for (tid_t tid = 0; tid < threads; tid++) {
                        if (_process_task(proc, tid) == self) {
                                self_tid = tid;
                                break;
                        }
                }

                do {
                        running = false;

                        /*
                         * NOTE: process mutex protects thread list. Thread state
                         *       at kernel space boundary is changed in critical
                         *       section, see suspend_if_out_of_syscall().
                         */
                        if (_mutex_lock(process_mtx, _WAIT_FOREVER_MS) != ESUCC) {
                                running = true;
                                _sleep_ms(10);
                                continue;
                        }

                        for (u8_t tid = 0; (tid < threads) and not running; tid++) {
                                if (self_tid == tid) {
                                        continue;
                                }

                                task_data_t *td = TD(proc, tid);
                                if (not td or not td->task) {
                                        continue;
                                }

                                /*
                                 * NOTE: not running thread is already parked
                                 *       (suspended at kernel space boundary).
                                 */
                                if (not td->running) {
                                        continue;
                                }

                                if (not suspend_if_out_of_syscall(proc, tid)) {
                                        running = true;
                                }
                        }

                        _mutex_unlock(process_mtx);

                        if (running) {
                                _sleep_ms(100);
                        }

                } while (running);

                proc->main_task.status = status;

                /* default (blocking) mode of stdin, stdout and stderr */
                for (int fd = 0; fd < 3; fd++) {
                        kfile_t *file = cast(kfile_t *, proc->desctab.resource[fd]);
                        if (file and (file->header.type == RES_TYPE_FILE)) {
                                file_ioctl(file, IOCTL_VFS__DEFAULT_RD_MODE);
                                file_ioctl(file, IOCTL_VFS__DEFAULT_WR_MODE);
                        }
                }

                ATOMIC (process_mtx) {
                        for (tid_t tid = 0; tid < threads; tid++) {
                                if (self_tid == tid) {
                                        continue;
                                }

                                task_data_t *td = TD(proc, tid);
                                if (not td) {
                                        continue;
                                }

                                if (td->task) {
                                        _task_destroy(td->task);
                                        td->task = NULL;
                                }

                                release_start_args(td, false);
                        }

                        /*
                         * NOTE: if process was killed in the meantime then it
                         *       is not in the active list and is released by
                         *       clean up function (kworker).
                         */
                        release = process_move_list(proc, &active_process_list, &release_process_list);

                        if (release) {
                                /*
                                 * NOTE: all other threads are destroyed, so the
                                 *       kill flag is cleared. Otherwise the lock of
                                 *       busy objects would be canceled when process
                                 *       resources are released (e.g. file close).
                                 */
                                proc->flag &= ~PROC_FLAG_KILL;
                        }

                        TD(proc, self_tid)->task = NULL;
                }

                /*
                 * NOTE: process resources are released in context of exiting
                 *       thread without process mutex, because closing of
                 *       process files can block for a long time. Exit flag is
                 *       set when process is moved to the zombie list. Detached
                 *       process object is released and must not be accessed
                 *       after this call.
                 */
                if (release) {
                        /*
                         * NOTE: task of process that is not detached is
                         *       destroyed with zombie by waiting process, so
                         *       memory is released immediately (not by idle
                         *       task as for task that destroys itself).
                         */
                        if (process_release(proc, _task_get_handle())) {
                                for (;;) {
                                        _task_suspend(_THIS_TASK);
                                }
                        }
                } else {
                        // process was killed in the meantime, kworker finishes it
                        _kworker_wake();
                }

                _task_exit();
        } else {
                _assert(is_proc_valid(proc));
        }
}

//==============================================================================
/**
 * @brief  The function works almost the same as _process_exit(), but set exit
 *         code to -1 and print on process's terminal suitable message.
 *
 * @param  proc         process container
 */
//==============================================================================
void _process_abort(_process_t *proc)
{
        if (is_proc_valid(proc)) {
                kfile_t *stderr = cast(kfile_t *, proc->desctab.resource[2]);

                static const char *aborted = "*** Aborted ***\n";
                size_t wrcnt;
                _vfs_fwrite(aborted, strlen(aborted), &wrcnt, stderr);

                pid_t pid = 0;
                _process_get_pid(proc, &pid);

                tid_t tid = _process_get_active_thread(proc, false);
                UNUSED_ARG1(tid); // printk() is empty when system messages are disabled

                printk("*** APP ABORT: '%s' [%u:%d:%d,%s] ***", _process_get_name(proc), _cpuctl_get_cpu_id(), pid, tid,
                        "USR");

                _process_exit(proc, -1);
        } else {
                _assert(is_proc_valid(proc));
        }
}

#if __OS_ENABLE_PERMISSIONS__ == _YES_
//==============================================================================
/**
 * @brief  Function returns data of the current thread of process.
 *
 * @return Thread data or NULL (task is not thread of process).
 */
//==============================================================================
static task_data_t *get_current_task_data(void)
{
        task_t *task = _task_get_handle();
        return task ? _task_get_storage_pointer(task, STORAGE_IDX_TASK_DATA) : NULL;
}

//==============================================================================
/**
 * @brief  Function returns effective credentials of the current thread (used by
 *         access checks; tasks that are not threads of process are root).
 *
 * @param  uid          user ID (can be NULL)
 * @param  gid          group ID (can be NULL)
 */
//==============================================================================
void _process_get_credentials(uid_t *uid, gid_t *gid)
{
        task_data_t *task_data = get_current_task_data();

        if (uid) {
                *uid = task_data ? task_data->uid : 0;
        }

        if (gid) {
                *gid = task_data ? task_data->gid : 0;
        }
}

//==============================================================================
/**
 * @brief  Function returns real credentials of the current thread (user that
 *         started the process; differ from effective credentials in programs
 *         with flag _PROGRAM_FLAG_PRIVILEGED).
 *
 * @param  uid          user ID (can be NULL)
 * @param  gid          group ID (can be NULL)
 */
//==============================================================================
void _process_get_real_credentials(uid_t *uid, gid_t *gid)
{
        task_data_t *task_data = get_current_task_data();

        if (uid) {
                *uid = task_data ? task_data->ruid : 0;
        }

        if (gid) {
                *gid = task_data ? task_data->rgid : 0;
        }
}

//==============================================================================
/**
 * @brief  Function sets credentials of thread data (root sets real and
 *         effective IDs).
 *
 * @param  td           thread data
 * @param  root         caller is root
 * @param  uid          new user ID (NULL: not changed)
 * @param  gid          new group ID (NULL: not changed)
 */
//==============================================================================
static void set_task_credentials(task_data_t *td, bool root, const uid_t *uid, const gid_t *gid)
{
        if (gid) {
                td->gid = *gid;
                if (root) {
                        td->rgid = *gid;
                }
        }

        if (uid) {
                td->uid = *uid;
                if (root) {
                        td->ruid = *uid;
                }
        }
}

//==============================================================================
/**
 * @brief  Function sets credentials of the current process (all threads, POSIX
 *         setuid() and setgid()) or of the current thread only: root (effective
 *         user ID 0) sets real and effective IDs to any value, other users set
 *         effective ID to own real or effective ID.
 *
 * @param  uid          new user ID (NULL: not changed)
 * @param  gid          new group ID (NULL: not changed)
 * @param  thread       change only the current thread
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_set_credentials(const uid_t *uid, const gid_t *gid, bool thread)
{
        task_data_t *task_data = get_current_task_data();

        if (!task_data) {
                return ESRCH;
        }

        bool root = (task_data->uid == 0);

        if (!root) {
                if ((uid && (*uid != task_data->uid) && (*uid != task_data->ruid)) ||
                        (gid && (*gid != task_data->gid) && (*gid != task_data->rgid))) {
                        return EPERM;
                }
        }

        _process_t *proc = _task_get_storage_pointer(_task_get_handle(), STORAGE_IDX_PROC);

        if (thread || !is_proc_valid(proc)) {
                set_task_credentials(task_data, root, uid, gid);

        } else {
                ATOMIC (process_mtx) {
                        for (int tid = 0; tid < proc->max_threads; tid++) {
                                task_data_t *td = TD(proc, tid);
                                if (td and td->task) {
                                        set_task_credentials(td, root, uid, gid);
                                }
                        }
                }
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function gets and sets file mode creation mask of the current
 *         process (tasks that are not threads of process: default mask).
 *
 * @param  mask         new mask (NULL: not changed)
 *
 * @return Previous mask.
 */
//==============================================================================
mode_t _process_umask(const mode_t *mask)
{
        mode_t old = _PROCESS_DEFAULT_UMASK;

        task_t *task = _task_get_handle();
        _process_t *proc = task ? _task_get_storage_pointer(task, STORAGE_IDX_PROC) : NULL;

        if (is_proc_valid(proc)) {
                old = proc->umask;

                if (mask) {
                        proc->umask = *mask & (S_IRWXU | S_IRWXG | S_IRWXO);
                }
        }

        return old;
}

//==============================================================================
/**
 * @brief  Function returns owner of process: real user ID of main thread (user
 *         that started the process).
 *
 * @param  pid          process ID
 * @param  uid          user ID
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_get_owner(pid_t pid, uid_t *uid)
{
        int err = ESRCH;

        ATOMIC (process_mtx) {
                _process_t *proc = NULL;
                if (_process_get_container(pid, &proc) == ESUCC) {
                        *uid = proc->main_task.ruid;
                        err = ESUCC;
                }
        }

        return err;
}
#endif

//==============================================================================
/**
 * @brief  Function get CWD path of selected process.
 *
 * @param  proc         process container
 *
 * @return CWD path (always valid).
 */
//==============================================================================
const char *_process_get_CWD(_process_t *proc)
{
        if (is_proc_valid(proc)) {
                return proc->cwd ? proc->cwd : "/";
        } else {
                return "/";
        }
}

//==============================================================================
/**
 * @brief  Function set CWD path of selected process. If NULL passed then
 *         CWD is set to empty string ("").
 *
 * @param  proc         process container
 * @param  CWD          current working directory path (can be NULL)
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_set_CWD(_process_t *proc, const char *CWD)
{
        int err = EINVAL;

        if (is_proc_valid(proc) && CWD && CWD[0] == '/') {
                char *cwd;
                err = _kmalloc(_MM_KRN, strsize(CWD), 0, NULL, 0, 0, cast(void *, &cwd));
                if (!err) {
                        strcpy(cwd, CWD);
                        _vfs_realpath(cwd, SUB_SLASH);

                        if (proc->cwd) {
                                _kfree(_MM_KRN, cast(void *, &proc->cwd));
                        }

                        proc->cwd = cwd;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function return collected statistics of process.
 *
 * @param  seek     process seek (start from 0)
 * @param  stat     process statistics
 *
 * @return One of errno value (ESUCC, EINVAL, ENOENT).
 */
//==============================================================================
int _process_get_stat_seek(size_t seek, _process_stat_t *stat)
{
        int err = EINVAL;

        if (stat) {
                err = ENOENT;

                ATOMIC (process_mtx) {
                        _process_t *proc = NULL;

                        foreach_process (p, active_process_list) {
                                if (seek == 0) {
                                        proc = p;
                                        goto finish;
                                }

                                seek--;
                        }

                        foreach_process (p, terminate_process_list) {
                                if (seek == 0) {
                                        proc = p;
                                        goto finish;
                                }

                                seek--;
                        }

                        foreach_process (p, destroy_process_list) {
                                if (seek == 0) {
                                        proc = p;
                                        goto finish;
                                }

                                seek--;
                        }

                        foreach_process (p, zombie_process_list) {
                                if (seek == 0) {
                                        proc = p;
                                        goto finish;
                                }

                                seek--;
                        }

                finish:
                        if (proc) {
                                process_get_stat(proc, stat);
                                err = ESUCC;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function return collected process statistics.
 *
 * @param  pid      PID
 * @param  stat     process statistics
 *
 * @return One of errno value (ESUCC, EINVAL, ENOENT).
 */
//==============================================================================
int _process_get_stat_pid(pid_t pid, _process_stat_t *stat)
{
        int err = EINVAL;

        if (pid and stat) {
                err = ENOENT;

                ATOMIC (process_mtx) {
                        _process_t *proc = NULL;

                        foreach_process (p, active_process_list) {
                                if (p->pid == pid) {
                                        proc = p;
                                        goto finish;
                                }
                        }

                        foreach_process (p, terminate_process_list) {
                                if (p->pid == pid) {
                                        proc = p;
                                        goto finish;
                                }
                        }

                        foreach_process (p, destroy_process_list) {
                                if (p->pid == pid) {
                                        proc = p;
                                        goto finish;
                                }
                        }

                        foreach_process (p, zombie_process_list) {
                                if (p->pid == pid) {
                                        proc = p;
                                        goto finish;
                                }
                        }

                finish:
                        if (proc) {
                                process_get_stat(proc, stat);
                                err = ESUCC;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function return name of selected process.
 *
 * @param  proc         process container
 *
 * @return On success process name is returned, otherwise "<NULL>".
 */
//==============================================================================
const char *_process_get_name(_process_t *proc)
{
        if (is_proc_valid(proc)) {
                return proc->pdata->name;
        } else {
                return "<NULL>";
        }
}

//==============================================================================
/**
 * @brief  Function return number of all processes (even zombies).
 *
 * @return Number of processes.
 */
//==============================================================================
size_t _process_get_count(void)
{
        size_t count = 0;

        ATOMIC (process_mtx) {
                foreach_process (proc, active_process_list) {
                        count++;
                }

                foreach_process (p, terminate_process_list) {
                        count++;
                }

                foreach_process (p, destroy_process_list) {
                        count++;
                }

                foreach_process (p, zombie_process_list) {
                        count++;
                }
        }

        return count;
}

//==============================================================================
/**
 * @brief  Function return active process.
 *
 * @return Object of active process or NULL if unknown process (e.g. idle task).
 */
//==============================================================================
_process_t *_process_get_active(void)
{
        return get_active_process();
}

//==============================================================================
/**
 * @brief Function return PID of selected process.
 *
 * @param proc         process container
 * @param pid          process PID
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_get_pid(_process_t *proc, pid_t *pid)
{
        int err = EINVAL;

        if (is_proc_valid(proc) && pid) {
                *pid = proc->pid;
                err = ESUCC;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function return event flags object.
 *
 * @param  proc         process container
 * @param  flag         pointer to flag set
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_get_event_flags(_process_t *proc, kflag_t **flag)
{
        int err = EINVAL;

        if (is_proc_valid(proc) && flag) {
                ATOMIC (process_mtx) {
                        *flag = proc->event;
                        err = ESUCC;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function return priority of selected process.
 *
 * @param  pid      process ID
 * @param  prio     priority
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_get_priority(pid_t pid, int *prio)
{
        int err = EINVAL;

        if (pid && prio) {
                _kernel_scheduler_lock();

                _process_t *active_proc = get_active_process();

                if (active_proc->pid == pid) {
                        *prio = _task_get_priority(active_proc->main_task.task);
                        err = ESUCC;

                } else {
                        foreach_process (proc, active_process_list) {
                                if (proc->pid == pid) {
                                        *prio = _task_get_priority(proc->main_task.task);
                                        err = ESUCC;
                                        break;
                                }
                        }
                }

                _kernel_scheduler_unlock();
        }

        return err;
}

//==============================================================================
/**
 * Function return container of selected process by PID.
 *
 * @param  pid          process ID
 * @param  process      process container
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_get_container(pid_t pid, _process_t **process)
{
        int err = EINVAL;

        if (pid && process) {
                _kernel_scheduler_lock();

                _process_t *active_proc = get_active_process();

                if (active_proc && (active_proc->pid == pid)) {
                        *process = active_proc;
                        err = ESUCC;
                }

                if (err) {
                        foreach_process (proc, active_process_list) {
                                if (proc->pid == pid) {
                                        *process = proc;
                                        err = ESUCC;
                                        break;
                                }
                        }
                }

                if (err) {
                        foreach_process (proc, terminate_process_list) {
                                if (proc->pid == pid) {
                                        *process = proc;
                                        err = ESUCC;
                                        break;
                                }
                        }
                }

                if (err) {
                        foreach_process (proc, destroy_process_list) {
                                if (proc->pid == pid) {
                                        *process = proc;
                                        err = ESUCC;
                                        break;
                                }
                        }
                }

                if (err) {
                        /*
                         * NOTE: process in release list has released resources
                         *       in progress. It can be used only to wait for exit.
                         */
                        foreach_process (proc, release_process_list) {
                                if (proc->pid == pid) {
                                        *process = proc;
                                        err = ESUCC;
                                        break;
                                }
                        }
                }

                if (err) {
                        foreach_process (proc, zombie_process_list) {
                                if (proc->pid == pid) {
                                        *process = proc;
                                        err = ESUCC;
                                        break;
                                }
                        }
                }

                _kernel_scheduler_unlock();
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function return thread ID of active thread
 *
 * @param  process              process (can be NULL, then active process is used)
 * @param  isr                  called from ISR
 *
 * @return Thread ID.
 */
//==============================================================================
tid_t _process_get_active_thread(_process_t *process, bool isr)
{
        tid_t tid = UINT8_MAX;

        if (not isr) {
                _kernel_scheduler_lock();
        }

        if (process == NULL) {
                process = get_active_process();
        }

        if (process) {
                tid = process->curr_task;

#if _CPUCTL_CORE_NUM > 1
                /* threads of one process can work on many cores at the same time */
                if (process == get_active_process()) {
                        task_data_t *task_data = _task_get_storage_pointer(_THIS_TASK, STORAGE_IDX_TASK_DATA);
                        if (task_data) {
                                tid = task_data->id;
                        }
                }
#endif
        }

        _assert(not process or (tid < process->max_threads));

        if (not isr) {
                _kernel_scheduler_unlock();
        }

        return tid;
}

//==============================================================================
/**
 * @brief  Function return PID of active process.
 *
 * @return Thread ID.
 */
//==============================================================================
pid_t _process_get_active_process_pid(void)
{
        pid_t pid = 0;

        _kernel_scheduler_lock();

        _process_t *active_proc = get_active_process();

        if (active_proc) {
                pid = active_proc->pid;
        }

        _kernel_scheduler_unlock();

        return pid;
}

//==============================================================================
/**
 * @brief  Function return max number of threads that can be handled by process.
 *
 * @param  proc         process
 *
 * @return On success number of threads, otherwise 0.
 */
//==============================================================================
u8_t _process_get_max_threads(_process_t *proc)
{
        u8_t threads = 0;

        if (is_proc_valid(proc)) {
                threads = proc->max_threads;
        }

        return threads;
}

//==============================================================================
/**
 * @brief  Function register selected resource in selected process.
 *
 * @param  proc         process container
 * @param  resource     resource to register
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_register_resource(_process_t *proc, res_header_t *resource)
{
        if (is_proc_valid(proc)) {
                resource->proc = proc;
                resource->next = NULL;
                resource->prev = NULL;

                // short list operation: scheduler lock is much cheaper than mutex
                _kernel_scheduler_lock();

                if (proc->res_list == NULL) {
                        proc->res_list = resource;
                } else {
                        resource->next = proc->res_list;
                        proc->res_list->prev = resource;
                        proc->res_list = resource;
                }

                proc->res_list_size++;

                _kernel_scheduler_unlock();

                return ESUCC;
        } else {
                return ESRCH;
        }
}

//==============================================================================
/**
 * @brief  Function release selected resource of selected type (type is confirmation).
 *
 * @param  proc         process container
 * @param  resource     resource address to release
 * @param  type         resource type
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_release_resource(_process_t *proc, res_header_t *resource, res_type_t type)
{
        if (not is_proc_valid(proc)) {
                return EINVAL;
        }

        if (not _mm_is_object_in_heap(resource) or (resource->self != resource) or (resource->type != type)) {
                return EINVAL;
        }

        if (not is_proc_valid(resource->proc) or (resource->proc != proc)) {
                return ENOENT;
        }

        _kernel_scheduler_lock();

        if (resource->prev) {
                resource->prev->next = resource->next;
        }

        if (resource->next) {
                resource->next->prev = resource->prev;
        }

        if (proc->res_list == resource) {
                proc->res_list = resource->next;
        }

        resource->next = NULL;
        resource->prev = NULL;

        proc->res_list_size--;

        _kernel_scheduler_unlock();

        int err = resource_destroy(resource);
        if (err) {
                _kernel_panic_report(_KERNEL_PANIC_DESC_CAUSE_INTERNAL_1);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function create a new thread for selected process.
 *
 * @param[in ]  proc         process container
 * @param[in ]  func         thread function
 * @param[in ]  attr         thread attributes
 * @param[in ]  arg          thread argument
 * @param[out]  tid          thread ID
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_thread_create(_process_t *proc, thread_func_t func, const _thread_attr_t *attr, void *arg, tid_t *tid)
{
        int err = EINVAL;

        if (!is_proc_valid(proc) || !func) {
                return err;
        }

        ATOMIC (process_mtx) {
                /*
                 * NOTE: slot of finished thread which is not joined yet
                 *       (zombie) is not free, so thread ID cannot be assigned
                 *       to the other thread before join.
                 */
                tid_t id = 1;
                task_data_t *td = NULL;
                for (; id < proc->max_threads; id++) {
                        td = TD(proc, id);
                        if (not td or ((td->task == NULL) and not td->zombie)) {
                                break;
                        }
                }

                if (id >= proc->max_threads) {
                        err = EAGAIN;

                } else if (td) {
                        memset(td, 0, sizeof(*td));
                        err = ESUCC;

                } else {
                        err = task_data_alloc(proc, id, &td);
                }

                if (not err) {
                        task_args_t *args = NULL;
                        err = _kmalloc(_MM_KRN, sizeof(*args), 0, _cpuctl_fast_mem, 0, 0, cast(void *, &args));
                        if (!err) {

                                args->func = func;
                                args->arg = arg;
                                args->proc = proc;
                                args->task_data = td;

                                size_t stack_size = get_stack_size(proc->pdata,
                                        attr ? attr->stack_size : _STACK_SIZE_1K);

                                td->stack_depth = _task_stack_depth(stack_size);
                                td->id = id;
                                td->curr_syscall = NO_SYSCALL;
                                td->kernelspace = (proc->flag & PROC_FLAG_KWORKER);
#if __OS_ENABLE_PERMISSIONS__ == _YES_
                                // credentials of creating thread
                                _process_get_credentials(&td->uid, &td->gid);
                                _process_get_real_credentials(&td->ruid, &td->rgid);
#endif

                                // kernel threads are never joined
                                td->detached = (proc->flag & PROC_FLAG_KWORKER) or (attr and attr->detached);

                                if (proc->event) {
                                        _flag_clear(proc->event, _PROCESS_EXIT_FLAG(id));
                                }

                                td->start_args = args;

                                err = _task_create(thread_code, "", stack_size, args, &td->task);
                                if (!err) {

                                        td->running = true;

                                        if (attr) {
                                                i16_t priority = min(attr->priority, _PRIORITY_HIGHEST);

                                                _task_set_priority(td->task, priority);
                                        }

                                        if (tid) {
                                                *tid = id;
                                        }

                                } else {
                                        td->start_args = NULL;
                                        _kfree(_MM_KRN, cast(void *, &args));
                                }
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function kill selected thread.
 *
 * @param  proc         process
 * @param  tid          thread ID
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_thread_kill(_process_t *proc, tid_t tid)
{
        int err = EINVAL;

        if (not(is_proc_valid(proc) && (tid > 0) && is_tid_in_range(proc, tid))) {
                return err;
        }

        task_t *self = _task_get_handle();
        task_t *task = NULL;

        /*
         * NOTE: threads of kworker are kernel threads that do not use syscalls
         *       (do not cross kernel space boundary), so they are destroyed
         *       immediately as before. Thread that kills itself is destroyed
         *       immediately too, because it cannot wait for itself.
         */
        bool wait = not(proc->flag & PROC_FLAG_KWORKER);

        ATOMIC (process_mtx) {
                task_data_t *td = TD(proc, tid);
                task = td ? td->task : NULL;

                if (td and td->zombie) {
                        // thread is finished already, it is destroyed by join
                        task = NULL;
                        err = ESUCC;

                } else if (not task) {
                        err = ESRCH;

                } else if ((task != self) and wait) {
                        // thread mutex/semaphore/queue waits are canceled from now on
                        td->kill = true;
                        err = ESUCC;

                } else {
                        wait = false;
                        thread_finish(proc, tid);
                        err = ESUCC;
                }
        }

        if (err or not task) {
                return err;
        }

        /*
         * NOTE: thread is destroyed when it is out of the syscall. Thread that
         *       is in the syscall leaves it (waits are canceled) and parks
         *       itself at kernel space boundary, see
         *       suspend_if_out_of_syscall().
         */
        while (wait) {
                bool parked = false;

                if (_mutex_lock(process_mtx, _WAIT_FOREVER_MS) == ESUCC) {

                        if (_process_task(proc, tid) != task) {
                                // thread was destroyed in the meantime
                                _mutex_unlock(process_mtx);
                                return ESUCC;
                        }

                        if (suspend_if_out_of_syscall(proc, tid)) {
                                thread_finish(proc, tid);
                                parked = true;
                        }

                        _mutex_unlock(process_mtx);
                }

                if (parked) {
                        break;
                }

                if (_process_is_kill_requested()) {
                        /*
                         * NOTE: caller is killed, so it cannot wait. Thread has
                         *       kill request and parks itself at kernel space
                         *       boundary. It is destroyed with the process.
                         */
                        return ECANCELED;
                }

                _sleep_ms(10);
        }

        /*
         * NOTE: task is destroyed outside the process mutex, because
         *       the thread can kill itself and mutex would never be
         *       released.
         */
        _task_destroy(task);

        return ESUCC;
}

//==============================================================================
/**
 * Function return task of selected thread (low level function).
 *
 * @param proc          process
 * @param tid           thread ID
 *
 * @return Task handle.
 */
//==============================================================================
task_t *_process_thread_get_task(_process_t *proc, tid_t tid)
{
        task_t *task = NULL;

        if (is_proc_valid(proc) && is_tid_in_range(proc, tid)) {
                ATOMIC (process_mtx) {
                        task = _process_task(proc, tid);
                }
        }

        return task;
}

//==============================================================================
/**
 * Function return thread statistics.
 *
 * @param  pid          process ID
 * @param  tid          thread ID
 * @param  stat         statistics
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_thread_get_stat(pid_t pid, tid_t tid, _thread_stat_t *stat)
{
        int err = EINVAL;

        if (not pid or not stat) {
                return err;
        }

        err = ENOENT;

        ATOMIC (process_mtx) {
                _process_t *proc = NULL;

                foreach_process (p, active_process_list) {
                        if (p->pid == pid) {
                                proc = p;
                                goto finish;
                        }
                }

                foreach_process (p, terminate_process_list) {
                        if (p->pid == pid) {
                                proc = p;
                                goto finish;
                        }
                }

                foreach_process (p, destroy_process_list) {
                        if (p->pid == pid) {
                                proc = p;
                                goto finish;
                        }
                }

                foreach_process (p, zombie_process_list) {
                        if (p->pid == pid) {
                                proc = p;
                                goto finish;
                        }
                }

        finish:;
                task_data_t *td = proc ? TD(proc, tid) : NULL;
                if (td && td->task) {

                        memset(stat, 0, sizeof(_thread_stat_t));

                        stat->tid = tid;

                        stat->CPU_load = 0;
                        for (size_t cpuid = 0; cpuid < _CPUCTL_CORE_NUM; cpuid++) {
                                stat->CPU_load += td->CPU_load[cpuid];
                        }

                        stat->priority = _task_get_priority(td->task);

                        stat->stack_size = td->stack_depth * sizeof(StackType_t);

                        stat->stack_max_usage = (td->stack_depth - _task_get_free_stack(td->task)) * sizeof(StackType_t);

                        stat->syscalls_per_sec = td->syscalls_per_sec;

                        err = ESUCC;
                }
        }

        return err;
}

//==============================================================================
/**
 * Function pin process thread to selected core.
 *
 * @param  pid          process ID
 * @param  tid          thread ID
 * @param  core_mask    core mask
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_thread_pin_to_core(pid_t pid, tid_t tid, u32_t core_mask)
{
#if ((configNUMBER_OF_CORES > 1) && (configUSE_CORE_AFFINITY == 1))
        int err = EINVAL;

        if (not pid or (tid >= _PROCESS_KERNEL_MAX_THREADS) or not core_mask) {
                return err;
        }

        err = ENOENT;

        ATOMIC (process_mtx) {
                foreach_process (p, active_process_list) {
                        if (p->pid == pid) {
                                task_t *task = _process_task(p, tid);
                                if (task) {
                                        _task_pin_core(task, core_mask);
                                        err = 0;
                                        break;
                                }
                        }
                }
        }

        return err;
#else
        UNUSED_ARG3(pid, tid, core_mask);
        return ENOTSUP;
#endif
}

//==============================================================================
/**
 * Function get current core.
 *
 * @param  core         current core
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_get_current_core(u8_t *core)
{
        if (not core) {
                return EINVAL;
        }

#if ((configNUMBER_OF_CORES > 1) && (configUSE_CORE_AFFINITY == 1))
        *core = _cpuctl_get_cpu_id();
#else
        *core = 0;
#endif
        return 0;
}

//==============================================================================
/**
 * Thread kill helper.
 *
 * @param  arg          thread's argument
 */
//==============================================================================
static void _kill_thread_helper(void *arg)
{
        _process_t *proc;
        tid_t tid;
        _task_get_process_container(arg, &proc, &tid);
        _process_thread_kill(proc, tid);
        _task_exit();
}

//==============================================================================
/**
 * Function exit from calling thread.
 *
 * @param  exit         exit code
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_thread_exit(int exit)
{
        _process_t *proc;
        tid_t tid;
        _task_get_process_container(NULL, &proc, &tid);

        int err = EINVAL;

        if (is_proc_valid(proc) and is_tid_in_range(proc, tid)) {

                if (tid == 0) {
                        _process_exit(proc, exit);

                } else {
                        ATOMIC (process_mtx) {
                                task_data_t *td = TD(proc, tid);
                                td->status = exit;

                                /*
                                 * NOTE: thread waits here only for destroy and
                                 *       does not use any resources, so it is not
                                 *       visible as being in the syscall. Otherwise
                                 *       kill helper would wait for it forever.
                                 */
                                td->kernelspace = false;
                                td->curr_syscall = NO_SYSCALL;
                        }

                        while (true) {
                                int err = _task_create(_kill_thread_helper, "", _STACK_SIZE_TASK_MIN,
                                        _task_get_handle(), NULL);
                                while (!err) {
                                        _sleep_ms(10);
                                }

                                _sleep_ms(100);
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function waits for finish of selected thread and releases it. Thread
 *         ID of finished thread is reserved until join.
 *
 * @param  proc         process
 * @param  tid          thread ID
 * @param  status       thread exit status (can be NULL)
 * @param  timeout      timeout [ms]
 *
 * @return One of errno value (ESRCH: no such thread, EINVAL: thread cannot be
 *         joined, ETIME: timeout).
 */
//==============================================================================
int _process_thread_join(_process_t *proc, tid_t tid, int *status, u32_t timeout)
{
        if (not is_proc_valid(proc) or (tid == 0) or not is_tid_in_range(proc, tid)) {
                return EINVAL;
        }

        kflag_t *flag = NULL;
        int err = _process_get_event_flags(proc, &flag);
        if (err) {
                return err;
        }

        task_t *self = _task_get_handle();

        ATOMIC (process_mtx) {
                task_data_t *td = TD(proc, tid);

                if (not td or ((td->task == NULL) and not td->zombie)) {
                        err = ESRCH;
                } else if (td->detached or (td->task == self)) {
                        err = EINVAL;
                }
        }

        if (err) {
                return err;
        }

        err = _flag_wait(flag, _PROCESS_EXIT_FLAG(tid), timeout);
        if (err) {
                return err;
        }

        task_t *task = NULL;

        ATOMIC (process_mtx) {
                task_data_t *td = TD(proc, tid);

                if (td and td->zombie) {
                        if (status) {
                                *status = td->status;
                        }

                        task = td->task;
                        td->task = NULL;
                        td->zombie = false;

                } else {
                        // joined by other thread in the meantime
                        err = ESRCH;
                }
        }

        /*
         * NOTE: task of finished thread is suspended (or suspends itself in a
         *       moment), destroyed task of the other task releases memory
         *       immediately.
         */
        if (task) {
                _task_destroy(task);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function suspends thread if it is not in a syscall. Caller must lock
 *         process mutex. Thread changes its state at kernel space boundary in
 *         critical section (also on other CPU core), so state check and suspend
 *         are done in critical section too.
 *
 * @param  proc         process
 * @param  tid          thread ID
 *
 * @return True if thread was suspended, false if thread is in a syscall.
 */
//==============================================================================
static bool suspend_if_out_of_syscall(_process_t *proc, tid_t tid)
{
        bool suspended = false;

        _critical_section_begin();
        {
                task_data_t *td = TD(proc, tid);
                if (td->curr_syscall == NO_SYSCALL) {
                        _task_suspend(td->task);
                        td->running = false;
                        suspended = true;
                }
        }
        _critical_section_end();

        return suspended;
}

//==============================================================================
/**
 * @brief  Function reads process container and thread ID of task.
 *
 * @param  taskhdl      task
 * @param  proc         process object (can be NULL)
 * @param  tid          thread ID (can be NULL)
 */
//==============================================================================
static void get_process_container(task_t *taskhdl, _process_t **proc, tid_t *tid)
{
        if (proc) {
                _process_t *p = _task_get_storage_pointer(taskhdl, STORAGE_IDX_PROC);
                _assert(p);
                *proc = p;
        }

        if (tid) {
                task_data_t *task_data = _task_get_storage_pointer(taskhdl, STORAGE_IDX_TASK_DATA);
                _assert(task_data);
                *tid = task_data->id;
        }
}

//==============================================================================
/**
 * @brief  Function marks thread as finished (thread was killed). Slot of
 *         detached thread is released, joinable thread becomes zombie.
 *
 * @note   Process mutex must be locked.
 *
 * @param  proc         process
 * @param  tid          thread ID
 */
//==============================================================================
static void thread_finish(_process_t *proc, tid_t tid)
{
        task_data_t *td = TD(proc, tid);

        td->task = NULL;
        td->running = false;
        td->zombie = not td->detached;

        // thread killed before start
        release_start_args(td, false);

        if (proc->event) {
                _flag_set(proc->event, _PROCESS_EXIT_FLAG(tid));
        }
}

//==============================================================================
/**
 * @brief  Function return process container and thread ID associated with task.
 *
 * @param taskhdl       task (NULL for this task)
 * @param proc          process object (can be NULL)
 * @param tid           thread ID (can be NULL)
 */
//==============================================================================
void _task_get_process_container(task_t *taskhdl, _process_t **proc, tid_t *tid)
{
        task_t *self = _task_get_handle();

        if (not taskhdl or (taskhdl == self)) {
                /*
                 * NOTE: storage pointers of this task are set only by this task
                 *       at start, so lock is not needed. This path is used at
                 *       each syscall.
                 */
                _assert(self);
                get_process_container(self, proc, tid);

        } else {
                ATOMIC (process_mtx) {
                        get_process_container(taskhdl, proc, tid);
                }
        }
}

//==============================================================================
/**
 * @brief  Function return process container associated with task.
 *
 * @param taskhdl       task (NULL for this task)
 * @param proc          process object
 *
 * @return On success process container pointer is returned, otherwise NULL.
 */
//==============================================================================
void _task_get_process_container_unprotected(task_t *taskhdl, _process_t **proc)
{
        taskhdl = taskhdl ? taskhdl : _task_get_handle();
        _assert(taskhdl);

        _process_t *p = _task_get_storage_pointer(taskhdl, STORAGE_IDX_PROC);

        _assert(p);
        *proc = p;
}

//==============================================================================
/**
 * @brief  Function add CPU time measured since the last call to selected task.
 *
 * @param  cpuid        CPU core
 * @param  task         task running on this core
 * @param  proc         process container (can be NULL)
 * @param  task_data    task data (can be NULL)
 */
//==============================================================================
#if (__OS_MONITOR_CPU_LOAD__ > 0)
static void account_CPU_time(u8_t cpuid, const void *task, const _process_t *proc, task_data_t *task_data)
{
        CPU_load_t *cpu_load = &CPU_load[cpuid];

        u32_t dt = CPU_time - cpu_load->CPU_time_accounted;
        cpu_load->CPU_time_accounted = CPU_time;

        if (_is_idle_task(task)) {
                cpu_load->idle_time += dt;

        } else if (proc and task_data and (proc->header.type == RES_TYPE_PROCESS)) {
                task_data->timecnt[cpuid] += dt;
        }
}
#endif

//==============================================================================
/**
 * @brief  Function calculate CPU load.
 *
 * @param  time         CPU time
 * @param  permille     1/1000 of the total time
 *
 * @return CPU load (1% = 10).
 */
//==============================================================================
static u32_t get_CPU_load(u32_t time, u32_t permille)
{
        return permille ? min((time + (permille / 2)) / permille, 1000U) : 0;
}

//==============================================================================
/**
 * @brief  Function update exponential moving average of CPU load. Average of all
 *         values is calculated until selected number of seconds is measured.
 *
 * @param  avg          average (1% = 10 << 16)
 * @param  load         CPU load in the last second (1% = 10)
 * @param  seconds      number of measured seconds
 * @param  period       period of average in seconds
 *
 * @return New average.
 */
//==============================================================================
static u32_t update_CPU_load_avg(u32_t avg, u32_t load, u32_t seconds, u32_t period)
{
        i32_t diff = cast(i32_t, load << 16) - cast(i32_t, avg);

        return avg + (diff / cast(i32_t, min(seconds, period)));
}

//==============================================================================
/**
 * @brief Function calculate CPU load of threads and general CPU load. General
 *        CPU load is the time that is not used by the idle task, so it contains
 *        also threads finished during the last second. Function is called at
 *        each second from the tick interrupt.
 */
//==============================================================================
void _calculate_CPU_load_from_IRQ(void)
{
#if (__OS_MONITOR_CPU_LOAD__ > 0)
        /*
         * Time of the running task must be added here, because the task could be
         * switched in at any time before (also in one of previous seconds).
         * Other cores do not switch tasks now, because the tick holds the ISR
         * lock.
         */
        for (size_t cpuid = 0; cpuid < _CPUCTL_CORE_NUM; cpuid++) {
                task_t *task = _task_get_handle_of_core(cpuid);
                if (task) {
                        account_CPU_time(cpuid, task, _task_get_storage_pointer(task, STORAGE_IDX_PROC),
                                _task_get_storage_pointer(task, STORAGE_IDX_TASK_DATA));
                }
        }
#endif

        for (size_t cpuid = 0; cpuid < _CPUCTL_CORE_NUM; cpuid++) {

                CPU_load_t *cpu_load = &CPU_load[cpuid];

                u32_t total_time = CPU_time - cpu_load->CPU_time_second;
                u32_t permille = total_time / 1000;

                cpu_load->CPU_time_second += total_time;

                foreach_process (proc, active_process_list) {

                        // blocks of thread table are read directly (interrupt, kernel process has many slots)
                        for (task_chunk_t *chunk = &proc->tasks; chunk; chunk = chunk->next) {
                                for (int i = 0; i < _PROCESS_TASK_CHUNK; i++) {

                                        task_data_t *td = chunk->task[i];

                                        if (td and td->task) {
                                                td->CPU_load[cpuid] = get_CPU_load(td->timecnt[cpuid], permille);
                                                td->timecnt[cpuid] = 0;

                                                if (cpuid == 0) {
                                                        td->syscalls_per_sec = td->syscalls_ctr;
                                                        td->syscalls_ctr = 0;
                                                }
                                        }
                                }
                        }
                }

                u32_t load = get_CPU_load(total_time - min(cpu_load->idle_time, total_time), permille);
                cpu_load->idle_time = 0;

                if (cpu_load->avg_seconds < 900) {
                        cpu_load->avg_seconds++;
                }

                _avg_CPU_load_t *avg = &cpu_load->avg_CPU_load;
                avg->avg1sec = load;
                avg->avg1min = update_CPU_load_avg(avg->avg1min, load, cpu_load->avg_seconds, 60);
                avg->avg5min = update_CPU_load_avg(avg->avg5min, load, cpu_load->avg_seconds, 300);
                avg->avg15min = update_CPU_load_avg(avg->avg15min, load, cpu_load->avg_seconds, 900);
        }
}

//==============================================================================
/**
 * @brief Function return calculated average CPU load.
 *
 * @param avg   average measurements
 *
 * @return One of errno value.
 */
//==============================================================================
int _get_average_CPU_load(_avg_CPU_load_t *avg)
{
        if (avg) {
                avg->avg1sec = 0;
                avg->avg1min = 0;
                avg->avg5min = 0;
                avg->avg15min = 0;

                for (size_t i = 0; i < _CPUCTL_CORE_NUM; i++) {
                        avg->avg1sec += CPU_load[i].avg_CPU_load.avg1sec;
                        avg->avg1min += (CPU_load[i].avg_CPU_load.avg1min + 0x8000) >> 16;
                        avg->avg5min += (CPU_load[i].avg_CPU_load.avg5min + 0x8000) >> 16;
                        avg->avg15min += (CPU_load[i].avg_CPU_load.avg15min + 0x8000) >> 16;
                }

                return ESUCC;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  Function check if all processes are consistent.
 *
 * @param  isr          called from ISR
 *
 * @return Return true if all is consistent, otherwise false.
 */
//==============================================================================
bool _process_is_consistent(bool isr)
{
        bool sanity_ok = true;
        if (not isr) {
                _kernel_scheduler_lock();
        }

        sanity_ok = (PID_cnt >= PID_MIN) && (PID_cnt <= PID_MAX);
        if (!sanity_ok) {
                if (not isr) {
                        _printk("PID counter not in range!");
                }
                goto end;
        }

        res_header_t *f = (void *)process_mtx;
        sanity_ok = (f->self == f) && (f->type == RES_TYPE_MUTEX);
        if (!sanity_ok) {
                if (not isr) {
                        _printk("Invalid process mutex!");
                }
                goto end;
        }

        sanity_ok = get_active_process() ? _mm_is_object_in_heap(get_active_process()) : true;
        if (!sanity_ok) {
                goto end;
        }

        size_t process_counter = 0;

        foreach_process (p, active_process_list) {

                sanity_ok = is_proc_valid(p);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("invalid process @ %p!", p);
                        }
                        goto end;
                }

                sanity_ok = (p->pid >= PID_MIN) && (p->pid <= PID_MAX);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: ID out of range!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = (p->pdata != NULL);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: NULL pdata!", p->pid);
                        }
                        goto end;
                }

                bool found = (p->pdata->main == _kworker_process) or is_program_entry_known(p->pdata);
                if (not found) {
                        if (not isr) {
                                _printk("PID %u: pdata not found!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = (strnlen(p->pdata->name, 256) < 256);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: too long name!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = (p->pdata->stack_size != NULL);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: NULL stack size pointer!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = (*p->pdata->stack_size != 0);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: 0 stack size!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = not _mm_is_object_in_heap(p->pdata->main);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: main object not in heap!", p->pid);
                        }
                        goto end;
                }

                res_header_t *flag = (void *)p->event;
                sanity_ok = (p->pdata->main != _kworker_process)
                        ? (_mm_is_object_in_heap(flag) && (flag->self == flag) && (flag->type == RES_TYPE_FLAG))
                        : true;
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: invalid event flag!", p->pid);
                        }
                        goto end;
                }

                dchain_t *chain = &p->desctab;
                while (chain and sanity_ok) {
                        for (size_t i = 0; sanity_ok and (i < ARRAY_SIZE(chain->resource)); i++) {
                                if (chain->resource[i]) {
                                        if (not _mm_is_object_in_heap(chain->resource[i])) {

                                                sanity_ok = false;
                                                if (not isr) {
                                                        _printk("PID %u: descriptor %u "
                                                                "out of heap!",
                                                                p->pid, i);
                                                }
                                                goto end;

                                        } else if (chain->resource[i]->proc != NULL) {
                                                sanity_ok = false;
                                                if (not isr) {
                                                        _printk("PID %u: descriptor %u "
                                                                "invalid proc-ref!",
                                                                p->pid, i);
                                                }
                                                goto end;

                                        } else if (chain->resource[i]->next != NULL) {

                                                sanity_ok = false;
                                                if (not isr) {
                                                        _printk("PID %u: descriptor %u "
                                                                "next not NULL!",
                                                                p->pid, i);
                                                }
                                                goto end;

                                        } else if (chain->resource[i]->prev != NULL) {

                                                sanity_ok = false;
                                                if (not isr) {
                                                        _printk("PID %u: descriptor %u "
                                                                "prev not NULL!",
                                                                p->pid, i);
                                                }
                                                goto end;
                                        }
                                }
                        }

                        chain = chain->next;
                }

                sanity_ok = (p->pdata->globals_size && (*p->pdata->globals_size > 0))
                        ? _mm_is_object_in_heap(p->globals)
                        : true;
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: globals not in heap!", p->pid);
                        }
                        goto end;
                }

                size_t n = 0;
                size_t m = p->res_list_size;
                res_header_t *prev = NULL;
                res_header_t *res = p->res_list;
                while (res && m) {

                        sanity_ok = _mm_is_object_in_heap(res) && (res->self == res) &&
                                ((res->type == RES_TYPE_DIR) || (res->type == RES_TYPE_MEMORY) ||
                                        (res->type == RES_TYPE_SEMAPHORE) || (res->type == RES_TYPE_FILE) ||
                                        (res->type == RES_TYPE_FLAG) || (res->type == RES_TYPE_MUTEX) ||
                                        (res->type == RES_TYPE_QUEUE) || (res->type == RES_TYPE_SOCKET));
                        if (!sanity_ok) {
                                if (not isr) {
                                        _printk("PID %u: invalid resource!", p->pid);
                                }
                                goto end;
                        }

                        sanity_ok = res->next != res;
                        if (!sanity_ok) {
                                if (not isr) {
                                        _printk("PID %u: resoruce loop!", p->pid);
                                }
                                goto end;
                        }

                        sanity_ok = res->prev == prev;
                        if (!sanity_ok) {
                                if (not isr) {
                                        _printk("PID %u: invalid prev resource!", p->pid);
                                }
                                goto end;
                        }

                        sanity_ok = is_proc_valid(res->proc);
                        if (!sanity_ok) {
                                if (not isr) {
                                        _printk("PID %u: invalid proc resource!", p->pid);
                                }
                                goto end;
                        }

                        prev = res;
                        res = res->next;
                        n++;
                        m--;
                }

                sanity_ok = (n == p->res_list_size) && (m == 0);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: resource number mismatch!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = (p->cwd != NULL);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: NULL CWD!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = _mm_is_object_in_heap(p->argv) && (p->argc >= 1);
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: argv not in heap!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = (p->pdata->main == _kworker_process) ? ((p->flag & PROC_FLAG_KWORKER) == PROC_FLAG_KWORKER)
                                                                 : true;
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: kworker without flag!", p->pid);
                        }
                        goto end;
                }

                sanity_ok = (p->pdata->main != _kworker_process) ? ((p->flag & PROC_FLAG_KWORKER) == 0) : true;
                if (!sanity_ok) {
                        if (not isr) {
                                _printk("PID %u: flagged as kworker!", p->pid);
                        }
                        goto end;
                }

                for (int i = 0; i < p->max_threads; i++) {
                        task_data_t *td = TD(p, i);
                        sanity_ok = (td and td->task) ? _mm_is_object_in_heap(td->task) : true;
                        if (!sanity_ok) {
                                if (not isr) {
                                        _printk("PID %u: thread %u task not in heap!", p->pid, i);
                                }
                                goto end;
                        }

                        sanity_ok = (td and td->task) ? (td->stack_depth > 0) : true;
                        if (!sanity_ok) {
                                if (not isr) {
                                        _printk("PID %u: 0 stack size of thread %u!", p->pid, i);
                                }
                                goto end;
                        }
                }

                if (++process_counter >= 256) {
                        sanity_ok = false;
                        if (not isr) {
                                _printk("Looped process list!");
                        }
                        goto end;
                }
        }

end:
        if (not isr) {
                _kernel_scheduler_unlock();
        }

        return sanity_ok;
}

//==============================================================================
/**
 * @brief  Function reads process container and thread ID of the calling thread.
 *         Lightweight version of _task_get_process_container() for syscalls.
 *
 * @param  proc         process container
 * @param  tid          thread ID
 */
//==============================================================================
void _process_get_syscall_context(_process_t **proc, tid_t *tid)
{
        _process_t *p = _task_get_storage_pointer(_THIS_TASK, STORAGE_IDX_PROC);
        task_data_t *task_data = _task_get_storage_pointer(_THIS_TASK, STORAGE_IDX_TASK_DATA);

        _assert(p and task_data and is_tid_in_range(p, task_data->id));

        *proc = p;
        *tid = task_data->id;
}

//==============================================================================
/**
 * @brief  Function mark thread that enter kernel space.
 *
 * @param  proc         process of the calling thread
 * @param  tid          thread ID of the calling thread
 * @param  syscall      syscall number
 */
//==============================================================================
void _process_enter_kernelspace(_process_t *proc, tid_t tid, u8_t syscall)
{
        extern struct _process *_kworker_proc;

        // NOTE: kernel worker process is never released, its validity is not checked
        if (is_own_proc_valid(proc) and _kworker_proc) {

                bool kill_request = false;

                /*
                 * NOTE: critical section is used instead of process mutex,
                 *       because this function is called at each syscall, see
                 *       suspend_if_out_of_syscall().
                 */
                task_data_t *td = TD(proc, tid);

                _critical_section_begin();
                {
                        td->kernelspace = true;
                        td->curr_syscall = syscall;
                        td->syscalls_ctr++;
                        _kworker_proc->main_task.syscalls_ctr++;

                        kill_request = (proc->flag & PROC_FLAG_KILL) or td->kill;
                        td->running = !kill_request;

                        if (kill_request) {
                                /*
                                 * NOTE: syscall will not be executed, so the thread
                                 *       must not be visible as being in kernel space,
                                 *       otherwise the process clean up waits forever.
                                 */
                                td->kernelspace = false;
                                td->curr_syscall = NO_SYSCALL;
                        }
                }
                _critical_section_end();

                if (kill_request) {
                        // thread is parked, kworker can finish the killed process
                        _kworker_wake();
                        _task_suspend(NULL);
                        while (true) {
                                ;
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Function mark thread that exit kernel space.
 *
 * @param  proc         process of the calling thread
 * @param  tid          thread ID of the calling thread
 */
//==============================================================================
void _process_exit_kernelspace(_process_t *proc, tid_t tid)
{
        if (is_own_proc_valid(proc)) {
                bool kill_request = false;

                task_data_t *td = TD(proc, tid);

                _critical_section_begin();
                {
                        td->kernelspace = false;
                        td->curr_syscall = NO_SYSCALL;

                        kill_request = (proc->flag & PROC_FLAG_KILL) or td->kill;
                        td->running = !kill_request;
                }
                _critical_section_end();

                if (kill_request) {
                        // thread is parked, kworker can finish the killed process
                        _kworker_wake();
                        _task_suspend(NULL);
                        while (true) {
                                ;
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Function get kernelspace indicator.
 *
 * @param  proc         process
 * @param  tid          thread ID
 * @param  isr          called from ISR
 *
 * @return Kernelspace indicator.
 */
//==============================================================================
bool _process_is_kernelspace(_process_t *proc, tid_t tid, bool isr)
{
        bool kernelspace = false;

        if (is_proc_valid(proc) && is_tid_in_range(proc, tid)) {

                if (isr) {
                        kernelspace = TD(proc, tid) ? TD(proc, tid)->kernelspace : false;
                } else {
                        ATOMIC (process_mtx) {
                                kernelspace = TD(proc, tid) ? TD(proc, tid)->kernelspace : false;
                        }
                }
        }

        return kernelspace;
}

//==============================================================================
/**
 * @brief  Function get current syscall.
 *
 * @param  proc         process
 * @param  isr          called from ISR
 *
 * @return Current syscall.
 */
//==============================================================================
u8_t _process_get_curr_syscall(_process_t *proc, tid_t tid, bool isr)
{
        u8_t syscall = NO_SYSCALL;

        if (is_proc_valid(proc) && is_tid_in_range(proc, tid)) {
                if (isr) {
                        syscall = TD(proc, tid) ? TD(proc, tid)->curr_syscall : NO_SYSCALL;

                } else {
                        ATOMIC (process_mtx) {
                                syscall = TD(proc, tid) ? TD(proc, tid)->curr_syscall : NO_SYSCALL;
                        }
                }
        }

        return syscall;
}

//==============================================================================
/**
 * @brief  Function returns tag of descriptors of process (1..DESC_TAG_MASK).
 *
 * @param  process      process
 *
 * @return Tag.
 */
//==============================================================================
static int process_descriptor_tag(_process_t *process)
{
        return (process->pid % DESC_TAG_MASK) + 1;
}

//==============================================================================
/**
 * @brief  Function finds slot of descriptor (process_mtx must be locked).
 *
 * @param  process      process
 * @param  desc         descriptor
 *
 * @return Pointer to slot of object or NULL (incorrect descriptor).
 */
//==============================================================================
static res_header_t **descriptor_slot(_process_t *process, int desc)
{
        if (desc < 0) {
                return NULL;
        }

        bool shared = desc & SHARED_DESCRIPTOR;
        int index = desc & DESC_INDEX_MASK;
        int tag = (desc >> DESC_TAG_SHIFT) & DESC_TAG_MASK;

        if (!shared && (tag != process_descriptor_tag(process)) && ((tag != 0) || (index >= DESC_STDIO_COUNT))) {
                return NULL; // descriptor of other process
        }

        dchain_t *chain = shared ? &shared_desctab.chain : &process->desctab;

        for (int node = 0; chain && (node < (index >> 4)); node++) {
                chain = chain->next;
        }

        if (!chain || !chain->resource[index & 0xF]) {
                return NULL;
        }

        if (shared && (tag != cast(shared_dchain_t *, chain)->tag[index & 0xF])) {
                return NULL; // descriptor of closed object
        }

        return &chain->resource[index & 0xF];
}

//==============================================================================
/**
 * @brief  Function allocate descriptor.
 *
 * @param  process      process
 * @param  descriptor   descriptor destination
 * @param  res          resource pointer
 * @param  shared       shared descriptor
 *
 * @return One of errno value.
 */
//==============================================================================
int _process_descriptor_allocate(_process_t *process, int *desc, res_header_t *res, bool shared)
{
        int err = EMFILE;

        ATOMIC (process_mtx) {

                dchain_t *chain = NULL;

                res->proc = NULL;
                res->next = NULL;
                res->prev = NULL;

                if (shared) {
                        chain = &shared_desctab.chain;
                } else {
                        chain = &process->desctab;
                }

                int node = 0;
                bool found = false;
                int tag = process_descriptor_tag(process);

                if (shared) {
                        shared_desc_tag = (shared_desc_tag % DESC_TAG_MASK) + 1; // generation 1..DESC_TAG_MASK
                        tag = shared_desc_tag;
                }

                while (chain and (not found) and ((node << 4) <= DESC_INDEX_MASK)) {
                        for (size_t i = 0; not found and (i < ARRAY_SIZE(chain->resource)); i++) {
                                if (chain->resource[i] == NULL) {
                                        chain->resource[i] = res;
                                        if (shared) {
                                                cast(shared_dchain_t *, chain)->tag[i] = tag;
                                        }
                                        *desc = (node << 4) | i;
                                        *desc |= shared ? SHARED_DESCRIPTOR : 0;
                                        *desc |= (tag & DESC_TAG_MASK) << DESC_TAG_SHIFT;
                                        found = true;
                                        err = ESUCC;
                                        break;
                                }
                        }

                        if (not found) {
                                if (chain->next == NULL) {
                                        size_t size = shared ? sizeof(shared_dchain_t) : sizeof(dchain_t);
                                        err = _kzalloc(_MM_KRN, size, 0, _cpuctl_fast_mem, 0, 0,
                                                cast(void **, &chain->next));
                                        if (err) {
                                                chain->next = NULL;
                                        }
                                }

                                chain = chain->next;
                                node++;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function free descriptor (and resource).
 *
 * @param  process      process
 * @param  descriptor   descriptor
 * @param  rtype        object type (validation)
 *
 * @return One of errno value (EBADF: incorrect descriptor or object type).
 */
//==============================================================================
int _process_descriptor_free(_process_t *process, int desc, res_type_t rtype)
{
        int err = EBADF;

        ATOMIC (process_mtx) {
                res_header_t **slot = descriptor_slot(process, desc);

                if (slot and ((rtype == RES_TYPE_UNKNOWN) or ((*slot)->type == rtype))) {
                        err = resource_destroy(*slot);
                        if (!err) {
                                *slot = NULL;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function returns object of descriptor.
 *
 * @param  process      process
 * @param  desc         descriptor
 * @param  rtype        expected object type (RES_TYPE_UNKNOWN: any)
 * @param  res          resource pointer
 *
 * @return One of errno value (EBADF: incorrect descriptor or object type).
 */
//==============================================================================
int _process_descriptor_get_resource(_process_t *process, int desc, res_type_t rtype, res_header_t **res)
{
        int err = EBADF;

        ATOMIC (process_mtx) {
                res_header_t **slot = descriptor_slot(process, desc);

                if (slot and ((rtype == RES_TYPE_UNKNOWN) or ((*slot)->type == rtype))) {
                        *res = *slot;
                        err = ESUCC;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This function start user process code [USERLAND].
 *
 * @param  mainfn         process argument - process main function
 */
//==============================================================================
static void process_code(void *arg)
{
        _assert(arg);

        task_args_t args = *cast(task_args_t *, arg);
        release_start_args(args.task_data, true);

        /*
         * NOTE: task data is set before process, because context switch hooks
         *       use task data when process is set (task can be switched
         *       between these operations).
         */
        _task_set_storage_pointer(NULL, STORAGE_IDX_TASK_DATA, args.task_data);
        _task_set_storage_pointer(NULL, STORAGE_IDX_PROC, args.proc);
        _task_yield();

        if (args.at_init) {
                args.at_init(args.at_init_ctx);
        }

        process_func_t func = args.func;
        args.task_data->status = func(args.proc->argc, args.proc->argv);

        if (args.at_exit) {
                args.at_exit();
        }

        _process_exit(args.proc, args.task_data->status);
        _task_suspend(_THIS_TASK);
        for (;;) {
                ;
        }
}

//==============================================================================
/**
 * @brief  This function start user thread code [USERLAND].
 *
 * @param  arg          thread arguments - main function and argument value.
 */
//==============================================================================
static void thread_code(void *arg)
{
        _assert(arg);

        task_args_t args = *cast(task_args_t *, arg);
        release_start_args(args.task_data, true);

        /*
         * NOTE: task data is set before process, because context switch hooks
         *       use task data when process is set (task can be switched
         *       between these operations).
         */
        _task_set_storage_pointer(NULL, STORAGE_IDX_TASK_DATA, args.task_data);
        _task_set_storage_pointer(NULL, STORAGE_IDX_PROC, args.proc);
        _task_yield();

        thread_func_t func = args.func;
        args.task_data->status = func(args.arg);

        bool detached = true;

        ATOMIC (process_mtx) {
                detached = args.task_data->detached;

                if (detached) {
                        args.task_data->task = NULL;
                } else {
                        // slot and task are released by join
                        args.task_data->zombie = true;
                        args.task_data->running = false;
                }

                if (args.proc->event) {
                        _flag_set(args.proc->event, _PROCESS_EXIT_FLAG(args.task_data->id));
                }
        }

        if (detached) {
                _task_exit();
        }

        /*
         * NOTE: task of joinable thread is destroyed by join. Memory is
         *       released immediately (not by idle task as for task that
         *       destroys itself).
         */
        for (;;) {
                _task_suspend(_THIS_TASK);
        }
}

//==============================================================================
/**
 * Function remove process from selected list.
 *
 * @param  proc         process to remove
 * @param  list         list
 */
//==============================================================================
static void process_remove_from_list(_process_t *proc, _process_t **list)
{
        ATOMIC (process_mtx) {
                _process_t *prev = NULL;
                foreach_process (p, *list) {
                        if (p == proc) {
                                if (prev) {
                                        prev->header.next = proc->header.next;
                                } else {
                                        *list = cast(_process_t *, proc->header.next);
                                }

                                proc->header.next = NULL;
                                break;
                        } else {
                                prev = p;
                        }
                }
        }
}

//==============================================================================
/**
 * Function move process from selected list to another.
 *
 * @param  proc         process to move
 * @param  list_from    source list
 * @param  list_to      destination list
 */
//==============================================================================
static bool process_move_list(_process_t *proc, _process_t **list_from, _process_t **list_to)
{
        bool moved = false;

        ATOMIC (process_mtx) {
                _process_t *prev = NULL;
                foreach_process (p, *list_from) {
                        if (p == proc) {

                                if (prev) {
                                        prev->header.next = proc->header.next;
                                } else {
                                        *list_from = cast(_process_t *, proc->header.next);
                                }

                                proc->header.next = cast(struct res_header *, *list_to);

                                *list_to = proc;

                                moved = true;
                                break;
                        } else {
                                prev = p;
                        }
                }
        }

        return moved;
}

//==============================================================================
/**
 * @brief  Function handles children of finished process. Nobody waits for
 *         them: finished children are removed from the zombie list and running
 *         children become detached (released when finished).
 *
 * @note   Process mutex must be locked.
 *
 * @param  parent       finished process
 */
//==============================================================================
static void process_orphan_children(_process_t *parent)
{
        _process_t *const lists[] = {
                active_process_list,
                terminate_process_list,
                destroy_process_list,
                release_process_list,
        };

        for (size_t l = 0; l < ARRAY_SIZE(lists); l++) {
                foreach_process (proc, lists[l]) {
                        if ((proc != parent) and (proc->ppid == parent->pid)) {
                                proc->ppid = 0;
                                proc->flag |= PROC_FLAG_DETACHED;
                        }
                }
        }

        bool found;
        do {
                found = false;

                foreach_process (proc, zombie_process_list) {
                        if (proc->ppid == parent->pid) {
                                _process_remove_zombie(proc, NULL);
                                found = true;
                                break;
                        }
                }
        } while (found);
}

//==============================================================================
/**
 * @brief  Function release resources of process that is in the release list.
 *         Resources are released without process mutex. When resources are
 *         released then process is moved to the zombie list (exit flag is set)
 *         or detached process object is freed.
 *
 * @param  proc         process in the release list
 * @param  exit_task    task of exiting process (destroyed with zombie), can be NULL
 *
 * @return true if exit task is destroyed with zombie.
 */
//==============================================================================
static bool process_release(_process_t *proc, task_t *exit_task)
{
        bool zombie = false;

        process_destroy_all_resources(proc);

        /*
         * NOTE: mutex must be locked to not leave process in the release
         *       list. Lock can be canceled if calling process is killed.
         */
        while (_mutex_lock(process_mtx, _WAIT_FOREVER_MS) != ESUCC) {
                ;
        }

        process_orphan_children(proc);

        // all threads of the process are destroyed, nobody waits for children
        if (proc->child_sem) {
                _semaphore_destroy(proc->child_sem);
                proc->child_sem = NULL;
        }

        if (not(proc->flag & PROC_FLAG_DETACHED)) {
                proc->exit_task = exit_task;
                zombie = true;

                process_move_list(proc, &release_process_list, &zombie_process_list);

                // waiting process can remove zombie from now on
                if (proc->event) {
                        _flag_set(proc->event, _PROCESS_EXIT_FLAG(0));
                }

                // parent that waits for any child
                foreach_process (parent, active_process_list) {
                        if ((parent->pid == proc->ppid) and parent->child_sem) {
                                _semaphore_signal(parent->child_sem);
                                break;
                        }
                }
        } else {
                process_remove_from_list(proc, &release_process_list);
                _flag_destroy(proc->event);
                proc->event = NULL;
                proc->header.self = NULL;
                proc->header.type = RES_TYPE_UNKNOWN;
                process_free(proc);
        }

        _mutex_unlock(process_mtx);

        return zombie and exit_task;
}

//==============================================================================
/**
 * @brief  Function destroy (release) all process resources. Function does not
 *         destroy process object.
 *
 * @param  proc     selected process container
 */
//==============================================================================
static void process_destroy_all_resources(_process_t *proc)
{
        destroy_all_tasks(proc, true);

        if (proc->argv) {
                argtab_destroy(proc->argv);
                proc->argv = NULL;
                proc->argc = 0;
        }

        // close files, directories, sockets
        res_header_t *resource_curr = proc->res_list;
        res_header_t *resource_prev = NULL;
        res_header_t *resource_next = NULL;

        while (resource_curr) {
                resource_next = resource_curr->next;

                if (resource_curr->type != RES_TYPE_MEMORY) {

                        if (resource_curr == proc->res_list) {
                                proc->res_list = resource_next;
                        } else {
                                if (resource_prev) {
                                        resource_prev->next = resource_next;
                                }
                        }

                        int err = resource_destroy(resource_curr);
                        if (err != ESUCC) {
                                printk("PROCESS: PID %d: unknown object %p\n", proc->pid, resource_curr);
                        }
                } else {
                        resource_prev = resource_curr;
                }

                resource_curr = resource_next;
        }

        // free all objects accessed from descriptor (files, dirs, mutexes, semaphores,
        // queues, sockets)
        dchain_t *chain = &proc->desctab;
        while (chain) {
                for (size_t i = 0; i < ARRAY_SIZE(chain->resource); i++) {
                        if (chain->resource[i]) {
                                int err = resource_destroy(chain->resource[i]);
                                if (!err) {
                                        chain->resource[i] = NULL;
                                } else {
                                        printk("PROCESS: PID %d: unknown object %p\n", proc->pid, chain->resource[i]);
                                }
                        }
                }

                chain = chain->next;
        }

        // free all memory regions
        while (proc->res_list) {
                res_header_t *resource = proc->res_list;
                proc->res_list = resource->next;

                int err = resource_destroy(resource);
                if (err != ESUCC) {
                        printk("PROCESS: PID %d: unknown object %p\n", proc->pid, resource);
                }
        }

        if (proc->cwd) {
                _kfree(_MM_KRN, cast(void *, &proc->cwd));
        }

        // detach from all shared memory regions
#if __OS_ENABLE_SHARED_MEMORY__ > 0
        _shm_detach_anywhere(proc->pid);
#endif

        proc->res_list_size = 0;
        proc->res_list = NULL;
        proc->globals = NULL;
}

//==============================================================================
/**
 * @brief  Function gets process statistics.
 *
 * @param  proc         process
 * @param  stat         statistics container
 */
//==============================================================================
static void process_get_stat(_process_t *proc, _process_stat_t *stat)
{
        char *cmdline_buf = stat->cmdline_buf;
        size_t cmdline_len = stat->cmdline_len;

        memset(stat, 0, sizeof(_process_stat_t));
        stat->cmdline_buf = cmdline_buf;
        stat->cmdline_len = cmdline_len;

        if (stat->cmdline_buf and stat->cmdline_len) {
                size_t n = 0;

                for (size_t i = 0; i < proc->argc; i++) {
                        n += sys_strfmt(&stat->cmdline_buf[n], stat->cmdline_len - n, "%s ", proc->argv[i]);
                }

                stat->cmdline_buf[n] = '\0';
        }

        stat->pid = proc->pid;
        stat->priority = (proc->main_task.task) ? _task_get_priority(proc->main_task.task) : 0;
#if __OS_ENABLE_PERMISSIONS__ == _YES_
        stat->uid = proc->main_task.uid;
        stat->gid = proc->main_task.gid;
#endif
        stat->CPU_load = 0;

        u8_t threads = proc->max_threads;
        for (tid_t tid = 0; tid < threads; tid++) {
                task_data_t *td = TD(proc, tid);
                if (td and td->task) {
                        stat->threads_count++;

                        for (size_t cpuid = 0; cpuid < _CPUCTL_CORE_NUM; cpuid++) {
                                stat->CPU_load += td->CPU_load[cpuid];
                        }

                        stat->syscalls_per_sec += td->syscalls_per_sec;

                        stat->stack_max_usage += (td->stack_depth - _task_get_free_stack(td->task)) *
                                sizeof(StackType_t);

                        stat->stack_size += td->stack_depth * sizeof(StackType_t);
                }
        }

        _kernel_scheduler_lock();

        foreach_resource (res, proc->res_list) {
                switch (res->type) {
                case RES_TYPE_FILE:
                        stat->files_count++;
                        break;

                case RES_TYPE_DIR:
                        stat->dir_count++;
                        break;

                case RES_TYPE_MUTEX:
                        stat->mutexes_count++;
                        break;

                case RES_TYPE_QUEUE:
                        stat->queue_count++;
                        break;

                case RES_TYPE_FLAG:
                case RES_TYPE_SEMAPHORE:
                        stat->semaphores_count++;
                        break;

                case RES_TYPE_MEMORY:
                        stat->memory_block_count++;
                        stat->memory_usage += _mm_get_block_size(res);
                        break;

                case RES_TYPE_SOCKET:
                        stat->socket_count++;
                        break;

                default:
                        break;
                }
        }

        _kernel_scheduler_unlock();

        dchain_t *chain = &proc->desctab;
        while (chain) {
                for (size_t i = 0; i < ARRAY_SIZE(chain->resource); i++) {
                        if (chain->resource[i]) {
                                switch (chain->resource[i]->type) {
                                case RES_TYPE_FILE:
                                        stat->files_count++;
                                        break;

                                case RES_TYPE_DIR:
                                        stat->dir_count++;
                                        break;

                                case RES_TYPE_MUTEX:
                                        stat->mutexes_count++;
                                        break;

                                case RES_TYPE_QUEUE:
                                        stat->queue_count++;
                                        break;

                                case RES_TYPE_FLAG:
                                case RES_TYPE_SEMAPHORE:
                                        stat->semaphores_count++;
                                        break;

                                case RES_TYPE_SOCKET:
                                        stat->socket_count++;
                                        break;

                                default:
                                        break;
                                }
                        }
                }

                chain = chain->next;
        }

        stat->memory_usage = _mm_align(stat->memory_usage);
}

//==============================================================================
/**
 * @brief  Function apply process attributes.
 *
 * @param  proc     process
 * @param  atrr     attributes
 *
 * @return One of errno value.
 */
//==============================================================================
static int process_apply_attributes(_process_t *proc, const _process_attr_t *attr)
{
        int err = ESUCC;

        if (attr) {
#if __OS_ENABLE_PERMISSIONS__ == _YES_
                /*
                 * Credentials and file mode creation mask of creator, other
                 * credentials can be selected only by root
                 */
                uid_t uid;
                gid_t gid;
                _process_get_credentials(&uid, &gid);

                if (attr->set_credentials && (uid != 0) && ((attr->uid != uid) || (attr->gid != gid))) {
                        err = EPERM;
                        goto finish;
                }

                /* stdio files below are opened with credentials of creator */
                proc->main_task.uid = attr->set_credentials ? attr->uid : uid;
                proc->main_task.gid = attr->set_credentials ? attr->gid : gid;
                proc->main_task.ruid = proc->main_task.uid;
                proc->main_task.rgid = proc->main_task.gid;

                proc->umask = _process_umask(NULL);
#endif

                /*
                 * Apply Current Working Directory path
                 */
                size_t cwdlen = attr->cwd ? strsize(attr->cwd) : strsize("/");

                err = _kmalloc(_MM_KRN, cwdlen, 0, NULL, 0, 0, cast(void *, &proc->cwd));
                if (!err) {
                        if (attr->cwd && attr->cwd[0] == '/') {
                                strcpy(proc->cwd, attr->cwd);
                        } else {
                                strcpy(proc->cwd, "/");
                        }

                        _vfs_realpath(proc->cwd, SUB_SLASH);
                } else {
                        goto finish;
                }

                /*
                 * Create stdin/out/err descriptors
                 */
                struct vfs_path cpath;
                cpath.CWD = proc->cwd;

                const struct {
                        int fd;
                        const char *path;
                        int flags;
                } stdio[3] = {
                        {attr->fd_stdin, attr->p_stdin, O_RDONLY},
                        {attr->fd_stdout, attr->p_stdout, O_RDWR | O_APPEND},
                        {attr->fd_stderr, attr->p_stderr, O_RDWR | O_APPEND},
                };

                for (size_t i = 0; i < ARRAY_SIZE(stdio); i++) {
                        if (stdio[i].fd >= 0) {
                                res_header_t *res = NULL;
                                _process_descriptor_get_resource(get_active_process(), stdio[i].fd, RES_TYPE_FILE,
                                        &res);

                                if (res and (res->type == RES_TYPE_FILE)) {
                                        if (_vfs_fopen_ref(res->self) == ESUCC) {
                                                proc->desctab.resource[i] = res;
                                        }
                                }

                        } else if (stdio[i].path) {
                                cpath.PATH = stdio[i].path;

#if __OS_ENABLE_PERMISSIONS__ == _YES_
                                // stream file is opened with rights of creator
                                err = _vfs_access(&cpath, (stdio[i].flags == O_RDONLY) ? _VFS_R_OK : _VFS_W_OK, uid,
                                        gid);
                                if (err) {
                                        goto finish;
                                }
#endif
                                kfile_t *file;
                                err = _vfs_fopen(&cpath, stdio[i].flags, 0, &file);
                                if (err) {
                                        goto finish;
                                }

                                // descriptor number must match the stream (0: stdin, 1: stdout, 2: stderr)
                                file->header.proc = NULL;
                                file->header.next = NULL;
                                file->header.prev = NULL;
                                proc->desctab.resource[i] = &file->header;
                        }
                }

                /*
                 * Set detached flag
                 */
                proc->flag |= attr->detached ? PROC_FLAG_DETACHED : 0;
        }

finish:
        return err;
}

//==============================================================================
/**
 * @brief  Function destroy all process tasks.
 *
 * @param  proc         process container
 * @param  with_zero    destroy all tasks with task number zero (main process task)
 */
//==============================================================================
static void destroy_all_tasks(_process_t *proc, bool with_zero)
{
        u8_t threads = proc->max_threads;

        for (tid_t tid = with_zero ? 0 : 1; tid < threads; tid++) {
                task_data_t *td = TD(proc, tid);
                if (not td) {
                        continue;
                }

                if (td->task) {
                        _task_destroy(td->task);
                        td->task = NULL;
                }

                // task destroyed before start
                release_start_args(td, false);
        }
}

//==============================================================================
/**
 * @brief  Function allocates data of thread in not used slot of thread table.
 *         Block of table is added when needed.
 *
 * @note   Process mutex must be locked.
 *
 * @param  proc         process
 * @param  tid          thread ID (slot without data)
 * @param  td           data of thread
 *
 * @return One of errno value.
 */
//==============================================================================
static int task_data_alloc(_process_t *proc, tid_t tid, task_data_t **td)
{
        task_chunk_t *chunk = &proc->tasks;
        u8_t idx = tid;

        while (idx >= _PROCESS_TASK_CHUNK) {
                if (chunk->next == NULL) {
                        task_chunk_t *next = NULL;
                        int err = _kzalloc(_MM_KRN, sizeof(*next), 0, _cpuctl_fast_mem, 0, 0, cast(void **, &next));
                        if (err) {
                                return err;
                        }

                        // block is visible for readers without lock when it is ready
                        __atomic_store_n(&chunk->next, next, __ATOMIC_RELEASE);
                }

                chunk = chunk->next;
                idx -= _PROCESS_TASK_CHUNK;
        }

        int err = _kzalloc(_MM_KRN, sizeof(task_data_t), 0, _cpuctl_fast_mem, 0, 0, cast(void **, td));
        if (not err) {
                __atomic_store_n(&chunk->task[idx], *td, __ATOMIC_RELEASE);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function releases process object with thread table. Tasks of process
 *         do not exist.
 *
 * @param  proc         process
 */
//==============================================================================
static void process_free(_process_t *proc)
{
        task_chunk_t *chunk = &proc->tasks;

        for (bool first = true; chunk; first = false) {
                for (int i = first ? 1 : 0; i < _PROCESS_TASK_CHUNK; i++) {
                        if (chunk->task[i]) {
                                _kfree(_MM_KRN, cast(void **, &chunk->task[i]));
                        }
                }

                task_chunk_t *next = chunk->next;

                if (not first) {
                        _kfree(_MM_KRN, cast(void **, &chunk));
                }

                chunk = next;
        }

        _kfree(_MM_KRN, cast(void **, &proc));
}

//==============================================================================
/**
 * @brief  Function releases start arguments of task. Arguments are released
 *         by task at start or when task is destroyed before start.
 *
 * @param  task_data    task data
 * @param  lock         lock process mutex (false: mutex is locked or task
 *                      does not run)
 */
//==============================================================================
static void release_start_args(task_data_t *task_data, bool lock)
{
        if (lock) {
                while (_mutex_lock(process_mtx, _WAIT_FOREVER_MS) != ESUCC) {
                        ;
                }
        }

        if (task_data->start_args) {
                _kfree(_MM_KRN, &task_data->start_args);
                task_data->start_args = NULL;
        }

        if (lock) {
                _mutex_unlock(process_mtx);
        }
}

//==============================================================================
/**
 * @brief Function create PID number.
 *
 * @return On success PID number is returned, otherwise 0.
 */
//==============================================================================
static int get_pid(pid_t *pid)
{
        int err = ESRCH;

        ATOMIC (process_mtx) {
                int n = PID_MAX + 1;
                while (pid && (n-- > 0)) {
                        if (++PID_cnt >= (PID_MAX + 1)) {
                                PID_cnt = PID_MIN;
                        }

                        _process_t *const lists[] = {
                                active_process_list,
                                terminate_process_list,
                                destroy_process_list,
                                release_process_list,
                                zombie_process_list,
                        };

                        bool found = false;

                        for (size_t l = 0; (l < ARRAY_SIZE(lists)) and not found; l++) {
                                foreach_process (proc, lists[l]) {
                                        found = proc->pid == PID_cnt;
                                        if (found) {
                                                break;
                                        }
                                }
                        }

                        if (not found) {
                                *pid = PID_cnt;
                                err = ESUCC;
                                break;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function destroy (release) selected resource.
 *
 * @param  resource     resource to release
 *
 * @return One of errno value.
 */
//==============================================================================
static int resource_destroy(res_header_t *resource)
{
        if (!_mm_is_object_in_heap(resource)) {
                printk("Resource object %p out of heap", resource);
                return EINVAL;
        }

        res_header_t *res2free = resource;

        switch (resource->type) {
        case RES_TYPE_FILE:
                _vfs_fclose(cast(kfile_t *, res2free));
                break;

        case RES_TYPE_DIR:
                _vfs_closedir(cast(kdir_t *, res2free));
                break;

        case RES_TYPE_MEMORY:
                _kfree(_MM_PROG, cast(void *, &res2free));
                break;

        case RES_TYPE_MUTEX:
                _mutex_destroy(cast(kmtx_t *, res2free));
                break;

        case RES_TYPE_QUEUE:
                _queue_destroy(cast(kqueue_t *, res2free));
                break;

        case RES_TYPE_SEMAPHORE:
                _semaphore_destroy(cast(ksem_t *, res2free));
                break;

        case RES_TYPE_FLAG:
                _flag_destroy(cast(kflag_t *, res2free));
                break;

        case RES_TYPE_SOCKET:
#if _ENABLE_NETWORK_ == _YES_
                _net_socket_destroy(cast(ksocket_t *, res2free));
                break;
#else
                return ENOTSUP;
#endif

        default:
                printk("Unknown resource object type %p", resource);
                return EINVAL;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function check if first command argument is a path.
 *
 * @param  cmd          command to check
 *
 * @return True if command is in path form, otherwise false.
 */
//==============================================================================
#if defined(CMD_PATHS)
static bool is_cmd_path(const char *cmd)
{
        cmd += strspn(cmd, " ");
        return ((cmd[0] == '.' && cmd[1] == '/') || (cmd[0] == '.' && cmd[1] == '.' && cmd[2] == '/') ||
                (cmd[0] == '/'));
}
#endif

//==============================================================================
/**
 * @brief  Function check if argument is a file with shebang (#!).
 *
 * @param  proc         process
 * @param  cmd          RAW command
 * @param  cmdarg       commands after shebang analyze
 *
 * @return One of errno value.
 */
//==============================================================================
#if __OS_SYSTEM_SHEBANG_ENABLE__ > 0
static int analyze_shebang(_process_t *proc, const char *cmd, char **cmdarg)
{
        // allocations
        char *filename = NULL;
        char *line = NULL;
        kfile_t *file = NULL;

        // skip leading spaces
        cmd += strspn(cmd, " ");

        // argument start
        char *args = strchr(cmd, ' ');
        args += args ? 1 : 0;
        size_t argslen = args ? strsize(args) : 0;

        // file name length
        size_t fnlen = args ? ((u32_t)args - (u32_t)cmd) : strsize(cmd);

        // allocate file name
        int err = _kmalloc(_MM_KRN, fnlen, 0, NULL, 0, 0, cast(void **, &filename));
        if (err) {
                goto finish;
        }
        sys_strlcpy(filename, cmd, fnlen);

        // allocate line
        err = _kzalloc(_MM_KRN, SHEBANGLEN, 0, NULL, 0, 0, cast(void **, &line));
        if (err) {
                goto finish;
        }

        // open file
        struct vfs_path path;
        path.CWD = proc->cwd;
        path.PATH = filename;
        err = _vfs_fopen(&path, O_RDONLY, 0, &file);
        if (err) {
                goto finish;
        }

        // check that file is set to execute
        struct stat st;
        st.st_mode = 0;
        err = _vfs_fstat(file, &st);
        if (err) {
                goto finish;
        }
        if ((st.st_mode & S_IXUSR) == 0) {
                err = EACCES;
                goto finish;
        }

        // read line
        size_t rd = 0;
        err = _vfs_fread(line, SHEBANGLEN - 1, &rd, file);
        if (err) {
                goto finish;
        }

        // check shebang
        if (line[0] == '#' && line[1] == '!') {
                char *p = line + 2;
                p += strspn(p, " ");

                char *end = strchr(p, '\r');
                end = end ? end : strchr(p, '\n');

                if (end) {
                        *end = '\0';
                }

                size_t arglen = strsize(p) + strsize(filename) + argslen;

                err = _kmalloc(_MM_KRN, arglen, 0, NULL, 0, 0, cast(void **, cmdarg));
                if (!err) {
                        sys_strlcpy(*cmdarg, p, arglen);
                        sys_strlcat(*cmdarg, " ", arglen);
                        sys_strlcat(*cmdarg, filename, arglen);

                        if (args) {
                                sys_strlcat(*cmdarg, " ", arglen);
                                sys_strlcat(*cmdarg, args, arglen);
                        }
                }
        }

finish:
        if (filename) {
                _kfree(_MM_KRN, cast(void **, &filename));
        }

        if (line) {
                _kfree(_MM_KRN, cast(void **, &line));
        }

        if (file) {
                _vfs_fclose(file);
        }

        return err;
}
#endif

//==============================================================================
/**
 * @brief  Function call ioctl of the file.
 *
 * @param  file         file
 * @param  request      request
 * @param  ...          argument
 *
 * @return One of errno value.
 */
//==============================================================================
static int file_ioctl(kfile_t *file, int request, ...)
{
        va_list arg;
        va_start(arg, request);
        int err = _vfs_vfioctl(file, request, arg);
        va_end(arg);
        return err;
}

#if defined(PROGRAM_FILES)
//==============================================================================
/**
 * @brief  Function open file with program (appsetfs: IOCTL_VFS__GET_PROGRAM)
 *         and set program of the process. The file is regular and executable.
 *
 * @param  proc         process
 * @param  filename     file name
 * @param  file         opened file (closed by caller after process creation)
 *
 * @return One of errno value: ENOEXEC when the file is not a program.
 */
//==============================================================================
static int open_program_path(_process_t *proc, const char *filename, kfile_t **file)
{
        kfile_t *f = NULL;

        struct vfs_path path;
        path.CWD = proc->cwd;
        path.PATH = filename;

        int err = _vfs_fopen(&path, O_RDONLY, 0, &f);
        if (err) {
                return err;
        }

        struct stat st;
        st.st_mode = 0;
        err = _vfs_fstat(f, &st);

        if (not err and (not S_ISREG(st.st_mode) or not(st.st_mode & S_IXUSR))) {
                err = ENOEXEC;
        }

        const void *entry = NULL;
        if (not err) {
                if ((file_ioctl(f, IOCTL_VFS__GET_PROGRAM, &entry) != ESUCC) or not is_program_entry_known(entry)) {
                        err = ENOEXEC;
                }
        }

        if (not err) {
                proc->pdata = entry;

                if (*file) {
                        _vfs_fclose(*file);
                }

                *file = f;
        } else {
                _vfs_fclose(f);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function open file with program, command in path form with arguments.
 *
 * @param  proc         process
 * @param  cmd          command (file path and arguments)
 * @param  file         opened file (closed by caller after process creation)
 *
 * @return One of errno value.
 */
//==============================================================================
static int open_program_file(_process_t *proc, const char *cmd, kfile_t **file)
{
        cmd += strspn(cmd, " ");

        size_t len = strcspn(cmd, " ");
        char *filename = NULL;

        int err = _kmalloc(_MM_KRN, len + 1, 0, NULL, 0, 0, cast(void **, &filename));
        if (not err) {
                memcpy(filename, cmd, len);
                filename[len] = '\0';

                err = open_program_path(proc, filename, file);

                _kfree(_MM_KRN, cast(void **, &filename));
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function search program in directories of __OS_PROGRAM_PATH__
 *         (separated by ':'), used when program is not found by name.
 *
 * @param  proc         process
 * @param  name         program name (without '/')
 * @param  file         opened file (closed by caller after process creation)
 *
 * @return One of errno value: ENOENT when program is not found.
 */
//==============================================================================
static int find_program_in_path(_process_t *proc, const char *name, kfile_t **file)
{
        static const char program_path[] = __OS_PROGRAM_PATH__;

        if ((sizeof(program_path) <= 1) or strchr(name, '/')) {
                return ENOENT;
        }

        size_t name_len = strlen(name);

        for (const char *dir = program_path; *dir;) {

                size_t dir_len = strcspn(dir, ":");

                if (dir_len > 0) {
                        char *filename = NULL;
                        int err = _kmalloc(_MM_KRN, dir_len + name_len + 2, 0, NULL, 0, 0, cast(void **, &filename));
                        if (err) {
                                return err;
                        }

                        memcpy(filename, dir, dir_len);
                        filename[dir_len] = '/';
                        memcpy(&filename[dir_len + 1], name, name_len + 1);

                        err = open_program_path(proc, filename, file);

                        _kfree(_MM_KRN, cast(void **, &filename));

                        if (not err) {
                                return ESUCC;
                        }
                }

                dir += dir_len;
                dir += (*dir == ':') ? 1 : 0;
        }

        return ENOENT;
}
#endif

//==============================================================================
/**
 * @brief Function parse one argument (shell quoting rules).
 *
 * Arguments are separated by spaces or tabs. Parts of argument can be quoted:
 * nothing is interpreted inside single quotes, inside double quotes backslash
 * escapes only $ ` " \ and new line, outside quotes backslash escapes any
 * character. Quoted and not quoted parts are joined, e.g. 'a'b"c" is "abc".
 * Not finished quote ends at end of string.
 *
 * @param[in,out] str          argument string (moved to the end of argument)
 * @param[out]    dst          destination buffer (NULL: only length is calculated)
 *
 * @return Argument length (without nul character).
 */
//==============================================================================
#if __OS_APPSET_MODE__ != 2
static size_t argument_parse(const char **str, char *dst)
{
        const char *s = *str;
        size_t n = 0;
        char quote = '\0';

        for (; *s != '\0'; s++) {
                char c = *s;

                if (quote == '\'') {
                        if (c == '\'') {
                                quote = '\0';
                                continue;
                        }

                } else if (quote == '"') {
                        if (c == '"') {
                                quote = '\0';
                                continue;
                        }

                        if ((c == '\\') && (s[1] != '\0') && strchr("$`\"\\\n", s[1])) {
                                c = *++s;
                                if (c == '\n') {
                                        continue;
                                }
                        }

                } else {
                        if ((c == ' ') || (c == '\t')) {
                                break;
                        }

                        if ((c == '\'') || (c == '"')) {
                                quote = c;
                                continue;
                        }

                        if ((c == '\\') && (s[1] != '\0')) {
                                c = *++s;
                                if (c == '\n') {
                                        continue;
                                }
                        }
                }

                if (dst) {
                        dst[n] = c;
                }

                n++;
        }

        *str = s;

        return n;
}
#endif

//==============================================================================
/**
 * @brief Function create new table with argument pointers.
 *
 * @param[in]  str              argument string (see argument_parse())
 * @param[out] argc             number of argument
 * @param[out] argv             pointer to pointer of argument array
 *
 * @return One of errno value.
 */
//==============================================================================
#if __OS_APPSET_MODE__ == 2
/* mini mode: only kernel starts processes (kworker and the application),
   the command is the program name without arguments */
static int argtab_create(const char *str, u16_t *argc, char **argv[])
{
        if (isstrempty(str) or not argc or not argv) {
                return EINVAL;
        }

        size_t len = strlen(str);
        char **arg = NULL;
        int err = _kmalloc(_MM_KRN, 2 * sizeof(char *), 0, NULL, 0, 0, cast(void *, &arg));
        if (!err) {
                err = _kmalloc(_MM_KRN, len + 1, 0, NULL, 0, 0, cast(void *, &arg[0]));
                if (!err) {
                        memcpy(arg[0], str, len + 1);
                        arg[1] = NULL;
                        *argc = 1;
                        *argv = arg;
                } else {
                        _kfree(_MM_KRN, cast(void *, &arg));
                }
        }

        return err;
}
#else
static int argtab_create(const char *str, u16_t *argc, char **argv[])
{
        int err = EINVAL;

        if (!isstrempty(str) && argc && argv) {

                llist_t *largs;
                err = _llist_create_krn(_MM_KRN, NULL, NULL, &largs);

                if (!err) {
                        // parse arguments
                        for (;;) {
                                // skip spaces
                                str += strspn(str, " \t");

                                if (*str == '\0') {
                                        break;
                                }

                                // calculate argument length
                                const char *start = str;
                                size_t str_len = argument_parse(&str, NULL);

                                // only escaped new lines (line continuation) is not an argument
                                if ((str_len == 0) && !memchr(start, '\'', str - start) &&
                                        !memchr(start, '"', str - start)) {
                                        continue;
                                }

                                // add argument to list
                                char *arg;
                                err = _kmalloc(_MM_KRN, str_len + 1, 0, NULL, 0, 0, cast(void **, &arg));
                                if (!err) {
                                        str = start;
                                        argument_parse(&str, arg);
                                        arg[str_len] = '\0';

                                        if (sys_llist_push_back(largs, arg) == NULL) {
                                                _kfree(_MM_KRN, cast(void *, &arg));
                                                err = ENOMEM;
                                                goto finish;
                                        }
                                } else {
                                        goto finish;
                                }
                        }

                        // create table with arguments
                        int no_of_args = sys_llist_size(largs);
                        if (no_of_args == 0) {
                                err = EINVAL;
                                goto finish;
                        }

                        if (no_of_args > UINT16_MAX) {
                                err = E2BIG;
                                goto finish;
                        }

                        *argc = no_of_args;

                        char **arg = NULL;
                        err = _kmalloc(_MM_KRN, (no_of_args + 1) * sizeof(char *), 0, NULL, 0, 0, cast(void *, &arg));
                        if (!err) {
                                for (int i = 0; i < no_of_args; i++) {
                                        arg[i] = sys_llist_take_front(largs);
                                }

                                arg[no_of_args] = NULL;
                                *argv = arg;
                        }

                finish:
                        sys_llist_destroy(largs);
                }
        }

        return err;
}
#endif

//==============================================================================
/**
 * @brief  Function remove argument table.
 *
 * @param  argv          pointer to argument table (must be ended with NULL)
 */
//==============================================================================
static void argtab_destroy(char **argv)
{
        if (argv) {
                int n = 0;
                while (argv[n]) {
                        _kfree(_MM_KRN, cast(void *, &argv[n]));
                        n++;
                }

                _kfree(_MM_KRN, cast(void *, &argv));
        }
}

//==============================================================================
/**
 * @brief  Return program table pointer.
 *
 * @return Program table address.
 */
//==============================================================================
const appset_table_t *_process_get_appset_table(void)
{
        return &appset_base;
}

//==============================================================================
/**
 * @brief  Attach appset (program table of mounted appsetfs). Data of the appset
 *         is initialized. Programs of the appset are not found by name, they
 *         are started by path of the file system (or __OS_PROGRAM_PATH__).
 *
 * @param  table        program table
 *
 * @return One of errno value: EBUSY when the table is attached already (also
 *         the main appset), EINVAL when the table is not valid.
 */
//==============================================================================
int _process_appset_attach(const _program_table_desc_t *table)
{
        if (not is_appset_table_valid(table)) {
                return EINVAL;
        }

        appset_table_t *at = NULL;
        int err = _kzalloc(_MM_KRN, sizeof(*at), 0, _cpuctl_fast_mem, 0, 0, cast(void **, &at));
        if (err) {
                return err;
        }

        at->table = table;

        err = EBUSY;

        ATOMIC (process_mtx) {
                appset_table_t *last = &appset_base;
                bool attached = false;

                for (appset_table_t *appset = &appset_base; appset and not attached; appset = appset->next) {
                        attached = (appset->table == table);
                        last = appset;
                }

                if (not attached) {
                        if (table->data_init_start and table->data_start and table->data_size) {
                                memcpy(table->data_start, table->data_init_start, table->data_size);
                        }

                        if (table->bss_start and table->bss_size) {
                                memset(table->bss_start, 0, table->bss_size);
                        }

                        last->next = at;
                        err = ESUCC;
                }
        }

        if (err) {
                _kfree(_MM_KRN, cast(void **, &at));
        }

        return err;
}

//==============================================================================
/**
 * @brief  Detach appset attached by _process_appset_attach().
 *
 * @param  table        program table
 *
 * @return One of errno value: EBUSY when program of the appset is used by a
 *         process (also finished process that was not waited for yet).
 */
//==============================================================================
int _process_appset_detach(const _program_table_desc_t *table)
{
        appset_table_t *at = NULL;
        int err = ENOENT;

        ATOMIC (process_mtx) {
                appset_table_t *prev = &appset_base;

                for (appset_table_t *appset = appset_base.next; appset; prev = appset, appset = appset->next) {
                        if (appset->table == table) {
                                at = appset;
                                break;
                        }
                }

                if (not at) {
                        break;
                }

                _process_t *const lists[] = {
                        active_process_list,
                        terminate_process_list,
                        destroy_process_list,
                        release_process_list,
                        zombie_process_list,
                };

                const _program_entry_t *first = &table->program_entry[0];
                const _program_entry_t *end = &table->program_entry[table->number_of_programs];

                err = ESUCC;

                for (size_t l = 0; (l < ARRAY_SIZE(lists)) and not err; l++) {
                        foreach_process (proc, lists[l]) {
                                if ((proc->pdata >= first) and (proc->pdata < end)) {
                                        err = EBUSY;
                                        break;
                                }
                        }
                }

                if (not err) {
                        prev->next = at->next;
                }
        }

        if (not err) {
                _kfree(_MM_KRN, cast(void **, &at));
        }

        return err;
}

//==============================================================================
/**
 * @brief  Check that program table is valid.
 *
 * @param  table        program table
 *
 * @return True when table is valid.
 */
//==============================================================================
static bool is_appset_table_valid(const _program_table_desc_t *table)
{
        return table and (table->magic == APPSET_TABLE_MAGIC) and (table->number_of_programs > 0) and
                (table->number_of_programs != UINT32_MAX);
}

//==============================================================================
/**
 * @brief  Check that program entry belongs to the main or attached appset.
 *
 * @param  entry        program entry
 *
 * @return True when entry is known.
 */
//==============================================================================
static bool is_program_entry_known(const _program_entry_t *entry)
{
        for (appset_table_t *appset = &appset_base; appset; appset = appset->next) {

                const _program_entry_t *first = &appset->table->program_entry[0];
                const _program_entry_t *end = &appset->table->program_entry[appset->table->number_of_programs];

                if ((entry >= first) and (entry < end)) {
                        return true;
                }
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function calculates stack size of program thread: stack size requested
 *         by the program is changed by values of the program entry (appset
 *         configuration), then stack used by kernel (syscalls) is added. Space
 *         for the thread context is added by _task_create().
 *
 * @param  entry        program entry
 * @param  stack_size   stack size requested by program [B]
 *
 * @return Stack size [B].
 */
//==============================================================================
static size_t get_stack_size(const _program_entry_t *entry, size_t stack_size)
{
        i64_t depth = (stack_size + sizeof(StackType_t) - 1) / sizeof(StackType_t);

        if (entry->stack_percent or entry->stack_offset) {
                depth += (depth * entry->stack_percent) / 100;
                depth += entry->stack_offset / (i64_t)sizeof(StackType_t);
        }

        // stack depth of task is kept in 16-bit field
        i64_t depth_max = UINT16_MAX - _CPUCTL_CONTEXT_STACK_DEPTH - (__OS_IO_STACK_DEPTH__);
        depth = max(depth, (i64_t)(__OS_TASK_MIN_STACK_DEPTH__));
        depth = min(depth, depth_max);

        return (depth + (__OS_IO_STACK_DEPTH__)) * sizeof(StackType_t);
}

//==============================================================================
/**
 * @brief Function find program by name and return program descriptor container.
 *
 * @param name         program name
 * @param prog         program container
 *
 * @return One of errno value.
 */
//==============================================================================
static int find_program(const char *name, const _program_entry_t **prog)
{
        static const size_t kworker_stack_size = _STACK_SIZE_TASK_MIN;
        static const size_t kworker_globals_size = 0;

        static const _program_entry_t kworker = {
                .globals_size = &kworker_globals_size,
                .main = _kworker_process,
                .name = "kworker",
                .stack_size = &kworker_stack_size,
        };

        if (strncmp(name, "kworker", 128) == 0) {
                *prog = &kworker;
                return ESUCC;
        }

#if __OS_APPSET_MODE__ == 2
        /* mini mode: the only program of the application (name is not checked) */
        UNUSED_ARG1(name);
        *prog = &appset_base.table->program_entry[0];
        return ESUCC;
#else
        // programs of attached appsets (appsetfs) are started by path
        const _program_table_desc_t *table = appset_base.table;

        if (is_appset_table_valid(table)) {
                for (size_t i = 0; i < table->number_of_programs; i++) {
                        if (strncmp(table->program_entry[i].name, name, 128) == 0) {
                                *prog = &table->program_entry[i];
                                return ESUCC;
                        }
                }
        }

        return ENOENT;
#endif
}

//==============================================================================
/**
 * @brief  Function allocate global variables for selected process.
 *
 * @param  proc                 process
 * @param  app_ctx_size         size of application context
 * @param  usrprog              program descriptor
 *
 * @return One of errno value.
 */
//==============================================================================
static int allocate_process_globals(_process_t *proc, size_t app_ctx_size, const _program_entry_t *usrprog)
{
        int err = ESUCC;

        const char **pref_ram = _cpuctl_preferred_APP_RAM;
        if (proc->pdata->pref_ram and *proc->pdata->pref_ram) {
                pref_ram = *proc->pdata->pref_ram;
        }

        if (*usrprog->globals_size > 0) {
                res_header_t *mem;
                err = _kzalloc(_MM_PROG, *usrprog->globals_size, 0, pref_ram, _MM_FLAG__DMA, _MM_FLAG__DMA,
                        cast(void *, &mem));
                if (!err) {
                        proc->globals = &mem[1];
                        _process_register_resource(proc, mem);
                }
        }

        if (!err and (app_ctx_size > 0)) {
                res_header_t *ctx;
                err = _kzalloc(_MM_PROG, app_ctx_size, 0, pref_ram, _MM_FLAG__DMA, _MM_FLAG__DMA, cast(void *, &ctx));
                if (!err) {
                        proc->app_ctx = &ctx[1];
                        _process_register_resource(proc, ctx);
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function return process of the current thread.
 *
 * @note   Multicore CPU: thread can be moved to other core between read of the
 *         core number and read of the table, so interrupts are masked.
 *
 * @return Process object or NULL (e.g. idle task).
 */
//==============================================================================
static _process_t *get_active_process(void)
{
#if _CPUCTL_CORE_NUM > 1
        UBaseType_t mask = portSET_INTERRUPT_MASK_FROM_ISR();
        _process_t *proc = active_process[_cpuctl_get_cpu_id()];
        portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
        return proc;
#else
        return active_process[0];
#endif
}

//==============================================================================
/**
 * @brief  Function set error number of the current thread.
 *
 * @param  err          error number
 */
//==============================================================================
void _process_set_errno(int err)
{
#if _CPUCTL_CORE_NUM > 1
        task_data_t *task_data = _task_get_storage_pointer(_THIS_TASK, STORAGE_IDX_TASK_DATA);
        if (task_data) {
                task_data->errnov = err;
        }
#else
        _errno = err;
#endif
}

//==============================================================================
/**
 * @brief  Function return references to variables of the current thread.
 *
 * @note   Multicore CPU: references do not depend on the core, because thread
 *         can be moved to other core before they are used.
 *
 * @param  global       reference to global variables pointer
 * @param  app_ctx      reference to application context pointer
 * @param  errnov       reference to error number
 */
//==============================================================================
void _process_get_runtime_context(void ***global, void ***app_ctx, int **errnov)
{
#if _CPUCTL_CORE_NUM > 1
        _process_t *proc = _task_get_storage_pointer(_THIS_TASK, STORAGE_IDX_PROC);
        task_data_t *task_data = _task_get_storage_pointer(_THIS_TASK, STORAGE_IDX_TASK_DATA);

        *global = &proc->globals;
        *app_ctx = &proc->app_ctx;
        *errnov = &task_data->errnov;
#else
        *global = &_global;
        *app_ctx = &_app_ctx;
        *errnov = &_errno;
#endif
}

//==============================================================================
/**
 * @brief  Function copy task context to standard variables (stdin, stdout, stderr,
 *         global, errno). Function is called when this task is already switched.
 *         See FreeRTOSConfig.h file.
 *
 * @param  task         current task
 * @param  proc         process container
 * @param  task_data    task data
 */
//==============================================================================
void _task_switched_in(void *task, void *proc, void *task_data)
{
        UNUSED_ARG1(task);

        u8_t cpuid = _cpuctl_get_cpu_id();

        active_process[cpuid] = proc;

        if (active_process[cpuid] && task_data && (active_process[cpuid]->header.type == RES_TYPE_PROCESS)) {
                active_process[cpuid]->curr_task = cast(task_data_t *, task_data)->id;
#if _CPUCTL_CORE_NUM == 1
                _errno = cast(task_data_t *, task_data)->errnov;
                _global = active_process[cpuid]->globals;
                _app_ctx = active_process[cpuid]->app_ctx;

        } else {
                _global = NULL;
                _app_ctx = NULL;
                _errno = 0;
#endif
        }
}

//==============================================================================
/**
 * @brief  Function copy standard variables (stdin, stdout, stderr, global, errno)
 *         to task context. Function is called before this task context to be
 *         switched.
 *         See FreeRTOSConfig.h file.
 *
 * @param  task         current task
 * @param  proc         process container
 * @param  task_data    task data
 */
//==============================================================================
void _task_switched_out(void *task, void *proc, void *task_data)
{
        UNUSED_ARG2(task, proc);

        u8_t cpuid = _cpuctl_get_cpu_id();

#if (__OS_MONITOR_CPU_LOAD__ > 0)
        CPU_time += _cpuctl_get_CPU_load_counter_delta();
        account_CPU_time(cpuid, task, active_process[cpuid], task_data);
#endif

        if (active_process[cpuid] && task_data && (active_process[cpuid]->header.type == RES_TYPE_PROCESS)) {
#if _CPUCTL_CORE_NUM == 1
                cast(task_data_t *, task_data)->errnov = _errno;
                active_process[cpuid]->globals = _global;
                active_process[cpuid]->app_ctx = _app_ctx;
#endif
        }
}

/*==============================================================================
  End of file
==============================================================================*/
