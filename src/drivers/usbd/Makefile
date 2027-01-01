# Makefile for GNU make
HDRLOC_NOARCH += drivers/usbd

# USB stack: src/usb/Makefile
ifeq ($(__ENABLE_USBD__), _YES_)
   ifeq ($(TARGET), $(filter $(TARGET), stm32f4 stm32f7 stm32h7))
      USBD_LLD   = drivers/usbd/stm32fx/usbd_lld_otg.c
   else ifeq ($(TARGET), stm32f1)
      # F102/F103: USB FS (fsdev), F105/F107: OTG FS (dwc2), selected in sources by CPU family
      USBD_LLD   = drivers/usbd/stm32fx/usbd_lld_fs.c
      USBD_LLD  += drivers/usbd/stm32fx/usbd_lld_otg.c
   else ifneq ($(filter $(TARGET), rp20xx rp23xx),)
      USBD_LLD   = drivers/usbd/rp2xxx/usbd_lld.c
   else ifeq ($(TARGET), posix)
      USBD_LLD   = drivers/usbd/posix/usbd_lld.c
   endif

   ifneq ($(USBD_LLD),)
      CSRC_ARCH   += $(USBD_LLD)
      CSRC_NOARCH += drivers/usbd/usbd.c
   else
      UNSUPPORTED_MODULES += USBD
   endif
endif
