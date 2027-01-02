# dnx RTOS

## Overview
The dnx RTOS is a general purpose operating system based on the FreeRTOS
kernel. The dnx layer is modeled on well-known Unix architecture. A destination
of the system are small microcontrollers supported by the FreeRTOS kernel,
especially 32-bit. The system is easy scalable to the user's needs, the user
can write own drivers, virtual devices, programs and so on. The program layer
is mostly compatible with the C standard. You can say that the dnx RTOS is a
FreeRTOS kernel distribution.

This repository contains only the operating system (kernel). Programs and
libraries are not part of the kernel – they are built as a separate image
called "application set" (appset). The appset, common libraries, board support
packages, configuration and build tools can be found in the
[dnx-rtos-workspace](https://github.com/devdnl/dnx-rtos-workspace) repository,
where this repository is included as the `kernel` git submodule. The workspace is
the recommended way to use the kernel.

## The minimal hardware requirements
There are minimal hardware requirements that allows to start system but with
very minimalistic software base:

- 64 KiB Flash memory,
- 20 KiB RAM memory.

The hardware requirements depends on the user's configuration.

## The system features
- Unix-like architecture: devices are visible as files in `/dev`, file systems
  are mounted in a single directory tree (VFS layer), pipes, FIFOs and standard
  streams,
- processes and threads; possibility to run many copies of the same program,
- simple porting of PC programs for the dnx (due to the C standard compatibility),
- programs are stored in separate application set image(s) linked independently
  of the kernel; the kernel finds programs through the appset table; for small
  devices the appset can be linked with the kernel to one image, also as a
  single application (option *Appset mode*, `__OS_APPSET_MODE__`),
- the first process (`__OS_INIT_PROG__`, `initd` by default) is started by the
  kernel and is responsible for initializing drivers, mounting file systems and
  starting user programs; it can be the service manager `initsys` of the
  workspace,
- simple drivers layer; drivers are initialized and released at runtime,
- drivers and file systems can be built and flashed separately from the kernel
  (drvset partition, `__OS_ENABLE_DRVSET__`),
- optional users and file permissions (owner, group and mode of files, user of
  processes, `__OS_ENABLE_PERMISSIONS__`),
- interrupts are not masked by the system (the RTOS feature),
- dynamic memory allocation with simple garbage collector for programs (memory,
  files and other resources are released when a program exits),
- heap and process consistency check; a crashed program is killed instead of
  rebooting the entire system, kernel panic report is kept over
  reset,
- stack overflow detection by hardware (MPU of STM32F3/F4/F7/H7, stack limit
  registers of RP2350),
- optional shared memory,
- system log (`dmesg`),
- CPU load measurement and optional interrupt statistics (`/proc/interrupts`),
- multi-core support (SMP, RP2040, RP2350),
- POSIX simulator: the system is started on PC as a Linux program (drivers of
  the `posix` architecture, models of hardware connected to the
  microcontroller),
- supports many CPU architectures (the FreeRTOS feature),
- modular design, everything is configurable by text-mode configuration tool.

## Supported architectures
| Architecture | Core                       | Example microcontrollers               |
|--------------|----------------------------|----------------------------------------|
| `stm32f1`    | Cortex-M3                  | STM32F103, STM32F107                   |
| `stm32f3`    | Cortex-M4F                 | STM32F303                              |
| `stm32f4`    | Cortex-M4F                 | STM32F429                              |
| `stm32f7`    | Cortex-M7                  | STM32F746, STM32F756                   |
| `stm32h7`    | Cortex-M7                  | STM32H747, STM32H753                   |
| `rp20xx`     | Cortex-M0+ (dual)          | RP2040 (Raspberry Pi Pico)             |
| `rp23xx`     | Cortex-M33 (dual)          | RP2350A, RP2354A (Raspberry Pi Pico 2) |
| `posix`      | x86 (32-bit Linux program) | none, simulator on PC                  |

## Drivers
Architecture independent (`noarch`) drivers are available on every platform.
Drivers are configured by structures (`IOCTL_<DRIVER>__CONFIGURE`) or by
configuration strings (`modprobe -c <node> key=value,key=value`): keys, values
and behavior of omitted keys of each driver are described in section
"Configuration string" of `src/drivers/<driver>/<driver>_ioctl.h`, the common
syntax in `IOCTL_DEVICE__CONFIGURE_STR` (`src/include/drivers/class/device/ioctl.h`).

| Driver   | Description                          | Architectures |
|----------|--------------------------------------|---------------|
| ADC      | analog-digital converter             | stm32f1, stm32f3, stm32f4, stm32f7, stm32h7, rp20xx, rp23xx, posix |
| AFM      | alternative function manager         | stm32f1, stm32f4, stm32f7, stm32h7 |
| CAN      | CAN bus                              | stm32f1, stm32f3, stm32f4, stm32f7, stm32h7 |
| CLK      | clock configuration                  | all except posix |
| CRC      | CRC calculation unit                 | stm32f1, stm32f4, stm32f7, stm32h7, posix |
| DCI      | digital camera interface             | stm32f4, stm32f7, stm32h7, posix |
| DMA      | direct memory access                 | stm32f1, stm32f3, stm32f4, stm32f7, stm32h7 |
| EMI      | external memory interface (SDRAM)    | stm32f4, stm32f7, stm32h7 |
| ETH      | Ethernet MAC                         | stm32f1, stm32f4, stm32f7, stm32h7, posix |
| GPIO     | general purpose I/O                  | all |
| HOSTDISK | file of the host as block device     | posix |
| HOSTNET  | hardware sockets emulated by the host | posix |
| I2C      | I2C bus                              | stm32f1, stm32f3, stm32f4, stm32f7, stm32h7, rp20xx, rp23xx, posix |
| IRQ      | external interrupts                  | stm32f1, stm32f3, stm32f4, stm32f7, stm32h7, posix |
| LTDC     | LCD-TFT display controller           | stm32f7, stm32h7, posix |
| NVM      | internal flash memory                | stm32f1, stm32f4, stm32f7, stm32h7 |
| PWM      | pulse width modulation               | stm32f1, stm32f3, stm32f4, stm32f7, stm32h7, posix |
| QSPI     | Quad-SPI flash memory                | stm32f4, stm32f7, stm32h7 |
| RTC      | real time clock                      | stm32f1, stm32f4, stm32f7, stm32h7, posix |
| SDMMC    | SD card interface (SDIO)             | stm32f4, stm32f7, stm32h7, posix |
| SND      | sound interface (SAI)                | stm32f4 |
| SPI      | SPI bus                              | stm32f1, stm32f4, stm32f7, stm32h7, rp20xx, rp23xx, posix |
| TIMENC   | timer based encoder                  | stm32f7 |
| UART     | serial port                          | all |
| URANDOM  | random number generator (ChaCha20, hardware entropy source if available) | all |
| USBD     | USB device: serial port (CDC ACM), HID, disks (mass storage) | stm32f1, stm32f4, stm32f7, stm32h7, rp20xx, rp23xx, posix |
| USBH     | USB host: disks, serial, HID         | stm32f1 (F105, F107), stm32f4, stm32f7, stm32h7, rp20xx, rp23xx, posix |
| WDG      | watchdog                             | stm32f1, stm32f4, stm32f7, stm32h7, rp20xx, rp23xx, posix |
| CRYPT    | block device encryption (LUKS1)      | noarch |
| CRYPTO   | /dev/crypto (cryptodev API): AES, SHA, HMAC | noarch; CRYP/HASH of stm32f4, stm32f7, stm32h7 |
| DHT11    | DHT11 humidity/temperature sensor    | noarch |
| ENC28J60 | SPI Ethernet controller              | noarch |
| FBRIDGE  | file bridge                          | noarch |
| I2CEE    | I2C EEPROM                           | noarch |
| LOOP     | loop device                          | noarch |
| MAX310X  | UARTs MAX3107/3108/3109 on SPI, I2C  | noarch |
| MEMBLOCK | memory region as block device        | noarch |
| NORFLASH | serial NOR flash memory (SPI, QSPI)  | noarch |
| ONEWIRE  | 1-Wire bus master on UART, DS2482-100/-800 | noarch |
| PART     | partitions (GPT, MBR) of block device | noarch |
| SDSPI    | SD card over SPI                     | noarch |
| SOFTI2C  | software I2C master on GPIO pins     | noarch |
| SOFTSPI  | software SPI master on GPIO pins     | noarch |
| SPIEE    | SPI EEPROM                           | noarch |
| TTY      | terminal (virtual terminals)         | noarch |
| W5500    | SPI Ethernet (MACRAW, hw sockets)    | noarch |
| ZERO     | zero source, null device             | noarch |

## File systems
- **ramfs** – file system in RAM (usually root file system),
- **procfs** – information about processes and system,
- **romfs** – read-only file system stored in FPKG container (e.g. in flash
  memory, created by `tools/mkfpkg.py`), files can be compressed,
- **fatfs** – FAT12/16/32 and exFAT (based on ChaN FatFs R0.14),
- **ext4fs** – EXT2/3/4 (based on lwext4),
- **eefs** – file system for EEPROM memories,
- **flatfs** – simple, damage resistant file system for flash memories,
- **owfs** – 1-Wire devices as directories with files of their properties
  (temperature sensors DS18B20 and others, EEPROMs DS2431, DS2433/DS24B33,
  DS28EC20; source: 1-Wire bus of ONEWIRE driver, e.g.
  `mount /dev/ow0 owfs /mnt/ow`),
- **appsetfs** – programs of an application set as executable files (source:
  memory region with the appset image or the main appset),
- **hostfs** – directories of the host (POSIX simulator only),
- pipes and FIFOs.

## Network
- **inet** – TCP/IP stack (based on lwIP), or a small stack which uses hardware
  sockets of a network device (`src/net/inethw`, drivers of class
  `drivers/class/sockif.h`, e.g. W5500), selected by
  `__ENABLE_TCPIP_HW_SOCKETS__`; API of programs is the same; WireGuard VPN
  interface (`__ENABLE_WIREGUARD__`, only with lwIP),
- **cannet** – network over CAN bus,
- **sipc** – simple serial protocol for point-to-point communication (very
  limited, not recommended for new projects, it will be removed),
- **uds** – Unix domain sockets: socket bound to path creates socket file
  (ramfs, e.g. `/run`; connect and send need write permission of the file) or
  abstract name (address starts with `'\0'`, no file and permissions), peer
  credentials of connection (`socket_get_peer_credentials()`).

Network is accessed by programs via sockets API.

## The project configuration
The kernel is normally configured and built from the
[dnx-rtos-workspace](https://github.com/devdnl/dnx-rtos-workspace) repository
(`make config-app-kernel`, `make build-app-kernel`), where configuration is
stored outside the kernel directory and passed by the `CONFIG_DIR` variable.

To configure the kernel standalone (configuration in `./config`), type in the
terminal:
```
make config
```
The configuration tool is a text-mode (`dialog` based) application written in
Lua (`tools/configtool-cli`). Configuration is stored in header files in the
`config` directory.

To compile the project, type in the terminal:
```
make
```
or with configuration from other directory:
```
make CONFIG_DIR=<path-to-config>
```
Output files (`dnx.elf`, `dnx.hex`, `dnx.bin`) are placed in the
`build/output` directory. The kernel can be built alone only when the appset is
in a separate partition (appset mode 0), in other modes it is linked with the
appset by the workspace.

Other targets:
- `make clean` – remove build files,
- `make doc` – create Doxygen documentation,
- `make check`, `make quickcheck` – static code analysis by using cppcheck,
- `./tools/tests.sh` – check documentation of driver configuration strings
  (`tools/cfgstr_check.py`) and build the kernel for all test configurations
  (`tools/test_bsp`, also configurations with drvset partition support and
  with the TCP/IP stack on hardware sockets); the current configuration is
  restored afterwards,
- `make help` – list of all targets.

Required tools: GNU make, `arm-none-eabi-` toolchain, Python 3, Lua 5.4 or newer
with LuaFileSystem (`lfs`) and `dialog` (configuration tool). All of them are
included in the Docker image provided by the workspace.

## Adding drivers and file systems
Drivers and file systems are added to the build automatically – each driver is
a directory in `src/drivers` and each file system is a directory in `src/fs`.
Templates of a new driver and a new file system can be created by scripts:
```
./tools/adddriver.sh <driver-name> <architecture> [brief] [author] [email]
./tools/addfilesystem.sh <filesystem-name> [brief] [author] [email]
```

## Version and releases
The version is kept in the `VERSION` file (`MAJOR.MINOR.PATCH`) and is built
into the kernel (`uname`), on branches other than release with the branch
name (e.g. `3.13.0+develop`), the commit hash has suffix `-dirty` when tracked
files are modified.

| Command            | Description |
|--------------------|-------------|
| `make bump-minor`  | increase minor version (`bump-major`, `bump-patch`) and commit `VERSION`, `NOCOMMIT=1`: file only |
| `make tag-release` | create tag `vX.Y.Z` of the current commit |

Branches: `feature/*` are merged into `develop`, release is prepared on
`release/X.Y` created from `develop` after `make bump-minor` (or
`bump-major`), the released commit is tagged (`make tag-release`), fixes of
the release are made on the release branch (`make bump-patch`, tag).

## Licenses
The kernel is licensed under GNU GPL version 2
(`LICENSES/LicenseRef-dnx-RTOS.txt`), the configuration (`config/`) is MIT,
third party components keep their licenses. Each component is described by a
`LICENSE.spdx` file (SPDX fields, e.g. `src/net/inet/lwip/LICENSE.spdx`), texts
of licenses are in `LICENSES/`. The build creates the list of components of
linked sources (`tools/licenses.py`):
`build/output/dnx.spdx` (SBOM, SPDX 2.3), `build/output/dnx-licenses.txt.gz`
(notices and license texts) and `build/output/dnx.files` (sources, used by the
workspace for licenses of the whole firmware).

## Folder structure
- `build`  - the project's binaries (created after compilation)
- `config` - the project's default configuration
- `doc`    - documentation (coding style, Doxygen configuration)
- `LICENSES` - texts of licenses (kernel: `LicenseRef-dnx-RTOS.txt`)
- `src`    - the project's sources:
  - `config`  - configuration headers used by sources,
  - `cpu`     - CPU ports (startup, CPU control, CMSIS, host part of the POSIX
    simulator),
  - `drivers` - drivers,
  - `drvset`  - parts of the drvset partition (drivers built separately from the
    kernel), not compiled into the kernel,
  - `fs`      - file systems and VFS,
  - `include` - kernel headers,
  - `init`    - kernel entry point,
  - `kernel`  - FreeRTOS kernel, dnx ports, process management, syscalls,
    kernel panic, kworker,
  - `lib`     - kernel internal libraries,
  - `mm`      - memory management (heap, shared memory),
  - `net`     - network layer (inet, inethw, cannet, sipc, uds),
  - `usb`     - USB library used by the USBD and USBH drivers (TinyUSB)
- `tools`  - the project's tools (configuration tool, driver and file system
  templates, FPKG image builder, test BSPs, etc.)

## License
The dnx RTOS kernel is distributed under the GNU General Public License
version 2. The license does not cover programs that use the kernel by system
calls (appsets linked separately from the kernel), and drivers and file
systems of the drvset partition may be distributed under terms of your choice
(dnx RTOS drvset exception), so proprietary programs and drivers can be used
with the kernel. See `LICENSES/LicenseRef-dnx-RTOS.txt` for details. Third
party software (FreeRTOS, lwIP, FatFs, lwext4, TinyUSB, CMSIS, etc.) is
licensed separately.
