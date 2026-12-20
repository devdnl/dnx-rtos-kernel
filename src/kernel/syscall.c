/*==============================================================================
@file    syscall.c

@author  Daniel Zorychta

@brief   System call handling - kernel space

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
         file: doc/license.txt.


==============================================================================*/

#pragma GCC optimize("O3")

/*==============================================================================
  Include files
==============================================================================*/
#include <string.h>
#include "config.h"
#include "fs/fsctrl.h"
#include "fs/vfs.h"
#include "drivers/drvctrl.h"
#include "kernel/syscall.h"
#include "kernel/kwrapper.h"
#include "cpu/cpuctl.h"
#include "kernel/printk.h"
#include "kernel/kpanic.h"
#include "kernel/errno.h"
#include "kernel/time.h"
#include "kernel/khooks.h"
#include "kernel/sysfunc.h"
#include "lib/sys/types.h"
#include "lib/cast.h"
#include "lib/unarg.h"
#include "lib/strlcat.h"
#include "lib/strlcpy.h"
#include "net/netm.h"
#include "mm/shm.h"
#include "lib/misc.h"
#include <build/defs.h>

/*==============================================================================
  Local macros
==============================================================================*/
/* sysconf() variables (the same values as _SC_* constants in libc unistd.h) */
#define SYSCONF_NPROCESSORS_CONF       83
#define SYSCONF_NPROCESSORS_ONLN       84
#define SYSCONF_LEVEL1_DCACHE_LINESIZE 190

/* confstr() variables (values compatible with glibc) */
#define CONFSTR_PATH 0

#define GETARG(type, var)    type var = va_arg(rq->args, type)
#define LOADARG(type)        va_arg(rq->args, type)
#define GETRETURN(type, var) type var = rq->retptr
#define GETTASKHDL()         rq->task
#define GETPROCESS()         (rq->client_proc)
#define GETTHREAD(_tid)      _process_thread_get_container(GETPROCESS(), _tid)
#define UNUSED_RQ()          UNUSED_ARG1(rq)

#define is_proc_valid(proc) (_mm_is_object_in_heap(proc) && ((res_header_t *)proc)->type == RES_TYPE_PROCESS)

#define STDIN_FD  0
#define STDOUT_FD 1
#define STDERR_FD 2

/*
 * Atomic test and set of libc (futex, heap) is done by the kernel (SYSCALL_ATOMICTAS) on CPUs
 * without exclusive access instructions (Cortex-M0+, compiler generates not atomic code for
 * atomic_flag) and on CPUs whose exclusive access does not work between cores (SoC without
 * global exclusive monitor): __DNX_ATOMIC_KERNEL__ in CPUCONFIG_CFLAGS of the CPU (kernel and
 * programs). The same condition is in libc/source/atomic.h of the workspace.
 */
#if defined(__arm__) && (!defined(__ARM_FEATURE_LDREX) || defined(__DNX_ATOMIC_KERNEL__))
#define SYSCALL_ATOMIC_TAS 1
#endif

/*
 * Multicore port: exclusive access instructions (ldrex/strex) protect futex and heap of libc
 * only when the SoC has global exclusive monitor and shared memory is not cached (MPU). Select
 * one in CPUCONFIG_CFLAGS of the CPU: -D__DNX_ATOMIC_KERNEL__ (kernel critical section, shall
 * be atomic between cores, e.g. hardware spinlock) or -D__DNX_ATOMIC_LDREX_SMP__ (ldrex/strex
 * work between cores).
 */
#if (_CPUCTL_CORE_NUM > 1) && !defined(SYSCALL_ATOMIC_TAS) && !defined(__DNX_ATOMIC_LDREX_SMP__)
#error "Multicore CPU: select atomic operations of libc (__DNX_ATOMIC_KERNEL__ or __DNX_ATOMIC_LDREX_SMP__)"
#endif

/*==============================================================================
  Local object types
==============================================================================*/
// SYSCALLS
// clang-format off
typedef enum {
        SYSCALL_GETRUNTIMECTX,          // int errno (_dnxrtctx_t *ctx)
        SYSCALL_MALLOC,                 // int errno (size_t *blk_size, void **alloc_mem)
        SYSCALL_ZALLOC,                 // int errno (size_t *blk_size, void **alloc_mem)
        SYSCALL_FREE,                   // int errno (void *mem)
        SYSCALL_SHMCREATE,              // int errno (const char *key, size_t *size)
        SYSCALL_SHMATTACH,              // int errno (const char *key, void **mem, size_t *size)
        SYSCALL_SHMDETACH,              // int errno (const char *key)
        SYSCALL_SHMDESTROY,             // int errno (const char *key)
        SYSCALL_PROCESSWAIT,            // int errno (const pid_t *pid, int *status, const uint32_t *timeout)
        SYSCALL_PROCESSSTATSEEK,        // int errno (size_t *seek, _process_stat_t *stat)
        SYSCALL_THREADSTAT,             // int errno (pid_t *pid , tid_t *tid, _thread_stat_t *stat)
        SYSCALL_PROCESSSTATPID,         // int errno (pid_t *pid, _process_stat_t *stat)
        SYSCALL_PROCESSGETPID,          // int errno (pid_t *pid)
        SYSCALL_PROCESSGETPRIO,         // int errno (pid_t *pid, int *priority)
        SYSCALL_GETCWD,                 // int errno (char *buf, size_t *size)
        SYSCALL_SETCWD,                 // int errno (const char *cwd)
        SYSCALL_SYSLOGREAD,             // int errno (char *str, size_t *len, const struct timeval *from, struct timeval *current, size_t *count)
        SYSCALL_THREADCREATE,           // int errno (thread_func_t, _thread_attr_t *attr, void *arg, tid_t *tid)
        SYSCALL_SEMAPHOREOPEN,          // int errno (const size_t *cnt_max, const size_t *cnt_init, int *fd, int *flags)
        SYSCALL_SEMAPHOREWAIT,          // int errno (int *fd_semaphore, uint32_t *timeout)
        SYSCALL_SEMAPHORESIGNAL,        // int errno (int *fd_semaphore)
        SYSCALL_SEMAPHOREGETVALUE,      // int errno (int *fd_semaphore, size_t *value)
        SYSCALL_MUTEXOPEN,              // int errno (const enum kmtx_type *mt, int *fd, int *flags)
        SYSCALL_MUTEXLOCK,              // int errno (int *mutex, uint32_t *timeout)
        SYSCALL_MUTEXUNLOCK,            // int errno (int *mutex)
        SYSCALL_CLOSE,                  // int errno (int *fd)
        SYSCALL_QUEUEOPEN,              // int errno (const size_t *length, const size_t *item_size, int *fd, int *flags)
        SYSCALL_QUEUERESET,             // int errno (int *fd_queue)
        SYSCALL_QUEUESEND,              // int errno (int *fd_queue, const void *item, const uint32_t *timeout)
        SYSCALL_QUEUERECEIVE,           // int errno (int *fd_queue, void *item, const uint32_t *timeout)
        SYSCALL_QUEUERECEIVEPEEK,       // int errno (int *fd_queue, void *item, const uint32_t *timeout)
        SYSCALL_QUEUEITEMSCOUNT,        // int errno (int *fd_queue, size_t *count)
        SYSCALL_QUEUEFREESPACE,         // int errno (int *fd_queue, size_t *count)
        SYSCALL_THREADKILL,             // int errno (tid_t *tid)
        SYSCALL_PROCESSCREATE,          // int errno (const char *command, _process_attr_t *attr, pid_t *pid)
        SYSCALL_PROCESSKILL,            // int errno (const pid_t *pid)
        SYSCALL_PROCESSABORT,           // int errno (void)
        SYSCALL_PROCESSEXIT,            // int errno (int *status)
        SYSCALL_MOUNT,                  // int errno (const char *FS_name, const char *src_path, const char *mount_point, const char *options)
        SYSCALL_UMOUNT,                 // int errno (const char *mount_point)
        SYSCALL_MKNOD,                  // int errno (const char *pathname, const char *mod_name, int *major, int *minor)
        SYSCALL_GETMNTENTRY,            // int errno (size_t *seek, struct mntent *mntent)
        SYSCALL_MKFIFO,                 // int errno (const char *pathname, mode_t *mode)
        SYSCALL_DIRSEEK,                // int errno (int *fd_dir, const uint32_t *seek)
        SYSCALL_DIRTELL,                // int errno (int *fd_dir, u32_t *pos)
        SYSCALL_DIRREAD,                // int errno (int *fd_dir, dirent_t **dirent)
        SYSCALL_REMOVE,                 // int errno (const char *path)
        SYSCALL_RENAME,                 // int errno (const char *old_name, const char *new_name)
        SYSCALL_CHMOD,                  // int errno (const char *pathname, mode_t *mode)
        SYSCALL_CHOWN,                  // int errno (const char *pathname, uid_t *owner, gid_t *group)
        SYSCALL_STATFS,                 // int errno (const char *path, struct statfs *buf)
        SYSCALL_STAT,                   // int errno (const char *pathname, struct stat *buf)
        SYSCALL_FSTAT,                  // int errno (int *fd, struct stat *buf)
        SYSCALL_OPEN,                   // int errno (int *fd, const char *path, int flags, mode_t mode)
        SYSCALL_WRITE,                  // int errno (int *fd, const void *src, size_t *count, size_t *written)
        SYSCALL_READ,                   // int errno (int *fd, void *dst, size_t *count, size_t *read)
        SYSCALL_SEEK64,                 // int errno (int *fd, i64_t *seek, int *origin)
        SYSCALL_IOCTL,                  // int errno (int *fd, int *request, va_list *arg)
        SYSCALL_FLUSH,                  // int errno (int *fd)
        SYSCALL_SYNC,                   // int errno (void)
        SYSCALL_GETTIMEOFDAY,           // int errno (struct timeval *tv, struct timezone *tz)
        SYSCALL_SETTIMEOFDAY,           // int errno (const struct timeval *tv, const struct timezone *tz)
        SYSCALL_DRIVERINIT,             // int errno (const char *mod_name, int *major, int *minor, const char *node_path, const char *config)
        SYSCALL_DRIVERRELEASE,          // int errno (const char *mod_name, int *major, int *minor)
        SYSCALL_KERNELPANICINFO,        // int errno (kernel_panic_info_t *info)
        SYSCALL_NETADD,                 // int errno (char *netname, NET_family_t *family, const char *if_path)
        SYSCALL_NETRM,                  // int errno (char *netname)
        SYSCALL_NETIFLIST,              // int errno (char *netname[], size_t *netname_len, size_t *count)
        SYSCALL_NETIFUP,                // int errno (const char *netname, const NET_generic_config_t *config, size_t *config_size)
        SYSCALL_NETIFDOWN,              // int errno (const char *netname)
        SYSCALL_NETIFSTATUS,            // int errno (const char *netname, NET_family_t *family, NET_generic_status_t *status, size_t *status_size)
        SYSCALL_NETGETHOSTBYNAME,       // int errno (const char *netname, const char *name, void *addr, size_t *addr_size)
        SYSCALL_NETSOCKETCREATE,        // int errno (int *fd, const char *netname, NET_socket_type_t *type, u8_t *protocol)
        SYSCALL_NETBIND,                // int errno (int *fd, const NET_generic_sockaddr_t *addr, size_t *addr_size)
        SYSCALL_NETLISTEN,              // int errno (int *fd)
        SYSCALL_NETACCEPT,              // int errno (int *fd, int *new_fd)
        SYSCALL_NETRECV,                // int errno (int *fd, void *buf, size_t *len, NET_flags_t *flags, size_t *rcved)
        SYSCALL_NETSEND,                // int errno (int *fd, const void *buf,size_t *len, NET_flags_t *flags, size_t *sent)
        SYSCALL_NETSETOPT,              // int errno (int *fd, int *level, int *optname, const void *optval, size_t *optlen)
        SYSCALL_NETGETOPT,              // int errno (int *fd, int *level, int *optname, void *optval, size_t *optlen)
        SYSCALL_NETCONNECT,             // int errno (int *fd, const NET_generic_sockaddr_t *addr, size_t *addr_size)
        SYSCALL_NETDISCONNECT,          // int errno (int *fd)
        SYSCALL_NETSHUTDOWN,            // int errno (int *fd, NET_shut_t *how)
        SYSCALL_NETSENDTO,              // int errno (int *fd, const void *buf, size_t *len, NET_flags_t *flags, const NET_generic_sockaddr_t *to_sockaddr, size_t *to_sockaddr_size, size_t *sent)
        SYSCALL_NETRECVFROM,            // int errno (int *fd, void *buf, size_t *len, NET_flags_t *flags, NET_generic_sockaddr_t *from_sockaddr, size_t *from_sockaddr_size, size_t *rcved)
        SYSCALL_NETGETADDRESS,          // int errno (int *fd, NET_generic_sockaddr_t *addr, size_t *addr_size)
        SYSCALL_NETHTON16,              // int errno (NET_family_t *family, uint16_t *value_in, uint16_t *value_out)
        SYSCALL_NETHTON32,              // int errno (NET_family_t *family, uint32_t *value_in, uint32_t *value_out)
        SYSCALL_NETHTON64,              // int errno (NET_family_t *family, uint64_t *value_in, uint64_t *value_out)
        SYSCALL_MSLEEP,                 // int errno (const uint32_t *mseconds)
        SYSCALL_USLEEP,                 // int errno (const uint32_t *useconds)
        SYSCALL_GETUID,                 // int errno (uid_t *uid)
        SYSCALL_GETGID,                 // int errno (gid_t *gid)
        SYSCALL_GETMEMDETAILS,          // int errno (memstat_t *stat)
        SYSCALL_GETMODMEMUSAGE,         // int errno (uint *module, int32_t *usage)
        SYSCALL_GETUPTIMEMS,            // int errno (clock_t *uptime_ms)
        SYSCALL_GETAVGCPULOAD,          // int errno (_avg_CPU_load_t *stat)
        SYSCALL_GETPLATFORMNAME,        // int errno (const char **ref)
        SYSCALL_GETOSNAME,              // int errno (const char **ref)
        SYSCALL_GETOSVER,               // int errno (const char **ref)
        SYSCALL_GETOSCOMMITHASH,        // int errno (const char **ref)
        SYSCALL_GETKERNELNAME,          // int errno (const char **ref)
        SYSCALL_GETKERNELVER,           // int errno (const char **ref)
        SYSCALL_GETHOSTNAME,            // int errno (char *buf, size_t *buf_len)
        SYSCALL_SETHOSTNAME,            // int errno (char *hostname)
        SYSCALL_GETDRIVERNAME,          // int errno (size_t *modno, const char **name_ref)
        SYSCALL_GETDRIVERID,            // int errno (const char *name, size_t *driver_id)
        SYSCALL_GETDRIVERCOUNT,         // int errno (size_t *count)
        SYSCALL_GETDRIVERINSTANCES,     // int errno (size_t id, size_t *count)
        SYSCALL_SYSTEMRESTART,          // int errno (void)
        SYSCALL_SYSTEMSHUTDOWN,         // int errno (void)
        SYSCALL_SYSLOGCLEAR,            // int errno (void)
        SYSCALL_GETACTIVETHREAD,        // int errno (tid_t *tid)
        SYSCALL_THREADEXIT,             // int errno (int *status)
        SYSCALL_SCHEDULERLOCK,          // int errno (void)
        SYSCALL_SCHEDULERUNLOCK,        // int errno (void)
        SYSCALL_THREADJOIN,             // int errno (const tid_t *tid , int *status, const uint32_t *timeout)
        SYSCALL_ISHEAPADDR,             // int errno (const void *addr)
        SYSCALL_CACHEFLUSH,             // int errno (void)
        SYSCALL_REBOOTTOADDR,           // int errno (const void *addr)
        SYSCALL_LOWPOWERMODE,           // int errno (const int *mode)
        SYSCALL_MEMREGIONINFO,          // int errno (size_t idx, _mm_region_info_t *region_info)
        SYSCALL_PINTHREADTOCORE,        // int errno (pid_t *pid , tid_t *tid, u32_t *core_mask)
        SYSCALL_GETCURRENTCORE,         // int errno (u8_t *core)
        SYSCALL_GETCPUCORECOUNT,        // int errno (u8_t *core_count)
        SYSCALL_SYSCONF,                // int errno (const int *name, long *value)
        SYSCALL_ATOMICTAS,              // int errno (u8_t *flag): 0 when flag set by caller, EBUSY when flag already set
        SYSCALL_CONFSTR,                // int errno (const int *name, const char **ref)
        SYSCALL_SETUID,                 // int errno (const uid_t *uid, const bool *thread)
        SYSCALL_SETGID,                 // int errno (const gid_t *gid, const bool *thread)
        SYSCALL_UMASK,                  // int errno (const mode_t *mask (NULL: get), mode_t *old)
        SYSCALL_GETEUID,                // int errno (uid_t *uid)
        SYSCALL_GETEGID,                // int errno (gid_t *gid)
        SYSCALL_NETGETPEERCRED,         // int errno (int *fd, NETM_credentials_t *cred)
        SYSCALL_PROCESSWAITCHILD,       // int errno (pid_t *pid, int *status, const uint32_t *timeout)
        SYSCALL_PROCESSTERMINATE,       // int errno (const pid_t *pid)
        SYSCALL_PROCESSTERMREQUESTED,   // int errno (bool *requested)
        _SYSCALL_COUNT,
} syscall_t;
// clang-format on

