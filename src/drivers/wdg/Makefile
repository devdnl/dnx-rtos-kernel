# Makefile for GNU make
HDRLOC_ARCH += drivers/wdg

ifeq ($(__ENABLE_WDG__), _YES_)
   ifeq ($(TARGET), stm32f1)
      CSRC_ARCH   += drivers/wdg/stm32fx/wdg.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f4)
      CSRC_ARCH   += drivers/wdg/stm32fx/wdg.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f7)
      CSRC_ARCH   += drivers/wdg/stm32fx/wdg.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32h7)
      CSRC_ARCH   += drivers/wdg/stm32fx/wdg.c
      CXXSRC_ARCH +=
   else ifneq ($(filter $(TARGET), rp20xx rp23xx),)
      CSRC_ARCH   += drivers/wdg/rp2xxx/wdg.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), posix)
      CSRC_ARCH   += drivers/wdg/posix/wdg.c
      CXXSRC_ARCH +=
   else
      UNSUPPORTED_MODULES += WDG
   endif
endif
