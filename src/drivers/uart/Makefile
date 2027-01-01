# Makefile for GNU make
HDRLOC_ARCH += drivers/uart

ifeq ($(__ENABLE_UART__), _YES_)
   CSRC_ARCH   += drivers/uart/uart.c
   ifeq ($(TARGET), stm32f1)
      CSRC_ARCH   += drivers/uart/stm32fx/uart_lld.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f3)
      CSRC_ARCH   += drivers/uart/stm32fx/uart_lld.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f4)
      CSRC_ARCH   += drivers/uart/stm32fx/uart_lld.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f7)
      CSRC_ARCH   += drivers/uart/stm32fx/uart_lld.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32h7)
      CSRC_ARCH   += drivers/uart/stm32fx/uart_lld.c
      CXXSRC_ARCH +=
   else ifneq ($(filter $(TARGET), rp20xx rp23xx),)
      CSRC_ARCH   += drivers/uart/rp2xxx/uart_lld.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), posix)
      CSRC_ARCH   += drivers/uart/posix/uart_lld.c
      CXXSRC_ARCH +=
   else
      UNSUPPORTED_MODULES += UART
   endif
endif
