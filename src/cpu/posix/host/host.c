/*==============================================================================
@file    host.c

@author  Daniel Zorychta

@brief   Host operating system support (POSIX simulator).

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

/*
 * NOTE: This file is compiled with host headers. Do not include dnx RTOS
 *       headers here (except FreeRTOS).
 */

/*==============================================================================
  Include files
==============================================================================*/
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/ucontext.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "FreeRTOS.h"
#include "task.h"
#include "host.h"
#include "board.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define DEFAULT_RAM_SIZE_KIB __CPU_RAM_SIZE_KIB__
#define MAX_RAM_SIZE_KIB     1048576
#define WDG_CHECK_PERIOD_MS  20 /* period of watchdog thread (resolution of the timeout) */

/* kernel panic causes (kernel/kpanic.h) */
#define KERNEL_PANIC_CAUSE_SEGFAULT   0
#define KERNEL_PANIC_CAUSE_CPUFAULT_1 2
#define KERNEL_PANIC_CAUSE_CPUFAULT_2 3
#define KERNEL_PANIC_CAUSE_CPUFAULT_3 4

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        const char *path;
        int fd;
        bool read_only;
} disk_t;

typedef enum {
        UART_TYPE__NONE,   /* not connected (data is dropped) */
        UART_TYPE__STDIO,  /* simulator terminal */
        UART_TYPE__PTY,    /* pseudo terminal */
        UART_TYPE__DEVICE, /* host serial port */
        UART_TYPE__BOARD,  /* board model (uart.attach() of board script) */
} uart_type_t;

typedef struct {
        uart_type_t type;
        const char *path; /* device path or PTY link path */
        int fd;
        bool link_created;
} uart_t;

typedef struct {
        char *name;  /* directory name used as hostfs source path */
        char *root;  /* host directory (real path) */
} hostfs_dir_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static void lock_section(const char *func);
static void unlock(void);

/* host call section, the function is shown when the simulator is terminated */
#define lock() lock_section(__func__)
static bool uart_board(int port);
static bool eth_board(void);
static void terminal_restore(void);
static void host_cleanup(void);
static void restart_system(void) __attribute__((noreturn));

/* kernel function (kernel/kpanic.h) */
extern void _kernel_panic_report_from_exception(int suggested_cause, uint32_t exc_num);

/*==============================================================================
  Local objects
==============================================================================*/
static struct {
        pthread_t main_thread;
        char **argv;
        size_t ram_size;
        void *ram;
        bool terminal_configured;
        const char *volatile lock_func; /* function in host call section (task) */
        int lock_depth;
        struct termios terminal_attr;
        disk_t disk[_HOST_DISK_COUNT];
        uart_t uart[_HOST_UART_COUNT];
        int uart_stdio; /* UART selected by --uart <n>=stdio, -1: default (UART 0) */
        char fault_info[128];
        hostfs_dir_t *fs_dir;
        size_t fs_dir_count;
        const char *tap_name;
        char *board_script;
        const char *panel_socket;
        bool board;
        int tap_fd;
        int usbip_listen; /* USB/IP server, -1: not used */
        int usbip_fd;     /* connected USB/IP host, -1: none */
        struct sockaddr_in usbip_addr;
        int usbh_fd;                  /* connection with USB/IP server (USB host), -1: none */
        bool usbh_connected;          /* connection is established */
        struct sockaddr_in usbh_addr; /* server, port 0: not used */
        char usbh_busid[32];
        char *drvset_path;

        /* watchdog of the WDG driver (own thread, works independently of the system) */
        struct {
                pthread_t thread;
                pthread_mutex_t mtx;
                bool started;
                uint32_t timeout_ms;
                uint64_t deadline_us;
        } wdg;
} host;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  External objects
==============================================================================*/
/* kernel functions (headers of kernel are not used with host library): active
 * process and its name, only read without locks (used by signal handler) */
extern void *_process_get_active(void);
extern const char *_process_get_name(void *proc);

/* system time counters of kernel, set by option --uptime */
extern uint64_t _tick_counter;
extern uint32_t _uptime_counter_sec;

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Enter to section where host library is used. Scheduler tick cannot
 *         switch tasks in this section because the host library can use
 *         internal locks.
 */
//==============================================================================
static void lock_section(const char *func)
{
        if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
                vPortEnterCritical();

                if (host.lock_depth++ == 0) {
                        host.lock_func = func;
                }
        }
}

//==============================================================================
/**
 * @brief  Exit from section where host library is used.
 */
//==============================================================================
static void unlock(void)
{
        if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
                if (--host.lock_depth == 0) {
                        host.lock_func = NULL;
                }

                vPortExitCritical();
        }
}

//==============================================================================
/**
 * @brief  Write all bytes to selected file descriptor.
 *
 * @param  fd           file descriptor
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Number of written bytes or -1 on error.
 */
//==============================================================================
static int write_all(int fd, const void *buf, size_t len)
{
        const char *ptr = buf;
        size_t left = len;

        while (left > 0) {
                ssize_t n = write(fd, ptr, left);
                if (n < 0) {
                        if (errno == EINTR) {
                                continue;
                        } else if (errno == EAGAIN) {
                                struct pollfd pfd = {.fd = fd, .events = POLLOUT};
                                poll(&pfd, 1, 10);
                                continue;
                        } else {
                                return -1;
                        }
                }

                ptr += n;
                left -= n;
        }

        return (int)len;
}

//==============================================================================
/**
 * @brief  Restore terminal configuration.
 */
//==============================================================================
static void terminal_restore(void)
{
        if (host.terminal_configured) {
                tcsetattr(STDIN_FILENO, TCSANOW, &host.terminal_attr);
                host.terminal_configured = false;
        }
}

//==============================================================================
/**
 * @brief  Configure terminal to raw mode. Ctrl+\ (SIGQUIT) terminates simulator.
 */
//==============================================================================
static void terminal_configure(void)
{
        if (isatty(STDIN_FILENO) && (tcgetattr(STDIN_FILENO, &host.terminal_attr) == 0)) {

                struct termios attr = host.terminal_attr;

                attr.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
                attr.c_oflag &= ~OPOST;
                attr.c_lflag &= ~(ECHO | ECHONL | ICANON | IEXTEN);
                attr.c_lflag |= ISIG;
                attr.c_cflag &= ~(CSIZE | PARENB);
                attr.c_cflag |= CS8;
                attr.c_cc[VINTR] = _POSIX_VDISABLE;
                attr.c_cc[VSUSP] = _POSIX_VDISABLE;
                attr.c_cc[VQUIT] = 0x1C; // Ctrl+'\'
                attr.c_cc[VMIN] = 1;
                attr.c_cc[VTIME] = 0;

                if (tcsetattr(STDIN_FILENO, TCSANOW, &attr) == 0) {
                        host.terminal_configured = true;
                }
        }
}

//==============================================================================
/**
 * @brief  Termination signal handler.
 *
 * @param  sig          signal number
 */
//==============================================================================
static void signal_terminate(int sig)
{
        host_cleanup();

        /*
         * Running task and its host call (e.g. blocking I/O of host) show the
         * reason when the simulator does not respond. Only async-signal-safe
         * functions are used (the system can be blocked in any place).
         */
        char msg[192] = "\r\n*** dnx RTOS simulator terminated";
        size_t len = strlen(msg);

        const char *part[5] = {NULL};
        if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
                void *proc = _process_get_active();
                const char *func = host.lock_func;
                part[0] = " (process \"";
                part[1] = proc ? _process_get_name(proc) : "kernel";
                part[2] = func ? "\", blocked in host call " : "\"";
                part[3] = func ? func : "";
                part[4] = ")";
        }

        for (size_t i = 0; i < 5; i++) {
                for (const char *c = part[i]; c && *c && (len < sizeof(msg) - 8); c++) {
                        msg[len++] = *c;
                }
        }

        memcpy(&msg[len], " ***\r\n", 7);
        len += 7;

        if (write(STDERR_FILENO, msg, len)) {
        }

        _exit(128 + sig);
}

//==============================================================================
/**
 * @brief  Function used as return point of crashed task. Task is killed by
 *         kernel crash handler.
 */
//==============================================================================
static void crashed_task_trap(void)
{
        for (;;) {
                _host_sleep_us(10000);
        }
}

//==============================================================================
/**
 * @brief  Fatal signal handler (segmentation fault, etc.). Fault in the task
 *         is reported to the kernel (as CPU exception on the microcontroller)
 *         and the task is redirected to the trap function. Kernel kills the
 *         crashed process or restarts the system.
 *
 * @param  sig          signal number
 * @param  info         signal information
 * @param  ctx          context
 */
//==============================================================================
static void signal_fatal(int sig, siginfo_t *info, void *ctx)
{
        char msg[160];
        int len;

        bool task_fault = (sig != SIGABRT) && (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) &&
                !pthread_equal(pthread_self(), host.main_thread);

        if (task_fault) {
                len = snprintf(msg, sizeof(msg), "\r\n*** dnx RTOS simulator: %s at address %p ***\r\n", strsignal(sig),
                        info->si_addr);

                if (write(STDERR_FILENO, msg, len)) {
                }

                int cause;
                switch (sig) {
                case SIGSEGV:
                        cause = KERNEL_PANIC_CAUSE_SEGFAULT;
                        break;
                case SIGBUS:
                        cause = KERNEL_PANIC_CAUSE_CPUFAULT_1;
                        break;
                case SIGILL:
                        cause = KERNEL_PANIC_CAUSE_CPUFAULT_2;
                        break;
                default:
                        cause = KERNEL_PANIC_CAUSE_CPUFAULT_3;
                        break;
                }

                /* return to trap function instead of broken code */
                ucontext_t *uc = ctx;
#if defined(__i386__)
                uintptr_t pc = (uintptr_t)uc->uc_mcontext.gregs[REG_EIP];
                uc->uc_mcontext.gregs[REG_EIP] = (greg_t)(uintptr_t)crashed_task_trap;
#elif defined(__x86_64__)
                uintptr_t pc = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
                uc->uc_mcontext.gregs[REG_RIP] = (greg_t)(uintptr_t)crashed_task_trap;
#else
#error Architecture not supported
#endif
                snprintf(host.fault_info, sizeof(host.fault_info), "signal %d (%s), address %p, PC %p", sig,
                        strsignal(sig), info->si_addr, (void *)pc);

                _kernel_panic_report_from_exception(cause, 0);

        } else {
                host_cleanup();

                len = snprintf(msg, sizeof(msg), "\r\n*** dnx RTOS simulator: signal %d (%s) at address %p ***\r\n",
                        sig, strsignal(sig), info->si_addr);

                if (write(STDERR_FILENO, msg, len)) {
                }

                signal(sig, SIG_DFL);
                raise(sig);
        }
}

//==============================================================================
/**
 * @brief  Configure host signals.
 */
