# Makefile for GNU make
HDRLOC_NOARCH += drivers/crypto

ifeq ($(__ENABLE_CRYPTO__), _YES_)
   CSRC_NOARCH   += drivers/crypto/crypto.c
   CSRC_NOARCH   += drivers/crypto/ddi.c
   CSRC_NOARCH   += drivers/crypto/sw_aes.c
   CSRC_NOARCH   += drivers/crypto/sw_hash.c
   ifeq ($(TARGET), $(filter $(TARGET), stm32f4 stm32f7 stm32h7))
      CSRC_ARCH  += drivers/crypto/stm32fx/crypto_lld.c
   else
      CSRC_NOARCH += drivers/crypto/noarch/crypto_lld.c
   endif
   CXXSRC_NOARCH +=
endif
