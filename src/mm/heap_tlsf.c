/*==============================================================================
@file    heap_tlsf.c

@author  Daniel Zorychta

@brief   Kernel heap with TLSF (Two-Level Segregated Fit) algorithm.

@note    Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

         This program is free software; you can redistribute it and/or modify
         it under the terms of the GNU General Public License version 2 as
         published by the Free Software Foundation.

         The dnx RTOS is distributed in the hope that it will be useful,
         but WITHOUT ANY WARRANTY; without even the implied warranty of
         MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
         GNU General Public License for more details.

         Programs using the kernel by system calls are not covered by the license,
         drivers and file systems of drvset partition: exception, see the license
         file: LICENSES/LicenseRef-dnx-RTOS.txt.


==============================================================================*/

/*
 * Kernel heap (API of mm/heap.h) that allocates and releases memory in constant
 * time, selected by __OS_HEAP_ALGORITHM__ (heap.c: first fit).
 *
 * Free blocks are kept on lists segregated by size: first level by power of 2,
 * second level splits each power of 2 into SL_COUNT ranges. Two bitmaps point
 * to the smallest list that surely has a big enough block. Lists are walked
 * only if such list does not exist (heap almost full), so that block that fits
 * exactly is not lost.
 *
 * Control structure (bitmaps and list heads, size depends on region size) is
 * placed at the end of region. Header of used block has 8 bytes. Positions of
 * blocks are offsets from the heap start.
 */

/*==============================================================================
  Include files
==============================================================================*/
#include "config.h"
#include "mm/heap.h"
#include "kernel/kwrapper.h"
#include "kernel/errno.h"
#include "kernel/khooks.h"
#include "kernel/printk.h"
#include <string.h>

#if __OS_HEAP_ALGORITHM__ == 2

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#if _HEAP_ALIGN_ < 4
#error "TLSF heap requires heap alignment of 4 bytes or more."
#endif

#define MEM_ALIGN_SIZE(size) (((size) + _HEAP_ALIGN_ - 1) & ~(size_t)(_HEAP_ALIGN_ - 1))

#define SL_BITS  4
#define SL_COUNT (1 << SL_BITS)

/* sizes below this value have lists of exact size (first level 0) */
#define SMALL_SIZE_BITS (SL_BITS + __builtin_ctz(_HEAP_ALIGN_))
#define SMALL_SIZE      (1u << SMALL_SIZE_BITS)

/* no block (list end) */
#define NIL SIZE_MAX

/* flag of used block stored in the lowest bit of the next block offset */
#define USED 1u

#define SIZEOF_STRUCT_MEM MEM_ALIGN_SIZE(sizeof(struct mem))
#define SIZEOF_FREE_LINKS MEM_ALIGN_SIZE(sizeof(struct links))
#define BLOCK_MIN_SIZE_ALIGNED                                                                         \
        (MEM_ALIGN_SIZE(__HEAP_BLOCK_SIZE__) > SIZEOF_FREE_LINKS ? MEM_ALIGN_SIZE(__HEAP_BLOCK_SIZE__) \
                                                                 : SIZEOF_FREE_LINKS)

/* the smallest block with header that can be created by split of block */
#define SPLIT_MIN_SIZE (SIZEOF_STRUCT_MEM + BLOCK_MIN_SIZE_ALIGNED)

#if __OS_HEAP_OVERFLOW_CHECK__ == _YES_
#define MEM_SANITY_REGION_BEFORE_ALIGNED 8
#define MEM_SANITY_REGION_AFTER_ALIGNED  8
#else
#define MEM_SANITY_REGION_BEFORE_ALIGNED 0
#define MEM_SANITY_REGION_AFTER_ALIGNED  0
#endif

#define MEM_SANITY_OFFSET   MEM_SANITY_REGION_BEFORE_ALIGNED
#define MEM_SANITY_OVERHEAD (MEM_SANITY_REGION_BEFORE_ALIGNED + MEM_SANITY_REGION_AFTER_ALIGNED)

#define PROTECT   _kernel_scheduler_lock
#define UNPROTECT _kernel_scheduler_unlock

#define HEAP_ASSERT(_cond, _msg)          \
        if (!(_cond)) {                   \
                _assert_msg(_cond, _msg); \
                return false;             \
        }