//==============================================================================
static void signals_configure(void)
{
        signal(SIGPIPE, SIG_IGN);

        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sigfillset(&sa.sa_mask);
        sa.sa_handler = signal_terminate;
        sigaction(SIGQUIT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGHUP, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);

        memset(&sa, 0, sizeof(sa));
        sigfillset(&sa.sa_mask);
        sa.sa_sigaction = signal_fatal;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        sigaction(SIGILL, &sa, NULL);
        sigaction(SIGFPE, &sa, NULL);
        sigaction(SIGABRT, &sa, NULL);
}

//==============================================================================
/**
 * @brief  Add host directory selected by the --hostfs <name>=<dir> option.
 *
 * @param  arg          option argument
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool hostfs_dir_add(const char *arg)
{
        const char *eq = arg ? strchr(arg, '=') : NULL;
        size_t namelen = eq ? (size_t)(eq - arg) : 0;

        if ((namelen == 0) || memchr(arg, '/', namelen) || (strncmp(arg, "..", namelen) == 0)) {
                fprintf(stderr, "Invalid hostfs argument (<name>=<dir>): %s\n", arg ? arg : "");
                return false;
        }

        for (size_t i = 0; i < host.fs_dir_count; i++) {
                if ((strlen(host.fs_dir[i].name) == namelen) && (strncmp(host.fs_dir[i].name, arg, namelen) == 0)) {
                        fprintf(stderr, "Duplicated hostfs name: %.*s\n", (int)namelen, arg);
                        return false;
                }
        }

        char *root = realpath(eq + 1, NULL);
        struct stat st;
        if (!root || (stat(root, &st) != 0) || !S_ISDIR(st.st_mode)) {
                fprintf(stderr, "Invalid hostfs directory: %s\n", eq + 1);
                free(root);
                return false;
        }

        char *name = strndup(arg, namelen);
        hostfs_dir_t *dir = realloc(host.fs_dir, (host.fs_dir_count + 1) * sizeof(hostfs_dir_t));
        if (dir) {
                host.fs_dir = dir;
        }

        if (!dir || !name) {
                fprintf(stderr, "Out of memory\n");
                free(name);
                free(root);
                return false;
        }

        dir[host.fs_dir_count].name = name;
        dir[host.fs_dir_count].root = root;
        host.fs_dir_count++;

        return true;
}

//==============================================================================
/**
 * @brief  Show program usage.
 *
 * @param  name         program name
 */
//==============================================================================
static void show_usage(const char *name)
{
        printf("Usage: %s [options]\n", name);
        printf("dnx RTOS simulator (POSIX).\n\n");
        printf("Options:\n");
        printf("  -r, --ram <KiB>          size of RAM (default: %u KiB)\n", DEFAULT_RAM_SIZE_KIB);
        printf("  -d, --disk <n>=<file>[:ro]\n");
        printf("                           connect file to the host disk <n> (0-%d),\n", _HOST_DISK_COUNT - 1);
        printf("                           disk is available by the HOSTDISK and SDMMC (key host_disk) drivers\n");
        printf("      --hostfs <name>=<dir>\n");
        printf("                           host directory available by the hostfs file system\n");
        printf("                           as <name> (mount source path), option can be used\n");
        printf("                           many times; siminit mounts directory \"host\" in /host\n");
        printf("  -u, --uart <n>=pty[:<link>]|<device>|board|stdio\n");
        printf("                           connect UART <n> (0-%d) to the new pseudo terminal\n", _HOST_UART_COUNT - 1);
        printf("                           (optional symbolic link to the terminal is created),\n");
        printf("                           to the host serial port, to the board model (UART\n");
        printf("                           <n> is \"UART:<n>\" of board script) or to the\n");
        printf("                           simulator terminal (stdio: one UART, UART 0 is then\n");
        printf("                           not connected); UART 0 is connected to the simulator\n");
        printf("                           terminal by default, other UARTs not selected by this\n");
        printf("                           option can be used by board models\n");
        printf("      --tap <name>         connect Ethernet interface (ETH driver) to the host\n");
        printf("                           TAP interface (e.g. tap0); Ethernet models of board\n");
        printf("                           script are connected with the system and TAP (hub)\n");
        printf("      --board <script>     board model (Lua script describing hardware connected\n");
        printf("                           to the microcontroller, e.g. GPIO and I2C devices)\n");
        printf("      --panel <socket>     create socket of the board panel (visualization in\n");
        printf("                           a web browser by tools/simpanel.py), needs --board\n");
        printf("      --usbip [<ip>:]<port>\n");
        printf("                           USB device (USBD driver) available for the host by USB/IP\n");
        printf("                           protocol on TCP port (default address: 127.0.0.1, usual\n");
        printf("                           port: 3240), connect: usbip attach -r 127.0.0.1 -b 1-1\n");
        printf("      --usbip-attach [<ip>:]<port>[/<busid>]\n");
        printf("                           USB device connected to the USB host (USBH driver):\n");
        printf("                           device exported by USB/IP server (default address:\n");
        printf("                           127.0.0.1, bus ID: 1-1), e.g. pendrive of Linux exported\n");
        printf("                           by usbipd; connected when the server is available\n");
        printf("      --drvset <file>      drvset partition image (drivers built separately from\n");
        printf("                           the kernel, tools/drvset), needs drvset enabled in\n");
        printf("                           the kernel configuration\n");
        printf("      --uptime <ms>        initial system time (uptime) in milliseconds, e.g.\n");
        printf("                           4294900000 starts about 1 minute before 32-bit\n");
        printf("                           millisecond counters (e.g. lwIP time) wrap\n");
        printf("  -h, --help               show this help\n\n");
        printf("Press Ctrl+\\ to terminate simulator.\n");
}

//==============================================================================
/**
 * @brief  Parse disk argument: <n>=<file>[:ro]
 *
 * @param  arg          argument
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool parse_disk(char *arg)
{
        char *eq = strchr(arg, '=');
        if (!eq) {
                return false;
        }

        *eq = '\0';
        char *end = NULL;
        int disk_no = (int)strtol(arg, &end, 10);
        if ((end == arg) || (*end != '\0')) {
                return false;
        }

        char *path = eq + 1;

        if ((disk_no < 0) || (disk_no >= _HOST_DISK_COUNT) || (*path == '\0')) {
                return false;
        }

        bool ro = false;
        size_t len = strlen(path);
        if ((len > 3) && (strcmp(&path[len - 3], ":ro") == 0)) {
                path[len - 3] = '\0';
                ro = true;
        }

        host.disk[disk_no].path = path;
        host.disk[disk_no].read_only = ro;

        return true;
}

//==============================================================================
/**
 * @brief  Parse UART argument: <n>=pty[:<link>] or <n>=<device>
 *
 * @param  arg          argument
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool parse_uart(char *arg)
{
        char *eq = strchr(arg, '=');
        if (!eq) {
                return false;
        }

        *eq = '\0';
        char *end = NULL;
        int port = (int)strtol(arg, &end, 10);
        if ((end == arg) || (*end != '\0') || (port < 0) || (port >= _HOST_UART_COUNT)) {
                return false;
        }

        char *val = eq + 1;
        uart_t *uart = &host.uart[port];

        if (strcmp(val, "pty") == 0) {
                uart->type = UART_TYPE__PTY;
                uart->path = NULL;

        } else if (strcmp(val, "board") == 0) {
                uart->type = UART_TYPE__BOARD;
                uart->path = NULL;

        } else if (strcmp(val, "stdio") == 0) {
                if ((host.uart_stdio >= 0) && (host.uart_stdio != port)) {
                        fprintf(stderr, "UART %d: simulator terminal is already connected to UART %d\n",
                                port, host.uart_stdio);
                        return false;
                }
                host.uart_stdio = port;
                uart->type = UART_TYPE__STDIO;
                uart->path = NULL;

        } else if (strncmp(val, "pty:", 4) == 0) {
                if (val[4] == '\0') {
                        return false;
                }
                uart->type = UART_TYPE__PTY;
                uart->path = &val[4];

        } else if (*val != '\0') {
                uart->type = UART_TYPE__DEVICE;
                uart->path = val;

        } else {
                return false;
        }

        return true;
}

//==============================================================================
/**
 * @brief  Open pseudo terminal of selected UART.
 *
 * @param  port         UART number
 * @param  uart         UART object
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool uart_open_pty(int port, uart_t *uart)
{
        uart->fd = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);

        if ((uart->fd < 0) || (grantpt(uart->fd) != 0) || (unlockpt(uart->fd) != 0)) {
                perror("pty");
                return false;
        }

        struct termios attr;
        if (tcgetattr(uart->fd, &attr) == 0) {
                cfmakeraw(&attr);
                tcsetattr(uart->fd, TCSANOW, &attr);
        }

        const char *name = ptsname(uart->fd);
        if (!name) {
                perror("pty");
                return false;
        }

        /*
         * Slave side is opened and closed, so master side reports hang up
         * until terminal is opened by user (not connected UART).
         */
        int slave = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
        if (slave >= 0) {
                close(slave);
        }

        if (uart->path) {
                struct stat st;
                if ((lstat(uart->path, &st) == 0) && S_ISLNK(st.st_mode)) {
                        unlink(uart->path);
                }

                if (symlink(name, uart->path) != 0) {
                        fprintf(stderr, "UART%d: cannot create link %s: %s\n", port, uart->path, strerror(errno));
                        return false;
                }

                uart->link_created = true;
                fprintf(stderr, "UART%d: %s -> %s\n", port, uart->path, name);
        } else {
                fprintf(stderr, "UART%d: %s\n", port, name);
        }

        return true;
}

