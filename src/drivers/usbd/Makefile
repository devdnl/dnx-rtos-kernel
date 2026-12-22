# Makefile for GNU make
HDRLOC_NOARCH += drivers/usbd

ifeq ($(__ENABLE_USBD__), _YES_)
   ifeq ($(TARGET), $(filter $(TARGET), stm32f4 stm32f7 stm32h7))
      USBD_LLD   = drivers/usbd/stm32fx/usbd_lld_otg.c
      USBD_LLD  += drivers/usbd/tinyusb/portable/synopsys/dwc2/dcd_dwc2.c
      USBD_LLD  += drivers/usbd/tinyusb/portable/synopsys/dwc2/dwc2_common.c
   else ifeq ($(TARGET), stm32f1)
      # F102/F103: USB FS (fsdev), F105/F107: OTG FS (dwc2), selected in sources by CPU family
      USBD_LLD   = drivers/usbd/stm32fx/usbd_lld_fs.c
      USBD_LLD  += drivers/usbd/stm32fx/usbd_lld_otg.c
      USBD_LLD  += drivers/usbd/tinyusb/portable/st/stm32_fsdev/dcd_stm32_fsdev.c
      USBD_LLD  += drivers/usbd/tinyusb/portable/st/stm32_fsdev/fsdev_common.c
      USBD_LLD  += drivers/usbd/tinyusb/portable/synopsys/dwc2/dcd_dwc2.c
      USBD_LLD  += drivers/usbd/tinyusb/portable/synopsys/dwc2/dwc2_common.c
      HDRLOC_ARCH += drivers/usbd/stm32fx/compat
   else ifeq ($(TARGET), posix)
      USBD_LLD   = drivers/usbd/posix/usbd_lld.c
   endif

   ifneq ($(USBD_LLD),)
      CSRC_ARCH     += $(USBD_LLD)
      HDRLOC_NOARCH += drivers/usbd/tinyusb
      CSRC_NOARCH   += drivers/usbd/usbd.c
      CSRC_NOARCH   += drivers/usbd/tusb_os.c
      CSRC_NOARCH   += drivers/usbd/tinyusb/tusb.c
      CSRC_NOARCH   += drivers/usbd/tinyusb/common/tusb_fifo.c
      CSRC_NOARCH   += drivers/usbd/tinyusb/device/usbd.c
      CSRC_NOARCH   += drivers/usbd/tinyusb/class/cdc/cdc_device.c
      CSRC_NOARCH   += drivers/usbd/tinyusb/class/hid/hid_device.c
      CSRC_NOARCH   += drivers/usbd/tinyusb/class/msc/msc_device.c
      CXXSRC_NOARCH +=
   else
      UNSUPPORTED_MODULES += USBD
   endif
endif