/*==============================================================================
  Local types, enums definitions
==============================================================================*/
/** header of block */
struct mem {
        size_t next; /**< offset of the next block, bit 0: this block is used */
        size_t prev; /**< offset of the previous block (own offset if first) */
#if __OS_HEAP_OVERFLOW_CHECK__ == _YES_
        size_t user_size; /**< user size used in overflow check */
#endif
};

/** links of free list, placed in data area of free block */
struct links {
        size_t next_free;
        size_t prev_free;
};

/** free lists of single first level */
struct level {
        u32_t sl_bitmap;
        size_t head[SL_COUNT];
};

/** control structure placed behind the end marker */
struct ctrl {
        u32_t fl_bitmap;
        u32_t fl_count;
        struct level level[];
};

/*==============================================================================
  Local object definitions
==============================================================================*/
#if __OS_HEAP_OVERFLOW_CHECK__ == _YES_
static const u8_t SANITY_REGION_BEFORE[MEM_SANITY_REGION_BEFORE_ALIGNED] = {0xd9, 0x2f, 0x71, 0x78, 0x3c, 0x31, 0x3a,
        0x46};

static const u8_t SANITY_REGION_AFTER[MEM_SANITY_REGION_AFTER_ALIGNED] = {0x52, 0x71, 0xd8, 0xf2, 0x6e, 0x2a, 0x13,
        0x08};
#endif

/*==============================================================================
  Function definitions
==============================================================================*/
//==============================================================================
/**
 * @brief  Function return block at selected offset.
 *
 * @param  heap         heap instance
 * @param  off          block offset
 *
 * @return Block header.
 */
//==============================================================================
static struct mem *block_at(const _heap_t *heap, size_t off)
{
        return (struct mem *)(void *)&heap->ram[off];
}

//==============================================================================
/**
 * @brief  Function return free list links of free block.
 *
 * @param  heap         heap instance
 * @param  off          block offset
 *
 * @return Links.
 */
//==============================================================================
static struct links *links_at(const _heap_t *heap, size_t off)
{
        return (struct links *)(void *)&heap->ram[off + SIZEOF_STRUCT_MEM];
}

//==============================================================================
/**
 * @brief  Function return control structure of heap.
 *
 * @param  heap         heap instance
 *
 * @return Control structure.
 */
//==============================================================================
static struct ctrl *ctrl_of(const _heap_t *heap)
{
        return (struct ctrl *)(void *)&heap->ram[heap->size + SIZEOF_STRUCT_MEM];
}

//==============================================================================
/**
 * @brief  Function return offset of the next block.
 *
 * @param  mem          block
 *
 * @return Offset.
 */
//==============================================================================
static size_t next_of(const struct mem *mem)
{
        return mem->next & ~(size_t)USED;
}

//==============================================================================
/**
 * @brief  Function check if block is used.
 *
 * @param  mem          block
 *
 * @return True if used.
 */
//==============================================================================
static bool is_used(const struct mem *mem)
{
        return mem->next & USED;
}

//==============================================================================
/**
 * @brief  Function return size of data area of block.
 *
 * @param  heap         heap instance
 * @param  off          block offset
 *
 * @return Size.
 */
//==============================================================================
static size_t data_size(const _heap_t *heap, size_t off)
{
        return next_of(block_at(heap, off)) - off - SIZEOF_STRUCT_MEM;
}

//==============================================================================
/**
 * @brief  Function return indexes of list of blocks of selected size.
 *
 * @param  size         size of data area
 * @param  fl           first level index
 * @param  sl           second level index
 */
//==============================================================================
static void mapping(size_t size, u32_t *fl, u32_t *sl)
{
        if (size < SMALL_SIZE) {
                *fl = 0;
                *sl = size / _HEAP_ALIGN_;
        } else {
                u32_t msb = 31 - __builtin_clz((u32_t)size);
                *fl = msb - SMALL_SIZE_BITS + 1;
                *sl = (size >> (msb - SL_BITS)) - SL_COUNT;
        }
}

//==============================================================================
/**
 * @brief  Function add free block to the list of its size.
 *
 * @param  heap         heap instance
 * @param  off          block offset
 */
