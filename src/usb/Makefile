# Makefile for GNU make
# USB stack (TinyUSB) of USB device (USBD) and USB host (USBH) drivers

ifeq ($(__ENABLE_USBD__), _YES_)
   USB_DEVICE := $(filter $(TARGET), stm32f1 stm32f4 stm32f7 stm32h7 posix)
endif

# stm32f4: library of STMicroelectronics is used (drivers/usbh/stm32f4)
ifeq ($(__ENABLE_USBH__), _YES_)
   USB_HOST := $(filter $(TARGET), stm32h7 posix)
endif

ifneq ($(USB_DEVICE)$(USB_HOST),)
   HDRLOC_NOARCH += usb
   HDRLOC_NOARCH += usb/tinyusb
   CSRC_NOARCH   += usb/tusb_os.c
   CSRC_NOARCH   += usb/tinyusb/tusb.c
   CSRC_NOARCH   += usb/tinyusb/common/tusb_fifo.c

   # OTG peripherals (STM32F1: F105/F107 dwc2, F102/F103 fsdev, selected in sources by CPU family)
   ifneq ($(TARGET), posix)
      CSRC_ARCH += usb/stm32fx/usb_otg.c
      CSRC_ARCH += usb/tinyusb/portable/synopsys/dwc2/dwc2_common.c
   endif

   ifeq ($(TARGET), stm32f1)
      HDRLOC_ARCH += usb/stm32fx/compat
   endif
endif

ifneq ($(USB_DEVICE),)
   CSRC_NOARCH += usb/tinyusb/device/usbd.c
   CSRC_NOARCH += usb/tinyusb/class/cdc/cdc_device.c
   CSRC_NOARCH += usb/tinyusb/class/hid/hid_device.c
   CSRC_NOARCH += usb/tinyusb/class/msc/msc_device.c

   ifneq ($(TARGET), posix)
      CSRC_ARCH += usb/tinyusb/portable/synopsys/dwc2/dcd_dwc2.c
   endif

   ifeq ($(TARGET), stm32f1)
      CSRC_ARCH += usb/tinyusb/portable/st/stm32_fsdev/dcd_stm32_fsdev.c
      CSRC_ARCH += usb/tinyusb/portable/st/stm32_fsdev/fsdev_common.c
   endif
endif

ifneq ($(USB_HOST),)
   CSRC_NOARCH += usb/tinyusb/host/usbh.c
   CSRC_NOARCH += usb/tinyusb/host/hub.c
   CSRC_NOARCH += usb/tinyusb/class/msc/msc_host.c

   ifneq ($(TARGET), posix)
      CSRC_ARCH += usb/tinyusb/portable/synopsys/dwc2/hcd_dwc2.c
   endif
endif