//==============================================================================
/**
 * @brief  Open host serial port of selected UART.
 *
 * @param  port         UART number
 * @param  uart         UART object
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool uart_open_device(int port, uart_t *uart)
{
        uart->fd = open(uart->path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (uart->fd < 0) {
                fprintf(stderr, "UART%d: %s: %s\n", port, uart->path, strerror(errno));
                return false;
        }

        struct termios attr;
        if (tcgetattr(uart->fd, &attr) == 0) {
                cfmakeraw(&attr);
                attr.c_cflag |= CLOCAL | CREAD;
                tcsetattr(uart->fd, TCSANOW, &attr);
        }

        fprintf(stderr, "UART%d: %s\n", port, uart->path);

        return true;
}

//==============================================================================
/**
 * @brief  Open all UARTs selected by program arguments.
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool uarts_open(void)
{
        for (int i = 0; i < _HOST_UART_COUNT; i++) {
                uart_t *uart = &host.uart[i];

                if (uart->type == UART_TYPE__PTY) {
                        if (!uart_open_pty(i, uart)) {
                                return false;
                        }
                } else if (uart->type == UART_TYPE__DEVICE) {
                        if (!uart_open_device(i, uart)) {
                                return false;
                        }
                }
        }

        return true;
}

//==============================================================================
/**
 * @brief  Open TAP interface selected by program arguments. Interface should
 *         be created by user (ip tuntap add <name> mode tap user <user>),
 *         otherwise only root can create it (interface is removed at exit).
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool tap_open(void)
{
        if (!host.tap_name) {
                return true;
        }

        host.tap_fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (host.tap_fd < 0) {
                fprintf(stderr, "TAP: /dev/net/tun: %s\n", strerror(errno));
                return false;
        }

        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
        strncpy(ifr.ifr_name, host.tap_name, IFNAMSIZ - 1);

        if (ioctl(host.tap_fd, TUNSETIFF, &ifr) != 0) {
                fprintf(stderr, "TAP: %s: %s\n", host.tap_name, strerror(errno));
                close(host.tap_fd);
                host.tap_fd = -1;
                return false;
        }

        fprintf(stderr, "ETH: %s\n", host.tap_name);

        return true;
}

//==============================================================================
/**
 * @brief  Parse address of USB/IP server: [<ip>:]<port>.
 *
 * @param  val          argument
 * @param  addr         address
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool parse_usbip(const char *val, struct sockaddr_in *addr)
{
        char ip[INET_ADDRSTRLEN] = "127.0.0.1";
        const char *port = strrchr(val, ':');

        if (port) {
                size_t len = (size_t)(port - val);
                if (len >= sizeof(ip)) {
                        return false;
                }
                memcpy(ip, val, len);
                ip[len] = '\0';
                port++;
        } else {
                port = val;
        }

        char *end = NULL;
        long number = strtol(port, &end, 10);
        if ((*port == '\0') || (*end != '\0') || (number <= 0) || (number > 65535)) {
                return false;
        }

        memset(addr, 0, sizeof(*addr));
        addr->sin_family = AF_INET;
        addr->sin_port = htons((uint16_t)number);

        return inet_pton(AF_INET, ip, &addr->sin_addr) == 1;
}

//==============================================================================
/**
 * @brief  Parse address of USB device: [<ip>:]<port>[/<busid>].
 *
 * @param  val          argument
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool parse_usbip_attach(const char *val)
{
        char server[64];
        const char *busid = strchr(val, '/');
        size_t len = busid ? (size_t)(busid - val) : strlen(val);

        if (len >= sizeof(server)) {
                return false;
        }

        memcpy(server, val, len);
        server[len] = '\0';

        busid = busid ? (busid + 1) : "1-1";
        if ((*busid == '\0') || (strlen(busid) >= sizeof(host.usbh_busid))) {
                return false;
        }
        strcpy(host.usbh_busid, busid);

        return parse_usbip(server, &host.usbh_addr);
}

//==============================================================================
/**
 * @brief  Open USB/IP server selected by program arguments.
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool usbip_open(void)
{
        if (host.usbip_addr.sin_port == 0) {
                return true;
        }

        host.usbip_listen = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);

        int on = 1;
        if ((host.usbip_listen < 0) ||
            (setsockopt(host.usbip_listen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) != 0) ||
            (bind(host.usbip_listen, (struct sockaddr *)&host.usbip_addr, sizeof(host.usbip_addr)) != 0) ||
            (listen(host.usbip_listen, 4) != 0)) {
                fprintf(stderr, "USB/IP: %s\n", strerror(errno));
                return false;
        }

        fprintf(stderr, "USB/IP: port %u\n", ntohs(host.usbip_addr.sin_port));

        return true;
}

//==============================================================================
/**
 * @brief  Function restore host state at simulator exit (terminal
 *         configuration, PTY links). Function is called from signal handlers.
 */
//==============================================================================
static void host_cleanup(void)
{
        terminal_restore();

        for (int i = 0; i < _HOST_UART_COUNT; i++) {
                if (host.uart[i].link_created) {
                        unlink(host.uart[i].path);
                        host.uart[i].link_created = false;
                }
        }

        /* socket of board panel (created by board module), also at termination by signal */
        if (host.board && host.panel_socket) {
                unlink(host.panel_socket);
        }
}

//==============================================================================
/**
 * @brief  Parse program arguments.
 *
 * @param  argc         argument count
 * @param  argv         arguments
 *
 * @return On success true is returned.
 */
//==============================================================================
static bool parse_args(int argc, char *argv[])
{
        for (int i = 1; i < argc; i++) {
                const char *opt = argv[i];
                char *val = (i + 1 < argc) ? argv[i + 1] : NULL;

                if ((strcmp(opt, "-h") == 0) || (strcmp(opt, "--help") == 0)) {
                        show_usage(argv[0]);
                        exit(EXIT_SUCCESS);

                } else if ((strcmp(opt, "-r") == 0) || (strcmp(opt, "--ram") == 0)) {
                        long kib = val ? strtol(val, NULL, 10) : 0;
                        if ((kib <= 0) || (kib > MAX_RAM_SIZE_KIB)) {
                                fprintf(stderr, "Invalid RAM size: %s\n", val ? val : "");
                                return false;
                        }
                        host.ram_size = (size_t)kib * 1024;
                        i++;

                } else if ((strcmp(opt, "-d") == 0) || (strcmp(opt, "--disk") == 0)) {
                        if (!val || !parse_disk(val)) {
                                fprintf(stderr, "Invalid disk argument: %s\n", val ? val : "");
                                return false;
                        }
                        i++;

                } else if ((strcmp(opt, "-u") == 0) || (strcmp(opt, "--uart") == 0)) {
                        if (!val || !parse_uart(val)) {
                                fprintf(stderr, "Invalid UART argument: %s\n", val ? val : "");
                                return false;
                        }
                        i++;

                } else if (strcmp(opt, "--tap") == 0) {
                        if (!val || (*val == '\0') || (strlen(val) >= IFNAMSIZ)) {
                                fprintf(stderr, "Invalid TAP interface name: %s\n", val ? val : "");
                                return false;
                        }
                        host.tap_name = val;
                        i++;

                } else if (strcmp(opt, "--usbip") == 0) {
                        if (!val || !parse_usbip(val, &host.usbip_addr)) {
                                fprintf(stderr, "Invalid USB/IP address: %s\n", val ? val : "");
                                return false;
                        }
                        i++;

                } else if (strcmp(opt, "--usbip-attach") == 0) {
                        if (!val || !parse_usbip_attach(val)) {
                                fprintf(stderr, "Invalid USB/IP address: %s\n", val ? val : "");
                                return false;
                        }
                        i++;

                } else if (strcmp(opt, "--board") == 0) {
                        char *script = val ? realpath(val, NULL) : NULL;
                        if (!script) {
                                fprintf(stderr, "Invalid board script: %s\n", val ? val : "");
                                return false;
                        }
                        free(host.board_script);
                        host.board_script = script;
                        i++;

                } else if (strcmp(opt, "--uptime") == 0) {
                        char *end = NULL;
                        errno = 0;
                        unsigned long long ms = val ? strtoull(val, &end, 10) : 0;
                        if (!val || (*val == '\0') || (*end != '\0') || (errno != 0) || (*val == '-')) {
                                fprintf(stderr, "Invalid uptime: %s\n", val ? val : "");
                                return false;
                        }
                        _tick_counter = (uint64_t)ms * configTICK_RATE_HZ / 1000;
                        _uptime_counter_sec = (uint32_t)(ms / 1000);
                        i++;

                } else if (strcmp(opt, "--panel") == 0) {
                        if (!val || (*val == '\0')) {
                                fprintf(stderr, "Invalid panel socket: %s\n", val ? val : "");
                                return false;
                        }
                        host.panel_socket = val;
                        i++;

                } else if (strcmp(opt, "--drvset") == 0) {
                        char *path = val ? realpath(val, NULL) : NULL;
                        if (!path) {
                                fprintf(stderr, "Invalid drvset image: %s\n", val ? val : "");
                                return false;
                        }
                        free(host.drvset_path);
                        host.drvset_path = path;
                        i++;

                } else if (strcmp(opt, "--hostfs") == 0) {
                        if (!hostfs_dir_add(val)) {
                                return false;
                        }
                        i++;

                } else {
                        fprintf(stderr, "Unknown option: %s\n", opt);
                        return false;
                }
        }

        return true;
}

//==============================================================================
/**
 * @brief  Program entry.
 *
 * @param  argc         argument count
 * @param  argv         arguments
 *
 * @return Program status.
 */
//==============================================================================
int main(int argc, char *argv[])
{
        host.main_thread = pthread_self();

        /* arguments are modified by parser, copy is used by restart */
        host.argv = calloc((size_t)argc + 1, sizeof(char *));
        for (int i = 0; host.argv && (i < argc); i++) {
                host.argv[i] = strdup(argv[i]);
                if (!host.argv[i]) {
                        host.argv = NULL;
                }
        }

        if (!host.argv) {
                perror("argv");
                return EXIT_FAILURE;
        }

        host.ram_size = (size_t)DEFAULT_RAM_SIZE_KIB * 1024;
        host.tap_fd = -1;
        host.usbh_fd = -1;
        host.usbip_listen = -1;
        host.usbip_fd = -1;

        for (int i = 0; i < _HOST_DISK_COUNT; i++) {
                host.disk[i].fd = -1;
        }

        for (int i = 0; i < _HOST_UART_COUNT; i++) {
                host.uart[i].fd = -1;
                host.uart[i].type = (i == 0) ? UART_TYPE__STDIO : UART_TYPE__NONE;
        }
        host.uart_stdio = -1;

        if (!parse_args(argc, argv)) {
                show_usage(argv[0]);
                return EXIT_FAILURE;
        }

        /* simulator terminal moved to other UART (--uart <n>=stdio): UART 0 is
         * not connected (when not selected by option) */
        if ((host.uart_stdio > 0) && (host.uart[host.uart_stdio].type == UART_TYPE__STDIO) &&
            (host.uart[0].type == UART_TYPE__STDIO)) {
                host.uart[0].type = UART_TYPE__NONE;
        } else {
                host.uart_stdio = 0;
        }

        if (host.panel_socket && !host.board_script) {
                fprintf(stderr, "Option --panel requires --board\n");
                return EXIT_FAILURE;
        }

        for (int i = 0; i < _HOST_UART_COUNT; i++) {
                if ((host.uart[i].type == UART_TYPE__BOARD) && !host.board_script) {
                        fprintf(stderr, "Option --uart %d=board requires --board\n", i);
                        return EXIT_FAILURE;
                }
        }

        host.ram = aligned_alloc(64, host.ram_size);
        if (!host.ram) {
                perror("RAM");
                return EXIT_FAILURE;
        }

        memset(host.ram, 0, host.ram_size);

        signals_configure();

        /*
         * Debugger (gdbserver --attach) can attach to the running simulator also
         * when ptrace is restricted to ancestors (Yama ptrace_scope 1); the call
         * fails without Yama, the error is not important.
         */
        prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);

        if (!uarts_open() || !tap_open() || !usbip_open()) {
                host_cleanup();
                return EXIT_FAILURE;
        }

        _Static_assert(_HOST_UART_COUNT <= _HOST_BOARD_UART_PORTS, "too many UARTs for board models");

        if (host.board_script) {
                /* UARTs not connected by option --uart can be used by board models */
                for (int i = 0; i < _HOST_UART_COUNT; i++) {
                        uart_type_t type = host.uart[i].type;
                        _host_board_uart_allow(i, (type == UART_TYPE__NONE) || (type == UART_TYPE__BOARD));
                }

                if (_host_board_init(host.board_script, host.panel_socket) != 0) {
                        host_cleanup();
                        return EXIT_FAILURE;
                }
                host.board = true;

                for (int i = 0; i < _HOST_UART_COUNT; i++) {
                        if ((host.uart[i].type == UART_TYPE__BOARD) && !_host_board_uart_attached(i)) {
                                fprintf(stderr, "UART%d: board script does not attach model to UART%d\n", i, i + 1);
                        }
                }
        }

        if (host.uart[host.uart_stdio].type == UART_TYPE__STDIO) {
                terminal_configure();
        }

        atexit(host_cleanup);

        return _dnx_main();
}

