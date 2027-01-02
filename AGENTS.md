# AGENTS.md — dnx RTOS kernel

Guidance for AI coding agents working in this repository. Read it before
changing code, configuration or build scripts.

## What this repository is

`dnx-rtos-kernel` is the kernel of **dnx RTOS**, a Unix-like OS layer on top
of FreeRTOS for 32-bit microcontrollers (STM32 F1/F3/F4/F7/H7, RP2040, which
is `rp20xx`, and RP2350, which is `rp23xx`). The repository contains only the kernel: CPU ports, drivers, file
systems, network, memory management, process management and syscalls.

Programs and user-space libraries (including the dnx libc) are **not** here.
They live in the [dnx-rtos-workspace](https://github.com/devdnl/dnx-rtos-workspace)
repository, which includes this repository as the `kernel` git submodule and is
the normal way to build it. There the same kernel sources are built twice, as
the application kernel (`config/app-kernel`) and as the bootloader kernel
(`config/btl-kernel`).

Development happens on the `develop` branch (`feature/*` branches merged into
it, `release/X.Y` branches for releases, no master branch).

Version: file `VERSION` (`MAJOR.MINOR.PATCH`), `tools/version.sh` writes
`DNX_RTOS_VERSION` (outside release branches with branch name, e.g.
`3.13.0+develop`) and `COMMIT_HASH` (`-dirty` with modified tracked files) to
`build/defs.h`; the build warns when `release/X.Y` does not match `VERSION`.
Licenses: components are described by `LICENSE.spdx` (SPDX fields,
`FilesMatch` for selected files, `tools/licenses.py`), license texts in
`LICENSES/<id>.txt`; third party code added to the kernel needs its own
`LICENSE.spdx` (otherwise it is reported as dnx RTOS kernel code). The build
writes `build/output/dnx.spdx`, `dnx-licenses.txt.gz` and `dnx.files`.

Release: `make bump-minor` on `develop` (commit "Version X.Y.Z."), branch
`release/X.Y`, `make tag-release` on the released commit (tag `vX.Y.Z`);
fixes of release: `make bump-patch` and tag on the release branch. Do not
edit the version in source files.

## Directory map

- `src/init/main.c` — kernel entry point (`main()`, `low_level_init_*`).
- `src/kernel/` — core: `process.c` (processes, threads, appset table),
  `syscall.c` (syscall table, version from `VERSION`), `kworker.c`, `kpanic.c`,
  `printk.c`, `sysapi.c`, `time.c`, `khooks.c`, `kwrapper.c`.
  - `src/kernel/FreeRTOS/` — FreeRTOS sources and `FreeRTOSConfig.h` (third party).
  - `src/kernel/dnx-ports/` — dnx-specific FreeRTOS ports (RP2040 SMP).
- `src/cpu/<arch>/` — CPU ports: startup, CPU control, vendor headers.
  `src/cpu/lib/CMSIS` is third party.
- `src/drivers/<name>/` — drivers. Each has `<name>_ioctl.h`, a `Makefile` and
  per-arch subdirectories (`noarch/`, `stm32f4/`, `stm32fx/`, …). Drivers with a
  common part (`uart`, `spi`, `i2c`, `sdmmc`: `<name>.c` + `<name>.h`) keep
  only the low level driver `<arch>/<name>_lld.c` per architecture (`posix/`
  for the simulator). Directory `rp2xxx/`: peripherals common for all RP2 chips.
  `src/drivers/adddriver.sh` is the build-time driver registration generator.
- `src/fs/<name>/` — file systems (ramfs, procfs, romfs, fatfs, ext4fs, eefs,
  flatfs, appsetfs, hostfs, owfs: 1-Wire devices of ONEWIRE bus as directories)
  plus `vfs.c`, `pipe.c`, `fsctrl.c`. `src/fs/addfs.sh` is the
  registration generator.
- `src/net/inethw/` — INET family on hardware sockets of a device (W5500),
  built instead of `src/net/inet` (lwIP) with `__ENABLE_TCPIP_HW_SOCKETS__`
  (exactly one of them is compiled, both implement `INET_*` of
  `net/inet/inet.h`). It uses only requests of class `drivers/class/sockif.h`:
  chip details belong to drivers (`w5500/noarch/w5500_sock.c`, `hostnet` of the
  POSIX simulator). DHCP and DNS clients are used when the device does not have
  own ones. Errors are converted to these reported by lwIP. Drivers of raw
  sockets return data without IP header, the stack creates it (TTL 0: not
  known). Multicast: one group of socket, kept by the driver (W5500 opens the
  chip socket again to join). Not supported: `NETM_FLAGS__REWIND`. Test
  configuration: overlay `tools/test_bsp/inethw.bsp`.
- `src/net/` — `netm.c` and network families: `inet` (lwIP, third party under
  `inet/lwip`), `cannet`, `sipc`, `uds`. UDS names are socket files
  (`S_IFSOCK`, created by `_vfs_mkfifo()`, only ramfs supports special files;
  connect/sendto check type and write permission) or abstract names (address
  starts with `'\0'`, stored as `"@<name>"`); peer credentials are stored by
  connect/listen and exchanged by accept. Socket options
  (`_net_socket_setopt()`/`_net_socket_getopt()`, syscalls `NETSETOPT`/
  `NETGETOPT`, constants `NETM_SOL_*`/`NETM_SO_*`/... with Linux values in
  `netm.h`): netm handles `SO_RCVTIMEO`/`SO_SNDTIMEO` (family timeout
  functions) and `SO_TYPE`, other options go to `<FAMILY>_socket_setopt()`/
  `getopt()` (INET only, other families: `ENOPROTOOPT`). INET: multicast
  groups of `IP_ADD_MEMBERSHIP` (max `INET_MCAST_GROUPS`, left at destroy),
  `SO_RCVBUF` (`LWIP_SO_RCVBUF`, UDP), TCP options; `igmp_mac_filter` of
  `inet.c` asks the interface driver to pass multicast frames
  (`IOCTL_ETHIF__SET_MULTICAST` of `class/ethif.h`: eth stm32fx/stm32h7,
  enc28j60; posix and w5500 pass them always) while any group except
  224.0.0.1 is joined.
  WireGuard (`inet/wireguard`, `__ENABLE_WIREGUARD__`) is an interface of
  `inet` without interface file (`if_path` "wireguard"): `wireguard.c` and
  `src/lib/wgcrypto` are not modified sources of wireguard-lwip, `wg.c` is own.
  One thread per interface owns the peers and does all cryptography; lwIP
  callbacks (core locked) only put packets to its queue, so do not call
  protocol functions from other threads (use `request()`). Only initiations of
  peers are handled, packets not addressed to the interface are dropped in
  both directions (no forwarding).
- `src/usb/` — common part of USB drivers (USBD and USBH): `tinyusb/` (sources of
  the TinyUSB master branch, only used files, local changes: `tinyusb_dnx.patch`, updated by
  `tinyusb_update.sh`, revision in `tinyusb/LICENSE.spdx`), `tusb_config.h`,
  OS abstraction `tusb_os.c`, `stm32fx/usb_otg.c` (OTG peripherals of STM32:
  clocks, ULPI PHY, interrupts passed to the driver which uses the port),
  `rp2xxx/usb_rp2xxx.c` (RP2040, RP2350: the controller is used by USBD or USBH, clock, timer,
  interrupt handled by core 0) and `rp2xxx/compat/` (functions of Pico SDK needed by the TinyUSB
  port, the SDK is not used). TinyUSB excludes the interrupt handler by disabled interrupts of one
  core, threads of dnx RTOS can work on the other one: `save_and_disable_interrupts()` of `compat`
  also takes a lock that the device interrupt handler takes.
- `src/mm/` — heap, memory manager, shared memory.
- `src/lib/`, `src/include/lib/` — kernel-internal libraries (printf family,
  llist, crc32, stropt, …). These are not the user-space libc.
  `memcpy.c`: `memcpy()`, `memmove()`, `memset()` of ARM targets instead of the
  newlib-nano versions that copy single bytes (only aligned accesses, works on
  Device memory; the same code is in libc, change both files).
- `src/include/` — kernel headers (`drivers/driver.h`, `fs/fs.h`,
  `kernel/sysapi.h`, `kernel/sysfunc.h`, `kernel/errno.h`, …).
- `config/` — default kernel configuration (used only for standalone builds).
- `tools/` — `configtool-cli` (Lua TUI configurator), `configtool.sh`,
  `adddriver.sh` / `addfilesystem.sh` (templates for new modules), `mkfpkg.py`,
  `syncdir.py`, `rungens.sh`, `apply_git_hooks.sh`, `doxygen.sh`, `test_bsp/`.
- `doc/` — `coding_style.txt`, Doxygen configuration.
- `build/` — output (git-ignored). Never edit or commit it.

## Build

Requirements: `arm-none-eabi-gcc` (10.3-2021.10 in the reference Docker image),
GNU make, Python 3, Lua 5.4 or newer with LuaFileSystem (`lfs`) and `dialog`
(configtool). The supported
environment is the Docker image from the workspace (`tools/Dockerfile` there).

```sh
make                          # build with ./config
make CONFIG_DIR=<path>        # build with configuration from another directory
make clean
make doc                      # Doxygen
make check                    # cppcheck static analysis
make config                   # interactive configtool (needs a terminal, do not run unattended)
```

From the workspace, the kernel is built by `make build-app-kernel` or
`make build-btl-kernel` (project `PROJECT`, default `example`). Each of these
cleans the kernel first and then builds it with
`CONFIG_DIR=../projects/<project>/config/<name>`.

Build outputs:
- `build/output/dnx.elf`, `dnx.hex`, `dnx.bin`.
- Generated driver and file system registration in `build/drivers/` and
  `build/fs/`.
- `build/build/defs.h` and `vars.h`, which hold the commit hash, branch name
  and build time.
- `build/ioctl/` — copies of all `<driver>_ioctl.h` files plus
  `ioctl_requests.h`. The workspace appset compiles against these
  (`make ioctl`: only these headers, without building the kernel).
- Appset modes 1 and 2 (`__OS_APPSET_MODE__`, see Kernel conventions):
  `build/build/appset_syscalls.h` and `appset_syscalls.ld` generated by
  `tools/mksyscalltab.py` from `APPSET_SYSCALLS` (target `appset_syscalls`).

Generator scripts listed in `GENERATOR` (e.g. `src/cpu/rp20xx/prepare.sh`) run
before compilation. Never hand-edit generated files.

If the toolchain is not available in your environment, do not install a
different GCC or modify the Makefiles to work around it. Say that the build
could not be verified.

`tools/cfgstr_check.py` checks that every key of driver configuration strings
(`sys_opt_get_*(opts, "<key>", ...)` in driver sources) is described in the
table of section "Configuration string" (`\subsection drv-<drv>-ddesc-cfgstr`)
of `<drv>_ioctl.h`, and that the table has no other keys; `tools/tests.sh` runs
it first. A driver with `IOCTL_<DRV>__CONFIGURE_STR` must have the table
(columns Key, Value, Omitted, Description; value notation and syntax in
`IOCTL_DEVICE__CONFIGURE_STR`).

The `config` argument of `API_MOD_INIT()` is the same configuration string
(`const char *`, NULL: not given; `driver_init()` of libc, `modprobe -i ... -c`,
`drv_instance_init()`), never a binary structure. A driver with
`IOCTL_<DRV>__CONFIGURE_STR` parses it in one function `configure_str()` called
by the ioctl request and by `API_MOD_INIT()` (the instance is configured before
its node is created and is released on error). Structures that cannot be a
string (pointers to commands, e.g. QSPI) are set only by
`IOCTL_<DRV>__CONFIGURE`.

`tools/tests.sh` builds the kernel for every configuration in
`tools/test_bsp/` (stm32f1, stm32f3, stm32f4, stm32f7, stm32h7, rp20xx, rp23xx and
drvset variants `stm32h7+stm32h7-drvset`, `rp20xx+drvset`, `rp23xx+drvset`, hardware sockets
instead of lwIP `stm32f4+inethw`, `rp20xx+inethw`: test configuration
with overlay BSP imported after it) and restores the current `config/` at the
end. Use it to check changes in shared
code across architectures. The configtool (`tools/configtool.sh`) needs `lua`
with `lfs` and the `dialog` command (the import fails without them).

Each test BSP contains only the files of its own architecture (plus `common` and `noarch`)
and enables every driver available for its CPU (peripheral list `uC.PERIPH`
in `config/arch/arch_flags.h` and all `noarch` drivers except `HOSTDISK`),
all file systems and network stacks, and UART1 in DMA mode. When flags are
added or a BSP is outdated, regenerate it: import the BSP into a clean copy of
`config/`, update flags, export it with
`tools/configtool.sh export=<file>:<dir>/,config` and remove sections of other
architectures (`tools/optimize_bsp.lua <file> <arch>` in the workspace).

## Configuration files (important)

Files under `config/**` (`config.h`, `*_flags.h`) are **hybrid files read by
both the C preprocessor and make**:

- Each flag is named `__FLAG_NAME__` and is defined twice: as a C `#define`
  and as a make assignment inside a `#/* … #*/` block. Keep both in sync.
- Boolean flags use `_YES_` / `_NO_`.
- Comment blocks `#/*-- … --*/` contain configtool (Lua) metadata such as
  `this:AddWidget(...)` and `this:SetToolTip(...)`. Do not reformat or remove
  them.
- Prefer changing configuration through configtool. When editing by hand,
  change only flag values and preserve the file layout.
- Do not run `clang-format` on configuration files.
- The default `config/` targets `stm32f1`. In the workspace, configuration
  lives in the workspace `projects/<project>/config/<name>/`, not here.
- Layout:
  - `config/arch/arch_flags.h` holds module enables (`__ENABLE_<DRV>__`) between
    `MODULE LIST` markers.
  - Driver options: `config/arch/noarch/` (drivers without
    architecture-specific code), `config/arch/common/` (drivers with
    architecture-specific code and the same options on many architectures,
    e.g. `usbh`), `config/arch/<arch>/` (options of the architecture, e.g.
    `gpio`). An option not available on some architectures is hidden by
    `uC.ARCH` in the file of `common`. A driver without options has no file.
  - `config/filesystems/`, `config/network/`, `config/os/` and
    `config/project/` hold the remaining settings.
- Linker memory regions are defined in `custom_linker_script.h` and
  `custom_linker_script.ld`.

## Coding style

- Formatting is defined by `.clang-format` (WebKit base, **8-space indent**,
  **120 columns**, braces always inserted, `PointerAlignment: Right`, includes
  not sorted, macros such as `foreach`, `scope` and `mutex_scope` treated as
  loops).
- Run `clang-format -i <file>` on C/C++ files you change. Do not reformat
  files you did not otherwise touch. Never format third-party code (FreeRTOS,
  lwIP, FatFs, lwext4, CMSIS, vendor headers).
- Formatting of Lua scripts (`tools/`) is defined by `.stylua.toml` (4-space
  indent, 120 columns). Run `stylua -s <file>` on Lua files you change (`-s`
  searches the configuration in parent directories); the same rule as for C:
  do not reformat untouched files, never format third-party code
  (`tools/configtool-cli/json.lua`).
- C18 for C, C++11 for C++ (no RTTI, no exceptions), built with `-Os`,
  `-Wall -Wextra` and many `-Werror=…` flags. Code must compile warning-free.
- Follow the existing file template:
  - a header block with `File`, `Author`, `Brief` and the license text,
  - then the `/*=====…` section banners (include files, local macros, local
    types, prototypes, local objects, exported objects, function definitions).
  - The easiest way to get this right is to copy an existing module
    (`src/drivers/zero`, `src/fs/ramfs`) or use the `tools/add*.sh` templates.
- Every function has a Doxygen comment framed with `//====…` lines
  (`@brief`, `@param[in]/[out]`, `@return`).
- License: kernel files are GPL-2.0-only; programs using the kernel by system
  calls are not covered, drvset modules may use other licenses (exception,
  `LICENSES/LicenseRef-dnx-RTOS.txt`). Configuration files (`config/`, `*_flags.h` created by
  `tools/adddriver.sh` and `tools/addfilesystem.sh`) are MIT. Keep the license of the file you edit. Ask before
  choosing a license for a new file if unclear.
- Code, comments and commit messages are in English. Commit messages are short
  sentences ending with a period, e.g. `Fix in the VFS.`.
- The commit-msg hook installed by `tools/apply_git_hooks.sh` (run by `make`)
  prefixes messages with the branch name (`develop: …`). Do not add the prefix
  yourself.

## Kernel conventions

- Kernel functions return an errno value (`ESUCC` on success, see
  `src/include/kernel/errno.h`), not -1/0.
- Drivers and file systems use only the kernel API: `drivers/driver.h`
  (drivers) or `fs/fs.h` (file systems). Both include the common API
  `kernel/sysapi.h`:
  - memory: `sys_malloc`, `sys_zalloc`, `sys_malloc2`, `sys_zalloc2`, `sys_free`,
  - synchronization: `sys_mutex_*`, `sys_semaphore_*`, `sys_queue_*`,
    `sys_flag_*`,
  - time: `sys_sleep_ms`, `sys_sleep_us`, `sys_get_uptime_ms`,
  - locking: `sys_critical_section_begin/end` (interrupts masked),
    `sys_scheduler_lock/unlock` (no context switch), `sys_spinlock_*`
    (`kspinlock_t` embedded in driver data, for short non-waiting code instead
    of mutex; `_irq` variant for data shared with interrupts),
  - caches: `sys_dcache_clean/invalidate/flush` (DMA buffers),
    `sys_icache_invalidate`, `sys_cache_sync_code` (new code in memory); no-op
    on CPUs without cache,
  - file access: `sys_fopen`/`sys_fread`/`sys_fwrite`/`sys_fclose`/`sys_ioctl`,
  - text: `sys_strfmt` (scnprintf semantics), `sys_sscanf`, `sys_opt_*`
    (option strings), `printk`.
- Fixed kernel entry points are the last vector table entries
  (`kernel/kvectors.h`): 255 syscall entry (used by libc,
  `__LIBC_DNX_RTOS_ADDRESS__` is the kernel vector table address), 254 kernel
  symbol table. Vector tables always have 256 entries.
- Kernel symbol table (`kernel/ksymtab.h`, `src/kernel/ksymtab.c`, enabled by
  `__OS_ENABLE_DRVSET__`): function addresses in flash for drivers built
  separately (drvset). Its pointer is stored in vector table entry 254.
  drvset links `src/drvset/ksymstub.S` (one stub per symbol, no RAM). When a
  function is added to the module API, append it at the end of
  `_KSYMTAB_LIST`; never remove or reorder entries; increment
  `_KSYMTAB_VERSION` when an exported function changes incompatibly.
- drvset partition (`drivers/drvset.h`, `src/drivers/drvset.c`): header
  `_drvset_header_t` at `__OS_DRVSET_FLASH_ADDRESS__` (binary interface:
  change only with `_DRVSET_HEADER_VERSION`), RAM `.drvset_ram` at the start
  of the main RAM region (kernel linker scripts), modules registered after
  built-in modules (`_MODULES_MAX`). Interrupts: unhandled vectors go to
  `__Default_Handler` of the vector table, which calls
  `_irq_shared_dispatch()` (`src/kernel/kirq.c`): shared handlers of kernel
  drivers, then `_drvset_irq_dispatch()` (IRQ table of the partition, indexed
  by IRQ number, and shared handlers of `DRV_IRQ_SHARED()`, no RAM); the
  partition may use only IRQs whose kernel vector is `__Default_Handler`. Driver
  interfaces of kernel drivers (`_GPIO_DDI_*`, `_DMA_DDI_*`, `_MDMA_DDI_*`,
  `_IRQ_DDI_*` for EXTI lines) are exported in the symbol table as optional
  symbols (`_KSYMTAB_OPTIONAL_LIST`, weak fallbacks in `drivers/drvset.c`
  return an error when the driver is not built); a new optional symbol needs
  entries in both lists. Build parts used by the workspace drvset build
  (`tools/drvset`): `src/drvset/` (`ksymstub.S`, `drvset_header.c`,
  `drvset.ld`, `mkirqtab.awk`); they are not compiled into the kernel.
  File systems of the partition: table of `struct _FS_entry` (public
  `fs/fsif.h`, interface layout depends on `__OS_ENABLE_*__`, `fs_magic`
  checked at start), `_mount()` looks up kernel file systems first, then
  `_drvset_get_filesystem()`.
  POSIX simulator: the image (option `--drvset`) and its RAM are mapped by
  `_host_drvset_map()` (RAM after the partition flash), the first RAM word
  holds the symbol table address (`__ksymtab_vector`), interrupts are not
  supported (header with interrupt tables is rejected).
- Shared interrupts of kernel drivers (`DRV_IRQ_SHARED()` of
  `drivers/driver.h`, many drivers on one IRQ line, e.g. `TIM6_DAC`,
  `SAI2_QUADSPI`): the driver Makefile adds the driver to `IRQ_SHARED`
  (`IRQ_SHARED += <drv>`), the kernel is then built with `__KERNEL_IRQ_SHARED__`
  and `src/kernel/kirq.c`. Entries (8 B flash each, no RAM) are collected in
  `.irq_shared` (`__irq_shared_start/end`, kernel linker scripts), dispatched
  from `__Default_Handler`; the IRQ must not have a handler in the vector
  table (`_irq_shared_init()` prints a warning at start). Kernel and drvset
  drivers can share one IRQ. Each handler checks flags of its own device; a
  driver must not disable the shared NVIC line on release. Without drvset
  and without `IRQ_SHARED` the dispatcher is not built (no cost).
- Interrupt statistics (`src/kernel/kirqstat.c`, `__OS_MONITOR_IRQ__` 0/1/2, not in the simulator): VTOR selects the
  second vector table, its interrupts (and SysTick) increment a counter and jump to the handler from the main
  table (`vectors`). Counters are read from `/proc/interrupts` (`<number>: <count> <name>`, only interrupts that
  occurred), values per second are calculated by programs (`irqstat`). Number and names of interrupts are
  generated from the vector table (`tools/mkirqtab.py`, `build/irqtab.h`). Each CPU core has own counters
  (one column of the file for each core).
- Atomic operations of libc (futex, heap lock): `SYSCALL_ATOMICTAS` (fast
  path of `syscall()`, critical section) is built on CPUs without
  `__ARM_FEATURE_LDREX` (Cortex-M0+) or with `__DNX_ATOMIC_KERNEL__` in
  `CPUCONFIG_CFLAGS`. A multicore CPU (`_CPUCTL_CORE_NUM > 1`) with ldrex/strex
  does not build until `__DNX_ATOMIC_KERNEL__` (critical section atomic between
  cores, e.g. hardware spinlock) or `__DNX_ATOMIC_LDREX_SMP__` (global
  exclusive monitor, shared memory not cached) is selected; the same flag is
  needed in `project_flags.h` of appsets (libc `source/atomic.h`).
- Prefix tells who can use the function: `sys_` drivers and file systems,
  `drv_` only drivers (`drv_lock`, `drv_get_instance`, `drv_instance_init` /
  `drv_instance_release` (instance of the same module with node, e.g. PART
  partitions), `drv_mem_*`,
  `drv_clock_changed`, …), `fs_` only file systems (`fs_dev_*` access to the
  device under file system, `fs_pipe_*`, `fs_mkdir`, `fs_stat`, …).
  `sys_llist_*` is a library available in file systems and kernel.
- Driver and file system sources are compiled with `__DNX_MODULE__` (kernel
  `Makefile`, `module_cflags`). Kernel internal headers (`kernel/sysfunc.h`,
  `kernel/kwrapper.h`, `kernel/process.h`, `fs/vfs.h`, `drivers/drvctrl.h`,
  `mm/*.h`, …) stop the build with `#error` there. Kernel parts in these
  directories (`drvctrl.c`, `drvapi.c`, `vfs.c`, `fsapi.c`, `fsctrl.c`, `pipe.c`,
  `procfs`) are excluded. Kernel internal code includes `kernel/sysfunc.h`.
  When a module needs a kernel service, add it to the API (`sysapi.h`/`sysapi.c`,
  `driver.h`/`drvapi.c` or `fs.h`/`fsapi.c`) instead of using kernel internals.
- Never call user-space libc or raw FreeRTOS APIs from drivers or file
  systems. In interrupts, use the `*_from_ISR` variants.
- Mark unused arguments with `UNUSED_ARG1/2/…`. Kernel log messages go through
  `printk`.
- Stack guard (`src/cpu/lib/armv7m/stackguard.c`, `__OS_STACK_GUARD_SIZE__`, STM32F3/F4/F7/H7): the
  lowest bytes of the stack of the running thread are read only (the last MPU region, moved by
  `portTASK_SWITCH_HOOK()`), overflow is reported as `STACKOVF` and only the program is terminated
  (system restarts when it happens in the kernel space). Stacks are aligned to the guard size
  (`pvPortMallocStack()`), the guard is added by `_CPUCTL_CONTEXT_STACK_DEPTH`. `MPU->RNR` is changed
  by each context switch: configure other MPU regions in the critical section. The frame of an exception
  with FPU has 104 B, a smaller guard is stepped over (seen on STM32H7: system restarts), so at least 128 B.
- Stack guard of `rp23xx` (`src/cpu/lib/armv8m/stackguard.c`, the same flag, each size > 0 enables it):
  stack limit registers of ARMv8-M instead of MPU, no memory is used. `portTASK_SWITCH_HOOK()` sets
  `PSPLIM` above the space for registers saved by PendSV (written by address, so not checked by CPU).
  `MSPLIM` protects main stacks of both cores (overflow in an interrupt restarts the system). A write below
  the stack by other pointer than SP is not detected.
- System log buffer (`printk.c`): static (`__OS_SYSTEM_LOG_SIZE__`) or, when
  `__OS_SYSTEM_LOG_REGION__` is not empty, allocated from the heap at
  registration of the first memory region and moved to the selected region
  (`__OS_SYSTEM_LOG_REGION_SIZE__`) when it is registered; the first buffer is
  then released. Messages printed before the first region is registered are
  lost in this mode, so `main()` calls `_cpuctl_init()` before the first
  `printk`.
- Drivers implement the `API_MOD_*` interface from `drivers/driver.h`:
  `API_MOD_INIT`, `RELEASE`, `OPEN`, `CLOSE`, `WRITE`, `READ`, `IOCTL`,
  `FLUSH`, `STAT`.
- `READ` functions of drivers and file systems take `enum vfs_rd_mode`, `WRITE`
  functions take `enum vfs_wr_mode` (`kernel/sysapi.h`):
  - `VFS_RD_MODE_DEFAULT`: wait for all requested data (short read is EOF),
  - `VFS_RD_MODE_NON_STRICT`: wait for the first data only, then return what is
    available,
  - `VFS_RD_MODE_NON_BLOCKING`: do not wait for data,
  - `VFS_WR_MODE_DEFAULT` / `VFS_WR_MODE_NON_BLOCKING`: wait / do not wait for
    free space.

  Modes are set for an open file by `IOCTL_VFS__*_RD_MODE` and
  `IOCTL_VFS__*_WR_MODE`.
- File systems implement `API_FS_*` from `fs/fs.h`.
- ioctl requests are defined in `<driver>_ioctl.h` with `_IO/_IOR/_IOW/_IOWR`
  as `IOCTL_<DRV>__<NAME>`.
- Drivers and file systems are discovered from the directory structure.
  - A new driver needs:
    - a directory in `src/drivers/<name>/` with `<name>_ioctl.h`,
    - a `Makefile` that adds sources under `ifeq ($(__ENABLE_<NAME>__), _YES_)`
      (using `CSRC_NOARCH`/`HDRLOC_NOARCH` or `CSRC_ARCH`/`HDRLOC_ARCH` with
      `$(TARGET)` checks),
    - an `__ENABLE_<NAME>__` entry in `config/arch/arch_flags.h`,
    - matching options files if needed.
  - Every driver enabled in the configuration is registered
    (`src/drivers/adddriver.sh`, `#if (__ENABLE_<NAME>__)`). Support of the
    selected CPU is decided by the driver `Makefile`: an enabled driver whose
    `Makefile` adds no source for `$(TARGET)` stops the build with "module(s)
    not supported" (kernel `Makefile`, `UNSUPPORTED_MODULES`), so names of
    per-arch subdirectories do not matter (no placeholder directories).
  - Drivers are character devices (`S_IFCHR`) by default. A driver of a
    medium that can hold a file system (random read and overwrite in place)
    is a block device: it defines `_<NAME>_BLOCK_DEVICE` in `<name>_ioctl.h`
    (read by `src/drivers/adddriver.sh`; optional value: the first minor number
    of block device, lower ones are character devices, e.g. `usbh`) and reports `st_blksize` in
    `API_MOD_STAT` (stacked drivers such as `part` and `loop` report 1, the
    underlying device handles alignment). File systems get the type with
    `fs_dev_type(dev)`.
  - `crypt` (LUKS1 of Linux cryptsetup, `src/drivers/crypt`): stacked block
    device with `st_blksize` 512 (sector is the unit of encryption, the
    block layer splits other requests); data are read to the buffer of the
    caller and decrypted in place, writes are encrypted in the write buffer
    (`wrbuf`, cache line aligned, DMA capable). Internal interfaces in
    `crypt.h`: sector cipher of dm-crypt (`cipher.c`), header and key slots
    (`luks1.c`); AES, hashes and PBKDF2 of the CRYPTO driver interface (the
    CRYPT build requires CRYPTO). Driver instances are listed (static list): device of an
    open volume is not formatted or opened by other instance. Program
    `cryptsetup` of the workspace, tests `sim-env/tests/crypt.lua` and
    `tools/luks1.py` (host check by libcryptsetup).
  - `crypto` (`src/drivers/crypto`): `/dev/crypto` of applications with the
    API of Linux cryptodev (`crypto_ioctl.h`, libc `<crypto/cryptodev.h>`:
    sessions of AES ECB/CBC/CTR/GCM, SHA-1/SHA-256 and HMAC, owner process
    of session, sessions of ended processes released by
    `drv_process_exists()`) and interface of kernel drivers
    `_CRYPTO_DDI_*` (`crypto_ddi.h`, exported as optional ksymtab
    symbols): AES modes incl. XTS of data units, GCM, hash/HMAC (one part:
    hardware; multi-part: software), PBKDF2. Software implementation
    (`sw_aes.c`, `sw_hash.c`, `ddi.c`), hardware by `<arch>/crypto_lld.c`
    (`_CRYPTO_LLD__*` of `crypto_int.h`; `stm32fx` for CRYP/HASH of F4/F7/H7
    found by `CRYP`/`HASH` of the device header, `noarch` stub). Hardware
    rules: each function is compared with software at the first use
    (failed function is not used, `printk`), busy hardware (mutex taken
    without waiting) means software, a hardware error means software unless
    the operation is in place (`EIO`); GCM by hardware only for IV of 12
    bytes and whole blocks, CTR hardware counter is 32-bit (DDI splits).
    Program `cryptotest` of the workspace (known answers, `-b` speed).
  - `part` reads GPT (CRC checked, backup GPT when primary is damaged and the
    protective MBR is valid, primary GPT header checked also when protective
    MBR is damaged) or MBR (`IOCTL_STORAGE__READ_PARTITION_TABLE`). Device
    without partition table (also FAT/exFAT/NTFS boot sector): partition 1 is
    the whole device; MBR without partitions, damaged GPT: no partitions. Disk instance (minor 0,
    config `nodes`) creates partition instances with nodes `<nodes>[p]<n>`
    (minors 1..15) and `<nodes>-<name>` (named GPT partitions, minors 17..31)
    by `drv_instance_init()`, removes nodes of deleted partitions (not opened
    ones) and releases them with the disk. Instances of one major and device
    are updated together. The device is open only when the instance is in use
    (first open to last close), the first open reads geometry again, so the
    medium can be changed between uses. ramfs calls open/close of drivers with
    own mutex locked and transfers need this mutex too: `open()` must not wait
    for a mutex which is locked by transfers.
  - Requests to block devices not aligned to `st_blksize` are split by
    `drvctrl.c` (read-modify-write), so block drivers get only aligned
    requests. Data buffer requirements (e.g. DMA) are declared in
    `API_MOD_STAT` (`st_rdbufalign`, `st_wrbufalign`, `st_bufdma`,
    `st_bufregions`); buffers that do not meet them are replaced by bounce
    buffers. Block drivers must not check alignment or copy data to own
    buffers.
  - Memory alignment is selected by the allocating code: `sys_malloc()` /
    `sys_zalloc()` use default heap alignment (`_HEAP_ALIGN_`),
    `sys_malloc2()` / `sys_zalloc2()` take `align` after size (drivers:
    `size, align, prefreg, required, mask, mem`; file systems: `size, align,
    prefreg, mem`; 0 is default alignment). The heap places aligned blocks
    natively and rounds their size up to the alignment, so a block aligned to
    `_CPUCTL_CACHE_ALIGN` does not share D-cache lines with other blocks (DMA
    buffers). Memory is always released by `sys_free()`. Buffers inside
    structures use `alignas(_CPUCTL_CACHE_ALIGN)` (FatFs: `FF_BUF_ALIGN`) and
    the structure is allocated with the same alignment. Do not over-allocate
    and move pointers manually. `drvctrl.c` also handles
    `IOCTL_STORAGE__STATS_*` / `IOCTL_STORAGE__GET_STATS` (I/O statistics,
    `iostat` program). The HOSTDISK driver (simulator) can emulate these
    constraints (`block_size`, `buffer_align` configuration string).
  - A new file system needs `src/fs/<name>/` with a `Makefile` and flags in
    `config/filesystems/`.
  - Use `tools/adddriver.sh` / `tools/addfilesystem.sh` or copy `drivers/zero`
    / `fs/ramfs`.
- **Appset mode** (`__OS_APPSET_MODE__` of `config/os/os_flags.h`, read by
  the Makefile with `sed`, os_flags.h has no make assignments): 0 separate
  appset partition (default, everything below), 1 appset linked with the
  kernel, 2 single application (mini). In modes 1 and 2 the kernel is linked
  with the relocatable appset object(s) `APPSET_OBJ` built by the workspace
  (`tools/appset`, `APPSET_MODE`) and the build fails without `APPSET_OBJ` and
  `APPSET_SYSCALLS` (`kernel/tools/tests.sh` builds mode 0): syscall entry
  `_dnx_syscall` (no vector 255, `vectors[_KVECTOR_TABLE_SIZE]` has its natural
  size unless drvset is enabled), program table `_program_table_desc` linked,
  data/bss of the appset are kernel sections (`_appset_*` symbols 0), the
  dispatcher `syscall_call()` handles only syscalls listed in `APPSET_SYSCALLS`
  (files with numbers used by the appset; libc of the workspace leaves
  references `__dnx_sc_<n>` in calling functions, the workspace reads them from
  relocations of sections kept by `--gc-sections`, others return `ENOSYS`),
  `_vsnprintf()`/`_vscnprintf()`/`_vsscanf()` call `_libc_vformat()`/
  `_libc_vsscanf()` of libc (one copy of the code). The syscall enum and the
  full `syscalltab[]` stay the source of `tools/mksyscalltab.py` (enum
  `syscall_t`, `[SYSCALL_X] = syscall_x` lines). Mode 2 also: `find_program()`
  returns the only program for any name except `kworker` and argv is
  `{program name}` (no argument parser), `SYSCALL_PROCESSCREATE` returns
  `ENOENT`, `_process_exit()` of the program (return from main, `exit()`,
  `abort()`) calls `_vfs_sync()` and restarts the system, kernel panic always
  restarts (no crash handler task, report stays in `.noinit`).
- In mode 0 programs are not linked with the kernel. The kernel finds them by name in
  the main appset table at `__PROJ_APPSET_TABLE_ADDRESS__`. Other appsets are
  mounted by `src/fs/appsetfs` (kernel part like procfs, not compiled with
  `__DNX_MODULE__`): source is a `MEMBLOCK` device (table address and region
  size by `IOCTL_MEMBLOCK__GET_CONFIGURATION`, image executed in place) or
  empty (main appset). Mount attaches the table to the kernel
  (`_process_appset_attach()`: data/bss initialized, `EBUSY` when attached),
  unmount detaches it (`_process_appset_detach()`: `EBUSY` while a process,
  also a zombie, uses its program). A command in path form opens the file and
  gets the program by `IOCTL_VFS__GET_PROGRAM` (regular executable file, entry
  of a known table; the file stays open until the process is created), then
  shebang is analyzed; a name not found in the main appset is searched in the
  directories of `__OS_PROGRAM_PATH__` (`:` separated, empty: no search;
  programs read it by `confstr(_CS_PATH)`, `SYSCALL_CONFSTR`, e.g. `dsh`
  completes program names from these directories). Both
  are built only with `__ENABLE_APPSETFS__`. `statfs` size is the partition
  size (memblock `block_size`, `__PROJ_APPSET_TABLE_SIZE__` [B] of the kernel
  configuration for the main appset, 0: unknown), used space is the image size
  (initial values of `.data` end the image, workspace
  `tools/appset/memory_layout.ld`). Programs of the main appset are
  listed by `appsetfs` mounted with empty source (`/bin` by `initd` and
  `siminit`); procfs has no program directory.
- Descriptors (`_process_descriptor_allocate/get_resource/free`): bits 0..14
  index in the descriptor table (16 slots per chain node), bit 15 shared
  descriptor (`O_SHARED`, global table), bits 16..30 tag: PID tag of the
  process (descriptor of other process: `EBADF`) or generation of the shared
  slot (descriptor of closed shared object: `EBADF`); 0, 1, 2 (stdio) are
  accepted without tag. `_process_descriptor_get_resource()` takes the
  expected object type (`RES_TYPE_UNKNOWN`: any), wrong type gives `EBADF`
  without kernel messages (like Linux); `close()` of incorrect descriptor
  returns `EBADF` silently.
- Optional functions of `config/os/os_flags.h` (`__OS_ENABLE_*__`) are kept
  only where they save flash without breaking the base system: `mkdir()`,
  `remove()`, `getcwd()` and `mknod()` are always present (initd, device
  nodes of drivers and dsh need them). `__OS_ENABLE_MKFIFO__` is needed by
  dsh pipelines and UDS socket files, `__OS_ENABLE_FSTAT__` by `stat()`
  users, `__OS_ENABLE_SHARED_MEMORY__` by netmgr. Before adding a flag,
  measure the kernel with and without it (clean build, the Makefile does not
  track headers).
- Users and file permissions (`__OS_ENABLE_PERMISSIONS__`, requires
  `__OS_ENABLE_CHMOD__`, `__OS_ENABLE_CHOWN__`, `__OS_ENABLE_FSTAT__`; off:
  no code, every task is root): credentials `uid`/`gid` are per thread
  (`task_data_t`), umask per process (`_PROCESS_DEFAULT_UMASK` 022).
  Threads and processes inherit credentials of the creator; a process is
  started as other user only by root (`_process_attr_t.set_credentials`,
  libc `process_create_as()`). A task that is not a process thread is root.
  Each thread has effective IDs (`uid`/`gid`, access checks) and real IDs
  (`ruid`/`rgid`, user that started the process); they differ only in
  programs with `_PROGRAM_FLAG_PRIVILEGED` (`_program_entry_t.flags`, libc
  `PROGRAM_PARAMS_FLAGS()`, e.g. `sudo`): such a program gets effective IDs
  0 and real IDs of the creator. Functions: `_process_get_credentials`
  (effective, `SYSCALL_GETEUID/GETEGID`), `_process_get_real_credentials`
  (`SYSCALL_GETUID/GETGID`), `_process_set_credentials`
  (`SYSCALL_SETUID/SETGID` with scope argument: all threads of the process
  (POSIX `setuid()`) or the calling thread (`thread_setuid()`); root sets real
  and effective IDs, others set effective ID to own real or effective ID),
  `_process_umask`
  (`SYSCALL_UMASK`), `_process_get_owner` (real user ID of main thread, used
  by kill). The program table magic is `ASV4` (entry with `flags`,
  `stack_percent` and `stack_offset`: change of stack size of all threads of
  the program, `get_stack_size()` in `process.c`); appsets
  built for older kernels are rejected. Checks are done only in syscalls
  (`src/kernel/syscall.c`) by `_vfs_access()` / `_vfs_access_parent()`
  (`fs/vfs.h`): owner/group/other bits, root (uid 0) passes all, `dev://`
  paths are denied for non-root, `x` bits of directories on the path are not
  checked. open: read/write by flags, `O_TRUNC` needs write, a new file needs
  write in parent; `O_DIRECTORY` needs read; mkdir/mkfifo/remove/rename need
  write in parent(s); chmod only owner; kill only own processes. Root-only
  syscalls (`syscall_is_root_only()`): mount, umount, mknod, chown,
  settimeofday, driver init/release, network add/remove/up/down, set host
  name, restart/shutdown, syslog clear, reboot to address, low power mode.
  VFS sets owner (creator) and mode (`& ~umask`) of new files, directories
  and FIFOs by chmod/chown of the file system (`set_new_object_owner()`).
  Files of ramfs device nodes have mode 0600. fatfs has no owner on disk:
  mount options `uid=`, `gid=`, `umask=` (default 022), `fmask=`, `dmask=`
  (like Linux vfat). romfs reads mode, uid and gid of files from
  the FPKG image (descriptor flags `FLAG_MODE` with mode in bits 16..24,
  entry `reserved` word uid | gid << 16, container header `FLAG_DIR_MODE`
  with mode of directories; directories are owned by root; images without
  the flags: 0444, option `exec` adds owner execute), written by
  `tools/mkfpkg.py -u -g -m -d -p`. Files not added to the image: `-x`
  (patterns, `!pattern` adds again, the last matching pattern decides;
  `!pattern` without files is an error). romfs takes the size of the image from
  the FPKG header (u32 at offset 64), so the device can be the whole
  partition (e.g. MEMBLOCK of partition size, rest erased); `statfs` gives
  the partition size and free space after the image, a device without image
  gives `EILSEQ`. Compressed files (`mkfpkg.py -c [-b <block size>]`,
  `__ROMFS_CFG_COMPRESSION__`): descriptor flag `FLAG_FILE_COMPRESSED` (bit 2),
  `file_size` is the uncompressed size, content (CRC32, encryption) is a table
  of `u32` block offsets followed by blocks (raw when not smaller, otherwise
  FastLZ level 2); container header `FLAG_COMPRESSED` (bit 3) with block size
  2^(bits 8..11) (512 B..32 KiB). Each mounted image with compressed files has
  one block buffer (block size + block size/32 + 16 B), compressed data is
  decoded in place (`mkfpkg.py` stores a block raw when it cannot be decoded
  so). Without the option such image is not mounted (`ENOTSUP`). Images
  without compressed files are the same as before. Decoder: `fastlz2.c` (MIT,
  rewritten FastLZ decoder, own `LICENSE.spdx`), the same in the workspace
  `fpkg` library. Identical files (`mkfpkg.py -l`): descriptor flag
  `FLAG_FILE_LINK` (bit 3), content is `u32` address of the descriptor of the
  first identical file (earlier in the image, not a link, the same
  `file_size`); name, mode, UID and GID are of the link, `file_crc32` covers
  the address; resolved by `resolve_link()` at open and in `validate`. Always
  supported (no option), the same in `fpkg`. File systems without modes (procfs,
  appsetfs) are readable by everybody.

## Compatibility with the workspace (important)

The kernel and the application set are separate images built from separate
repositories, so the interface between them must stay consistent:

- **Syscall numbers**: the enum in `src/kernel/syscall.c` must match
  `packages/dnx/libs/libc/source/syscall.h` (`_LIBC_SYS_*`) in the workspace. Add new
  syscalls at the end of both lists and update both sides together. Never
  reorder or remove entries without being asked.
- **ioctl headers** (`<driver>_ioctl.h`, `drivers/ioctl_macros.h`,
  `src/include/drivers/class/`, `gpio_flags.h`) are exported to `build/ioctl/`
  and used by user-space programs. Changing request numbers or structures
  breaks existing programs. `src/include/drivers/class/` holds only the public
  API of driver classes (requests and types); code shared by drivers of a class
  goes to `src/drivers/class/<class>/` (not exported, e.g. configuration string
  keys of ETHIF), code of one driver stays in its directory (e.g. MBR of PART).
- **Appset table format** (`_program_table_desc_t`, magic value in
  `process.c`) is shared with the appset build. In appset modes 1 and 2 the
  numbering of syscalls is also used by `tools/mksyscalltab.py` (libc refers
  to syscalls by number) and `_libc_vformat()`/`_libc_vsscanf()` of libc are
  called by the kernel (`src/lib/vsnprintf.c`, `vsscanf.c`). In the POSIX simulator the
  main table is `_program_table_desc` and the workspace may link more appsets
  (`SIM_APPSETS`): `siminit` mounts them by `appsetfs` (memblock device of
  each table, references in the `dnx_appset_tables` section of the appsets).
- **Board API of the POSIX simulator** (`src/cpu/posix/host/board.c`, Lua
  functions `gpio`, `i2c`, `spi`, `uart`, `panel`, `host`) is used by board
  scripts and device models in the workspace `sim-env` (described in
  `sim-env/README.md`); keep it backward compatible. UARTs not selected by
  `--uart` can be attached by board scripts (`uart.attach("UART:<n>", dev)`).
  Buses and UARTs are named as in `driver_init()`: `"<driver>:<major>"`
  (`"I2C:0"`, `"SPI:1"`, `"UART:2"` is `/dev/ttyS2`).
  `host.c` passes UART calls of ports attached by board to
  `_host_board_uart_*()`. Ethernet models (`eth.attach()`) make `/dev/eth`
  available without `--tap`; `host.c` connects the system, the TAP interface
  and models as a hub (`_host_board_eth_attached/input/output()`).
- **TTY raw mode** (`IOCTL_TTY__RAW_MODE_ON/OFF`) is used by the workspace
  `libtui` library (nano, mc, dialog). In raw mode input bytes go directly to
  the reader and output bypasses the screen buffer; `dsh` switches the
  terminal back to line mode before each prompt.
- **Stack sizes**: `_STACK_SIZE_*` (`sysapi.h`), `_thread_attr_t::stack_size`
  and `stack_size` of the program entry are in bytes of the thread code only
  (the same values as `STACK_SIZE_*` of the workspace libc). The kernel adds
  its parts in one place each: `_task_create()` (`_task_stack_depth()`,
  `kwrapper.c`) converts bytes to levels (at least
  `__OS_TASK_MIN_STACK_DEPTH__`) and adds `_CPUCTL_CONTEXT_STACK_DEPTH` for every
  task; `get_stack_size()` (`process.c`) adds `__OS_IO_STACK_DEPTH__` for
  threads of processes (programs, kworker: drivers and network). Process and
  thread statistics report whole stacks in bytes (`u32_t`). lwIP thread stack
  sizes (`__NETWORK_*_THREAD_STACKSIZE__`) are bytes too.
- **Main stack (MSP)**: `__main_stack_size` in `src/cpu/<arch>/ld/common.ld`
  (1536 B) is used by `main()` until the scheduler is started and then only by
  interrupts (threads use PSP); it is never given to the heap. On `rp20xx` and
  `rp23xx` core 0 uses this stack and core 1 has its own (`__core1_stack_size`).
- **Context of threads**: `_CPUCTL_CONTEXT_STACK_DEPTH` (`src/cpu/<arch>/cpuctl.h`)
  is the space for the context of the interrupted thread, saved on the stack of
  the thread (exception frame and registers saved by PendSV). It depends only
  on the CPU core and the FreeRTOS port, so it is not a configuration flag:
  24 levels without FPU, 32 on `rp20xx` (hardware divider), 64 with FPU.
- **Thread and process lifetime**: a finished thread that is not detached
  stays a zombie (thread ID reserved) until `thread_join` releases it, kernel
  (kworker) threads are always detached. `process_kill` does not remove the
  zombie of a killed process, the parent must wait for it (exit status
  `_PROCESS_STATUS_KILLED`, 137, the same as `PROCESS_STATUS_KILLED` in libc);
  kill of a finished process that was not waited for yet succeeds and keeps
  its status. Tasks of finished joinable threads and processes are destroyed
  by `thread_join`/`process_wait` (memory is released immediately, a task that
  deletes itself is released only by the idle task). Stress tests of this
  behavior are in the workspace `perf` program (`perf -s`).
- **Process attributes** (`_process_attr_t` in `src/include/lib/sys/types.h`)
  match `_syscall_process_attr_t` of the workspace libc (`concurrent.c`):
  `at_init` (creates stdio streams in the new process) and `at_exit` (called
  in `process_code()` at return from `main()`, flushes libc stream buffers;
  `exit()` flushes them in libc before the syscall). Change both sides
  together.
- **Pipes and FIFOs** (`src/fs/pipe.c`): a non-permanent pipe closed by
  `IOCTL_PIPE__CLOSE` (dsh, when the writer of a pipeline finishes) returns
  remaining data and then EOF (read of 0 bytes) to every reader. A reader
  blocked on an empty pipe is woken by a byte added at close; such bytes stay
  in the queue (counted by `eof_marks`, only peeked), are never returned as
  data and are not counted in the pipe length. `IOCTL_PIPE__CLEAR` removes
  them.
- **Command line parsing** (`argument_parse()`/`argtab_create()` in
  `process.c`) follows shell quoting rules and is relied on by `dsh`,
  `system()`, Lua `io.popen()` and configtool's dialog calls. `argc` is
  limited to 65535 arguments.
- When a change requires a matching change in the workspace (libc, programs,
  configuration), point it out to the user. This repository cannot be
  verified alone.

## Working rules for agents

- Keep changes minimal and focused. Do not refactor or reformat unrelated
  code.
- Never modify `build/`, generated files or third-party sources unless the
  task explicitly requires it. Third-party forks such as FatFs (`src/fs/fatfs/ffs`)
  and lwext4 (`src/fs/ext4fs/lwext4`) carry local patches, so read them before
  editing.
- Do not change memory layout defaults (`custom_linker_script.*`, appset or
  romfs addresses) without being asked.
- After changes, build the kernel if the toolchain is available and report the
  result. Prefer building from the workspace with the affected configuration.
  For changes in architecture-specific code, check the matching BSP in
  `tools/test_bsp/`. If you cannot build, state it explicitly.
- Do not run `make config`, flashing or other interactive or hardware targets
  unless the user asks.
