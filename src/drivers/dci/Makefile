# Makefile for GNU make
HDRLOC_ARCH += drivers/dci

ifeq ($(__ENABLE_DCI__), _YES_)
   ifeq ($(TARGET), $(filter $(TARGET), stm32f4 stm32f7 stm32h7))
      CSRC_ARCH   += drivers/dci/stm32fx/dci.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), posix)
      CSRC_ARCH   += drivers/dci/$(TARGET)/dci.c
      CXXSRC_ARCH +=
   else
      UNSUPPORTED_MODULES += DCI
   endif
endif
