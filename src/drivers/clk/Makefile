# Makefile for GNU make
HDRLOC_ARCH += drivers/clk

ifeq ($(__ENABLE_CLK__), _YES_)
   ifeq ($(TARGET), stm32f1)
      CSRC_ARCH   += drivers/clk/$(TARGET)/clk.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f3)
      CSRC_ARCH   += drivers/clk/$(TARGET)/clk.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f4)
      CSRC_ARCH   += drivers/clk/$(TARGET)/clk.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32f7)
      CSRC_ARCH   += drivers/clk/$(TARGET)/clk.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), stm32h7)
      CSRC_ARCH   += drivers/clk/$(TARGET)/clk.c
      CXXSRC_ARCH +=
   else ifeq ($(TARGET), rp20xx)
      CSRC_ARCH   += drivers/clk/$(TARGET)/clk.c
      CXXSRC_ARCH +=
   else
      UNSUPPORTED_MODULES += CLK
   endif
endif
