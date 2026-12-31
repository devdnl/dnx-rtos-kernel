# Makefile for GNU make
HDRLOC_ARCH += drivers/qspi

ifeq ($(__ENABLE_QSPI__), _YES_)
   ifeq ($(TARGET), $(filter $(TARGET),stm32f4 stm32f7 stm32h7))
      CSRC_ARCH   += drivers/qspi/stm32fx/qspi.c
      CSRC_ARCH   += drivers/qspi/stm32fx/stm32fxxx_hal_qspi.c
      CXXSRC_ARCH +=
   else
      UNSUPPORTED_MODULES += QSPI
   endif
endif