//==============================================================================
/**
 * @brief  Terminate simulator.
 *
 * @param  status       exit status
 */
//==============================================================================
void _host_exit(int status)
{
        lock();
        if (host.board) {
                _host_board_exit();
        }
        host_cleanup();
        _exit(status);
}

//==============================================================================
/**
 * @brief  Restart simulator (program is started again with the same arguments).
 */
//==============================================================================
void _host_restart(void)
{
        lock();
        restart_system();
}

//==============================================================================
/**
 * @brief  Restart the simulator process (host call section is not entered, so
 *         the function can be called by host threads, e.g. by the watchdog).
 */
//==============================================================================
static void restart_system(void)
{
        if (host.board) {
                _host_board_exit();
        }
        host_cleanup();

        for (int i = 0; i < _HOST_DISK_COUNT; i++) {
                if (host.disk[i].fd >= 0) {
                        fsync(host.disk[i].fd);
                }
        }

        /*
         * Tick timer is preserved by execv: SIGALRM before installation of the
         * handler in the new program would terminate it. Timer is stopped and
         * pending signal is discarded.
         */
        struct itimerval timer;
        memset(&timer, 0, sizeof(timer));
        setitimer(ITIMER_REAL, &timer, NULL);
        signal(SIGALRM, SIG_IGN);

        /* signals must be unblocked in the new program */
        sigset_t set;
        sigemptyset(&set);
        pthread_sigmask(SIG_SETMASK, &set, NULL);

        execv("/proc/self/exe", host.argv);

        perror("restart");
        _exit(EXIT_FAILURE);
}

//==============================================================================
/**
 * @brief  Print message on the host standard error.
 *
 * @param  str          string
 */
//==============================================================================
void _host_print(const char *str)
{
        lock();
        write_all(STDERR_FILENO, str, strlen(str));
        unlock();
}

//==============================================================================
/**
 * @brief  Return information about the last task fault.
 *
 * @return Fault description.
 */
//==============================================================================
const char *_host_get_fault_info(void)
{
        return host.fault_info[0] ? host.fault_info : "no fault information";
}

//==============================================================================
/**
 * @brief  Return RAM block used by kernel as heap.
 *
 * @param  size         RAM size
 *
 * @return RAM address.
 */
//==============================================================================
void *_host_get_ram(size_t *size)
{
        *size = host.ram_size;
        return host.ram;
}

//==============================================================================
/**
 * @brief  Map drvset partition image (option --drvset) and its RAM at fixed
 *         addresses (kernel drivers/drvset.c). Flash is filled by the image
 *         (rest is erased: 0xFF) and is read-only and executable, RAM is zeroed.
 *
 * @param  flash        flash address
 * @param  flash_size   flash size
 * @param  ram          RAM address
 * @param  ram_size     RAM size
 *
 * @return 0 on success, 1 when partition is not used (no --drvset option),
 *         -1 on error (message is printed).
 */
