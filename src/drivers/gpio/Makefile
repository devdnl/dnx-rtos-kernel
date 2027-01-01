# Makefile for GNU make
HDRLOC_ARCH += drivers/gpio

ifeq ($(__ENABLE_GPIO__), _YES_)
   ifneq ($(filter $(TARGET), rp20xx rp23xx),)
      CSRC_ARCH   += drivers/gpio/rp2xxx/gpio.c
   else
      CSRC_ARCH   += drivers/gpio/$(TARGET)/gpio.c
   endif
   CXXSRC_ARCH += 
endif
