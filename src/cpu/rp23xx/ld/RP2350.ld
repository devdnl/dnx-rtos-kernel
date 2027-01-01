SEARCH_DIR(.);
SEARCH_DIR(src/cpu/rp23xx/ld);

MEMORY
{
   rom (rx)       : org = 0x10000000, len = 4096k   /* external flash, e.g. Raspberry Pi Pico 2: 4 MiB */
   ram (rwx)      : org = 0x20000000, len = 520k
}

INCLUDE common.ld