typedef struct {
        _process_t *client_proc;
        tid_t client_thread;
        syscall_t syscall_no;
        va_list args;
} syscallrq_t;

typedef int (*syscallfunc_t)(syscallrq_t *);

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int syscall_do(void *rq);

static int syscall_mount(syscallrq_t *rq);
static int syscall_umount(syscallrq_t *rq);
static int syscall_getmntentry(syscallrq_t *rq);
static int syscall_mknod(syscallrq_t *rq);
static int syscall_mkfifo(syscallrq_t *rq);
static int syscall_dirread(syscallrq_t *rq);
static int syscall_remove(syscallrq_t *rq);
static int syscall_rename(syscallrq_t *rq);
static int syscall_chmod(syscallrq_t *rq);
static int syscall_chown(syscallrq_t *rq);
static int syscall_statfs(syscallrq_t *rq);
static int syscall_stat(syscallrq_t *rq);
static int syscall_fstat(syscallrq_t *rq);
static int syscall_open(syscallrq_t *rq);
static int syscall_close(syscallrq_t *rq);
static int syscall_write(syscallrq_t *rq);
static int syscall_read(syscallrq_t *rq);
static int syscall_seek64(syscallrq_t *rq);
static int syscall_ioctl(syscallrq_t *rq);
static int syscall_flush(syscallrq_t *rq);
static int syscall_sync(syscallrq_t *rq);
static int syscall_gettimeofday(syscallrq_t *rq);
static int syscall_settimeofday(syscallrq_t *rq);
static int syscall_driverinit(syscallrq_t *rq);
static int syscall_driverrelease(syscallrq_t *rq);
static int syscall_malloc(syscallrq_t *rq);
static int syscall_zalloc(syscallrq_t *rq);
static int syscall_free(syscallrq_t *rq);
static int syscall_syslogread(syscallrq_t *rq);
static int syscall_kernelpanicinfo(syscallrq_t *rq);
static int syscall_processcreate(syscallrq_t *rq);
static int syscall_processkill(syscallrq_t *rq);
static int syscall_processwait(syscallrq_t *rq);
static int syscall_processwaitchild(syscallrq_t *rq);
static int syscall_processterminate(syscallrq_t *rq);
static int syscall_processtermrequested(syscallrq_t *rq);
static int syscall_processstatseek(syscallrq_t *rq);
static int syscall_processstatpid(syscallrq_t *rq);
static int syscall_processgetpid(syscallrq_t *rq);
static int syscall_processgetprio(syscallrq_t *rq);
static int syscall_processabort(syscallrq_t *rq);
static int syscall_processexit(syscallrq_t *rq);
static int syscall_threadstat(syscallrq_t *rq);
static int syscall_getcwd(syscallrq_t *rq);
static int syscall_setcwd(syscallrq_t *rq);
static int syscall_threadcreate(syscallrq_t *rq);
static int syscall_threadkill(syscallrq_t *rq);
static int syscall_semaphoreopen(syscallrq_t *rq);
static int syscall_mutexopen(syscallrq_t *rq);
static int syscall_queueopen(syscallrq_t *rq);
static int syscall_netifadd(syscallrq_t *rq);
static int syscall_netifrm(syscallrq_t *rq);
static int syscall_netiflist(syscallrq_t *rq);
static int syscall_netifup(syscallrq_t *rq);
static int syscall_netifdown(syscallrq_t *rq);
static int syscall_netifstatus(syscallrq_t *rq);
static int syscall_netsocketcreate(syscallrq_t *rq);
static int syscall_netbind(syscallrq_t *rq);
static int syscall_netlisten(syscallrq_t *rq);
static int syscall_netaccept(syscallrq_t *rq);
static int syscall_netrecv(syscallrq_t *rq);
static int syscall_netsend(syscallrq_t *rq);
static int syscall_netgethostbyname(syscallrq_t *rq);
static int syscall_netsetopt(syscallrq_t *rq);
static int syscall_netgetopt(syscallrq_t *rq);
static int syscall_netconnect(syscallrq_t *rq);
static int syscall_netdisconnect(syscallrq_t *rq);
static int syscall_netshutdown(syscallrq_t *rq);
static int syscall_netsendto(syscallrq_t *rq);
static int syscall_netrecvfrom(syscallrq_t *rq);
static int syscall_netgetaddress(syscallrq_t *rq);
static int syscall_netgetpeercred(syscallrq_t *rq);
static int syscall_nethton16(syscallrq_t *rq);
static int syscall_nethton32(syscallrq_t *rq);
static int syscall_nethton64(syscallrq_t *rq);
static int syscall_shmcreate(syscallrq_t *rq);
static int syscall_shmattach(syscallrq_t *rq);
static int syscall_shmdetach(syscallrq_t *rq);
static int syscall_shmdestroy(syscallrq_t *rq);
static int syscall_msleep(syscallrq_t *rq);
static int syscall_usleep(syscallrq_t *rq);
static int syscall_getgid(syscallrq_t *rq);
static int syscall_getuid(syscallrq_t *rq);
static int syscall_getmemdetails(syscallrq_t *rq);
static int syscall_getmodmemusage(syscallrq_t *rq);
static int syscall_getavgcpuload(syscallrq_t *rq);
static int syscall_getplatformname(syscallrq_t *rq);
static int syscall_getosname(syscallrq_t *rq);
static int syscall_getosver(syscallrq_t *rq);
static int syscall_getoscommithash(syscallrq_t *rq);
static int syscall_getkernelname(syscallrq_t *rq);
static int syscall_getkernelver(syscallrq_t *rq);
static int syscall_gethostname(syscallrq_t *rq);
static int syscall_sethostname(syscallrq_t *rq);
static int syscall_getdrivername(syscallrq_t *rq);
static int syscall_getdriverid(syscallrq_t *rq);
static int syscall_getdrivercount(syscallrq_t *rq);
static int syscall_getdriverinstances(syscallrq_t *rq);
static int syscall_systemrestart(syscallrq_t *rq);
static int syscall_systemshutdown(syscallrq_t *rq);
static int syscall_syslogclear(syscallrq_t *rq);
static int syscall_getactivethread(syscallrq_t *rq);
static int syscall_threadexit(syscallrq_t *rq);
static int syscall_semaphorewait(syscallrq_t *rq);
static int syscall_semaphoresignal(syscallrq_t *rq);
static int syscall_semaphoregetvalue(syscallrq_t *rq);
static int syscall_mutexlock(syscallrq_t *rq);
static int syscall_mutexunlock(syscallrq_t *rq);
static int syscall_queuereset(syscallrq_t *rq);
static int syscall_queuesend(syscallrq_t *rq);
static int syscall_queuereceive(syscallrq_t *rq);
static int syscall_queuereceviepeek(syscallrq_t *rq);
static int syscall_queueitemscount(syscallrq_t *rq);
static int syscall_queuefreespace(syscallrq_t *rq);
static int syscall_dirtell(syscallrq_t *rq);
static int syscall_dirseek(syscallrq_t *rq);
static int syscall_schedulerlock(syscallrq_t *rq);
static int syscall_schedulerunlock(syscallrq_t *rq);
static int syscall_threadjoin(syscallrq_t *rq);
static int syscall_isheapaddr(syscallrq_t *rq);
static int syscall_cacheflush(syscallrq_t *rq);
static int syscall_reboottoaddr(syscallrq_t *rq);
static int syscall_lowpowermode(syscallrq_t *rq);
static int syscall_memregioninfo(syscallrq_t *rq);
static int syscall_pinthreadtocore(syscallrq_t *rq);
static int syscall_getcurrentcore(syscallrq_t *rq);
static int syscall_getcpucorecount(syscallrq_t *rq);
static int syscall_sysconf(syscallrq_t *rq);
static int syscall_confstr(syscallrq_t *rq);
static int syscall_setuid(syscallrq_t *rq);
static int syscall_setgid(syscallrq_t *rq);
static int syscall_umask(syscallrq_t *rq);
static int syscall_geteuid(syscallrq_t *rq);
static int syscall_getegid(syscallrq_t *rq);
#if __OS_ENABLE_PERMISSIONS__ == _YES_
static bool syscall_is_root_only(syscall_t syscall);
static int access_check(const struct vfs_path *path, int amode);
static int access_check_parent(const struct vfs_path *path, int amode);
static int open_access_check(const struct vfs_path *path, int flags);
#endif

