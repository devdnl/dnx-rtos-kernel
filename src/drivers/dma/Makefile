# Makefile for GNU make
HDRLOC_ARCH += drivers/dma

ifeq ($(__ENABLE_DMA__), _YES_)
    ifeq ($(TARGET), stm32f1)
        CSRC_ARCH   += drivers/dma/drv/STM32F1F3/dma.c
        CXXSRC_ARCH += 
    else ifeq ($(TARGET), stm32f3)
        CSRC_ARCH   += drivers/dma/drv/STM32F1F3/dma.c
        CXXSRC_ARCH += 
    else ifeq ($(TARGET), stm32f4)
        CSRC_ARCH   += drivers/dma/drv/STM32F4F7H7/dma.c
        CXXSRC_ARCH += 
    else ifeq ($(TARGET), stm32f7)
        CSRC_ARCH   += drivers/dma/drv/STM32F4F7H7/dma.c
        CXXSRC_ARCH += 
    else ifeq ($(TARGET), stm32h7)
        CSRC_ARCH   += drivers/dma/drv/STM32F4F7H7/dma.c
        CSRC_ARCH   += drivers/dma/stm32h7/mdma.c
        CXXSRC_ARCH += 
    else
        UNSUPPORTED_MODULES += DMA
    endif
endif
