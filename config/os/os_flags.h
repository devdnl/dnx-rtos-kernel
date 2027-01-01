/*==============================================================================
@file    os_flags.h

@author  Daniel Zorychta

@brief   Operating System configuration flags

@note    MIT License

         Copyright (C) 2015 Daniel Zorychta <daniel.zorychta@gmail.com>

         Permission is hereby granted, free of charge, to any person obtaining
         a copy of this software and associated documentation files (the
         "Software"), to deal in the Software without restriction, including
         without limitation the rights to use, copy, modify, merge, publish,
         distribute, sublicense, and/or sell copies of the Software, and to
         permit persons to whom the Software is furnished to do so, subject to
         the following conditions:

         The above copyright notice and this permission notice shall be included
         in all copies or substantial portions of the Software.

         THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
         OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
         FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
         THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
         OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
         ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
         OTHER DEALINGS IN THE SOFTWARE.


==============================================================================*/

/*
 * NOTE: All flags defined as: __FLAG_NAME__ (with doubled underscore as suffix
 *       and prefix) are exported to the single configuration file
 *       (by using Configtool) when entire project configuration is exported.
 *       All other flag definitions and statements are ignored.
 */

#ifndef _OS_FLAGS_H_
#define _OS_FLAGS_H_

/*--
# this:SetTitle("Home > Operating System", "Operating system settings.")
++*/

/*--
this:AddWidget("Spinbox", 48, 8192, "Minimal size of task stack [levels]")
this:SetToolTip("This value determines the lowest possible stack size that can be assigned for the task. "..
                "The value is a part of entire stack size.")
--*/
#define __OS_TASK_MIN_STACK_DEPTH__ 64

/*--
this:AddWidget("Spinbox", 48, 8192, "Size of I/O threads stack [levels]")
this:SetToolTip("This value determines the size of stack that is used by the file systems, network, etc.")
--*/
#define __OS_IO_STACK_DEPTH__ 240

/*--
this:AddWidget("Combobox", "Stack guard")
this:AddItem("Disabled", "0")
this:AddItem("128 bytes", "128")
this:AddItem("256 bytes", "256")
this:SetToolTip("Size of read only area at the end of stack of the running thread (MPU). Stack overflow\n"..
                "raises CPU exception before other memory is overwritten, so only the crashed\n"..
                "program is terminated. The guard is added to each stack (stacks are aligned to its\n"..
                "size). Guard is larger than registers saved by exception (104 bytes with FPU), which\n"..
                "would step over a smaller guard. Supported by STM32F3 (with MPU), STM32F4,\n"..
                "STM32F7 and STM32H7, ignored on other microcontrollers.\n"..
                "RP2350: stack limit registers of CPU are used instead of MPU. Each size enables the\n"..
                "guard, it does not take memory and it cannot be stepped over by a stack frame.")
--*/
#define __OS_STACK_GUARD_SIZE__ 128

/*--
this:AddWidget("Spinbox", 10, 1000, "Context switch frequency [Hz]")
this:SetToolTip("Context switch frequency has influence to system response for events.\n"..
                "If your system should response faster for events set this value to higher ones.\n"..
                "If your microcontroller works on slower frequency this value should be smaller to avoid wasting of CPU time for context switch.")
--*/
#define __OS_TASK_SCHED_FREQ__ 1000

/*--
this:AddWidget("Spinbox", 8, 24, "Maximum number of process threads")
this:SetToolTip("Number of threads that can be started by process.")
--*/
#define __OS_PROCESS_MAX_THREADS__ 16

/*--
this:AddWidget("Combobox", "Sleep on idle")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("If this option is selected then system is halted in the idle task (CPU goes to sleep mode). This option can prevent debugging.")
--*/
#define __OS_SLEEP_ON_IDLE__ _NO_

/*--
this:AddWidget("Combobox", "Measure CPU load")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This function enables CPU load measurement.")
--*/
#define __OS_MONITOR_CPU_LOAD__ _YES_

