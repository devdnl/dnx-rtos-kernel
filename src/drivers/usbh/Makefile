# Makefile for GNU make
HDRLOC_ARCH += drivers/usbh

ifeq ($(__ENABLE_USBH__), _YES_)
   # USB stack: src/usb/Makefile
   ifneq ($(filter $(TARGET), stm32f1 stm32f4 stm32f7 stm32h7),)
      CSRC_ARCH   += drivers/usbh/stm32fx/usbh_lld_otg.c
      CSRC_NOARCH += drivers/usbh/usbh.c drivers/usbh/usbh_hid.c
   else ifneq ($(filter $(TARGET), rp20xx rp23xx),)
      CSRC_ARCH   += drivers/usbh/rp2xxx/usbh_lld.c
      CSRC_NOARCH += drivers/usbh/usbh.c drivers/usbh/usbh_hid.c
   else ifeq ($(TARGET), posix)
      CSRC_ARCH   += drivers/usbh/posix/usbh_lld.c
      CSRC_NOARCH += drivers/usbh/usbh.c drivers/usbh/usbh_hid.c
   else
      UNSUPPORTED_MODULES += USBH
   endif
endif