//==============================================================================
static void insert_block(_heap_t *heap, size_t off)
{
        struct ctrl *ctrl = ctrl_of(heap);
        u32_t fl, sl;
        mapping(data_size(heap, off), &fl, &sl);

        size_t head = ctrl->level[fl].head[sl];
        links_at(heap, off)->next_free = head;
        links_at(heap, off)->prev_free = NIL;

        if (head != NIL) {
                links_at(heap, head)->prev_free = off;
        }

        ctrl->level[fl].head[sl] = off;
        ctrl->level[fl].sl_bitmap |= (1u << sl);
        ctrl->fl_bitmap |= (1u << fl);
}

//==============================================================================
/**
 * @brief  Function remove free block from its list (block size not changed yet).
 *
 * @param  heap         heap instance
 * @param  off          block offset
 */
//==============================================================================
static void remove_block(_heap_t *heap, size_t off)
{
        struct ctrl *ctrl = ctrl_of(heap);
        size_t next = links_at(heap, off)->next_free;
        size_t prev = links_at(heap, off)->prev_free;

        if (next != NIL) {
                links_at(heap, next)->prev_free = prev;
        }

        if (prev != NIL) {
                links_at(heap, prev)->next_free = next;

        } else {
                u32_t fl, sl;
                mapping(data_size(heap, off), &fl, &sl);

                ctrl->level[fl].head[sl] = next;

                if (next == NIL) {
                        ctrl->level[fl].sl_bitmap &= ~(1u << sl);

                        if (ctrl->level[fl].sl_bitmap == 0) {
                                ctrl->fl_bitmap &= ~(1u << fl);
                        }
                }
        }
}

//==============================================================================
/**
 * @brief  Function find the first non-empty list starting from selected one.
 *
 * @param  heap         heap instance
 * @param  fl           first level index (in/out)
 * @param  sl           second level index (in/out)
 *
 * @return True if list was found.
 */
//==============================================================================
static bool next_list(const _heap_t *heap, u32_t *fl, u32_t *sl)
{
        const struct ctrl *ctrl = ctrl_of(heap);

        if (*fl >= ctrl->fl_count) {
                return false;
        }

        u32_t map = (*sl < SL_COUNT) ? (ctrl->level[*fl].sl_bitmap & (~0u << *sl)) : 0;

        if (!map) {
                u32_t fl_map = ctrl->fl_bitmap & (~0u << (*fl + 1));
                if (!fl_map) {
                        return false;
                }

                *fl = __builtin_ctz(fl_map);
                map = ctrl->level[*fl].sl_bitmap;
        }

        *sl = __builtin_ctz(map);

        return true;
}

//==============================================================================
/**
 * @brief  Function check if free block can hold block of selected size and
 *         alignment.
 *
 * @param  heap         heap instance
 * @param  off          offset of free block
 * @param  size         size of data area
 * @param  align        alignment of data (0: default)
 * @param  gap          space before the new block (stays free block)
 *
 * @return True if block fits.
 */
//==============================================================================
static bool fits(const _heap_t *heap, size_t off, size_t size, size_t align, size_t *gap)
{
        *gap = 0;

        if (align) {
                uintptr_t data = (uintptr_t)&heap->ram[off] + SIZEOF_STRUCT_MEM + MEM_SANITY_OFFSET;
                *gap = ((data + align - 1) & ~(uintptr_t)(align - 1)) - data;

                /* leading space must be big enough to be a free block */
                while (*gap && (*gap < SPLIT_MIN_SIZE)) {
                        *gap += align;
                }
        }

        return (data_size(heap, off) >= *gap) && (data_size(heap, off) - *gap >= size);
}

//==============================================================================
/**
 * @brief  Function find free block for allocation.
 *
 * @param  heap         heap instance
 * @param  size         size of data area
 * @param  align        alignment of data (0: default)
 * @param  gap          space before the new block
 *
 * @return Offset of free block, NIL if not found.
 */
//==============================================================================
static size_t find_block(const _heap_t *heap, size_t size, size_t align, size_t *gap)
{
        const struct ctrl *ctrl = ctrl_of(heap);
        u32_t fl, sl;

        /*
         * Constant time: first block of list whose all blocks are big enough
         * (also for the worst case of alignment).
         */
        size_t need = size + (align ? (align + SPLIT_MIN_SIZE) : 0);

        if (need >= size && need <= heap->size) {
                if (need >= SMALL_SIZE) {
                        need += (1u << (31 - __builtin_clz((u32_t)need) - SL_BITS)) - 1;
                }

                mapping(need, &fl, &sl);

                if (next_list(heap, &fl, &sl)) {
                        size_t off = ctrl->level[fl].head[sl];

                        if (fits(heap, off, size, align, gap)) {
                                return off;
                        }
                }
        }

        /*
         * There is no such list: check blocks of lists that can have block
         * that fits.
         */
        for (mapping(size, &fl, &sl); next_list(heap, &fl, &sl); sl++) {
                for (size_t off = ctrl->level[fl].head[sl]; off != NIL; off = links_at(heap, off)->next_free) {
                        if (fits(heap, off, size, align, gap)) {
                                return off;
                        }
                }
        }

        return NIL;
}