/*--
this:AddWidget("Combobox", "Interrupt statistics")
this:AddItem("Disabled", "0")
this:AddItem("Enabled", "1")
this:AddItem("Enabled with names of interrupts", "2")
this:SetToolTip("Counters of interrupts available in the /proc/interrupts file (PROCFS) and by the irqstat\n"..
                "program. Each interrupt takes several CPU cycles more. Memory usage: 4 bytes of RAM for each\n"..
                "interrupt of CPU, the second vector table in flash, names take additional 1-2 KiB of flash.\n"..
                "RP2040, RP2350: 8 bytes of RAM (separate counters of both cores). Ignored in the simulator.")
--*/
#define __OS_MONITOR_IRQ__ 0

/*--
this:AddWidget("Combobox", "Time management functions")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This function enables time management (RTC).")
--*/
#define __OS_ENABLE_TIMEMAN__ _YES_

/*--
this:AddWidget("Combobox", "Enable mkfifo() function")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This option enables mkfifo() function: named pipes (FIFO) and socket files of UNIX domain sockets. Pipelines of dsh use FIFO files, without this option UDS supports only abstract names.")
--*/
#define __OS_ENABLE_MKFIFO__ _YES_

/*--
this:AddWidget("Combobox", "Enable rename() function")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This function enables file rename functionality.")
--*/
#define __OS_ENABLE_RENAME__ _NO_

/*--
this:AddWidget("Combobox", "Enable chmod() function")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This function enables changing of file mode.")
--*/
#define __OS_ENABLE_CHMOD__ _NO_

/*--
this:AddWidget("Combobox", "Enable chown() function")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This function enables changing of file owner.")
--*/
#define __OS_ENABLE_CHOWN__ _NO_

/*--
this:AddWidget("Combobox", "Enable users and file permissions")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This option enables user and group of threads (setuid(), setgid(), umask(), process_create() with "..
                "credentials), checking of file permissions (owner, group, others), file systems management, "..
                "drivers, network configuration, time and restart only for root and kill of own processes.\n"..
                "The option needs chmod(), chown() and fstat() functions.")
--*/
#define __OS_ENABLE_PERMISSIONS__ _NO_

/*--
this:AddWidget("Combobox", "Enable statfs() and getmntentry() functions")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This option enables reading of file system statistics.")
--*/
#define __OS_ENABLE_STATFS__ _YES_

/*--
this:AddWidget("Combobox", "Enable stat() and fstat() functions")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This option enables stat() and fstat() functions. Programs use them to check files (ls, cp, test, libc buffering), the option is needed by file permissions and socket files of UNIX domain sockets.")
--*/
#define __OS_ENABLE_FSTAT__ _YES_

/*--
this:AddWidget("Combobox", "Enable System assert")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This option enables assert system assert function. Use only for debug purposes!")
--*/
#define __OS_ENABLE_SYS_ASSERT__ _NO_

/*--
this:AddWidget("Combobox", "Enable external drivers (drvset)")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This option enables kernel symbol table used by drivers and file systems\n"..
                "built separately from the kernel (drvset partition). The table is\n"..
                "located in flash (about 4 bytes per function), RAM is not used.")
--*/
#define __OS_ENABLE_DRVSET__ _NO_

/*--
this:AddWidget("Editline", false, "drvset flash address")
this:SetToolTip("Address of the drvset partition in flash memory (partition header).\n"..
                "Used when external drivers (drvset) are enabled. POSIX simulator:\n"..
                "address of the image given by option --drvset (free address range of\n"..
                "the simulator process, partition RAM follows the partition).")
--*/
#define __OS_DRVSET_FLASH_ADDRESS__ 0x08080000

/*--
this:AddWidget("Spinbox", 1, 4096, "drvset flash size [KiB]")
this:SetToolTip("Size of the drvset partition in flash memory.\n"..
                "Used when external drivers (drvset) are enabled.")
--*/
#define __OS_DRVSET_FLASH_SIZE__ 128

