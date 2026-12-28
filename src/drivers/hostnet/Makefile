# Makefile for GNU make
HDRLOC_ARCH += drivers/hostnet

ifeq ($(__ENABLE_HOSTNET__), _YES_)
   ifeq ($(TARGET), posix)
      CSRC_ARCH   += drivers/hostnet/posix/hostnet.c
      CXXSRC_ARCH +=
   else
      UNSUPPORTED_MODULES += HOSTNET
   endif
endif