//==============================================================================
/**
 * @brief  Function split block. The second part is a new block, not used and not
 *         added to the free list.
 *
 * @param  heap         heap instance
 * @param  off          offset of block to split (not used)
 * @param  size         size of the first part with header
 *
 * @return Offset of the second part.
 */
//==============================================================================
static size_t split_block(_heap_t *heap, size_t off, size_t size)
{
        struct mem *mem = block_at(heap, off);
        size_t off2 = off + size;
        struct mem *mem2 = block_at(heap, off2);

        mem2->next = next_of(mem);
        mem2->prev = off;
        mem->next = off2;

        if (next_of(mem2) != heap->size) {
                block_at(heap, next_of(mem2))->prev = off2;
        }

        return off2;
}

//==============================================================================
/**
 * @brief  Function check if memory block representation is valid.
 *
 * @param  heap         heap instance
 * @param  off          block offset
 *
 * @return True if links are valid.
 */
//==============================================================================
static bool link_valid(const _heap_t *heap, size_t off)
{
        const struct mem *mem = block_at(heap, off);
        size_t next = next_of(mem);

        return (next > off) && (next <= heap->size) && (mem->prev <= off) &&
                ((mem->prev == off) ? (off == 0) : (next_of(block_at(heap, mem->prev)) == off)) &&
                ((next == heap->size) || (block_at(heap, next)->prev == off));
}

//==============================================================================
/**
 * @brief  Function check heap consistency.
 *
 * @param  heap         heap instance
 *
 * @return Return true if sanity correct, otherwise false.
 */
//==============================================================================
static bool sanity(_heap_t *heap)
{
        const struct ctrl *ctrl = ctrl_of(heap);
        size_t used = 0;
        size_t free_blocks = 0;
        size_t prev = 0;
        bool prev_free = false;

        /* all blocks of heap */
        for (size_t off = 0; off != heap->size;) {
                const struct mem *mem = block_at(heap, off);
                size_t next = next_of(mem);

                HEAP_ASSERT(MEM_ALIGN_SIZE(next) == next, "HEAP: element next ptr unaligned");
                HEAP_ASSERT((next > off) && (next <= heap->size), "HEAP: element next ptr invalid");
                HEAP_ASSERT(mem->prev == prev, "HEAP: element prev ptr invalid");

                if (is_used(mem)) {
                        used += next - off;
                        prev_free = false;
                } else {
                        HEAP_ASSERT(!prev_free, "HEAP: 2 element unused in row?");
                        free_blocks++;
                        prev_free = true;
                }

                prev = off;
                off = next;
        }

        HEAP_ASSERT(is_used(block_at(heap, heap->size)), "HEAP: end ptr sanity");
        HEAP_ASSERT(used == heap->used, "HEAP: invalid usage counter");

        /* free lists */
        for (u32_t fl = 0; fl < ctrl->fl_count; fl++) {
                HEAP_ASSERT(!(ctrl->fl_bitmap & (1u << fl)) == !ctrl->level[fl].sl_bitmap, "HEAP: invalid bitmap");

                for (u32_t sl = 0; sl < SL_COUNT; sl++) {
                        size_t off = ctrl->level[fl].head[sl];
                        size_t last = NIL;

                        HEAP_ASSERT(!(ctrl->level[fl].sl_bitmap & (1u << sl)) == (off == NIL), "HEAP: invalid bitmap");

                        while (off != NIL) {
                                HEAP_ASSERT((off < heap->size) && (MEM_ALIGN_SIZE(off) == off),
                                        "HEAP: invalid free list");
                                HEAP_ASSERT(!is_used(block_at(heap, off)) && link_valid(heap, off),
                                        "HEAP: invalid element on free list");

                                u32_t bfl, bsl;
                                mapping(data_size(heap, off), &bfl, &bsl);
                                HEAP_ASSERT((bfl == fl) && (bsl == sl), "HEAP: element on wrong free list");
                                HEAP_ASSERT(links_at(heap, off)->prev_free == last, "HEAP: invalid free list");
                                HEAP_ASSERT(free_blocks > 0, "HEAP: sanity: dead loop");

                                free_blocks--;
                                last = off;
                                off = links_at(heap, off)->next_free;
                        }
                }
        }

        HEAP_ASSERT(free_blocks == 0, "HEAP: free element not on list");

        return true;
}

