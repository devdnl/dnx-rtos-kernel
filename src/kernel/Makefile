# Makefile for GNU make
CSRC_CORE   += kernel/syscall.c
CSRC_CORE   += kernel/sysapi.c
CSRC_CORE   += kernel/ksymtab.c
CSRC_CORE   += kernel/kirq.c
CSRC_CORE   += kernel/kirqstat.c
CSRC_CORE   += kernel/process.c
CSRC_CORE   += kernel/time.c
CSRC_CORE   += kernel/khooks.c
CSRC_CORE   += kernel/kwrapper.c
CSRC_CORE   += kernel/kworker.c
CSRC_CORE   += kernel/kpanic.c
CSRC_CORE   += kernel/printk.c
CSRC_CORE   += kernel/FreeRTOS/Source/croutine.c
CSRC_CORE   += kernel/FreeRTOS/Source/event_groups.c
CSRC_CORE   += kernel/FreeRTOS/Source/list.c
CSRC_CORE   += kernel/FreeRTOS/Source/queue.c
CSRC_CORE   += kernel/FreeRTOS/Source/tasks.c
CSRC_CORE   += kernel/FreeRTOS/Source/timers.c
CSRC_CORE   += kernel/FreeRTOS/Source/portable/MemMang/heap_dnx.c
HDRLOC_CORE += kernel/FreeRTOS/Source/include
HDRLOC_CORE += kernel/FreeRTOS
HDRLOC_CORE += kernel

ifeq ($(TARGET), stm32f1)
CSRC_ARCH   += kernel/FreeRTOS/Source/portable/GCC/ARM_CM3/port.c
HDRLOC_CORE += kernel/FreeRTOS/Source/portable/GCC/ARM_CM3
endif

ifeq ($(TARGET), stm32f3)
CSRC_ARCH   += kernel/FreeRTOS/Source/portable/GCC/ARM_CM4F/port.c
HDRLOC_CORE += kernel/FreeRTOS/Source/portable/GCC/ARM_CM4F
endif

ifeq ($(TARGET), stm32f4)
CSRC_ARCH   += kernel/FreeRTOS/Source/portable/GCC/ARM_CM4F/port.c
HDRLOC_CORE += kernel/FreeRTOS/Source/portable/GCC/ARM_CM4F
endif

ifeq ($(TARGET), stm32f7)
CSRC_ARCH   += kernel/FreeRTOS/Source/portable/GCC/ARM_CM7/r0p1/port.c
HDRLOC_CORE += kernel/FreeRTOS/Source/portable/GCC/ARM_CM7/r0p1
endif

ifeq ($(TARGET), stm32h7)
CSRC_ARCH   += kernel/FreeRTOS/Source/portable/GCC/ARM_CM7/r0p1/port.c
HDRLOC_CORE += kernel/FreeRTOS/Source/portable/GCC/ARM_CM7/r0p1
endif

ifeq ($(TARGET), posix)
CSRC_HOST   += kernel/dnx-ports/GCC/Posix/port.c
CSRC_HOST   += kernel/dnx-ports/GCC/Posix/utils/wait_for_event.c
HDRLOC_CORE += kernel/dnx-ports/GCC/Posix
HDRLOC_HOST += kernel/dnx-ports/GCC/Posix
HDRLOC_HOST += kernel/FreeRTOS/Source/include
HDRLOC_HOST += kernel/FreeRTOS
endif

ifeq ($(TARGET), rp20xx)
CSRC_ARCH   += kernel/dnx-ports/GCC/RP2040/port.c
CSRC_ARCH   += kernel/dnx-ports/GCC/RP2040/port_helper.c
HDRLOC_CORE += kernel/dnx-ports/GCC/RP2040
endif

ifeq ($(TARGET), rp23xx)
CSRC_ARCH   += kernel/dnx-ports/GCC/RP2350/port.c
CSRC_ARCH   += kernel/dnx-ports/GCC/RP2350/port_helper.c
HDRLOC_CORE += kernel/dnx-ports/GCC/RP2350
endif
