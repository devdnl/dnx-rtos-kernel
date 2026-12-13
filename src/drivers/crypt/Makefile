# Makefile for GNU make
HDRLOC_NOARCH += drivers/crypt

ifeq ($(__ENABLE_CRYPT__), _YES_)
   ifneq ($(__ENABLE_CRYPTO__), _YES_)
      $(error CRYPT driver requires CRYPTO driver (__ENABLE_CRYPTO__))
   endif
   CSRC_NOARCH   += drivers/crypt/crypt.c
   CSRC_NOARCH   += drivers/crypt/luks1.c
   CSRC_NOARCH   += drivers/crypt/cipher.c
   CXXSRC_NOARCH +=
endif
