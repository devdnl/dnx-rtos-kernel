# Makefile for GNU make
HDRLOC_NOARCH += drivers/w5500

ifeq ($(__ENABLE_W5500__), _YES_)
   CSRC_NOARCH   += drivers/w5500/noarch/w5500.c
   CSRC_NOARCH   += drivers/w5500/noarch/w5500_sock.c
   CXXSRC_NOARCH +=
endif