/*==============================================================================
  Local objects
==============================================================================*/
/* syscall table */
#if __OS_APPSET_MODE__ > 0
/* appset linked with kernel: only syscalls used by programs are dispatched (generated) */
#pragma GCC diagnostic ignored "-Wunused-function"
static int syscall_call(u8_t no, syscallrq_t *rq)
{
        switch (no) {
#include <build/appset_syscalls.h>
        default:
                return ENOSYS;
        }
}
#else
static const syscallfunc_t syscalltab[] = {
        [SYSCALL_GETRUNTIMECTX] = NULL, // handled directly by syscall function
        [SYSCALL_MOUNT] = syscall_mount,
        [SYSCALL_UMOUNT] = syscall_umount,
        [SYSCALL_SHMCREATE] = syscall_shmcreate,
        [SYSCALL_SHMATTACH] = syscall_shmattach,
        [SYSCALL_SHMDETACH] = syscall_shmdetach,
        [SYSCALL_SHMDESTROY] = syscall_shmdestroy,
        [SYSCALL_GETMNTENTRY] = syscall_getmntentry,
        [SYSCALL_MKNOD] = syscall_mknod,
        [SYSCALL_MKFIFO] = syscall_mkfifo,
        [SYSCALL_CLOSE] = syscall_close,
        [SYSCALL_DIRREAD] = syscall_dirread,
        [SYSCALL_REMOVE] = syscall_remove,
        [SYSCALL_RENAME] = syscall_rename,
        [SYSCALL_CHMOD] = syscall_chmod,
        [SYSCALL_CHOWN] = syscall_chown,
        [SYSCALL_STATFS] = syscall_statfs,
        [SYSCALL_STAT] = syscall_stat,
        [SYSCALL_FSTAT] = syscall_fstat,
        [SYSCALL_OPEN] = syscall_open,
        [SYSCALL_WRITE] = syscall_write,
        [SYSCALL_READ] = syscall_read,
        [SYSCALL_SEEK64] = syscall_seek64,
        [SYSCALL_IOCTL] = syscall_ioctl,
        [SYSCALL_FLUSH] = syscall_flush,
        [SYSCALL_SYNC] = syscall_sync,
        [SYSCALL_GETTIMEOFDAY] = syscall_gettimeofday,
        [SYSCALL_SETTIMEOFDAY] = syscall_settimeofday,
        [SYSCALL_DRIVERINIT] = syscall_driverinit,
        [SYSCALL_DRIVERRELEASE] = syscall_driverrelease,
        [SYSCALL_MALLOC] = syscall_malloc,
        [SYSCALL_ZALLOC] = syscall_zalloc,
        [SYSCALL_FREE] = syscall_free,
        [SYSCALL_SYSLOGREAD] = syscall_syslogread,
        [SYSCALL_KERNELPANICINFO] = syscall_kernelpanicinfo,
        [SYSCALL_PROCESSCREATE] = syscall_processcreate,
        [SYSCALL_PROCESSKILL] = syscall_processkill,
        [SYSCALL_PROCESSWAIT] = syscall_processwait,
        [SYSCALL_PROCESSSTATSEEK] = syscall_processstatseek,
        [SYSCALL_PROCESSSTATPID] = syscall_processstatpid,
        [SYSCALL_PROCESSGETPID] = syscall_processgetpid,
        [SYSCALL_PROCESSGETPRIO] = syscall_processgetprio,
        [SYSCALL_PROCESSABORT] = syscall_processabort,
        [SYSCALL_PROCESSEXIT] = syscall_processexit,
        [SYSCALL_THREADSTAT] = syscall_threadstat,
        [SYSCALL_GETCWD] = syscall_getcwd,
        [SYSCALL_SETCWD] = syscall_setcwd,
        [SYSCALL_THREADCREATE] = syscall_threadcreate,
        [SYSCALL_THREADKILL] = syscall_threadkill,
        [SYSCALL_SEMAPHOREOPEN] = syscall_semaphoreopen,
        [SYSCALL_MUTEXOPEN] = syscall_mutexopen,
        [SYSCALL_QUEUEOPEN] = syscall_queueopen,
        [SYSCALL_NETADD] = syscall_netifadd,
        [SYSCALL_NETRM] = syscall_netifrm,
        [SYSCALL_NETIFLIST] = syscall_netiflist,
        [SYSCALL_NETIFUP] = syscall_netifup,
        [SYSCALL_NETIFDOWN] = syscall_netifdown,
        [SYSCALL_NETIFSTATUS] = syscall_netifstatus,
        [SYSCALL_NETSOCKETCREATE] = syscall_netsocketcreate,
        [SYSCALL_NETBIND] = syscall_netbind,
        [SYSCALL_NETLISTEN] = syscall_netlisten,
        [SYSCALL_NETACCEPT] = syscall_netaccept,
        [SYSCALL_NETRECV] = syscall_netrecv,
        [SYSCALL_NETSEND] = syscall_netsend,
        [SYSCALL_NETGETHOSTBYNAME] = syscall_netgethostbyname,
        [SYSCALL_NETSETOPT] = syscall_netsetopt,
        [SYSCALL_NETGETOPT] = syscall_netgetopt,
        [SYSCALL_NETCONNECT] = syscall_netconnect,
        [SYSCALL_NETDISCONNECT] = syscall_netdisconnect,
        [SYSCALL_NETSHUTDOWN] = syscall_netshutdown,
        [SYSCALL_NETSENDTO] = syscall_netsendto,
        [SYSCALL_NETRECVFROM] = syscall_netrecvfrom,
        [SYSCALL_NETGETADDRESS] = syscall_netgetaddress,
        [SYSCALL_NETHTON16] = syscall_nethton16,
        [SYSCALL_NETHTON32] = syscall_nethton32,
        [SYSCALL_NETHTON64] = syscall_nethton64,
        [SYSCALL_MSLEEP] = syscall_msleep,
        [SYSCALL_USLEEP] = syscall_usleep,
        [SYSCALL_GETGID] = syscall_getgid,
        [SYSCALL_GETUID] = syscall_getuid,
        [SYSCALL_GETMEMDETAILS] = syscall_getmemdetails,
        [SYSCALL_GETMODMEMUSAGE] = syscall_getmodmemusage,
        [SYSCALL_GETUPTIMEMS] = NULL,
        [SYSCALL_GETAVGCPULOAD] = syscall_getavgcpuload,
        [SYSCALL_GETPLATFORMNAME] = syscall_getplatformname,
        [SYSCALL_GETOSNAME] = syscall_getosname,
        [SYSCALL_GETOSVER] = syscall_getosver,
        [SYSCALL_GETOSCOMMITHASH] = syscall_getoscommithash,
        [SYSCALL_GETKERNELNAME] = syscall_getkernelname,
        [SYSCALL_GETKERNELVER] = syscall_getkernelver,
        [SYSCALL_GETHOSTNAME] = syscall_gethostname,
        [SYSCALL_SETHOSTNAME] = syscall_sethostname,
        [SYSCALL_GETDRIVERNAME] = syscall_getdrivername,
        [SYSCALL_GETDRIVERID] = syscall_getdriverid,
        [SYSCALL_GETDRIVERCOUNT] = syscall_getdrivercount,
        [SYSCALL_GETDRIVERINSTANCES] = syscall_getdriverinstances,
        [SYSCALL_SYSTEMRESTART] = syscall_systemrestart,
        [SYSCALL_SYSTEMSHUTDOWN] = syscall_systemshutdown,
        [SYSCALL_SYSLOGCLEAR] = syscall_syslogclear,
        [SYSCALL_GETACTIVETHREAD] = syscall_getactivethread,
        [SYSCALL_THREADEXIT] = syscall_threadexit,
        [SYSCALL_SEMAPHOREWAIT] = syscall_semaphorewait,
        [SYSCALL_SEMAPHORESIGNAL] = syscall_semaphoresignal,
        [SYSCALL_SEMAPHOREGETVALUE] = syscall_semaphoregetvalue,
        [SYSCALL_MUTEXLOCK] = syscall_mutexlock,
        [SYSCALL_MUTEXUNLOCK] = syscall_mutexunlock,
        [SYSCALL_QUEUERESET] = syscall_queuereset,
        [SYSCALL_QUEUESEND] = syscall_queuesend,
        [SYSCALL_QUEUERECEIVE] = syscall_queuereceive,
        [SYSCALL_QUEUERECEIVEPEEK] = syscall_queuereceviepeek,
        [SYSCALL_QUEUEITEMSCOUNT] = syscall_queueitemscount,
        [SYSCALL_QUEUEFREESPACE] = syscall_queuefreespace,
        [SYSCALL_DIRSEEK] = syscall_dirseek,
        [SYSCALL_DIRTELL] = syscall_dirtell,
        [SYSCALL_SCHEDULERLOCK] = syscall_schedulerlock,
        [SYSCALL_SCHEDULERUNLOCK] = syscall_schedulerunlock,
        [SYSCALL_THREADJOIN] = syscall_threadjoin,
        [SYSCALL_ISHEAPADDR] = syscall_isheapaddr,
        [SYSCALL_CACHEFLUSH] = syscall_cacheflush,
        [SYSCALL_REBOOTTOADDR] = syscall_reboottoaddr,
        [SYSCALL_LOWPOWERMODE] = syscall_lowpowermode,
        [SYSCALL_MEMREGIONINFO] = syscall_memregioninfo,
        [SYSCALL_PINTHREADTOCORE] = syscall_pinthreadtocore,
        [SYSCALL_GETCURRENTCORE] = syscall_getcurrentcore,
        [SYSCALL_GETCPUCORECOUNT] = syscall_getcpucorecount,
        [SYSCALL_SYSCONF] = syscall_sysconf,
        [SYSCALL_ATOMICTAS] = NULL,
        [SYSCALL_CONFSTR] = syscall_confstr,
        [SYSCALL_SETUID] = syscall_setuid,
        [SYSCALL_SETGID] = syscall_setgid,
        [SYSCALL_UMASK] = syscall_umask,
        [SYSCALL_GETEUID] = syscall_geteuid,
        [SYSCALL_GETEGID] = syscall_getegid,
        [SYSCALL_NETGETPEERCRED] = syscall_netgetpeercred,
        [SYSCALL_PROCESSWAITCHILD] = syscall_processwaitchild,
        [SYSCALL_PROCESSTERMINATE] = syscall_processterminate,
        [SYSCALL_PROCESSTERMREQUESTED] = syscall_processtermrequested,
};
#endif