#if __OS_HEAP_OVERFLOW_CHECK__ == _YES_
//==============================================================================
/**
 * @brief  Function check block overflow.
 *
 * @param  p            pointer to examine
 * @param  size         allocation size
 */
//==============================================================================
static void overflow_check_raw(void *p, size_t size)
{
        u8_t *m = (u8_t *)p - MEM_SANITY_REGION_BEFORE_ALIGNED;
        if (memcmp(m, SANITY_REGION_BEFORE, MEM_SANITY_REGION_BEFORE_ALIGNED) != 0) {
                _printk("HEAP: block underflow @ %p:%lu", p, size);
        }

        m = (u8_t *)p + size;
        if (memcmp(m, SANITY_REGION_AFTER, MEM_SANITY_REGION_AFTER_ALIGNED) != 0) {
                _printk("HEAP: block overflow @ %p:%lu", p, size);
        }
}
#endif

//==============================================================================
/**
 * @brief  Function initialize overflow parameters of memory block representation.
 *
 * @param  mem          memory block
 * @param  user_size    allocated size
 */
//==============================================================================
static void overflow_init_element(struct mem *mem, size_t user_size)
{
#if __OS_HEAP_OVERFLOW_CHECK__ == _YES_
        u8_t *p = (u8_t *)mem + SIZEOF_STRUCT_MEM + MEM_SANITY_OFFSET;
        mem->user_size = user_size;
        memcpy(p - MEM_SANITY_REGION_BEFORE_ALIGNED, SANITY_REGION_BEFORE, MEM_SANITY_REGION_BEFORE_ALIGNED);
        memcpy(p + user_size, SANITY_REGION_AFTER, MEM_SANITY_REGION_AFTER_ALIGNED);
#else
        (void)mem;
        (void)user_size;
#endif
}

//==============================================================================
/**
 * @brief  Function check if block overflow occurred.
 *
 * @param  mem          memory block
 */
//==============================================================================
static void overflow_check_element(struct mem *mem)
{
#if __OS_HEAP_OVERFLOW_CHECK__ == _YES_
        void *p = (u8_t *)mem + SIZEOF_STRUCT_MEM + MEM_SANITY_OFFSET;
        overflow_check_raw(p, mem->user_size);
#else
        (void)mem;
#endif
}

//==============================================================================
/**
 * @brief  Function initialize heap in selected memory region.
 *
 * @param  heap          heap object
 * @param  start         memory start address
 * @param  size          memory size
 *
 * @return One of errno value.
 */
