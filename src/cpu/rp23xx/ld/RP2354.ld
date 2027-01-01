SEARCH_DIR(.);
SEARCH_DIR(src/cpu/rp23xx/ld);

MEMORY
{
   rom (rx)       : org = 0x10000000, len = 2048k   /* internal flash */
   ram (rwx)      : org = 0x20000000, len = 520k
}

INCLUDE common.ld