/*==============================================================================
  Exported objects
==============================================================================*/
const char *const dnx_RTOS_version = DNX_RTOS_VERSION;
const char *const dnx_RTOS_name = "dnx RTOS";
const char *const dnx_RTOS_commit_hash = COMMIT_HASH;
const char *const dnx_RTOS_platform_name = _CPUCTL_PLATFORM_NAME;
struct reboot_to_address reboot_address;

/*==============================================================================
  External objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Initialize system calls.
 */
//==============================================================================
int _syscall_init(void)
{
        return 0;
}

//==============================================================================
/**
 * @brief  Function call selected syscall [USERSPACE].
 *
 * @note   Function address is stored in the vector table entry _KVECTOR_SYSCALL
 *         (kernel/kvectors.h). Programs (libc) call the function by this entry.
 *
 * @param  syscall      syscall number
 * @param  ...          additional arguments
 *
 * @return Operation status (errno value).
 */
//==============================================================================
#if defined(ARCH_posix) || (__OS_APPSET_MODE__ > 0)
/* in the POSIX simulator the syscall() name is used by the host library;
   appset linked with kernel (__OS_APPSET_MODE__ > 0) */
#define syscall_entry _dnx_syscall
#else
#define syscall_entry syscall
#endif

int syscall_entry(syscall_t syscall, va_list args)
{
        int err = ENOSYS;
        u8_t cpuid = _cpuctl_get_cpu_id();

        if (syscall == SYSCALL_GETRUNTIMECTX) {
                /*
                 * NOTE: handled separately because this syscall should work as
                 *       fast as possible.
                 */

                _dnxrtctx_t *ctx = va_arg(args, _dnxrtctx_t *);
                ctx->global_ref = &_global[cpuid];
                ctx->errno_ref = &_errno[cpuid];
                ctx->app_ctx_ref = &_app_ctx[cpuid];
                err = 0;

        } else if (syscall == SYSCALL_GETUPTIMEMS) {

                clock_t *uptime_ms = va_arg(args, clock_t *);
                if (uptime_ms) {
                        *uptime_ms = _kernel_get_uptime_ms();
                        err = 0;
                } else {
                        err = EINVAL;
                        _errno[cpuid] = err;
                }

        } else if (syscall == SYSCALL_ATOMICTAS) {
#if defined(SYSCALL_ATOMIC_TAS)
                /*
                 * NOTE: atomic test and set of a flag (futex, heap of libc),
                 *       see SYSCALL_ATOMIC_TAS.
                 *       Critical section is atomic also between cores of SMP
                 *       port (RP2040: interrupts disabled and hardware spinlock).
                 *       The flag is written only when cleared, because owner
                 *       clears the flag without the syscall.
                 */
                volatile u8_t *flag = va_arg(args, volatile u8_t *);
                err = EBUSY;

                _critical_section_begin();
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (*flag == 0) {
                        *flag = 1;
                        err = 0;
                }
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                _critical_section_end();
#else
                /* libc uses exclusive access instructions (checked by libc) */
                err = ENOSYS;
#endif
        } else if (syscall < _SYSCALL_COUNT) {
                _process_clean_up_killed_processes();

                syscallrq_t syscallrq = {
                        .syscall_no = syscall,
                        .args = args,
                };

                _process_get_syscall_context(&syscallrq.client_proc, &syscallrq.client_thread);

                err = syscall_do(&syscallrq);
                if (err) {
                        _errno[cpuid] = err;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function is called in thread and realize requested syscall.
 *
 * @param  rq           request information
 *
 * @return Operation status (errno value).
 */
//==============================================================================
static int syscall_do(void *rq)
{
        syscallrq_t *sysrq = rq;

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        if (syscall_is_root_only(sysrq->syscall_no)) {
                uid_t uid;
                _process_get_credentials(&uid, NULL);
                if (uid != 0) {
                        return EPERM;
                }
        }
#endif

        _process_enter_kernelspace(sysrq->client_proc, sysrq->client_thread, sysrq->syscall_no);
#if __OS_APPSET_MODE__ > 0
        int err = syscall_call(sysrq->syscall_no, sysrq);
#else
        int err = syscalltab[sysrq->syscall_no](sysrq);
#endif
        _process_exit_kernelspace(sysrq->client_proc, sysrq->client_thread);

        return err;
}

//==============================================================================
/**
 * @brief  This syscall mount selected file system to selected path.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_mount(syscallrq_t *rq)
{
        GETARG(const char *, FS_name);

        struct vfs_path src_path;
        src_path.CWD = _process_get_CWD(GETPROCESS());
        src_path.PATH = LOADARG(const char *);

        struct vfs_path mount_point;
        mount_point.CWD = src_path.CWD;
        mount_point.PATH = LOADARG(const char *);

        GETARG(const char *, opts);

        return _mount(FS_name, &src_path, &mount_point, opts);
}

//==============================================================================
/**
 * @brief  This syscall unmount selected file system.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_umount(syscallrq_t *rq)
{
        struct vfs_path mount_point;
        mount_point.CWD = _process_get_CWD(GETPROCESS());
        mount_point.PATH = LOADARG(const char *);

        return _umount(&mount_point);
}

//==============================================================================
/**
 * @brief  This syscall return information about selected file system.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getmntentry(syscallrq_t *rq)
{
#if __OS_ENABLE_STATFS__ == _YES_
        GETARG(int *, seek);
        GETARG(struct mntent *, mntent);

        return _vfs_getmntentry(*seek, mntent);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall create device node.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_mknod(syscallrq_t *rq)
{
        struct vfs_path pathname;
        pathname.CWD = _process_get_CWD(GETPROCESS());
        pathname.PATH = LOADARG(const char *);
        GETARG(const char *, mod_name);
        GETARG(int *, major);
        GETARG(int *, minor);

        return _vfs_mknod(&pathname, _dev_t__create(_module_get_ID(mod_name), *major, *minor));
}

//==============================================================================
/**
 * @brief  This syscall create FIFO pipe.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_mkfifo(syscallrq_t *rq)
{
#if __OS_ENABLE_MKFIFO__ == _YES_
        struct vfs_path path;
        path.CWD = _process_get_CWD(GETPROCESS());
        path.PATH = LOADARG(const char *);
        GETARG(mode_t *, mode);

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        int err = access_check_parent(&path, _VFS_W_OK);
        if (err) {
                return err;
        }

        return _vfs_mkfifo(&path, *mode & S_IPMT & ~_process_umask(NULL));
#else
        return _vfs_mkfifo(&path, *mode & S_IPMT);
#endif
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall read selected directory.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_dirread(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(dirent_t **, dirent);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_DIR) {
                        err = _vfs_readdir(res->self, dirent);

                } else {
                        err = EINVAL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall remove selected file.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_remove(syscallrq_t *rq)
{
        struct vfs_path path;
        path.CWD = _process_get_CWD(GETPROCESS());
        path.PATH = LOADARG(const char *);

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        int err = access_check_parent(&path, _VFS_W_OK);
        if (err) {
                return err;
        }
#endif
        return _vfs_remove(&path);
}

//==============================================================================
/**
 * @brief  This syscall rename selected file.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_rename(syscallrq_t *rq)
{
#if __OS_ENABLE_RENAME__ == _YES_
        struct vfs_path oldname;
        oldname.CWD = _process_get_CWD(GETPROCESS());
        oldname.PATH = LOADARG(const char *);

        struct vfs_path newname;
        newname.CWD = _process_get_CWD(GETPROCESS());
        newname.PATH = LOADARG(const char *);

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        int err = access_check_parent(&oldname, _VFS_W_OK);
        if (!err) {
                err = access_check_parent(&newname, _VFS_W_OK);
        }

        if (err) {
                return err;
        }
#endif
        return _vfs_rename(&oldname, &newname);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall change mode of selected file.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_chmod(syscallrq_t *rq)
{
#if __OS_ENABLE_CHMOD__ == _YES_
        struct vfs_path path;
        path.CWD = _process_get_CWD(GETPROCESS());
        path.PATH = LOADARG(const char *);
        GETARG(mode_t *, mode);

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        /* mode can be changed by owner or root */
        uid_t uid;
        _process_get_credentials(&uid, NULL);
        if (uid != 0) {
                struct stat st;
                int err = _vfs_stat(&path, &st);
                if (err) {
                        return err;
                }

                if (st.st_uid != uid) {
                        return EPERM;
                }
        }
#endif
        return _vfs_chmod(&path, *mode);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall change owner and group of selected file.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_chown(syscallrq_t *rq)
{
#if __OS_ENABLE_CHOWN__ == _YES_
        struct vfs_path path;
        path.CWD = _process_get_CWD(GETPROCESS());
        path.PATH = LOADARG(const char *);
        GETARG(uid_t *, owner);
        GETARG(gid_t *, group);

        return _vfs_chown(&path, *owner, *group);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall read statistics of selected file by path.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_stat(syscallrq_t *rq)
{
#if __OS_ENABLE_FSTAT__ == _YES_
        struct vfs_path path;
        path.CWD = _process_get_CWD(GETPROCESS());
        path.PATH = LOADARG(const char *);
        GETARG(struct stat *, buf);

        return _vfs_stat(&path, buf);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall read statistics of selected file by FILE object.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_fstat(syscallrq_t *rq)
{
#if __OS_ENABLE_FSTAT__ == _YES_
        GETARG(int *, fd);
        GETARG(struct stat *, buf);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_FILE) {
                        err = _vfs_fstat(cast(kfile_t *, res), buf);
                } else {
                        err = EINVAL;
                }
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall read statistics of file system mounted in selected path.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_statfs(syscallrq_t *rq)
{
#if __OS_ENABLE_STATFS__ == _YES_
        struct vfs_path path;
        path.CWD = _process_get_CWD(GETPROCESS());
        path.PATH = LOADARG(const char *);
        GETARG(struct statfs *, buf);

        return _vfs_statfs(&path, buf);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall open selected file.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_open(syscallrq_t *rq)
{
        GETARG(int *, fd);
        struct vfs_path path;
        path.CWD = _process_get_CWD(GETPROCESS());
        path.PATH = LOADARG(const char *);
        GETARG(int *, flags);
        GETARG(mode_t *, mode);

        int err = EFAULT;
        int desc;
        mode_t new_mode = *mode;

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        if (*flags & O_DIRECTORY) {
                err = (*flags & O_CREAT) ? access_check_parent(&path, _VFS_W_OK) : access_check(&path, _VFS_R_OK);
        } else {
                err = open_access_check(&path, *flags);
        }

        if (err) {
                return err;
        }

        new_mode &= ~_process_umask(NULL);
#endif

        if (*flags & O_DIRECTORY) {

                if (*flags & O_CREAT) {
                        err = _vfs_mkdir(&path, new_mode);
                } else {
                        err = 0;
                }

                if (not err) {
                        kdir_t *dir;
                        err = _vfs_opendir(&path, &dir);
                        if (!err) {
                                err = _process_descriptor_allocate(GETPROCESS(), &desc, &dir->header,
                                        *flags & O_SHARED);
                                if (err) {
                                        _vfs_closedir(dir);
                                } else {
                                        *fd = desc;
                                }
                        }
                }

        } else {
                kfile_t *file;
                err = _vfs_fopen(&path, *flags, new_mode, &file);
                if (!err) {
                        err = _process_descriptor_allocate(GETPROCESS(), &desc, &file->header, *flags & O_SHARED);
                        if (err) {
                                _vfs_fclose(file);
                        } else {
                                *fd = desc;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall destroy selected descriptor.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_close(syscallrq_t *rq)
{
        GETARG(int *, desc);

        // incorrect descriptor: EBADF (like in Linux, without messages)
        return _process_descriptor_free(GETPROCESS(), *desc, RES_TYPE_UNKNOWN);
}

//==============================================================================
/**
 * @brief  This syscall write data to selected file.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_write(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(const void *, buf);
        GETARG(size_t *, count);
        GETARG(size_t *, wrctr);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_FILE) {
                        err = _vfs_fwrite(buf, *count, wrctr, cast(kfile_t *, res));

                } else if (res->type == RES_TYPE_SOCKET) {
#if _ENABLE_NETWORK_ == _YES_
                        err = _net_socket_send(res->self, buf, *count, NETM_FLAGS__COPY, wrctr);
#else
                        err = ENOTSUP;
#endif

                } else {
                        err = EINVAL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall read data from selected file.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================;
static int syscall_read(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(void *, buf);
        GETARG(size_t *, count);
        GETARG(size_t *, rdctr);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_FILE) {
                        err = _vfs_fread(buf, *count, rdctr, cast(kfile_t *, res));

                } else if (res->type == RES_TYPE_SOCKET) {
#if _ENABLE_NETWORK_ == _YES_
                        err = _net_socket_recv(res->self, buf, *count, 0, rdctr);
#else
                        err = ENOTSUP;
#endif

                } else {
                        err = EINVAL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall move file pointer.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================;
static int syscall_seek64(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(i64_t *, lseek);
        GETARG(int *, orgin);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_FILE) {
                        err = _vfs_fseek(cast(kfile_t *, res), *lseek, *orgin);
                        if (!err) {
                                err = _vfs_ftell(cast(kfile_t *, res), lseek);
                        }
                } else {
                        err = EINVAL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall perform not standard operation on selected file/device.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_ioctl(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(int *, request);
        GETARG(va_list *, arg);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_FILE) {
                        err = _vfs_vfioctl(cast(kfile_t *, res), *request, *arg);
                } else {
                        err = EINVAL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall flush buffers of selected file.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_flush(syscallrq_t *rq)
{
        GETARG(int *, fd);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_FILE) {
                        err = _vfs_fflush(cast(kfile_t *, res));
                } else {
                        err = EINVAL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall synchronize all buffers of filesystems.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_sync(syscallrq_t *rq)
{
        UNUSED_RQ();
        _vfs_sync();
        return 0;
}

//==============================================================================
/**
 * @brief  This syscall return current time value (UTC timestamp).
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_gettimeofday(syscallrq_t *rq)
{
#if __OS_ENABLE_TIMEMAN__ == _YES_
        GETARG(struct timeval *, timeval);
        GETARG(struct timezone *, tz);

        int err = 0;

        if (timeval) {
                err = _gettime(timeval);
        }

        if (not err and tz) {
                tz->tz_minuteswest = (_ltimeoff_sec / 60);
                tz->tz_dsttime = 0;
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall set current system time (UTC timestamp).
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_settimeofday(syscallrq_t *rq)
{
#if __OS_ENABLE_TIMEMAN__ == _YES_
        GETARG(const struct timeval *, tv);
        GETARG(const struct timezone *, tz);

        int err = 0;

        if (tv) {
                err = _settime(&tv->tv_sec);
        }

        if (not err and tz) {
                _ltimeoff_sec = tz->tz_minuteswest * 60;
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall initialize selected driver and create node.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_driverinit(syscallrq_t *rq)
{
        GETARG(const char *, mod_name);
        GETARG(int *, major);
        GETARG(int *, minor);
        GETARG(const char *, node_path);
        GETARG(const char *, config);

        dev_t drvid = -1;
        return _driver_init(mod_name, *major, *minor, node_path, config, &drvid);
}

//==============================================================================
/**
 * @brief  This syscall release selected driver.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_driverrelease(syscallrq_t *rq)
{
        GETARG(const char *, mod_name);
        GETARG(int *, major);
        GETARG(int *, minor);

        return _driver_release(_dev_t__create(_module_get_ID(mod_name), *major, *minor));
}

//==============================================================================
/**
 * @brief  This syscall allocate memory for application.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_malloc(syscallrq_t *rq)
{
        GETARG(size_t *, size);
        GETARG(void **, blk);

        const char **pref_ram = _cpuctl_preferred_APP_RAM;
        if (GETPROCESS()->pdata->pref_ram and *GETPROCESS()->pdata->pref_ram) {
                pref_ram = *GETPROCESS()->pdata->pref_ram;
        }

        void *mem = NULL;
        int err = _kmalloc(_MM_PROG, *size, 0, pref_ram, _MM_FLAG__DMA, _MM_FLAG__DMA, &mem);
        if (!err) {
                err = _process_register_resource(GETPROCESS(), mem);
                if (err) {
                        _kfree(_MM_PROG, &mem);
                } else {
                        *blk = &cast(res_header_t *, mem)[1];
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall allocate memory for application and clear allocated block.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_zalloc(syscallrq_t *rq)
{
        GETARG(size_t *, size);
        GETARG(void **, blk);

        const char **pref_ram = _cpuctl_preferred_APP_RAM;
        if (GETPROCESS()->pdata->pref_ram and *GETPROCESS()->pdata->pref_ram) {
                pref_ram = *GETPROCESS()->pdata->pref_ram;
        }

        void *mem = NULL;
        int err = _kzalloc(_MM_PROG, *size, 0, pref_ram, _MM_FLAG__DMA, _MM_FLAG__DMA, &mem);
        if (!err) {
                err = _process_register_resource(GETPROCESS(), mem);
                if (err) {
                        _kfree(_MM_PROG, &mem);
                } else {
                        *blk = &cast(res_header_t *, mem)[1];
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall free allocated memory by application.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_free(syscallrq_t *rq)
{
        GETARG(void *, mem);

        int err = _process_release_resource(GETPROCESS(), cast(res_header_t *, mem) - 1, RES_TYPE_MEMORY);
        if (err) {
                res_header_t *res;
                if (_process_descriptor_get_resource(GETPROCESS(), STDERR_FD, RES_TYPE_FILE, &res) == 0) {
                        const char *msg = "*** Error: double free or corruption ***\n";
                        size_t wrcnt;
                        _vfs_fwrite(msg, strlen(msg), &wrcnt, cast(kfile_t *, res));
                }

                _process_suicide();
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall read syslog and pass to selected buffer.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_syslogread(syscallrq_t *rq)
{
#if (__OS_SYSTEM_MSG_ENABLE__ > 0)
        GETARG(char *, str);
        GETARG(size_t *, len);
        GETARG(const struct timeval *, from_time);
        GETARG(struct timeval *, curr_time);
        GETARG(size_t *, count);

        *count = _printk_read(str, *len, from_time, curr_time);
        return 0;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall check if kernel panic occurred in last session.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_kernelpanicinfo(syscallrq_t *rq)
{
        GETARG(struct _kernel_panic_info *, info);

        if (_kernel_panic_info(info)) {
                return 0;
        } else {
                return ENOENT;
        }
}

//==============================================================================
/**
 * @brief  This syscall create new process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processcreate(syscallrq_t *rq)
{
#if __OS_APPSET_MODE__ == 2
        /* mini mode: the application is the only program (system() and
           process_create() of the application fail as for unknown program) */
        UNUSED_ARG1(rq);
        return ENOENT;
#else
        GETARG(const char *, cmd);
        GETARG(_process_attr_t *, attr);
        GETARG(pid_t *, pid);

        return _process_create(cmd, attr, pid);
#endif
}

#if __OS_ENABLE_PERMISSIONS__ == _YES_
//==============================================================================
/**
 * @brief  Process can be killed or asked to finish by its user or root.
 *
 * @param  pid                  process ID
 *
 * @return One of errno value.
 */
//==============================================================================
static int process_signal_access_check(pid_t pid)
{
        uid_t uid;
        _process_get_credentials(&uid, NULL);
        if (uid != 0) {
                uid_t owner;
                int err = _process_get_owner(pid, &owner);
                if (err) {
                        return err;
                }

                if (owner != uid) {
                        return EPERM;
                }
        }

        return ESUCC;
}
#endif

//==============================================================================
/**
 * @brief  This syscall destroy existing process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processkill(syscallrq_t *rq)
{
        GETARG(const pid_t *, pid);

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        int err = process_signal_access_check(*pid);
        if (err) {
                return err;
        }
#endif

        /*
         * NOTE: killed process is not removed here. Process which is not
         *       detached becomes zombie and must be waited for by parent
         *       (the same as process that finished by itself).
         */
        return _process_kill(*pid);
}

//==============================================================================
/**
 * @brief  This syscall asks process to finish.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processterminate(syscallrq_t *rq)
{
        GETARG(const pid_t *, pid);

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        int err = process_signal_access_check(*pid);
        if (err) {
                return err;
        }
#endif

        return _process_terminate(*pid);
}

//==============================================================================
/**
 * @brief  This syscall returns finish request of calling process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processtermrequested(syscallrq_t *rq)
{
        GETARG(bool *, requested);

        *requested = GETPROCESS()->terminate_requested;

        return ESUCC;
}

//==============================================================================
/**
 * @brief  This syscall waits for any child process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processwaitchild(syscallrq_t *rq)
{
        GETARG(pid_t *, pid);
        GETARG(int *, status);
        GETARG(const uint32_t *, timeout);

        return _process_wait_child(GETPROCESS(), pid, status, *timeout);
}

//==============================================================================
/**
 * @brief  This syscall wait for process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processwait(syscallrq_t *rq)
{
        GETARG(const pid_t *, pid);
        GETARG(int *, status);
        GETARG(const uint32_t *, timeout);

        _process_t *proc = NULL;
        int err = _process_get_container(*pid, &proc);
        if (!err) {
                kflag_t *flag;
                err = _process_get_event_flags(proc, &flag);
                if (!err) {
                        const uint32_t mask = _PROCESS_EXIT_FLAG(0);
                        err = _flag_wait(flag, mask, *timeout);
                        if (!err) {
                                /*
                                 * NOTE: exit flag is set when resources of the
                                 *       process are released (also its tasks,
                                 *       memory is freed immediately), so a
                                 *       scheduler switch is not needed here.
                                 */
                                _process_remove_zombie(proc, status);
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall read process statistics by seek.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processstatseek(syscallrq_t *rq)
{
        GETARG(size_t *, seek);
        GETARG(_process_stat_t *, stat);

        return _process_get_stat_seek(*seek, stat);
}

//==============================================================================
/**
 * @brief  This syscall read thread statistics.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_threadstat(syscallrq_t *rq)
{
        GETARG(pid_t *, pid);
        GETARG(tid_t *, tid);
        GETARG(_thread_stat_t *, stat);

        return _process_thread_get_stat(*pid, *tid, stat);
}

//==============================================================================
/**
 * @brief  This syscall read process statistics by pid.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processstatpid(syscallrq_t *rq)
{
        GETARG(pid_t *, pid);
        GETARG(_process_stat_t *, stat);

        return _process_get_stat_pid(*pid, stat);
}

//==============================================================================
/**
 * @brief  This syscall return PID of caller process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processgetpid(syscallrq_t *rq)
{
        GETARG(pid_t *, pid);

        // NOTE: own process of the caller, heap range check is not needed
        if (pid) {
                *pid = GETPROCESS()->pid;
                return ESUCC;
        }

        return EINVAL;
}

//==============================================================================
/**
 * @brief  This syscall return PID's priority.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processgetprio(syscallrq_t *rq)
{
        GETARG(pid_t *, pid);
        GETARG(int *, prio);

        return _process_get_priority(*pid, prio);
}

//==============================================================================
/**
 * @brief  This syscall abort process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processabort(syscallrq_t *rq)
{
        UNUSED_ARG1(rq);
        _process_abort(_process_get_active());
        for (;;) {
                _sleep_ms(100);
        }
        return EFAULT;
}

//==============================================================================
/**
 * @brief  This syscall exit process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_processexit(syscallrq_t *rq)
{
        GETARG(int *, status);
        _process_exit(_process_get_active(), *status);
        for (;;) {
                _sleep_ms(100);
        }
        return EFAULT;
}

//==============================================================================
/**
 * @brief  This syscall return CWD of current process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getcwd(syscallrq_t *rq)
{
        GETARG(char *, buf);
        GETARG(size_t *, size);

        int err = EINVAL;

        const char *cwd = NULL;
        if (buf && *size) {
                cwd = _process_get_CWD(GETPROCESS());
                _strlcpy(buf, cwd, *size);
                err = 0;
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall set CWD of current process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_setcwd(syscallrq_t *rq)
{
        GETARG(const char *, cwd);
        return _process_set_CWD(GETPROCESS(), cwd);
}

//==============================================================================
/**
 * @brief  This syscall create new thread.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_threadcreate(syscallrq_t *rq)
{
        GETARG(thread_func_t, func);
        GETARG(_thread_attr_t *, attr);
        GETARG(void *, arg);
        GETARG(tid_t *, tid);

        return _process_thread_create(GETPROCESS(), func, attr, arg, tid);
}

//==============================================================================
/**
 * @brief  This syscall destroy thread.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_threadkill(syscallrq_t *rq)
{
        GETARG(tid_t *, tid);

        return _process_thread_kill(rq->client_proc, *tid);
}

//==============================================================================
/**
 * @brief  This syscall create new semaphore descriptor.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_semaphoreopen(syscallrq_t *rq)
{
        GETARG(const size_t *, cnt_max);
        GETARG(const size_t *, cnt_init);
        GETARG(int *, fd);
        GETARG(int *, flags);

        int desc = -1;
        ksem_t *sem = NULL;
        int err = _semaphore_create(*cnt_max, *cnt_init, &sem);
        if (not err) {
                err = _process_descriptor_allocate(GETPROCESS(), &desc, &sem->header, *flags & O_SHARED);
                if (err) {
                        _semaphore_destroy(sem);
                } else {
                        *fd = desc;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall wait for semaphore.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_semaphorewait(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(uint32_t *, timeout);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SEMAPHORE, &res);
        if (!err) {
                err = _semaphore_wait(cast(ksem_t *, res), *timeout);
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall signal semaphore.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_semaphoresignal(syscallrq_t *rq)
{
        GETARG(int *, fd);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SEMAPHORE, &res);
        if (!err) {
                err = _semaphore_signal(cast(ksem_t *, res));
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall wait for semaphore.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_semaphoregetvalue(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(size_t *, value);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SEMAPHORE, &res);
        if (!err) {
                err = _semaphore_get_value(cast(ksem_t *, res), value);
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall create new mutex.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_mutexopen(syscallrq_t *rq)
{
        GETARG(const enum kmtx_type *, type);
        GETARG(int *, fd);
        GETARG(int *, flags);

        int desc = -1;
        kmtx_t *mtx = NULL;
        int err = _mutex_create(*type, &mtx);
        if (not err) {
                err = _process_descriptor_allocate(GETPROCESS(), &desc, &mtx->header, *flags & O_SHARED);
                if (err) {
                        _mutex_destroy(mtx);
                } else {
                        *fd = desc;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall signal semaphore.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_mutexlock(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(uint32_t *, timeout);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_MUTEX, &res);
        if (!err) {
                err = _mutex_lock(cast(kmtx_t *, res), *timeout);
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall signal semaphore.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_mutexunlock(syscallrq_t *rq)
{
        GETARG(int *, fd);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_MUTEX, &res);
        if (!err) {
                err = _mutex_unlock(cast(kmtx_t *, res));
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall create new queue.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_queueopen(syscallrq_t *rq)
{
        GETARG(const size_t *, length);
        GETARG(const size_t *, item_size);
        GETARG(int *, fd);
        GETARG(int *, flags);

        int desc = -1;
        kqueue_t *queue = NULL;
        int err = _queue_create(*length, *item_size, &queue);
        if (not err) {
                err = _process_descriptor_allocate(GETPROCESS(), &desc, &queue->header, *flags & O_SHARED);
                if (err) {
                        _queue_destroy(queue);
                } else {
                        *fd = desc;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall reset queue.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_queuereset(syscallrq_t *rq)
{
        GETARG(int *, fd);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_QUEUE, &res);
        if (!err) {
                err = _queue_reset(cast(kqueue_t *, res));
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall send item to queue.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_queuesend(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(const void *, item);
        GETARG(const u32_t *, timeout);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_QUEUE, &res);
        if (!err) {
                err = _queue_send(cast(kqueue_t *, res), item, *timeout);
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall receive item from queue.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_queuereceive(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(void *, item);
        GETARG(const u32_t *, timeout);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_QUEUE, &res);
        if (!err) {
                err = _queue_receive(cast(kqueue_t *, res), item, *timeout);
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall receive item from queue without grab.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_queuereceviepeek(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(void *, item);
        GETARG(const u32_t *, timeout);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_QUEUE, &res);
        if (!err) {
                err = _queue_receive_peek(cast(kqueue_t *, res), item, *timeout);
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall return number of items in queue.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_queueitemscount(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(size_t *, count);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_QUEUE, &res);
        if (!err) {
                err = _queue_get_number_of_items(cast(kqueue_t *, res), count);
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall return number of items in queue.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_queuefreespace(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(size_t *, count);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_QUEUE, &res);
        if (!err) {
                err = _queue_get_space_available(cast(kqueue_t *, res), count);
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall add network interface.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netifadd(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(const char *, netname);
        GETARG(NETM_family_t *, family);
        GETARG(const char *, if_path);

        return _net_ifadd(netname, *family, if_path);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall remove network interface.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netifrm(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(const char *, netname);

        return _net_ifrm(netname);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall list network interfaces.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netiflist(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(char **, netname);
        GETARG(size_t *, netname_len);
        GETARG(size_t *, count);

        return _net_iflist(netname, *netname_len, count);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall up network.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netifup(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(const char *, netname);
        GETARG(const NETM_generic_config_t *, config);
        GETARG(const size_t *, config_size);

        return _net_ifup(netname, config, *config_size);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall down network.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netifdown(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(const char *, netname);

        return _net_ifdown(netname);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall return network status.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netifstatus(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(const char *, netname);
        GETARG(NETM_family_t *, family);
        GETARG(NETM_generic_status_t *, status);
        GETARG(const size_t *, status_size);

        return _net_ifstatus(netname, family, status, *status_size);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall create new socket.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netsocketcreate(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(const char *, netname);
        GETARG(NETM_socket_type_t *, type);
        GETARG(u8_t *, protocol);

        ksocket_t *socket;
        int err = _net_socket_create(netname, *type, *protocol, &socket);
        if (!err) {
                err = _process_descriptor_allocate(GETPROCESS(), fd, cast(res_header_t *, socket), false);
                if (err) {
                        _net_socket_destroy(socket);
                }
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall bind socket with address.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netbind(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(const NETM_generic_sockaddr_t *, addr);
        GETARG(const size_t *, addr_size);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_bind(res->self, addr, *addr_size);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall listen connection on selected socket.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netlisten(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_listen(res->self);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall accept incoming connection.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netaccept(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(int *, new_fd);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                ksocket_t *socknew;
                err = _net_socket_accept(res->self, &socknew);
                if (!err) {
                        err = _process_descriptor_allocate(GETPROCESS(), new_fd, cast(res_header_t *, socknew), false);
                        if (err) {
                                _net_socket_destroy(socknew);
                        }
                }
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall receive incoming bytes on socket.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netrecv(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(void *, buf);
        GETARG(size_t *, len);
        GETARG(NETM_flags_t *, flags);
        GETARG(size_t *, recved);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_recv(res->self, buf, *len, *flags, recved);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall receive incoming bytes on socket.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netrecvfrom(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(void *, buf);
        GETARG(size_t *, len);
        GETARG(NETM_flags_t *, flags);
        GETARG(NETM_generic_sockaddr_t *, sockaddr);
        GETARG(const size_t *, sockaddr_size);
        GETARG(size_t *, recved);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_recvfrom(res->self, buf, *len, *flags, sockaddr, *sockaddr_size, recved);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall send buffer to socket.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netsend(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(const void *, buf);
        GETARG(size_t *, len);
        GETARG(NETM_flags_t *, flags);
        GETARG(size_t *, sent);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_send(res->self, buf, *len, *flags, sent);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall send buffer to socket.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netsendto(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(const void *, buf);
        GETARG(size_t *, len);
        GETARG(NETM_flags_t *, flags);
        GETARG(const NETM_generic_sockaddr_t *, to_addr);
        GETARG(const size_t *, to_addr_size);
        GETARG(size_t *, sent);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_sendto(res->self, buf, *len, *flags, to_addr, *to_addr_size, sent);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall gets address of server by name.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netgethostbyname(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(const char *, netname);
        GETARG(const char *, name);
        GETARG(NETM_generic_sockaddr_t *, addr);
        GETARG(const size_t *, addr_size);

        return _net_gethostbyname(netname, name, addr, *addr_size);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall sets option of socket (setsockopt()).
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netsetopt(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(int *, level);
        GETARG(int *, optname);
        GETARG(const void *, optval);
        GETARG(size_t *, optlen);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_setopt(res->self, *level, *optname, optval, *optlen);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall gets option of socket (getsockopt()).
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netgetopt(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(int *, level);
        GETARG(int *, optname);
        GETARG(void *, optval);
        GETARG(size_t *, optlen);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_getopt(res->self, *level, *optname, optval, optlen);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall connect socket to address.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netconnect(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(const NETM_generic_sockaddr_t *, addr);
        GETARG(const size_t *, addr_size);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_connect(res->self, addr, *addr_size);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall disconnect socket.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netdisconnect(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_disconnect(res->self);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall shut down selected connection direction.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netshutdown(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(NETM_shut_t *, how);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_shutdown(res->self, *how);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall return socket address.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netgetaddress(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(NETM_generic_sockaddr_t *, sockaddr);
        GETARG(const size_t *, sockaddr_size);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_getaddress(res->self, sockaddr, *sockaddr_size);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall return credentials of peer of connected socket.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_netgetpeercred(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(int *, fd);
        GETARG(NETM_credentials_t *, cred);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_SOCKET, &res);
        if (!err) {
                err = _net_socket_getpeercred(res->self, cred);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall return host to newtwork (or network to host) endianness
 *         conversion according to selected network family.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_nethton16(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(NETM_family_t *, family);
        GETARG(uint16_t *, value_in);
        GETARG(uint16_t *, value_out);

        *value_out = _net_hton_u16(*family, *value_in);
        return 0;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall return host to newtwork (or network to host) endianness
 *         conversion according to selected network family.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_nethton32(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(NETM_family_t *, family);
        GETARG(uint32_t *, value_in);
        GETARG(uint32_t *, value_out);

        *value_out = _net_hton_u32(*family, *value_in);
        return 0;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall return host to newtwork (or network to host) endianness
 *         conversion according to selected network family.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_nethton64(syscallrq_t *rq)
{
#if _ENABLE_NETWORK_ == _YES_
        GETARG(NETM_family_t *, family);
        GETARG(uint64_t *, value_in);
        GETARG(uint64_t *, value_out);

        *value_out = _net_hton_u64(*family, *value_in);
        return 0;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall creates shared memory region.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_shmcreate(syscallrq_t *rq)
{
#if __OS_ENABLE_SHARED_MEMORY__ == _YES_
        GETARG(const char *, key);
        GETARG(const size_t *, size);

        return _shm_create(key, *size);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall return shared memory region.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_shmattach(syscallrq_t *rq)
{
#if __OS_ENABLE_SHARED_MEMORY__ == _YES_
        GETARG(const char *, key);
        GETARG(void **, mem);
        GETARG(size_t *, size);

        pid_t pid = 0;
        int err = _process_get_pid(GETPROCESS(), &pid);
        if (!err) {
                err = _shm_attach(key, mem, size, pid);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall destroy shared memory region.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_shmdetach(syscallrq_t *rq)
{
#if __OS_ENABLE_SHARED_MEMORY__ == _YES_
        GETARG(const char *, key);

        pid_t pid = 0;
        int err = _process_get_pid(GETPROCESS(), &pid);
        if (!err) {
                err = _shm_detach(key, pid);
        }

        return err;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall destroy shared memory region.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_shmdestroy(syscallrq_t *rq)
{
#if __OS_ENABLE_SHARED_MEMORY__ == _YES_
        GETARG(const char *, key);

        return _shm_destroy(key);
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall suspend task/thread for specified time in milliseconds.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_msleep(syscallrq_t *rq)
{
        GETARG(const uint32_t *, msec);
        _sleep_ms(*msec);
        return 0;
}

//==============================================================================
/**
 * @brief  This syscall suspend task/thread for specified time in microseconds.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_usleep(syscallrq_t *rq)
{
        GETARG(const uint32_t *, usec);

        u32_t ms = *usec / 1000;
        u32_t us = *usec % 1000;

        if (ms) {
                _sleep_ms(ms);
        }

        if (us) {
                _cpuctl_delay_us(us);
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Function returns one ID of the current thread.
 *
 * @param  rq                   syscall request (u16_t *id: uid_t or gid_t)
 * @param  real                 real IDs (otherwise effective IDs)
 * @param  group                group ID (otherwise user ID)
 *
 * @return One of errno value.
 */
//==============================================================================
static int get_id(syscallrq_t *rq, bool real, bool group)
{
        GETARG(u16_t *, id);

        if (!id) {
                return EINVAL;
        }

        *id = 0;

#if __OS_ENABLE_PERMISSIONS__ == _YES_
        uid_t uid;
        gid_t gid;
        if (real) {
                _process_get_real_credentials(&uid, &gid);
        } else {
                _process_get_credentials(&uid, &gid);
        }
        *id = group ? gid : uid;
#else
        UNUSED_ARG2(real, group);
#endif
        return ESUCC;
}

//==============================================================================
/**
 * @brief  This syscall get real group ID of the current thread.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getgid(syscallrq_t *rq)
{
        return get_id(rq, true, true);
}

//==============================================================================
/**
 * @brief  This syscall get real user ID of the current thread.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getuid(syscallrq_t *rq)
{
        return get_id(rq, true, false);
}

//==============================================================================
/**
 * @brief  This syscall get effective group ID of the current thread.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getegid(syscallrq_t *rq)
{
        return get_id(rq, false, true);
}

//==============================================================================
/**
 * @brief  This syscall get effective user ID of the current thread.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_geteuid(syscallrq_t *rq)
{
        return get_id(rq, false, false);
}

//==============================================================================
/**
 * @brief  This syscall get free memory (RAM).
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getmemdetails(syscallrq_t *rq)
{
        GETARG(_mm_mem_usage_t *, details);

        return _mm_get_mem_usage_details(details);
}

//==============================================================================
/**
 * @brief  This syscall get free memory (RAM).
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getmodmemusage(syscallrq_t *rq)
{
        GETARG(uint *, module);
        GETARG(int32_t *, usage);

        return _mm_get_module_mem_usage(*module, usage);
}

//==============================================================================
/**
 * @brief  This syscall get average CPU load.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getavgcpuload(syscallrq_t *rq)
{
        GETARG(_avg_CPU_load_t *, stat);

        return _get_average_CPU_load(stat);
}

//==============================================================================
/**
 * @brief  This syscall get platform name.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getplatformname(syscallrq_t *rq)
{
        GETARG(const char **, ref);

        if (ref) {
                *ref = dnx_RTOS_platform_name;
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get OS name.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getosname(syscallrq_t *rq)
{
        GETARG(const char **, ref);

        if (ref) {
                *ref = dnx_RTOS_name;
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get OS version.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getosver(syscallrq_t *rq)
{
        GETARG(const char **, ref);

        if (ref) {
                *ref = dnx_RTOS_version;
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get OS codename.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getoscommithash(syscallrq_t *rq)
{
        GETARG(const char **, ref);

        if (ref) {
                *ref = dnx_RTOS_commit_hash;
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get kernel name.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getkernelname(syscallrq_t *rq)
{
        GETARG(const char **, ref);

        if (ref) {
                *ref = _KERNEL_NAME;
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get kernel version.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getkernelver(syscallrq_t *rq)
{
        GETARG(const char **, ref);

        if (ref) {
                *ref = _KERNEL_VERSION;
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get host name.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_gethostname(syscallrq_t *rq)
{
        GETARG(char *, buf);
        GETARG(size_t *, buf_len);

        if (buf and buf_len and *buf_len) {
                _strlcpy(buf, __OS_HOSTNAME__, *buf_len);
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get host name.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_sethostname(syscallrq_t *rq)
{
        GETARG(char *, buf);

        if (buf) {
                return ENOSYS;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get module name.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getdrivername(syscallrq_t *rq)
{
        GETARG(size_t *, modno);
        GETARG(const char **, name_ref);

        if (modno and name_ref) {
                *name_ref = _module_get_name(*modno);
                if (*name_ref) {
                        return 0;
                } else {
                        return ENOENT;
                }
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get module ID.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getdriverid(syscallrq_t *rq)
{
        GETARG(const char *, modname);
        GETARG(size_t *, driver_id);

        if (not modname or not driver_id) {
                return EINVAL;
        }

        int id = _module_get_ID(modname);

        if (id < 0) {
                return ENOENT;
        } else {
                *driver_id = id;
                return 0;
        }
}

//==============================================================================
/**
 * @brief  This syscall get module ID.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getdrivercount(syscallrq_t *rq)
{
        GETARG(size_t *, count);

        if (count) {
                *count = _module_get_count();
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall get module ID.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getdriverinstances(syscallrq_t *rq)
{
        GETARG(size_t *, id);
        GETARG(size_t *, count);

        if (id and count) {
                ssize_t n = _module_get_number_of_instances(*id);
                if (n >= 0) {
                        *count = n;
                        return 0;
                } else {
                        return ENOENT;
                }
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall system restart.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_systemrestart(syscallrq_t *rq)
{
        UNUSED_ARG1(rq);
        _cpuctl_restart_system();
        return EFAULT;
}

//==============================================================================
/**
 * @brief  This syscall system restart.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_systemshutdown(syscallrq_t *rq)
{
        UNUSED_ARG1(rq);
        _cpuctl_shutdown_system();
        return EFAULT;
}

//==============================================================================
/**
 * @brief  This syscall system restart.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_syslogclear(syscallrq_t *rq)
{
        UNUSED_ARG1(rq);
        _printk_clear();
        return 0;
}

//==============================================================================
/**
 * @brief  This syscall get active thread.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getactivethread(syscallrq_t *rq)
{
        GETARG(tid_t *, tid);

        if (tid) {
                *tid = rq->client_thread;
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall exit thread.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_threadexit(syscallrq_t *rq)
{
        GETARG(int *, status);

        return _process_thread_exit(*status);
}

//==============================================================================
/**
 * @brief  This syscall set dir position.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_dirseek(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(const u32_t *, seek);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_DIR) {
                        err = _vfs_seekdir(res->self, *seek);

                } else {
                        err = EINVAL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall get dir position.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_dirtell(syscallrq_t *rq)
{
        GETARG(int *, fd);
        GETARG(u32_t *, pos);

        res_header_t *res;
        int err = _process_descriptor_get_resource(GETPROCESS(), *fd, RES_TYPE_UNKNOWN, &res);
        if (!err) {
                if (res->type == RES_TYPE_DIR) {
                        err = _vfs_telldir(res->self, pos);

                } else {
                        err = EINVAL;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  This syscall lock scheduler.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_schedulerlock(syscallrq_t *rq)
{
        UNUSED_ARG1(rq);
        _kernel_scheduler_lock();
        return 0;
}

//==============================================================================
/**
 * @brief  This syscall unlock scheduler.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_schedulerunlock(syscallrq_t *rq)
{
        UNUSED_ARG1(rq);
        _kernel_scheduler_unlock();
        return 0;
}

//==============================================================================
/**
 * @brief  This syscall wait for thread join.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_threadjoin(syscallrq_t *rq)
{
        GETARG(const tid_t *, tid);
        GETARG(int *, status);
        GETARG(const u32_t *, timeout);

        return _process_thread_join(rq->client_proc, *tid, status, *timeout);
}

//==============================================================================
/**
 * @brief  This syscall wait for thread join.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_isheapaddr(syscallrq_t *rq)
{
        GETARG(const void *, addr);

        if (_mm_is_object_in_heap(addr)) {
                return 0;
        } else {
                return ENOENT;
        }
}

//==============================================================================
/**
 * @brief  This syscall flush CPU cache.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_cacheflush(syscallrq_t *rq)
{
        UNUSED_ARG1(rq);

        sys_cache_sync_code(NULL, 0);

        return 0;
}

//==============================================================================
/**
 * @brief  This syscall reboot system and jump to specified address in low level
 *         init 0 stage.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_reboottoaddr(syscallrq_t *rq)
{
        GETARG(const u32_t *, addr);

        reboot_address.address = *addr;
        reboot_address.address_validator = *addr ^ REBOOT_TO_ADDRESS_VALIDATOR;
        reboot_address.key = REBOOT_TO_ADDRESS_KEY;

        _cpuctl_restart_system();

        return 0;
}

//==============================================================================
/**
 * @brief  Function enter CPU to selected low power mode. The mode depends on
 *         used CPU.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_lowpowermode(syscallrq_t *rq)
{
        GETARG(const int *, mode);
        return _cpuctl_low_power_mode(*mode);
}

//==============================================================================
/**
 * @brief  Function get memory region information.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_memregioninfo(syscallrq_t *rq)
{
        GETARG(size_t, idx);
        GETARG(_mm_region_info_t *, region_info);
        return _mm_get_region_info(idx, region_info);
}

//==============================================================================
/**
 * @brief  This syscall pin process's thread to the core.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_pinthreadtocore(syscallrq_t *rq)
{
        GETARG(pid_t *, pid);
        GETARG(tid_t *, tid);
        GETARG(u32_t *, core_mask);

        pid_t _pid = *pid;

        if (_pid == 0) {
                _process_get_pid(GETPROCESS(), &_pid);
        }

        return _process_thread_pin_to_core(_pid, *tid, *core_mask);
}

//==============================================================================
/**
 * @brief  This syscall return current core.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getcurrentcore(syscallrq_t *rq)
{
        GETARG(u8_t *, core);

        return _process_get_current_core(core);
}

//==============================================================================
/**
 * @brief  This syscall return number of CPU cores.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_getcpucorecount(syscallrq_t *rq)
{
        GETARG(u8_t *, core_count);

        if (core_count) {
                *core_count = _CPUCTL_CORE_NUM;
                return 0;
        } else {
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall return value of system configuration variable
 *         (sysconf() function). Variable numbers are the same as _SC_*
 *         constants in libc unistd.h.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_sysconf(syscallrq_t *rq)
{
        GETARG(const int *, name);
        GETARG(long *, value);

        if (!name || !value) {
                return EINVAL;
        }

        switch (*name) {
        case SYSCONF_NPROCESSORS_CONF:
        case SYSCONF_NPROCESSORS_ONLN:
                *value = _CPUCTL_CORE_NUM;
                return 0;

        case SYSCONF_LEVEL1_DCACHE_LINESIZE:
                *value = (_CPUCTL_CACHE_ALIGN > 1) ? _CPUCTL_CACHE_ALIGN : 0;
                return 0;

        default:
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall returns string of system configuration variable
 *         (confstr()): CONFSTR_PATH is the program search path
 *         (__OS_PROGRAM_PATH__, programs of appsetfs).
 *
 * @param  rq                   syscall request
 */
//==============================================================================
static int syscall_confstr(syscallrq_t *rq)
{
        GETARG(const int *, name);
        GETARG(const char **, ref);

        if (!name || !ref) {
                return EINVAL;
        }

        switch (*name) {
        case CONFSTR_PATH:
#if (__ENABLE_APPSETFS__ == _YES_)
                *ref = __OS_PROGRAM_PATH__;
#else
                *ref = "";
#endif
                return 0;

        default:
                return EINVAL;
        }
}

//==============================================================================
/**
 * @brief  This syscall sets user ID of the calling process (all threads) or of
 *         the calling thread only.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_setuid(syscallrq_t *rq)
{
#if __OS_ENABLE_PERMISSIONS__ == _YES_
        GETARG(const uid_t *, uid);
        GETARG(const bool *, thread);
        return (uid && thread) ? _process_set_credentials(uid, NULL, *thread) : EINVAL;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall sets group ID of the calling process (all threads) or
 *         of the calling thread only.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_setgid(syscallrq_t *rq)
{
#if __OS_ENABLE_PERMISSIONS__ == _YES_
        GETARG(const gid_t *, gid);
        GETARG(const bool *, thread);
        return (gid && thread) ? _process_set_credentials(NULL, gid, *thread) : EINVAL;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

//==============================================================================
/**
 * @brief  This syscall gets and sets file mode creation mask of process.
 *
 * @param  rq                   syscall request
 *
 * @return One of errno value.
 */
//==============================================================================
static int syscall_umask(syscallrq_t *rq)
{
#if __OS_ENABLE_PERMISSIONS__ == _YES_
        GETARG(const mode_t *, mask);
        GETARG(mode_t *, old);

        mode_t prev = _process_umask(mask);
        if (old) {
                *old = prev;
        }

        return ESUCC;
#else
        UNUSED_ARG1(rq);
        return ENOSYS;
#endif
}

#if __OS_ENABLE_PERMISSIONS__ == _YES_
//==============================================================================
/**
 * @brief  Function checks if syscall can be used only by root (system
 *         configuration: drivers, file systems, network, time, restart).
 *
 * @param  syscall              syscall number
 *
 * @return true if syscall is available only for root.
 */
//==============================================================================
static bool syscall_is_root_only(syscall_t syscall)
{
        switch (syscall) {
        case SYSCALL_MOUNT:
        case SYSCALL_UMOUNT:
        case SYSCALL_MKNOD:
        case SYSCALL_CHOWN:
        case SYSCALL_SETTIMEOFDAY:
        case SYSCALL_DRIVERINIT:
        case SYSCALL_DRIVERRELEASE:
        case SYSCALL_NETADD:
        case SYSCALL_NETRM:
        case SYSCALL_NETIFUP:
        case SYSCALL_NETIFDOWN:
        case SYSCALL_SETHOSTNAME:
        case SYSCALL_SYSTEMRESTART:
        case SYSCALL_SYSTEMSHUTDOWN:
        case SYSCALL_SYSLOGCLEAR:
        case SYSCALL_REBOOTTOADDR:
        case SYSCALL_LOWPOWERMODE:
                return true;
        default:
                return false;
        }
}

//==============================================================================
/**
 * @brief  Function checks access of the calling thread to file or directory.
 *
 * @param  path                 path
 * @param  amode                access mode (_VFS_R_OK, _VFS_W_OK, _VFS_X_OK)
 *
 * @return One of errno value.
 */
//==============================================================================
static int access_check(const struct vfs_path *path, int amode)
{
        uid_t uid;
        gid_t gid;
        _process_get_credentials(&uid, &gid);

        return _vfs_access(path, amode, uid, gid);
}

//==============================================================================
/**
 * @brief  Function checks access of the calling thread to directory that
 *         contains selected object.
 *
 * @param  path                 path of object
 * @param  amode                access mode of directory
 *
 * @return One of errno value.
 */
//==============================================================================
static int access_check_parent(const struct vfs_path *path, int amode)
{
        uid_t uid;
        gid_t gid;
        _process_get_credentials(&uid, &gid);

        return _vfs_access_parent(path, amode, uid, gid);
}

//==============================================================================
/**
 * @brief  Function checks access of the calling thread for open(): read and
 *         write rights of existing file or write right of directory of new
 *         file.
 *
 * @param  path                 path of file
 * @param  flags                open flags
 *
 * @return One of errno value.
 */
//==============================================================================
static int open_access_check(const struct vfs_path *path, int flags)
{
        uid_t uid;
        gid_t gid;
        _process_get_credentials(&uid, &gid);

        if (uid == 0) {
                return ESUCC;
        }

        int acc = flags & O_ACCMODE;
        int amode = 0;

        if ((acc == O_RDONLY) || (acc == O_RDWR)) {
                amode |= _VFS_R_OK;
        }

        if ((acc == O_WRONLY) || (acc == O_RDWR) || (flags & O_TRUNC)) {
                amode |= _VFS_W_OK;
        }

        int err = _vfs_access(path, amode, uid, gid);
        if ((err == ENOENT) && (flags & O_CREAT)) {
                err = _vfs_access_parent(path, _VFS_W_OK, uid, gid);
        }

        return err;
}
#endif

/*==============================================================================
  End of file
==============================================================================*/