//==============================================================================
int _host_drvset_map(void *flash, size_t flash_size, void *ram, size_t ram_size)
{
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
        if (!host.drvset_path) {
                return 1;
        }

        int fd = open(host.drvset_path, O_RDONLY);
        struct stat st;
        if ((fd < 0) || (fstat(fd, &st) != 0)) {
                fprintf(stderr, "drvset: %s: %s\r\n", host.drvset_path, strerror(errno));
                if (fd >= 0) {
                        close(fd);
                }
                return -1;
        }

        if ((size_t)st.st_size > flash_size) {
                fprintf(stderr, "drvset: image larger than partition (%lu > %lu bytes)\r\n",
                        (unsigned long)st.st_size, (unsigned long)flash_size);
                close(fd);
                return -1;
        }

        void *f = mmap(flash, flash_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                       -1, 0);
        void *r = mmap(ram, ram_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1,
                       0);

        if ((f != flash) || (r != ram)) {
                fprintf(stderr, "drvset: address range %p-%p is not available\r\n", flash,
                        (void *)((char *)ram + ram_size));
                close(fd);
                return -1;
        }

        memset(flash, 0xFF, flash_size);

        size_t n = 0;
        while (n < (size_t)st.st_size) {
                ssize_t rd = read(fd, (char *)flash + n, (size_t)st.st_size - n);
                if ((rd < 0) && (errno == EINTR)) {
                        continue;
                }
                if (rd <= 0) {
                        fprintf(stderr, "drvset: %s: read error\r\n", host.drvset_path);
                        close(fd);
                        return -1;
                }
                n += (size_t)rd;
        }

        close(fd);

        if (mprotect(flash, flash_size, PROT_READ | PROT_EXEC) != 0) {
                fprintf(stderr, "drvset: %s\r\n", strerror(errno));
                return -1;
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Return monotonic time in microseconds.
 *
 * @return Time in microseconds.
 */
//==============================================================================
uint64_t _host_get_monotonic_us(void)
{
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return ((uint64_t)t.tv_sec * 1000000) + ((uint64_t)t.tv_nsec / 1000);
}

//==============================================================================
/**
 * @brief  Return real time (UTC) in microseconds since epoch.
 *
 * @return Time in microseconds.
 */
//==============================================================================
int64_t _host_get_realtime_us(void)
{
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        return ((int64_t)t.tv_sec * 1000000) + ((int64_t)t.tv_nsec / 1000);
}

//==============================================================================
/**
 * @brief  GPIO output state was changed (board model is notified).
 *
 * @param  port         port index
 * @param  state        port output state
 * @param  changed      mask of changed pins
 */
//==============================================================================
void _host_gpio_output(int port, uint32_t state, uint32_t changed)
{
        if (host.board) {
                lock();
                _host_board_gpio_output(port, state, changed);
                unlock();
        }
}

//==============================================================================
/**
 * @brief  LCD framebuffer is shown by the board panel (NULL: detached).
 */
//==============================================================================
void _host_lcd_attach(const void *fb, uint16_t width, uint16_t height, int format, uint8_t bg_r,
                      uint8_t bg_g, uint8_t bg_b)
{
        if (host.board) {
                lock();
                _host_board_lcd_attach(fb, width, height, format, bg_r, bg_g, bg_b);
                unlock();
        }
}

//==============================================================================
/**
 * @brief  Get state of GPIO pins driven by board model.
 *
 * @param  port         port index
 * @param  level        levels of driven pins
 *
 * @return Mask of pins driven by board.
 */
//==============================================================================
uint32_t _host_gpio_input(int port, uint32_t *level)
{
        uint32_t mask = 0;
        *level = 0;

        if (host.board) {
                lock();
                mask = _host_board_gpio_input(port, level);
                unlock();
        }

        return mask;
}

//==============================================================================
/**
 * @brief  Read random data of host generator (URANDOM driver).
 *
 * @param  buf          destination
 * @param  len          number of bytes
 *
 * @return 0 on success, -1 on error.
 */
//==============================================================================
int _host_random(void *buf, size_t len)
{
        size_t done = 0;

        while (done < len) {
                ssize_t n = getrandom((char *)buf + done, len - done, 0);
                if (n < 0) {
                        if (errno == EINTR) {
                                continue;
                        }
                        return -1;
                }
                done += (size_t)n;
        }

        return 0;
}

//==============================================================================
/**
 * @brief  Watchdog thread: resets the simulator when the system does not reset
 *         the watchdog on time. The thread works independently of the system
 *         (as the watchdog peripheral), so a hang of the system is detected too.
 */
//==============================================================================
static void *wdg_thread(void *arg)
{
        (void)arg;

        for (;;) {
                struct timespec period = {.tv_sec = 0, .tv_nsec = WDG_CHECK_PERIOD_MS * 1000000L};
                nanosleep(&period, NULL);

                pthread_mutex_lock(&host.wdg.mtx);
                uint64_t deadline = host.wdg.deadline_us;
                uint32_t timeout = host.wdg.timeout_ms;
                pthread_mutex_unlock(&host.wdg.mtx);

                if (_host_get_monotonic_us() >= deadline) {
                        fprintf(stderr, "\nWDG: watchdog not reset in %u ms: system reset\n", timeout);
                        fflush(stderr);
                        restart_system();
                }
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Start watchdog: the simulator is restarted when the watchdog is not
 *         reset in the given time. The watchdog cannot be stopped (as the
 *         independent watchdog of the microcontroller).
 *
 * @param  timeout_ms   reset time in milliseconds
 *
 * @return 0 on success, otherwise -1.
 */
//==============================================================================
int _host_wdg_start(uint32_t timeout_ms)
{
        lock();

        int result = -1;

        if (!host.wdg.started && (timeout_ms > 0)) {
                pthread_mutex_init(&host.wdg.mtx, NULL);
                host.wdg.timeout_ms = timeout_ms;
                host.wdg.deadline_us = _host_get_monotonic_us() + ((uint64_t)timeout_ms * 1000);

                /* watchdog thread does not handle any signal (scheduler signals are sent to tasks) */
                sigset_t all, old;
                sigfillset(&all);
                pthread_sigmask(SIG_SETMASK, &all, &old);
                int err = pthread_create(&host.wdg.thread, NULL, wdg_thread, NULL);
                pthread_sigmask(SIG_SETMASK, &old, NULL);

                if (err) {
                        pthread_mutex_destroy(&host.wdg.mtx);
                } else {
                        host.wdg.started = true;
                        result = 0;
                }
        }

        unlock();

        return result;
}

//==============================================================================
/**
 * @brief  Reset watchdog counter.
 */
//==============================================================================
void _host_wdg_reset(void)
{
        lock();

        if (host.wdg.started) {
                pthread_mutex_lock(&host.wdg.mtx);
                host.wdg.deadline_us = _host_get_monotonic_us() + ((uint64_t)host.wdg.timeout_ms * 1000);
                pthread_mutex_unlock(&host.wdg.mtx);
        }

        unlock();
}

//==============================================================================
/**
 * @brief  Get voltage of ADC channel (board model). Without board model all
 *         channels are 0 V.
 *
 * @param  adc          converter number
 * @param  channel      channel
 * @param  uv           voltage [uV]
 *
 * @return 0 on success, -1 if converter or channel does not exist.
 */
//==============================================================================
int _host_adc_read(int adc, int channel, uint32_t *uv)
{
        *uv = 0;

        if (host.board) {
                lock();
                int r = _host_board_adc_read(adc, channel, uv);
                unlock();
                return r;
        }

        return ((adc >= 0) && (adc < 4) && (channel >= 0) && (channel < 18)) ? 0 : -1;
}

//==============================================================================
/**
 * @brief  Settings of PWM channel were changed by system (board model).
 *
 * @param  pwm          PWM timer number
 * @param  channel      channel
 * @param  enabled      channel is enabled
 * @param  clock        timer clock [Hz]
 * @param  prescaler    timer prescaler (1..65536)
 * @param  reload       timer reload value (top)
 * @param  value        PWM value
 */
//==============================================================================
void _host_pwm_output(int pwm, int channel, bool enabled, uint32_t clock, uint32_t prescaler, uint32_t reload,
        uint32_t value)
{
        if (host.board) {
                lock();
                _host_board_pwm_output(pwm, channel, enabled, clock, prescaler, reload, value);
                unlock();
        }
}

//==============================================================================
/**
 * @brief  Number of pulses counted on an IRQ line (board model). Without the
 *         board model all lines count 0.
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 * @param  count        number of pulses counted on the line
 *
 * @return 0 on success, -1 if controller or line does not exist.
 */
//==============================================================================
int _host_irq_counter(int irq, int line, uint32_t *count)
{
        *count = 0;

        if (host.board) {
                lock();
                int r = _host_board_irq_counter(irq, line, count);
                unlock();
                return r;
        }

        return ((irq == 0) && (line >= 0) && (line < 16)) ? 0 : -1;
}

//==============================================================================
/**
 * @brief  Trigger of an IRQ line (board model).
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 * @param  falling      falling edge of the connected pin is counted
 * @param  rising       rising edge of the connected pin is counted
 */
//==============================================================================
void _host_irq_configure(int irq, int line, bool falling, bool rising)
{
        if (host.board) {
                lock();
                _host_board_irq_configure(irq, line, falling, rising);
                unlock();
        }
}

//==============================================================================
/**
 * @brief  Port of the pin connected to an IRQ line selected by system (board
 *         model).
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 * @param  port         port index, -1: pin connected by board script
 *
 * @return 0 on success, -1 if controller, line or port does not exist.
 */
//==============================================================================
int _host_irq_connect(int irq, int line, int port)
{
        int r = 0;

        if (host.board) {
                lock();
                r = _host_board_irq_connect(irq, line, port);
                unlock();
        }

        return r;
}

//==============================================================================
/**
 * @brief  Software trigger of an IRQ line (board model).
 *
 * @param  irq          IRQ controller number
 * @param  line         IRQ line number
 */
//==============================================================================
void _host_irq_trigger(int irq, int line)
{
        if (host.board) {
                lock();
                _host_board_irq_trigger(irq, line);
                unlock();
        }
}

//==============================================================================
/**
 * @brief  I2C master: START or repeated START condition (board model). Bus
 *         without board model has no devices (address is not acknowledged).
 *
 * @param  bus          bus index
 *
 * @return 0: ACK, -1: error.
 */
//==============================================================================
int _host_i2c_start(int bus)
{
        int result = _HOST_BOARD_I2C_ACK;

        if (host.board) {
                lock();
                result = _host_board_i2c_start(bus);
                unlock();
        }

        return result;
}

//==============================================================================
/**
 * @brief  I2C master: send device address (board model).
 *
 * @param  bus          bus index
 * @param  address      7-bit address or 10-bit address with _HOST_I2C_ADDR_10BIT flag
 * @param  read         true: read transfer
 *
 * @return 0: ACK, 1: NACK, -1: error.
 */
//==============================================================================
int _host_i2c_address(int bus, uint16_t address, bool read)
{
        int result = _HOST_BOARD_I2C_NACK;

        if (host.board) {
                lock();
                result = _host_board_i2c_address(bus, address, read);
                unlock();
        }

        return result;
}

//==============================================================================
/**
 * @brief  I2C master: transmit bytes (board model).
 *
 * @param  bus          bus index
 * @param  src          data
 * @param  count        number of bytes
 * @param  written      number of acknowledged bytes
 *
 * @return 0: ACK, 1: NACK, -1: error.
 */
//==============================================================================
int _host_i2c_write(int bus, const uint8_t *src, size_t count, size_t *written)
{
        int result = _HOST_BOARD_I2C_NACK;
        *written = 0;

        if (host.board) {
                lock();
                result = _host_board_i2c_write(bus, src, count, written);
                unlock();
        }

        return result;
}

//==============================================================================
/**
 * @brief  I2C master: receive bytes (board model).
 *
 * @param  bus          bus index
 * @param  dst          destination
 * @param  count        number of bytes
 *
 * @return 0: ACK, 1: NACK, -1: error.
 */
//==============================================================================
int _host_i2c_read(int bus, uint8_t *dst, size_t count)
{
        int result = _HOST_BOARD_I2C_NACK;

        if (host.board) {
                lock();
                result = _host_board_i2c_read(bus, dst, count);
                unlock();
        } else {
                memset(dst, 0xFF, count);
        }

        return result;
}

//==============================================================================
/**
 * @brief  I2C master: STOP condition (board model).
 *
 * @param  bus          bus index
 */
//==============================================================================
void _host_i2c_stop(int bus)
{
        if (host.board) {
                lock();
                _host_board_i2c_stop(bus);
                unlock();
        }
}

//==============================================================================
/**
 * @brief  Check if camera model is attached to the camera interface by the
 *         board script.
 *
 * @param  dci          camera interface index (DCI driver major)
 *
 * @return true if camera model is attached.
 */
//==============================================================================
bool _host_dci_is_available(int dci)
{
        lock();
        bool attached = host.board && _host_board_dci_attached(dci);
        unlock();

        return attached;
}

//==============================================================================
/**
 * @brief  Capture frame of the camera model (board model).
 *
 * @param  dci          camera interface index (DCI driver major)
 * @param  buf          buffer of the frame
 * @param  size         buffer size (longer frame is truncated)
 * @param  len          length of the frame of the model (greater than size: frame is truncated)
 *
 * @return 0 on success, otherwise -1.
 */
//==============================================================================
int _host_dci_capture(int dci, void *buf, size_t size, size_t *len)
{
        int result = -1;

        *len = 0;

        if (host.board) {
                lock();
                result = _host_board_dci_capture(dci, buf, size, len);
                unlock();
        }

        return result;
}

//==============================================================================
/**
 * @brief  SPI master: full duplex transfer (board model). Without board model
 *         received data are 0xFF (MISO pulled up).
 *
 * @param  bus          bus index
 * @param  tx           data to transmit (NULL: fill byte)
 * @param  rx           received data (can be NULL)
 * @param  count        number of bytes
 * @param  fill         byte transmitted when tx is NULL
 * @param  flags        SPI mode and bit order
 *
 * @return 0 on success, -1 on error.
 */
//==============================================================================
int _host_spi_transfer(int bus, const uint8_t *tx, uint8_t *rx, size_t count, uint8_t fill, unsigned flags)
{
        int result = 0;

        if (host.board) {
                lock();
                result = _host_board_spi_transfer(bus, tx, rx, count, fill, flags);
                unlock();
        } else if (rx) {
                memset(rx, 0xFF, count);
        }

        return result;
}

//==============================================================================
/**
 * @brief  Sleep host thread. Function can be interrupted by scheduler tick.
 *
 * @param  us           microseconds
 */
//==============================================================================
void _host_sleep_us(uint32_t us)
{
        struct timespec t = {.tv_sec = us / 1000000, .tv_nsec = (long)(us % 1000000) * 1000};
        nanosleep(&t, NULL);
}

//==============================================================================
/**
 * @brief  Check if selected UART is available. Not connected UART is also
 *         available (output data is dropped, there is no input data).
 *
 * @param  port         UART number
 *
 * @return If UART is available true is returned.
 */
//==============================================================================
bool _host_uart_is_available(int port)
{
        return (port >= 0) && (port < _HOST_UART_COUNT);
}

//==============================================================================
/**
 * @brief  Check if UART is connected to board model (option --uart <n>=board
 *         or UART not selected by option --uart and attached by board script).
 *
 * @param  port         UART number
 *
 * @return true if UART is connected to board model.
 */
//==============================================================================
static bool uart_board(int port)
{
        uart_type_t type = host.uart[port].type;

        lock();
        bool attached = host.board && ((type == UART_TYPE__BOARD) || (type == UART_TYPE__NONE)) &&
                _host_board_uart_attached(port);
        unlock();

        return attached;
}

//==============================================================================
/**
 * @brief  Configure UART (host serial port only, other UARTs ignore
 *         configuration).
 *
 * @param  port         UART number
 * @param  baud         baud rate
 * @param  parity       parity (0: off, 1: odd, 2: even)
 * @param  stop_bits    number of stop bits (1, 2)
 *
 * @return 0 on success, otherwise host errno value.
 */
//==============================================================================
int _host_uart_configure(int port, uint32_t baud, int parity, int stop_bits)
{
        if (!_host_uart_is_available(port)) {
                return ENODEV;
        }

        uart_t *uart = &host.uart[port];

        if (uart_board(port)) {
                lock();
                int err = _host_board_uart_configure(port, baud, parity, stop_bits);
                unlock();
                return err;
        }

        if (uart->type != UART_TYPE__DEVICE) {
                return 0;
        }

        static const struct {
                uint32_t baud;
                speed_t speed;
        } SPEED[] = {
                {50, B50},
                {75, B75},
                {110, B110},
                {134, B134},
                {150, B150},
                {200, B200},
                {300, B300},
                {600, B600},
                {1200, B1200},
                {1800, B1800},
                {2400, B2400},
                {4800, B4800},
                {9600, B9600},
                {19200, B19200},
                {38400, B38400},
                {57600, B57600},
                {115200, B115200},
                {230400, B230400},
                {460800, B460800},
                {500000, B500000},
                {576000, B576000},
                {921600, B921600},
                {1000000, B1000000},
                {1152000, B1152000},
                {1500000, B1500000},
                {2000000, B2000000},
                {2500000, B2500000},
                {3000000, B3000000},
                {3500000, B3500000},
                {4000000, B4000000},
        };

        speed_t speed = 0;
        for (size_t i = 0; i < sizeof(SPEED) / sizeof(SPEED[0]); i++) {
                if (SPEED[i].baud == baud) {
                        speed = SPEED[i].speed;
                        break;
                }
        }

        if (speed == 0) {
                return EINVAL;
        }

        int err = 0;

        lock();

        struct termios attr;
        if (tcgetattr(uart->fd, &attr) == 0) {
                cfsetispeed(&attr, speed);
                cfsetospeed(&attr, speed);

                attr.c_cflag &= ~(PARENB | PARODD | CSTOPB);
                attr.c_cflag |= (parity == 1) ? (PARENB | PARODD) : (parity == 2) ? PARENB : 0;
                attr.c_cflag |= (stop_bits == 2) ? CSTOPB : 0;

                if (tcsetattr(uart->fd, TCSANOW, &attr) != 0) {
                        err = errno;
                }
        } else {
                err = errno;
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Read data from UART (non-blocking).
 *
 * @param  port         UART number
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Number of read bytes, 0 if no data, -1 on error.
 */
//==============================================================================
int _host_uart_read(int port, void *buf, size_t len)
{
        if (!_host_uart_is_available(port)) {
                return -1;
        }

        uart_t *uart = &host.uart[port];

        if (uart_board(port)) {
                lock();
                int n = _host_board_uart_read(port, buf, len);
                unlock();
                return n;
        }

        if ((uart->type == UART_TYPE__NONE) || (uart->type == UART_TYPE__BOARD)) {
                return 0;
        }

        int fd = (uart->type == UART_TYPE__STDIO) ? STDIN_FILENO : uart->fd;
        int n = 0;

        lock();

        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int r = poll(&pfd, 1, 0);
        if (r > 0) {
                if (pfd.revents & POLLIN) {
                        n = (int)read(fd, buf, len);
                        if (n < 0) {
                                /* EIO: terminal is not opened (PTY) */
                                n = ((errno == EINTR) || (errno == EAGAIN) || (errno == EIO)) ? 0 : -1;
                        }
                } else if (uart->type == UART_TYPE__STDIO) {
                        /* hang up or error: stdin closed */
                        n = -1;
                }
        } else if (r < 0) {
                n = (errno == EINTR) ? 0 : -1;
        }

        unlock();

        return n;
}

//==============================================================================
/**
 * @brief  Write data to UART. Write to the simulator terminal is blocking,
 *         write to other UARTs is non-blocking. When PTY is not opened by any
 *         program then data is dropped.
 *
 * @param  port         UART number
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Number of written bytes (0 if UART is busy), -1 on error.
 */
//==============================================================================
int _host_uart_write(int port, const void *buf, size_t len)
{
        if (!_host_uart_is_available(port)) {
                return -1;
        }

        uart_t *uart = &host.uart[port];
        int n = -1;

        if (uart_board(port)) {
                lock();
                n = _host_board_uart_write(port, buf, len);
                unlock();
                return n;
        }

        lock();

        switch (uart->type) {
        case UART_TYPE__NONE:
        case UART_TYPE__BOARD:
                n = (int)len;
                break;

        case UART_TYPE__STDIO:
                n = write_all(STDOUT_FILENO, buf, len);
                break;

        case UART_TYPE__PTY: {
                struct pollfd pfd = {.fd = uart->fd, .events = POLLOUT};
                if ((poll(&pfd, 1, 0) > 0) && (pfd.revents & POLLHUP)) {
                        /* terminal is not opened: drop data */
                        tcflush(uart->fd, TCOFLUSH);
                        n = (int)len;
                        break;
                }
        }
                /* fall through */

        case UART_TYPE__DEVICE:
                n = (int)write(uart->fd, buf, len);
                if ((n < 0) && ((errno == EAGAIN) || (errno == EINTR))) {
                        n = 0;
                }
                break;
        }

        unlock();

        return n;
}

//==============================================================================
/**
 * @brief  Check if Ethernet models of board script are connected.
 *
 * @return true if board script attached Ethernet model.
 */
//==============================================================================
static bool eth_board(void)
{
        lock();
        bool attached = host.board && _host_board_eth_attached();
        unlock();

        return attached;
}

//==============================================================================
/**
 * @brief  Check if Ethernet interface (TAP or board models) is available.
 *
 * @return If interface is available true is returned.
 */
//==============================================================================
bool _host_eth_is_available(void)
{
        return (host.tap_fd >= 0) || eth_board();
}

//==============================================================================
/**
 * @brief  Check if Ethernet link is connected (TAP interface is up on the host
 *         or models of board script are connected).
 *
 * @return If link is connected true is returned.
 */
//==============================================================================
bool _host_eth_is_link_up(void)
{
        if (eth_board()) {
                return true;
        }

        if (host.tap_fd < 0) {
                return false;
        }

        bool up = false;

        lock();

        int sock = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (sock >= 0) {
                struct ifreq ifr;
                memset(&ifr, 0, sizeof(ifr));
                strncpy(ifr.ifr_name, host.tap_name, IFNAMSIZ - 1);

                if (ioctl(sock, SIOCGIFFLAGS, &ifr) == 0) {
                        up = (ifr.ifr_flags & IFF_UP) != 0;
                }

                close(sock);
        }

        unlock();

        return up;
}

//==============================================================================
/**
 * @brief  Receive Ethernet frame (non-blocking). Network of the simulator is a
 *         hub of the system, host TAP interface and board models: frames sent
 *         by models are received by the system and sent to TAP, frames
 *         received by TAP go to the system and to models.
 *
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Frame size, 0 if there is no frame, -1 on error.
 */
//==============================================================================
int _host_eth_read(void *buf, size_t len)
{
        bool board = eth_board();

        if ((host.tap_fd < 0) && !board) {
                return -1;
        }

        if (board) {
                lock();
                int n = _host_board_eth_output(buf, len);
                unlock();

                if (n > 0) {
                        if (host.tap_fd >= 0) {
                                lock();
                                ssize_t r = write(host.tap_fd, buf, (size_t)n);
                                (void)r; /* host does not receive frame: frame is lost (as in network) */
                                unlock();
                        }
                        return n;
                }
        }

        int n = 0;

        if (host.tap_fd >= 0) {
                lock();
                n = (int)read(host.tap_fd, buf, len);
                if ((n < 0) && ((errno == EAGAIN) || (errno == EINTR))) {
                        n = 0;
                }

                if ((n > 0) && board) {
                        _host_board_eth_input(buf, (size_t)n);
                }
                unlock();
        }

        return n;
}

//==============================================================================
/**
 * @brief  Send Ethernet frame to host TAP interface and board models.
 *
 * @param  buf          frame
 * @param  len          frame length
 *
 * @return Number of sent bytes, 0 if interface is busy, -1 on error (e.g.
 *         interface is down).
 */
//==============================================================================
int _host_eth_write(const void *buf, size_t len)
{
        bool board = eth_board();

        if ((host.tap_fd < 0) && !board) {
                return -1;
        }

        int n = (int)len;

        if (host.tap_fd >= 0) {
                lock();
                n = (int)write(host.tap_fd, buf, len);
                if ((n < 0) && ((errno == EAGAIN) || (errno == EINTR))) {
                        n = 0;
                }
                unlock();

                if (n == 0) {
                        return 0; /* TAP busy: system sends the frame again */
                }

                if ((n < 0) && board) {
                        n = (int)len; /* TAP is down: models receive the frame */
                }
        }

        if (board) {
                lock();
                _host_board_eth_input(buf, len);
                unlock();
        }

        return n;
}

//==============================================================================
/**
 * @brief  Check if USB/IP server is enabled (option --usbip).
 *
 * @return If server is enabled then true is returned.
 */
//==============================================================================
bool _host_usbip_is_available(void)
{
        return host.usbip_listen >= 0;
}

//==============================================================================
/**
 * @brief  Accept connection of USB/IP host (non-blocking) and check that the
 *         connection is not closed.
 *
 * @return If the host is connected then true is returned.
 */
//==============================================================================
bool _host_usbip_poll(void)
{
        lock();

        if (host.usbip_fd >= 0) {
                char c;
                ssize_t n = recv(host.usbip_fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
                if ((n == 0) || ((n < 0) && (errno != EAGAIN) && (errno != EINTR))) {
                        close(host.usbip_fd);
                        host.usbip_fd = -1;
                        unlock();
                        return false; /* driver handles disconnection */
                }

        } else if (host.usbip_listen >= 0) {
                host.usbip_fd = accept4(host.usbip_listen, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (host.usbip_fd >= 0) {
                        int on = 1;
                        setsockopt(host.usbip_fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
                }
        }

        bool connected = host.usbip_fd >= 0;

        unlock();

        return connected;
}

//==============================================================================
/**
 * @brief  Number of bytes received from USB/IP host.
 *
 * @return Number of bytes.
 */
//==============================================================================
size_t _host_usbip_available(void)
{
        int n = 0;

        lock();
        if ((host.usbip_fd < 0) || (ioctl(host.usbip_fd, FIONREAD, &n) != 0)) {
                n = 0;
        }
        unlock();

        return (size_t)n;
}

//==============================================================================
/**
 * @brief  Receive data from USB/IP host (non-blocking).
 *
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Number of bytes, 0 if there is no data, -1 when not connected.
 */
//==============================================================================
int _host_usbip_read(void *buf, size_t len)
{
        lock();

        ssize_t n = -1;

        if (host.usbip_fd >= 0) {
                n = recv(host.usbip_fd, buf, len, 0);
                if (n == 0) {
                        n = -1; /* connection closed */
                } else if ((n < 0) && ((errno == EAGAIN) || (errno == EINTR))) {
                        n = 0;
                }
        }

        unlock();

        return (int)n;
}

//==============================================================================
/**
 * @brief  Send data to USB/IP host (non-blocking).
 *
 * @param  buf          data
 * @param  len          data length
 *
 * @return Number of sent bytes, 0 if the host is busy, -1 when not connected.
 */
//==============================================================================
int _host_usbip_write(const void *buf, size_t len)
{
        lock();

        ssize_t n = -1;

        if (host.usbip_fd >= 0) {
                n = send(host.usbip_fd, buf, len, MSG_NOSIGNAL);
                if ((n < 0) && ((errno == EAGAIN) || (errno == EINTR))) {
                        n = 0;
                }
        }

        unlock();

        return (int)n;
}

//==============================================================================
/**
 * @brief  Close connection of USB/IP host.
 */
//==============================================================================
void _host_usbip_close(void)
{
        lock();
        if (host.usbip_fd >= 0) {
                close(host.usbip_fd);
                host.usbip_fd = -1;
        }
        unlock();
}

//==============================================================================
/**
 * @brief  Check if USB device of the USB host is selected (option --usbip-attach).
 *
 * @return If device is selected then true is returned.
 */
//==============================================================================
bool _host_usbh_is_available(void)
{
        return host.usbh_addr.sin_port != 0;
}

//==============================================================================
/**
 * @brief  Bus ID of USB device.
 *
 * @return Bus ID.
 */
//==============================================================================
const char *_host_usbh_get_busid(void)
{
        return host.usbh_busid;
}

//==============================================================================
/**
 * @brief  Connect to USB/IP server (non-blocking, called until connected).
 *
 * @return If connection is established then true is returned.
 */
//==============================================================================
bool _host_usbh_connect(void)
{
        lock();

        if (host.usbh_fd < 0) {
                host.usbh_connected = false;
                host.usbh_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        }

        if ((host.usbh_fd >= 0) && !host.usbh_connected) {
                int res = connect(host.usbh_fd, (struct sockaddr *)&host.usbh_addr, sizeof(host.usbh_addr));

                if ((res == 0) || (errno == EISCONN)) {
                        int on = 1;
                        setsockopt(host.usbh_fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
                        host.usbh_connected = true;

                } else if ((errno != EINPROGRESS) && (errno != EALREADY) && (errno != EINTR)) {
                        close(host.usbh_fd); /* server is not available */
                        host.usbh_fd = -1;
                }
        }

        bool connected = host.usbh_connected;

        unlock();

        return connected;
}

//==============================================================================
/**
 * @brief  Check if USB/IP server did not close the connection.
 *
 * @return If connection is open or received data was not read then true is returned.
 */
//==============================================================================
bool _host_usbh_is_connected(void)
{
        bool connected = false;

        lock();
        if (host.usbh_connected) {
                char c;
                ssize_t n = recv(host.usbh_fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
                connected = (n > 0) || ((n < 0) && ((errno == EAGAIN) || (errno == EINTR)));
        }
        unlock();

        return connected;
}

//==============================================================================
/**
 * @brief  Number of bytes received from USB/IP server.
 *
 * @return Number of bytes.
 */
//==============================================================================
size_t _host_usbh_available(void)
{
        int n = 0;

        lock();
        if (!host.usbh_connected || (ioctl(host.usbh_fd, FIONREAD, &n) != 0)) {
                n = 0;
        }
        unlock();

        return (size_t)n;
}

//==============================================================================
/**
 * @brief  Receive data from USB/IP server (non-blocking).
 *
 * @param  buf          buffer
 * @param  len          buffer length
 *
 * @return Number of bytes, 0 if there is no data, -1 when not connected.
 */
//==============================================================================
int _host_usbh_read(void *buf, size_t len)
{
        ssize_t n = -1;

        lock();
        if (host.usbh_connected) {
                n = recv(host.usbh_fd, buf, len, 0);
                if (n == 0) {
                        n = -1; /* connection closed */
                } else if ((n < 0) && ((errno == EAGAIN) || (errno == EINTR))) {
                        n = 0;
                }
        }
        unlock();

        return (int)n;
}

//==============================================================================
/**
 * @brief  Send data to USB/IP server (non-blocking).
 *
 * @param  buf          data
 * @param  len          data length
 *
 * @return Number of sent bytes, 0 if the server is busy, -1 when not connected.
 */
//==============================================================================
int _host_usbh_write(const void *buf, size_t len)
{
        ssize_t n = -1;

        lock();
        if (host.usbh_connected) {
                n = send(host.usbh_fd, buf, len, MSG_NOSIGNAL);
                if ((n < 0) && ((errno == EAGAIN) || (errno == EINTR))) {
                        n = 0;
                }
        }
        unlock();

        return (int)n;
}

//==============================================================================
/**
 * @brief  Close connection with USB/IP server.
 */
//==============================================================================
void _host_usbh_close(void)
{
        lock();
        if (host.usbh_fd >= 0) {
                close(host.usbh_fd);
                host.usbh_fd = -1;
        }
        host.usbh_connected = false;
        unlock();
}

//==============================================================================
/**
 * @brief  Open host disk (disk can be used by one driver instance).
 *
 * @param  disk         disk number
 * @param  size         disk size
 * @param  read_only    read only flag
 *
 * @return 0 on success, otherwise host errno value.
 */
//==============================================================================
int _host_disk_open(int disk, uint64_t *size, bool *read_only)
{
        if ((disk < 0) || (disk >= _HOST_DISK_COUNT)) {
                return ENODEV;
        }

        disk_t *d = &host.disk[disk];

        if (!d->path) {
                return ENODEV;
        }

        int err = 0;

        lock();

        if (d->fd >= 0) {
                unlock();
                return EBUSY; /* used by other driver (HOSTDISK, SDMMC) */
        }

        d->fd = open(d->path, d->read_only ? O_RDONLY : O_RDWR);

        if (d->fd >= 0) {
                struct stat st;
                if (fstat(d->fd, &st) == 0) {
                        *size = (uint64_t)st.st_size;
                        *read_only = d->read_only;
                } else {
                        err = errno;
                }
        } else {
                err = errno;
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Close host disk.
 *
 * @param  disk         disk number
 */
//==============================================================================
void _host_disk_close(int disk)
{
        if ((disk >= 0) && (disk < _HOST_DISK_COUNT) && (host.disk[disk].fd >= 0)) {
                lock();
                fsync(host.disk[disk].fd);
                close(host.disk[disk].fd);
                host.disk[disk].fd = -1;
                unlock();
        }
}

//==============================================================================
/**
 * @brief  Read data from host disk.
 *
 * @param  disk         disk number
 * @param  offset       offset
 * @param  buf          buffer
 * @param  len          length
 *
 * @return Number of read bytes, -1 on error.
 */
//==============================================================================
int _host_disk_read(int disk, uint64_t offset, void *buf, size_t len)
{
        if ((disk < 0) || (disk >= _HOST_DISK_COUNT) || (host.disk[disk].fd < 0)) {
                return -1;
        }

        size_t done = 0;

        lock();

        while (done < len) {
                ssize_t n = pread(host.disk[disk].fd, (char *)buf + done, len - done, (off_t)(offset + done));
                if (n < 0) {
                        if (errno == EINTR) {
                                continue;
                        }
                        done = (done == 0) ? (size_t)-1 : done;
                        break;
                } else if (n == 0) {
                        break;
                }
                done += (size_t)n;
        }

        unlock();

        return (int)done;
}

//==============================================================================
/**
 * @brief  Write data to host disk.
 *
 * @param  disk         disk number
 * @param  offset       offset
 * @param  buf          buffer
 * @param  len          length
 *
 * @return Number of written bytes, -1 on error.
 */
//==============================================================================
int _host_disk_write(int disk, uint64_t offset, const void *buf, size_t len)
{
        if ((disk < 0) || (disk >= _HOST_DISK_COUNT) || (host.disk[disk].fd < 0) || host.disk[disk].read_only) {
                return -1;
        }

        size_t done = 0;

        lock();

        while (done < len) {
                ssize_t n = pwrite(host.disk[disk].fd, (const char *)buf + done, len - done, (off_t)(offset + done));
                if (n < 0) {
                        if (errno == EINTR) {
                                continue;
                        }
                        done = (done == 0) ? (size_t)-1 : done;
                        break;
                }
                done += (size_t)n;
        }

        unlock();

        return (int)done;
}

//==============================================================================
/**
 * @brief  Synchronize host disk.
 *
 * @param  disk         disk number
 *
 * @return 0 on success, -1 on error.
 */
//==============================================================================
int _host_disk_sync(int disk)
{
        if ((disk < 0) || (disk >= _HOST_DISK_COUNT) || (host.disk[disk].fd < 0)) {
                return -1;
        }

        lock();
        int r = fsync(host.disk[disk].fd);
        unlock();

        return r;
}

//==============================================================================
/**
 * @brief  Convert host errno value to the host error code.
 *
 * @param  err          host errno value
 *
 * @return Host error code.
 */
//==============================================================================
static int fs_err(int err)
{
        switch (err) {
        case 0:
                return _HOST_ESUCC;
        case EPERM:
                return _HOST_EPERM;
        case ENOENT:
                return _HOST_ENOENT;
        case EIO:
                return _HOST_EIO;
        case EBADF:
                return _HOST_EBADF;
        case ENOMEM:
                return _HOST_ENOMEM;
        case EACCES:
                return _HOST_EACCES;
        case EBUSY:
                return _HOST_EBUSY;
        case EEXIST:
                return _HOST_EEXIST;
        case EXDEV:
                return _HOST_EXDEV;
        case ENOTDIR:
                return _HOST_ENOTDIR;
        case EISDIR:
                return _HOST_EISDIR;
        case EINVAL:
                return _HOST_EINVAL;
        case EMFILE:
        case ENFILE:
                return _HOST_EMFILE;
        case EFBIG:
                return _HOST_EFBIG;
        case ENOSPC:
        case EDQUOT:
                return _HOST_ENOSPC;
        case EROFS:
                return _HOST_EROFS;
        case ENAMETOOLONG:
                return _HOST_ENAMETOOLONG;
        case ENOTEMPTY:
                return _HOST_ENOTEMPTY;
        case ENOTSUP:
                return _HOST_ENOTSUP;
        default:
                return _HOST_EOTHER;
        }
}

//==============================================================================
/**
 * @brief  Create host path from dnx path. The dnx path must be absolute and
 *         its first element selects host directory ("/<name>[/...]"). Path
 *         cannot contain ".." elements (path cannot leave host directory).
 *
 * @param  path         dnx path ("/<name>[/...]")
 * @param  buf          host path buffer (_HOST_FS_PATH_MAX)
 * @param  is_root      true if path selects host directory itself (can be NULL)
 *
 * @return Host error code.
 */
//==============================================================================
static int fs_path(const char *path, char *buf, bool *is_root)
{
        if (!path || (path[0] != '/')) {
                return _HOST_EINVAL;
        }

        /* host directory selected by name */
        const char *name = path + 1;
        size_t namelen = strcspn(name, "/");
        const char *root = NULL;

        for (size_t i = 0; i < host.fs_dir_count; i++) {
                if ((strlen(host.fs_dir[i].name) == namelen) && (strncmp(host.fs_dir[i].name, name, namelen) == 0)) {
                        root = host.fs_dir[i].root;
                        break;
                }
        }

        if (!root) {
                return _HOST_ENOENT;
        }

        /* reject ".." elements */
        const char *rest = name + namelen;
        for (const char *p = rest; *p; p++) {
                if ((p[0] == '.') && (p[1] == '.') && (p[-1] == '/') && ((p[2] == '/') || (p[2] == '\0'))) {
                        return _HOST_EACCES;
                }
        }

        int len = snprintf(buf, _HOST_FS_PATH_MAX, "%s%s", root, rest);
        if ((len < 0) || (len >= _HOST_FS_PATH_MAX)) {
                return _HOST_ENAMETOOLONG;
        }

        /* remove trailing slashes */
        size_t rootlen = strlen(root);
        while (((size_t)len > rootlen) && (buf[len - 1] == '/')) {
                buf[--len] = '\0';
        }

        if (is_root) {
                *is_root = ((size_t)len == rootlen);
        }

        return _HOST_ESUCC;
}

//==============================================================================
/**
 * @brief  Convert host stat to host file information.
 *
 * @param  st           host stat
 * @param  stat         file information
 */
//==============================================================================
static void fs_stat_convert(const struct stat *st, struct _host_stat *stat)
{
        stat->size = (uint64_t)st->st_size;
        stat->mtime = (int64_t)st->st_mtime;
        stat->ctime = (int64_t)st->st_ctime;
        stat->perm = (uint32_t)(st->st_mode & 0777);

        if (S_ISREG(st->st_mode)) {
                stat->type = _HOST_FTYPE_FILE;
        } else if (S_ISDIR(st->st_mode)) {
                stat->type = _HOST_FTYPE_DIR;
        } else {
                stat->type = _HOST_FTYPE_OTHER;
        }
}

//==============================================================================
/**
 * @brief  Open file.
 *
 * @param  path         file path
 * @param  flags        _HOST_FS_O_* flags
 * @param  perm         permission of created file
 * @param  fd           file descriptor
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_open(const char *path, uint32_t flags, uint32_t perm, int *fd)
{
        char hpath[_HOST_FS_PATH_MAX];
        int err = fs_path(path, hpath, NULL);
        if (err) {
                return err;
        }

        int oflags = O_CLOEXEC | O_NOCTTY;

        switch (flags & 0x03) {
        case _HOST_FS_O_WRONLY:
                oflags |= O_WRONLY;
                break;
        case _HOST_FS_O_RDWR:
                oflags |= O_RDWR;
                break;
        default:
                oflags |= O_RDONLY;
                break;
        }

        oflags |= (flags & _HOST_FS_O_CREAT) ? O_CREAT : 0;
        oflags |= (flags & _HOST_FS_O_EXCL) ? O_EXCL : 0;
        oflags |= (flags & _HOST_FS_O_TRUNC) ? O_TRUNC : 0;

        lock();

        int f;
        do {
                f = open(hpath, oflags, (mode_t)(perm & 0777));
        } while ((f < 0) && (errno == EINTR));

        err = (f < 0) ? fs_err(errno) : _HOST_ESUCC;

        if (!err) {
                struct stat st;
                if ((fstat(f, &st) == 0) && S_ISDIR(st.st_mode)) {
                        close(f);
                        err = _HOST_EISDIR;
                } else {
                        *fd = f;
                }
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Close file.
 *
 * @param  fd           file descriptor
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_close(int fd)
{
        lock();
        int err = (close(fd) == 0) ? _HOST_ESUCC : fs_err(errno);
        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Read data from file.
 *
 * @param  fd           file descriptor
 * @param  offset       file offset
 * @param  buf          buffer
 * @param  len          number of bytes to read
 * @param  rdcnt        number of read bytes
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_read(int fd, uint64_t offset, void *buf, size_t len, size_t *rdcnt)
{
        int err = _HOST_ESUCC;
        *rdcnt = 0;

        lock();

        while (*rdcnt < len) {
                ssize_t n = pread(fd, (char *)buf + *rdcnt, len - *rdcnt, (off_t)(offset + *rdcnt));
                if (n < 0) {
                        if (errno == EINTR) {
                                continue;
                        }
                        err = fs_err(errno);
                        break;
                } else if (n == 0) {
                        break;
                }

                *rdcnt += (size_t)n;
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Write data to file.
 *
 * @param  fd           file descriptor
 * @param  offset       file offset
 * @param  buf          buffer
 * @param  len          number of bytes to write
 * @param  wrcnt        number of written bytes
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_write(int fd, uint64_t offset, const void *buf, size_t len, size_t *wrcnt)
{
        int err = _HOST_ESUCC;
        *wrcnt = 0;

        lock();

        while (*wrcnt < len) {
                ssize_t n = pwrite(fd, (const char *)buf + *wrcnt, len - *wrcnt, (off_t)(offset + *wrcnt));
                if (n < 0) {
                        if (errno == EINTR) {
                                continue;
                        }
                        err = fs_err(errno);
                        break;
                } else if (n == 0) {
                        err = _HOST_ENOSPC;
                        break;
                }

                *wrcnt += (size_t)n;
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Synchronize file.
 *
 * @param  fd           file descriptor
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_sync(int fd)
{
        lock();
        int err = (fsync(fd) == 0) ? _HOST_ESUCC : fs_err(errno);
        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Synchronize host file system of the shared directory. Some file
 *         systems (e.g. btrfs) update free space statistics after commit only.
 *
 * @param  path         directory path ("/<name>[/...]")
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_syncfs(const char *path)
{
        char hpath[_HOST_FS_PATH_MAX];
        int err = fs_path(path, hpath, NULL);
        if (err) {
                return err;
        }

        lock();

        int fd = open(hpath, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd >= 0) {
                if (syncfs(fd) != 0) {
                        err = fs_err(errno);
                }
                close(fd);
        } else {
                err = fs_err(errno);
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Return information about opened file.
 *
 * @param  fd           file descriptor
 * @param  stat         file information
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_fstat(int fd, struct _host_stat *stat)
{
        struct stat st;

        lock();
        int err = (fstat(fd, &st) == 0) ? _HOST_ESUCC : fs_err(errno);
        unlock();

        if (!err) {
                fs_stat_convert(&st, stat);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Return information about file.
 *
 * @param  path         file path
 * @param  info         file information
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_stat(const char *path, struct _host_stat *info)
{
        char hpath[_HOST_FS_PATH_MAX];
        int err = fs_path(path, hpath, NULL);
        if (err) {
                return err;
        }

        struct stat st;

        lock();
        err = (stat(hpath, &st) == 0) ? _HOST_ESUCC : fs_err(errno);
        unlock();

        if (!err) {
                fs_stat_convert(&st, info);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Host permission of directory: dnx RTOS does not use execute (search)
 *         permission of directories, search permission is added when read
 *         permission is set.
 *
 * @param  perm         permission of dnx RTOS
 *
 * @return Host permission.
 */
//==============================================================================
static mode_t dir_perm(uint32_t perm)
{
        perm &= 0777;
        return (mode_t)(perm | ((perm & 0444) >> 2));
}

//==============================================================================
/**
 * @brief  Create directory.
 *
 * @param  path         directory path
 * @param  perm         permission
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_mkdir(const char *path, uint32_t perm)
{
        char hpath[_HOST_FS_PATH_MAX];
        int err = fs_path(path, hpath, NULL);
        if (err) {
                return err;
        }

        lock();
        err = (mkdir(hpath, dir_perm(perm)) == 0) ? _HOST_ESUCC : fs_err(errno);
        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Remove file or empty directory.
 *
 * @param  path         path
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_remove(const char *path)
{
        char hpath[_HOST_FS_PATH_MAX];
        bool is_root;
        int err = fs_path(path, hpath, &is_root);
        if (err) {
                return err;
        }

        if (is_root) {
                return _HOST_EBUSY;
        }

        lock();

        struct stat st;
        if (lstat(hpath, &st) != 0) {
                err = fs_err(errno);
        } else if (S_ISDIR(st.st_mode)) {
                err = (rmdir(hpath) == 0) ? _HOST_ESUCC : fs_err(errno);
                if (err == _HOST_EEXIST) {
                        err = _HOST_ENOTEMPTY;
                }
        } else {
                err = (unlink(hpath) == 0) ? _HOST_ESUCC : fs_err(errno);
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Rename file or directory.
 *
 * @param  old_path     old path
 * @param  new_path     new path
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_rename(const char *old_path, const char *new_path)
{
        char hold[_HOST_FS_PATH_MAX];
        char hnew[_HOST_FS_PATH_MAX];

        int err = fs_path(old_path, hold, NULL);
        if (!err) {
                err = fs_path(new_path, hnew, NULL);
        }

        if (!err) {
                lock();
                err = (rename(hold, hnew) == 0) ? _HOST_ESUCC : fs_err(errno);
                unlock();
        }

        return err;
}

//==============================================================================
/**
 * @brief  Change file permission.
 *
 * @param  path         path
 * @param  perm         permission
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_chmod(const char *path, uint32_t perm)
{
        char hpath[_HOST_FS_PATH_MAX];
        int err = fs_path(path, hpath, NULL);
        if (err) {
                return err;
        }

        lock();
        struct stat st;
        if (stat(hpath, &st) != 0) {
                err = fs_err(errno);
        } else {
                mode_t mode = S_ISDIR(st.st_mode) ? dir_perm(perm) : (mode_t)(perm & 0777);
                err = (chmod(hpath, mode) == 0) ? _HOST_ESUCC : fs_err(errno);
        }
        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Open directory.
 *
 * @param  path         directory path
 * @param  dir          directory handle
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_opendir(const char *path, void **dir)
{
        char hpath[_HOST_FS_PATH_MAX];
        int err = fs_path(path, hpath, NULL);
        if (err) {
                return err;
        }

        lock();

        DIR *d = opendir(hpath);
        if (d) {
                *dir = d;
        } else {
                err = fs_err(errno);
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Read next directory entry ("." and ".." entries are skipped).
 *
 * @param  dir          directory handle
 * @param  name         entry name buffer
 * @param  name_len     name buffer length
 * @param  stat         entry information
 *
 * @return Host error code. _HOST_ENOENT if there is no more entries.
 */
//==============================================================================
int _host_fs_readdir(void *dir, char *name, size_t name_len, struct _host_stat *stat)
{
        DIR *d = dir;
        int err = _HOST_ENOENT;

        lock();

        for (;;) {
                errno = 0;
                struct dirent *e = readdir(d);
                if (!e) {
                        err = (errno == 0) ? _HOST_ENOENT : fs_err(errno);
                        break;
                }

                if ((strcmp(e->d_name, ".") == 0) || (strcmp(e->d_name, "..") == 0)) {
                        continue;
                }

                struct stat st;
                if (fstatat(dirfd(d), e->d_name, &st, 0) != 0) {
                        /* broken link or file removed in the meantime */
                        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
                                continue;
                        }
                }

                snprintf(name, name_len, "%s", e->d_name);
                fs_stat_convert(&st, stat);
                err = _HOST_ESUCC;
                break;
        }

        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Rewind directory.
 *
 * @param  dir          directory handle
 */
//==============================================================================
void _host_fs_rewinddir(void *dir)
{
        lock();
        rewinddir(dir);
        unlock();
}

//==============================================================================
/**
 * @brief  Close directory.
 *
 * @param  dir          directory handle
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_closedir(void *dir)
{
        lock();
        int err = (closedir(dir) == 0) ? _HOST_ESUCC : fs_err(errno);
        unlock();

        return err;
}

//==============================================================================
/**
 * @brief  Return host file system information.
 *
 * @param  path         directory path ("/<name>[/...]")
 * @param  statfs       file system information
 *
 * @return Host error code.
 */
//==============================================================================
int _host_fs_statfs(const char *path, struct _host_statfs *statfs)
{
        char hpath[_HOST_FS_PATH_MAX];
        int err = fs_path(path, hpath, NULL);
        if (err) {
                return err;
        }

        struct statvfs st;

        lock();
        err = (statvfs(hpath, &st) == 0) ? _HOST_ESUCC : fs_err(errno);
        unlock();

        if (!err) {
                statfs->bsize = st.f_frsize ? st.f_frsize : st.f_bsize;
                statfs->blocks = st.f_blocks;
                statfs->bfree = st.f_bavail;
                statfs->files = st.f_files;
                statfs->ffree = st.f_ffree;
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