/*--
this:AddWidget("Spinbox", 1, 64, "drvset RAM size [KiB]")
this:SetToolTip("RAM reserved for data of drivers from the drvset partition\n"..
                "(.data and .bss), placed at the start of the main RAM region.\n"..
                "Dynamic memory of drivers is allocated from the heap.\n"..
                "Used when external drivers (drvset) are enabled.")
--*/
#define __OS_DRVSET_RAM_SIZE__ 4

/*--
this:AddWidget("Spinbox", 1, 32, "drvset maximum number of modules")
this:SetToolTip("Maximum number of modules in the drvset partition\n"..
                "(4 bytes of RAM per module for memory statistics).\n"..
                "Used when external drivers (drvset) are enabled.")
--*/
#define __OS_DRVSET_MAX_MODULES__ 8

/*--
this:AddWidget("Combobox", "Enable IPC Shared memory")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("This option enables IPC shared memory (shmget(), shmat()). Network manager (netmgr) uses shared memory.")
--*/
#define __OS_ENABLE_SHARED_MEMORY__ _NO_

/*--
this:AddWidget("Combobox", "Enable System log function")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("If this function is selected then system messages can be send to the terminal or file.")
--*/
#define __OS_SYSTEM_MSG_ENABLE__ _YES_

/*--
this:AddWidget("Combobox", "Execute scripts")
this:AddItem("Yes", "_YES_")
this:AddItem("No", "_NO_")
this:SetToolTip("If this option is enabled then system is able to run scripts with shebang (#!).")
--*/
#define __OS_SYSTEM_SHEBANG_ENABLE__ _NO_

/*--
this:AddWidget("Spinbox", 8, 1024, "Length of stream buffer [bytes]")
this:SetToolTip("This value determines a size of buffer used in the particular streams.")
--*/
#define __OS_STREAM_BUFFER_LENGTH__ 100

/*--
this:AddWidget("Spinbox", 8, 1024, "Length of pipe buffer [bytes]")
this:SetToolTip("This value determines a size of buffer used in the each pipe (FIFO file).")
--*/
#define __OS_PIPE_LENGTH__ 8

/*--
this:AddWidget("Spinbox", 4, 1024, "Memory allocation size [bytes]")
this:SetToolTip("The allocation block size is a minimal memory block that can be allocated by the Dynamic Memory Management (e.g. malloc function).")
--*/
#define __HEAP_BLOCK_SIZE__ 4

/*--
this:AddWidget("Combobox", "Heap algorithm")
this:AddItem("First fit", "1")
this:AddItem("TLSF", "2")
this:SetToolTip("Algorithm of kernel heap.\n"..
                "First fit: the smallest code and memory usage, time of allocation grows with\n"..
                "number of blocks (fragmented heap).\n"..
                "TLSF: constant time of allocation and release, less fragmentation, smaller\n"..
                "block header; control structure at end of each memory region (about 0.5-1.5 KiB),\n"..
                "bigger code.")
--*/
#define __OS_HEAP_ALGORITHM__ 1

/*--
this:AddWidget("Spinbox", 1, 250, "System log columns")
this:SetToolTip("This option determine how many characters in row can be stored. " ..
                "Option is active when system log function is enabled.")
--*/
#define __OS_SYSTEM_MSG_COLS__ 64

/*--
this:AddWidget("Spinbox", 1, 65536, "System log size [bytes]")
this:SetToolTip("This option determine how many bytes are reserved for log buffer. " ..
                "Option is active when system log function is enabled.")
--*/
#define __OS_SYSTEM_LOG_SIZE__ 2048

/*--
this:AddWidget("Editline", true, "System log memory region")
this:SetToolTip("Name of heap memory region of the system log, e.g. SDRAM, SRAM4, CCM.\n"..
                "Empty: the log is stored in a static buffer (System log size).\n"..
                "Not empty: the log starts in a buffer allocated from the heap (System log size)\n"..
                "and is moved to the region when it is registered (e.g. by the EMI driver), then\n"..
                "the first buffer is released. The first buffer should store all messages\n"..
                "printed before the region is registered.")
--*/
#define __OS_SYSTEM_LOG_REGION__ ""

