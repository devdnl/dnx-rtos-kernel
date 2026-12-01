# Makefile for GNU make
HDRLOC_ARCH += drivers/sdmmc

ifeq ($(__ENABLE_SDMMC__), _YES_)
   ifeq ($(TARGET), stm32f4)
      CSRC_ARCH   += drivers/sdmmc/sdmmc.c
      CSRC_ARCH   += drivers/sdmmc/stm32fx/sdmmc_lld.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32f4xx_hal_mmc.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32f4xx_hal_sd.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32f4xx_ll_sdmmc.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f7)
      CSRC_ARCH   += drivers/sdmmc/sdmmc.c
      CSRC_ARCH   += drivers/sdmmc/stm32fx/sdmmc_lld.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32f7xx_hal_mmc.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32f7xx_hal_sd.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32f7xx_ll_sdmmc.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32h7)
      CSRC_ARCH   += drivers/sdmmc/sdmmc.c
      CSRC_ARCH   += drivers/sdmmc/stm32fx/sdmmc_lld.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32h7xx_hal_mmc_ex.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32h7xx_hal_mmc.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32h7xx_hal_sd_ex.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32h7xx_hal_sd.c
      CSRC_ARCH   += drivers/sdmmc/$(TARGET)/stm32h7xx_ll_sdmmc.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), posix)
      CSRC_ARCH   += drivers/sdmmc/sdmmc.c
      CSRC_ARCH   += drivers/sdmmc/posix/sdmmc_lld.c
      CXXSRC_ARCH +=
   else
      UNSUPPORTED_MODULES += SDMMC
   endif
endif