//==============================================================================
int _heap_init(_heap_t *heap, void *start, size_t size)
{
        if (!heap || !start || !size) {
                return EINVAL;
        }

        /* align the heap start address */
        uintptr_t start_addr = (uintptr_t)start;
        size_t pad = MEM_ALIGN_SIZE(start_addr) - start_addr;

        /* control structure for the biggest block that can exist in region */
        u32_t fl, sl;
        mapping(size, &fl, &sl);
        size_t ctrl_size = MEM_ALIGN_SIZE(sizeof(struct ctrl) + (fl + 1) * sizeof(struct level));

        if (size < pad + (2 * SIZEOF_STRUCT_MEM) + BLOCK_MIN_SIZE_ALIGNED + MEM_SANITY_OVERHEAD + ctrl_size) {
                return EINVAL;
        }

        heap->used = 0;
        heap->used_max = 0;
        heap->lfree = NULL;
        heap->ram = (u8_t *)start + pad;

        /* the end marker and control structure are placed behind the heap */
        heap->size = (size - pad - SIZEOF_STRUCT_MEM - ctrl_size) & ~(size_t)(_HEAP_ALIGN_ - 1);

        heap->ram_end = block_at(heap, heap->size);
        heap->ram_end->next = heap->size | USED;
        heap->ram_end->prev = heap->size;

        struct ctrl *ctrl = ctrl_of(heap);
        ctrl->fl_bitmap = 0;
        ctrl->fl_count = fl + 1;

        for (u32_t i = 0; i < ctrl->fl_count; i++) {
                ctrl->level[i].sl_bitmap = 0;

                for (u32_t n = 0; n < SL_COUNT; n++) {
                        ctrl->level[i].head[n] = NIL;
                }
        }

        /* the whole heap is a single free block */
        struct mem *mem = block_at(heap, 0);
        mem->next = heap->size;
        mem->prev = 0;
        insert_block(heap, 0);

#if __OS_HEAP_SANITY_CHECK__ == _YES_
        sanity(heap);
#endif

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Release block.
 *
 * @param  heap         heap object
 * @param  rmem         is the data portion of a struct mem as returned by a previous
 *                      call to _heap_alloc()
 * @param  freed        freed block size (can be NULL)
 */
//==============================================================================
void _heap_free(_heap_t *heap, void *rmem, size_t *freed)
{
        if (!heap || !rmem || !heap->size) {
                return;
        }

        PROTECT();

        if ((((uintptr_t)rmem) & (_HEAP_ALIGN_ - 1)) != 0) {
                _printk("HEAP: free: unaligned pointer");
                UNPROTECT();
                return;
        }

        struct mem *mem = (struct mem *)(void *)((u8_t *)rmem - (SIZEOF_STRUCT_MEM + MEM_SANITY_OFFSET));
        if ((u8_t *)mem < heap->ram || (u8_t *)rmem + BLOCK_MIN_SIZE_ALIGNED > (u8_t *)heap->ram_end) {
                _printk("HEAP: free: illegal pointer");
                UNPROTECT();
                return;
        }

        if (!is_used(mem)) {
                _printk("HEAP: free: block unused");
                UNPROTECT();
                return;
        }

        size_t off = (u8_t *)mem - heap->ram;

        if (!link_valid(heap, off)) {
                _printk("HEAP: free: invalid link");
                UNPROTECT();
                return;
        }

        /* block is validated, so stored user size can be trusted */
        overflow_check_element(mem);

        mem->next = next_of(mem);

        size_t blksize = mem->next - off;
        heap->used -= blksize;
        if (freed) {
                *freed = blksize;
        }

        /* join with the next free block */
        size_t next = mem->next;
        if ((next != heap->size) && !is_used(block_at(heap, next))) {
                remove_block(heap, next);
                mem->next = next_of(block_at(heap, next));
        }

        /* join with the previous free block */
        if ((mem->prev != off) && !is_used(block_at(heap, mem->prev))) {
                remove_block(heap, mem->prev);
                block_at(heap, mem->prev)->next = mem->next;
                off = mem->prev;
                mem = block_at(heap, off);
        }

        if (mem->next != heap->size) {
                block_at(heap, mem->next)->prev = off;
        }

        insert_block(heap, off);

#if __OS_HEAP_SANITY_CHECK__ == _YES_
        sanity(heap);
#endif

        UNPROTECT();
}

//==============================================================================
/**
 * @brief  Allocate a block of memory with a minimum of 'size' bytes.
 *         Note that the returned value will always be aligned (as defined by
 *         _HEAP_ALIGN_).
 *
 *         Larger alignment can be requested (e.g. D-cache line for DMA buffers):
 *         the block is placed at aligned address (space before the block remains
 *         free) and the size is rounded up to the alignment, so the block does
 *         not share alignment units (cache lines) with other blocks.
 *
 * @param  heap         heap object
 * @param  size_in      is the minimum size of the requested block in bytes.
 * @param  align        block alignment (power of 2), 0 or values not bigger than
 *                      heap alignment select default alignment
 * @param  allocated    real size of allocated block (it can be bigger than size)
 *
 * @return Pointer to allocated memory or NULL if no free memory was found.
 */
//==============================================================================
void *_heap_alloc(_heap_t *heap, size_t size_in, size_t align, size_t *allocated)
{
        if (!heap || size_in == 0 || !heap->size || (align & (align - 1))) {
                return NULL;
        }

        if (align <= _HEAP_ALIGN_) {
                align = 0;

        } else if (size_in > (SIZE_MAX - align)) {
                return NULL;
        }

        size_t size = align ? ((size_in + align - 1) & ~(align - 1)) : MEM_ALIGN_SIZE(size_in);
        if (size < BLOCK_MIN_SIZE_ALIGNED) {
                size = BLOCK_MIN_SIZE_ALIGNED;
        }

        size += MEM_SANITY_OVERHEAD;

        if (size > heap->size || size < size_in) {
                return NULL;
        }

        /* protect the heap from concurrent access */
        PROTECT();

        size_t gap = 0;
        size_t off = find_block(heap, size, align, &gap);

        if (off == NIL) {
                UNPROTECT();
                return NULL;
        }

        remove_block(heap, off);

        if (gap) {
                /* leading part remains free */
                size_t off2 = split_block(heap, off, gap);
                insert_block(heap, off);
                off = off2;
        }

        if (data_size(heap, off) - size >= SPLIT_MIN_SIZE) {
                insert_block(heap, split_block(heap, off, SIZEOF_STRUCT_MEM + size));
        }

        struct mem *mem = block_at(heap, off);
        size_t used = mem->next - off;
        mem->next |= USED;

        heap->used += used;
        heap->used_max = heap->used_max < heap->used ? heap->used : heap->used_max;
        if (allocated) {
                *allocated = used;
        }

        overflow_init_element(mem, size_in);

#if __OS_HEAP_SANITY_CHECK__ == _YES_
        sanity(heap);
#endif

        UNPROTECT();

        return (u8_t *)mem + SIZEOF_STRUCT_MEM + MEM_SANITY_OFFSET;
}

//==============================================================================
/**
 * @brief  Function return free heap
 *
 * @param  heap         heap object
 *
 * @return Free heap value
 */
//==============================================================================
size_t _heap_get_free(_heap_t *heap)
{
        size_t size = 0;

        PROTECT();
        size = (heap->size - heap->used);
        UNPROTECT();

        return size;
}

//==============================================================================
/**
 * @brief  Function return used heap
 *
 * @param  heap         heap object
 *
 * @return Use heap value
 */
//==============================================================================
size_t _heap_get_used(_heap_t *heap)
{
        return heap->used;
}

//==============================================================================
/**
 * @brief  Function return heap size
 *
 * @param  heap         heap object
 *
 * @return Heap size
 */
//==============================================================================
size_t _heap_get_size(_heap_t *heap)
{
        if (heap->size) {
                return heap->size + SIZEOF_STRUCT_MEM;
        } else {
                return 0;
        }
}

//==============================================================================
/**
 * @brief  Function return size of selected block
 *
 * @param  heap     heap object
 * @param  rmem     memory block
 *
 * @return Block size, 0 on error
 */
//==============================================================================
size_t _heap_get_block_size(_heap_t *heap, void *rmem)
{
        if (!heap || !rmem || !heap->size) {
                return 0;
        }

        if ((((uintptr_t)rmem) & (_HEAP_ALIGN_ - 1)) != 0) {
                _printk("HEAP: blksize: unaligned pointer");
                return 0;
        }

        struct mem *mem = (struct mem *)(void *)((u8_t *)rmem - (SIZEOF_STRUCT_MEM + MEM_SANITY_OFFSET));
        if ((u8_t *)mem < heap->ram || (u8_t *)rmem + BLOCK_MIN_SIZE_ALIGNED > (u8_t *)heap->ram_end) {
                _printk("HEAP: blksize: illegal pointer");
                return 0;
        }

        PROTECT();

        if (!is_used(mem)) {
                UNPROTECT();
                _printk("HEAP: blksize: block unused");
                return 0;
        }

        size_t off = (u8_t *)mem - heap->ram;

        if (!link_valid(heap, off)) {
                UNPROTECT();
                _printk("HEAP: blksize: invalid link");
                return 0;
        }

        size_t blksize = next_of(mem) - off;

        UNPROTECT();

        return blksize;
}

//==============================================================================
/**
 * @brief  Function check heap consistency.
 *
 * @param  heap         heap object
 *
 * @return On success true is returned, otherwise false.
 */
//==============================================================================
bool _heap_check_consistency(_heap_t *heap)
{
        if (heap->size) {
                return sanity(heap);
        } else {
                return true;
        }
}

#endif /* __OS_HEAP_ALGORITHM__ == 2 */

/*==============================================================================
  End of file
==============================================================================*/
