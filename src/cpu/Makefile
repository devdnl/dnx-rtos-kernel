# Makefile for GNU make
HDRLOC_CORE += cpu

ifeq ($(TARGET), stm32f1)
ASRC_ARCH   += cpu/stm32f1/cmx_startup.s
CSRC_ARCH   += cpu/stm32f1/cpuctl.c
CSRC_ARCH   += cpu/stm32f1/stm32f10x_vectors.c
CSRC_ARCH   += cpu/stm32f1/lib/misc.c
CSRC_ARCH   += cpu/stm32f1/lib/stm32f10x_rcc.c
HDRLOC_ARCH += cpu/stm32f1
HDRLOC_ARCH += cpu/lib/CMSIS
endif

ifeq ($(TARGET), stm32f3)
ASRC_ARCH   += cpu/stm32f3/cmx_startup.s
CSRC_ARCH   += cpu/stm32f3/cpuctl.c
CSRC_ARCH   += cpu/lib/armv7m/stackguard.c
CSRC_ARCH   += cpu/stm32f3/stm32f3xx_vectors.c
CSRC_ARCH   += cpu/stm32f3/lib/misc.c
CSRC_ARCH   += cpu/stm32f3/lib/stm32f3xx_ll_rcc.c
HDRLOC_ARCH += cpu/stm32f3/stm32f3xx
HDRLOC_ARCH += cpu/stm32f3
HDRLOC_ARCH += cpu/lib/CMSIS
endif

ifeq ($(TARGET), stm32f4)
ASRC_ARCH   += cpu/stm32f4/cmx_startup.s
CSRC_ARCH   += cpu/stm32f4/cpuctl.c
CSRC_ARCH   += cpu/lib/armv7m/stackguard.c
CSRC_ARCH   += cpu/stm32f4/stm32f4xx_vectors.c
CSRC_ARCH   += cpu/stm32f4/lib/misc.c
CSRC_ARCH   += cpu/stm32f4/lib/stm32f4xx_rcc.c
HDRLOC_ARCH += cpu/stm32f4/stm32f4xx
HDRLOC_ARCH += cpu/stm32f4
HDRLOC_ARCH += cpu/lib/CMSIS
endif

ifeq ($(TARGET), stm32f7)
ASRC_ARCH   += cpu/stm32f7/cmx_startup.s
CSRC_ARCH   += cpu/stm32f7/cpuctl.c
CSRC_ARCH   += cpu/lib/armv7m/stackguard.c
CSRC_ARCH   += cpu/stm32f7/stm32f7xx_vectors.c
CSRC_ARCH   += cpu/stm32f7/lib/misc.c
CSRC_ARCH   += cpu/stm32f7/lib/stm32f7xx_ll_rcc.c
HDRLOC_ARCH += cpu/stm32f7/stm32f7xx
HDRLOC_ARCH += cpu/stm32f7
HDRLOC_ARCH += cpu/lib/CMSIS
endif

ifeq ($(TARGET), stm32h7)
ASRC_ARCH   += cpu/stm32h7/cmx_startup.s
CSRC_ARCH   += cpu/stm32h7/cpuctl.c
CSRC_ARCH   += cpu/lib/armv7m/stackguard.c
CSRC_ARCH   += cpu/stm32h7/stm32h7xx_vectors.c
CSRC_ARCH   += cpu/stm32h7/lib/misc.c
CSRC_ARCH   += cpu/stm32h7/lib/stm32h7xx_ll_rcc.c
CSRC_ARCH   += cpu/stm32h7/lib/stm32h7xx_ll_delayblock.c
HDRLOC_ARCH += cpu/stm32h7/stm32h7xx
HDRLOC_ARCH += cpu/stm32h7
HDRLOC_ARCH += cpu/lib/CMSIS
endif

ifeq ($(TARGET), rp20xx)
ASRC_ARCH   += cpu/rp20xx/cm0_startup.s
ifneq ($(__CPU_BOOT2_FILE__), none)
    CSRC_ARCH   += cpu/rp20xx/boot_stage2/build/$(__CPU_BOOT2_FILE__)
endif
CSRC_ARCH   += cpu/rp20xx/cpuctl.c
CSRC_ARCH   += cpu/rp20xx/rp20xx_vectors.c
CSRC_ARCH   += cpu/rp20xx/misc/misc.c
HDRLOC_ARCH += cpu/rp20xx/hardware_regs/include
HDRLOC_ARCH += cpu/rp20xx/hardware_structs/include
HDRLOC_ARCH += cpu/rp20xx/pico_platform/include
HDRLOC_ARCH += cpu/rp20xx
HDRLOC_ARCH += cpu/lib/CMSIS
GENERATOR   += $(SYS_CPU_LOC)/rp20xx/prepare.sh
endif

ifeq ($(TARGET), rp23xx)
ASRC_ARCH   += cpu/rp23xx/cm33_startup.s
CSRC_ARCH   += cpu/rp23xx/image_def.c
CSRC_ARCH   += cpu/rp23xx/cpuctl.c
CSRC_ARCH   += cpu/rp23xx/rp23xx_vectors.c
CSRC_ARCH   += cpu/rp23xx/misc/misc.c
CSRC_ARCH   += cpu/lib/armv8m/stackguard.c
HDRLOC_ARCH += cpu/rp23xx/hardware_regs/include
HDRLOC_ARCH += cpu/rp23xx/hardware_structs/include
HDRLOC_ARCH += cpu/rp23xx
HDRLOC_ARCH += cpu/lib/CMSIS6
endif

ifeq ($(TARGET), posix)
CSRC_ARCH   += cpu/posix/cpuctl.c
CSRC_HOST   += cpu/posix/host/host.c
CSRC_HOST   += cpu/posix/host/hostsock.c
CSRC_HOST   += cpu/posix/host/board.c
CSRC_HOST   += cpu/posix/host/board_gfx.c
CSRC_HOST_LIB += $(foreach f, lapi lauxlib lbaselib lcode lcorolib lctype ldblib ldebug \
                   ldo ldump lfunc lgc linit liolib llex lmathlib \
                   lmem loadlib lobject lopcodes loslib lparser lstate lstring \
                   lstrlib ltable ltablib ltm lundump lutf8lib lvm lzio,cpu/posix/host/lua/$(f).c)
HOST_LIB_FLAGS += -DLUA_USE_POSIX
HDRLOC_ARCH += cpu/posix
HDRLOC_ARCH += cpu/posix/compat
HDRLOC_HOST += cpu/posix/host
endif