/*--
this:AddWidget("Spinbox", 1, 16777216, "System log size in memory region [bytes]")
this:SetToolTip("Size of log buffer in the selected memory region (not smaller than System log size).\n"..
                "Option is active when system log memory region is selected.")
--*/
#define __OS_SYSTEM_LOG_REGION_SIZE__ 65536

/*--
this:AddWidget("Spinbox", 10, 600, "Cache synchronization interval [s]")
this:SetToolTip("This option determine period of cache synchronization with storage.")
--*/
#define __OS_SYSTEM_CACHE_SYNC_PERIOD__ 30

/*--
this:AddWidget("Spinbox", 0, 16777216, "Network memory limit [bytes]")
this:SetToolTip("This option enables memory limit for network subsystem. Use 0 for no limit.")
--*/
#define __OS_MONITOR_NETWORK_MEMORY_USAGE_LIMIT__ 0

/*--
this:AddWidget("Combobox", "Heap sanity check")
this:AddItem("Disable", "_NO_")
this:AddItem("Enable", "_YES_")
this:SetToolTip("Enable/Disable sanity check of heap memory.")
--*/
#define __OS_HEAP_SANITY_CHECK__ _NO_

/*--
this:AddWidget("Combobox", "Heap block overflow check")
this:AddItem("Disable", "_NO_")
this:AddItem("Enable", "_YES_")
this:SetToolTip("Enable/Disable block overflow check of heap memory.")
--*/
#define __OS_HEAP_OVERFLOW_CHECK__ _NO_

/*--
this:AddWidget("Editline", true, "Host name")
this:SetToolTip("This string configures host name in the e.g. network.")
--*/
#define __OS_HOSTNAME__ "dnxboard"

/*--
this:AddWidget("Editline", true, "RTC device path")
this:SetToolTip("This is RTC device path. By using this file (device) the system will read the time.")
--*/
#define __OS_RTC_FILE_PATH__ "/dev/rtc"

/*--
this:AddWidget("Combobox", "Appset mode")
this:AddItem("Separate partition", "0")
this:AddItem("Linked with kernel", "1")
this:AddItem("Single application (mini)", "2")
this:SetToolTip("Place of the appset (programs and libc).\n"..
                "Separate partition: the appset is built and flashed separately from the\n"..
                "kernel (all syscalls in kernel, own partition aligned to flash sectors).\n"..
                "Linked with kernel: the appset is linked with the kernel to one image (one\n"..
                "printf/scanf code, only syscalls used by programs, no partition gap);\n"..
                "programs, processes and shell work as with separate partition.\n"..
                "Single application: as linked with kernel, the appset contains one program\n"..
                "started by the kernel (name of initialization program is not used, argv[0]\n"..
                "is the program name); process_create() of the program fails (ENOENT), exit\n"..
                "of the program or its crash restarts the system.\n"..
                "The workspace builds the appset together with the kernel in modes other\n"..
                "than separate partition (the kernel cannot be built alone).")
--*/
#define __OS_APPSET_MODE__ 0

/*--
this:AddWidget("Editline", true, "Initialization program")
this:SetToolTip("This is the first program started after system startup.")
--*/
#define __OS_INIT_PROG__ "initd"

/*--
this:AddWidget("Editline", true, "system() shell program")
this:SetToolTip("This is a program that execute command passed to system() function.")
--*/
#define __OS_SYSTEM_PROG__ "dsh -e"

/*--
this:AddWidget("Editline", true, "Program search path")
this:SetToolTip("Directories (separated by ':') searched for a program that is not\n"..
                "found by name in the main appset, e.g. \"/bin:/opt/progs\".\n"..
                "Programs are files of the appsetfs (main appset is mounted in\n"..
                "/bin by init). The path is read by programs with\n"..
                "confstr(_CS_PATH), e.g. dsh completes program names from it.\n"..
                "Empty: no search.")
--*/
#define __OS_PROGRAM_PATH__ ""

/* HEAP alignment depends on selected CPU */
#define  _HEAP_ALIGN_ _CPU_HEAP_ALIGN_

#endif /* _OS_FLAGS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
