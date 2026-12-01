# Makefile for GNU make
HDRLOC_NOARCH += drivers/part

ifeq ($(__ENABLE_PART__), _YES_)
   CSRC_NOARCH   += drivers/part/noarch/part.c
   CSRC_NOARCH   += drivers/part/noarch/mbr.c
   CXXSRC_NOARCH +=
endif
