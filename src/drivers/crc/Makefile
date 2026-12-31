# Makefile for GNU make
HDRLOC_ARCH += drivers/crc

ifeq ($(__ENABLE_CRC__), _YES_)
	ifeq ($(TARGET), stm32f1)
      CSRC_ARCH   += drivers/crc/stm32fx/crc.c
      CXXSRC_ARCH +=
	else ifeq ($(TARGET), stm32f4)
      CSRC_ARCH   += drivers/crc/stm32fx/crc.c
      CXXSRC_ARCH +=
	else ifeq ($(TARGET), stm32f7)
      CSRC_ARCH   += drivers/crc/stm32fx/crc.c
      CXXSRC_ARCH +=
	else ifeq ($(TARGET), stm32h7)
      CSRC_ARCH   += drivers/crc/stm32fx/crc.c
      CXXSRC_ARCH +=
	else ifeq ($(TARGET), posix)
      CSRC_ARCH   += drivers/crc/posix/crc.c
      CXXSRC_ARCH +=
	else
      UNSUPPORTED_MODULES += CRC
	endif
endif
