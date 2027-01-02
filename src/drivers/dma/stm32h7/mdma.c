/*==============================================================================
@file    mdma.c

@author  Daniel Zorychta

@brief   MDMA (master DMA) controller: driver interface _MDMA_DDI_*.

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

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "stm32h7/dma_ddi.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define CHANNEL_COUNT  16
#define CHANNEL_REG(n) ((MDMA_Channel_TypeDef *)(MDMA_Channel0_BASE + ((n) * 0x40UL)))

/* channel descriptor: ID [31:8], channel + 1 [7:0] */
#define DMAD(ch, id)     (((id) << 8) | ((ch) + 1))
#define GETCHANNEL(dmad) (((dmad) & 0xFF) - 1)

#define MAX_BLOCK_SIZE    65536
#define MAX_BLOCK_REPEAT  4095
#define MAX_BUFFER_LENGTH 128

#define FLAGS_ALL (MDMA_CIFCR_CTEIF | MDMA_CIFCR_CCTCIF | MDMA_CIFCR_CBRTIF | MDMA_CIFCR_CBTIF | MDMA_CIFCR_CLTCIF)
#define IE_ALL    (MDMA_CCR_TEIE | MDMA_CCR_CTCIE | MDMA_CCR_BRTIE | MDMA_CCR_BTIE | MDMA_CCR_TCIE)

/* the running buffer transfer (up to 128 bytes) is finished before the channel is disabled */
#define DISABLE_POLL_LOOPS 100000

/* the whole cache is flushed when memory block is not smaller than the cache */
#define DCACHE_SIZE 16384

/* timeout of a single memory-to-memory block */
#define M2M_TRANSFER_TIMEOUT 1000

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        u32_t dmad;
        void *user_ctx;
        _MDMA_cb_t cb_channel;
        _MDMA_cb_t cb_block;
        _MDMA_cb_t cb_block_repeat;
        _MDMA_cb_t cb_buffer;
        _MDMA_cb_t cb_error;
        void *flush_addr;  // cacheable memory written by the running transfer
        size_t flush_size; // 0: flush is not required
        bool release;
} channel_t;

typedef struct {
        ksem_t *sem;
        int err;
} M2M_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static channel_t *get_channel(u32_t dmad);
static bool is_TCM(u32_t address);
static void flush_dcache(void *addr, size_t size);
static bool disable_channel(MDMA_Channel_TypeDef *reg);
static bool M2M_finished(MDMA_Channel_TypeDef *reg, void *arg);
static bool M2M_error(MDMA_Channel_TypeDef *reg, void *arg);
static bool IRQ_handle(u32_t n);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(DMA);

static channel_t *channels; // allocated at first use
static u32_t ID_ctr;

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Function allocate free MDMA channel.
 *
 * @return On success DMA descriptor number, otherwise 0.
 */
//==============================================================================
u32_t _MDMA_DDI_reserve(void)
{
        if (not channels) {
                channel_t *mem = NULL;
                if (sys_zalloc(CHANNEL_COUNT * sizeof(channel_t), cast(void **, &mem))) {
                        return 0;
                }

                sys_critical_section_begin();
                {
                        if (not channels) {
                                SET_BIT(RCC->AHB3ENR, RCC_AHB3ENR_MDMAEN);
                                (void)READ_BIT(RCC->AHB3ENR, RCC_AHB3ENR_MDMAEN); /* clock enable delay */
                                channels = mem;
                                mem = NULL;
                        }
                }
                sys_critical_section_end();

                if (mem) {
                        sys_free(cast(void **, &mem));
                }

                NVIC_SetPriority(MDMA_IRQn, __CPU_DEFAULT_IRQ_PRIORITY__);
                NVIC_EnableIRQ(MDMA_IRQn);
        }

        u32_t dmad = 0;

        sys_critical_section_begin();
        {
                for (u32_t i = 0; (i < CHANNEL_COUNT) and (dmad == 0); i++) {
                        if (channels[i].dmad == 0) {
                                dmad = DMAD(i, ID_ctr++);
                                channels[i].dmad = dmad;
                        }
                }
        }
        sys_critical_section_end();

        return dmad;
}

//==============================================================================
/**
 * @brief Function free allocated channel. Running transfer is aborted.
 *
 * @param dmad                  DMA descriptor.
 */
//==============================================================================
void _MDMA_DDI_release(u32_t dmad)
{
        channel_t *ch = get_channel(dmad);

        if (ch and (_MDMA_DDI_abort(dmad) == ESUCC)) {
                memset(ch, 0, sizeof(*ch));
        }
}

//==============================================================================
/**
 * @brief Function start transfer. The IRQ flags (CTCIE, TEIE and flags of
 *        defined callbacks) are added automatically.
 *
 * @param dmad                  DMA descriptor.
 * @param config                DMA configuration.
 *
 * @return One of errno value.
 */
//==============================================================================
int _MDMA_DDI_transfer(u32_t dmad, _MDMA_DDI_config_t *config)
{
        channel_t *ch = get_channel(dmad);

        if (not ch or not config) {
                return EINVAL;
        }

        u32_t source_align = (1 << config->source_data_size) - 1;
        u32_t destination_align = (1 << config->destination_data_size) - 1;

        if ((config->block_size == 0) or (config->block_size > MAX_BLOCK_SIZE) or
                (config->block_repeat_count > MAX_BLOCK_REPEAT) or (config->buffer_transfer_length == 0) or
                (config->buffer_transfer_length > MAX_BUFFER_LENGTH) or
                (config->block_size & (source_align | destination_align)) or (config->source_address & source_align) or
                (config->destination_address & destination_align)) {
                return EINVAL;
        }

        MDMA_Channel_TypeDef *reg = CHANNEL_REG(GETCHANNEL(dmad));

        if (reg->CCR & MDMA_CCR_EN) {
                return EBUSY;
        }

        /* range of memory is known only for a single block with incremented address */
        bool single_block = (config->block_repeat_count == 0) and (config->link_address == 0);

        void *src = cast(void *, config->source_address);
        if ((config->source_address_pointer_mode != _MDMA_DDI_SOURCE_ADDRESS_POINTER_FIXED) and
                drv_mem_is_cacheable(src)) {
                sys_dcache_clean(NULL, 0);
        }

        void *dst = cast(void *, config->destination_address);
        ch->flush_size = 0;
        if (drv_mem_is_cacheable(dst)) {
                ch->flush_addr = dst;
                ch->flush_size = (single_block and
                                         (config->destination_address_pointer_mode ==
                                                 _MDMA_DDI_DESTINATION_ADDRESS_PONTER_INCREMENTED))
                        ? config->block_size
                        : DCACHE_SIZE;
                flush_dcache(ch->flush_addr, ch->flush_size);
        }

        ch->user_ctx = config->user_ctx;
        ch->cb_channel = config->cb_channel_transfer_completed;
        ch->cb_block = config->cb_block_transfer_completed;
        ch->cb_block_repeat = config->cb_block_transfer_repeat_completed;
        ch->cb_buffer = config->cb_buffer_transfer_completed;
        ch->cb_error = config->cb_transfer_error;
        ch->release = config->release;

        reg->CCR = 0;
        reg->CIFCR = FLAGS_ALL;

        reg->CTCR = (config->source_address_pointer_mode << MDMA_CTCR_SINC_Pos) |
                (config->destination_address_pointer_mode << MDMA_CTCR_DINC_Pos) |
                (config->source_data_size << MDMA_CTCR_SSIZE_Pos) |
                (config->destination_data_size << MDMA_CTCR_DSIZE_Pos) |
                (config->source_increment_offset_size << MDMA_CTCR_SINCOS_Pos) |
                (config->destination_increment_offset_size << MDMA_CTCR_DINCOS_Pos) |
                (config->source_burst << MDMA_CTCR_SBURST_Pos) | (config->destination_burst << MDMA_CTCR_DBURST_Pos) |
                ((config->buffer_transfer_length - 1) << MDMA_CTCR_TLEN_Pos) |
                (config->pack_mode << MDMA_CTCR_PKE_Pos) | (config->padding_alignment_mode << MDMA_CTCR_PAM_Pos) |
                (config->trigger_mode << MDMA_CTCR_TRGM_Pos) |
                (cast(u32_t, config->request_mode) << MDMA_CTCR_SWRM_Pos) |
                (cast(u32_t, config->bufferable_write_mode) << MDMA_CTCR_BWM_Pos);

        reg->CBNDTR = (config->block_size << MDMA_CBNDTR_BNDT_Pos) |
                (config->block_repeat_source_address_update_mode << MDMA_CBNDTR_BRSUM_Pos) |
                (config->block_repeat_destination_address_update_mode << MDMA_CBNDTR_BRDUM_Pos) |
                (config->block_repeat_count << MDMA_CBNDTR_BRC_Pos);

        reg->CSAR = config->source_address;
        reg->CDAR = config->destination_address;

        reg->CBRUR = (config->block_repeat_source_address_update << MDMA_CBRUR_SUV_Pos) |
                (cast(u32_t, config->block_repeat_destination_address_update) << MDMA_CBRUR_DUV_Pos);

        reg->CLAR = config->link_address;

        bool source_AHB = config->source_bus or is_TCM(config->source_address);
        bool destination_AHB = config->destination_bus or is_TCM(config->destination_address);

        reg->CTBR = (config->trigger_selection << MDMA_CTBR_TSEL_Pos) | (source_AHB ? MDMA_CTBR_SBUS : 0) |
                (destination_AHB ? MDMA_CTBR_DBUS : 0);

        reg->CMAR = config->mask_address;
        reg->CMDR = config->mask_data;

        reg->CCR = MDMA_CCR_TEIE | MDMA_CCR_CTCIE | (ch->cb_block_repeat ? MDMA_CCR_BRTIE : 0) |
                (ch->cb_block ? MDMA_CCR_BTIE : 0) | (ch->cb_buffer ? MDMA_CCR_TCIE : 0) |
                (config->priority_level << MDMA_CCR_PL_Pos) | (config->byte_endianess_exchange << MDMA_CCR_BEX_Pos) |
                (config->half_word_endianess_exchange << MDMA_CCR_HEX_Pos) |
                (config->word_endianess_exchange << MDMA_CCR_WEX_Pos);

        /* from this point the channel must not be modified when hardware request is used */
        __DSB();
        SET_BIT(reg->CCR, MDMA_CCR_EN);

        if (config->software_request) {
                SET_BIT(reg->CCR, MDMA_CCR_SWRQ);
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief Function abort configured transfer (callbacks are not called). Function
 *        can be used in interrupt.
 *
 * @param dmad                  DMA descriptor.
 *
 * @return One of errno value.
 */
//==============================================================================
int _MDMA_DDI_abort(u32_t dmad)
{
        channel_t *ch = get_channel(dmad);
        if (not ch) {
                return EINVAL;
        }

        MDMA_Channel_TypeDef *reg = CHANNEL_REG(GETCHANNEL(dmad));

        if (not disable_channel(reg)) {
                printk("MDMA CH%u: channel can't be disabled", GETCHANNEL(dmad));
                return EIO;
        }

        reg->CIFCR = FLAGS_ALL;

        /* part of the memory could be written */
        flush_dcache(ch->flush_addr, ch->flush_size);
        ch->flush_size = 0;

        return ESUCC;
}

//==============================================================================
/**
 * @brief Function return MDMA channel according to DMA descriptor.
 *
 * @param dmad                  DMA descriptor.
 * @param stream                channel
 *
 * @return One of errno value.
 */
//==============================================================================
int _MDMA_DDI_get_channel(u32_t dmad, MDMA_Channel_TypeDef **stream)
{
        if (not dmad or not stream) {
                return EINVAL;
        }

        if (not get_channel(dmad)) {
                return ENODEV;
        }

        *stream = CHANNEL_REG(GETCHANNEL(dmad));

        return ESUCC;
}

//==============================================================================
/**
 * @brief Function start memory-to-memory transfer by using free channel. All
 *        memories are supported (including DTCM and ITCM).
 *
 * @param dst                   destination address.
 * @param src                   source address.
 * @param size                  block size.
 *
 * @return One of errno value.
 */
//==============================================================================
int _MDMA_DDI_memcpy(void *dst, const void *src, size_t size)
{
        if (not dst or not src or not size) {
                return EINVAL;
        }

        M2M_t m2m = {.sem = NULL, .err = EIO};

        int err = sys_semaphore_create(1, 0, &m2m.sem);
        if (err) {
                return err;
        }

        u32_t dmad = _MDMA_DDI_reserve();
        if (not dmad) {
                sys_semaphore_destroy(m2m.sem);
                return EBUSY;
        }

        bool words = ((cast(u32_t, dst) | cast(u32_t, src)) & 3) == 0;

        _MDMA_DDI_config_t config = {0};
        config.user_ctx = &m2m;
        config.cb_channel_transfer_completed = M2M_finished;
        config.cb_transfer_error = M2M_error;
        config.source_address = cast(u32_t, src);
        config.destination_address = cast(u32_t, dst);
        config.buffer_transfer_length = MAX_BUFFER_LENGTH;
        config.software_request = _MDMA_DDI_SOFTWARE_REQUEST_ENABLE;
        config.request_mode = _MDMA_DDI_REQUEST_MODE_SOFTWARE;
        config.trigger_mode = _MDMA_DDI_TRIGGER_MODE_LINKED_LIST_TRANSFER;
        config.priority_level = _MDMA_DDI_PRIORITY_LEVEL_LOW;
        config.source_address_pointer_mode = _MDMA_DDI_SOURCE_ADDRESS_PONTER_INCREMENTED;
        config.destination_address_pointer_mode = _MDMA_DDI_DESTINATION_ADDRESS_PONTER_INCREMENTED;

        while (not err and (size > 0)) {
                size_t block = min(size, MAX_BLOCK_SIZE);

                if (words and (block >= 4)) {
                        block &= ~3;
                        config.source_data_size = _MDMA_DDI_SOURCE_DATA_SIZE_WORD;
                        config.source_increment_offset_size = _MDMA_DDI_SOURCE_INCREMENT_OFFSET_WORD;
                        config.destination_data_size = _MDMA_DDI_DESTINATION_DATA_SIZE_WORD;
                        config.destination_increment_offset_size = _MDMA_DDI_DESTINATION_INCREMENT_OFFSET_WORD;
                } else {
                        config.source_data_size = _MDMA_DDI_SOURCE_DATA_SIZE_BYTE;
                        config.source_increment_offset_size = _MDMA_DDI_SOURCE_INCREMENT_OFFSET_BYTE;
                        config.destination_data_size = _MDMA_DDI_DESTINATION_DATA_SIZE_BYTE;
                        config.destination_increment_offset_size = _MDMA_DDI_DESTINATION_INCREMENT_OFFSET_BYTE;
                }

                config.block_size = block;

                err = _MDMA_DDI_transfer(dmad, &config);
                if (not err) {
                        err = sys_semaphore_wait(m2m.sem, M2M_TRANSFER_TIMEOUT);
                        if (not err) {
                                err = m2m.err;
                        }
                }

                config.source_address += block;
                config.destination_address += block;
                size -= block;
        }

        _MDMA_DDI_release(dmad);
        sys_semaphore_destroy(m2m.sem);

        return err;
}

//==============================================================================
/**
 * @brief  Function return channel object.
 *
 * @param  dmad         DMA descriptor
 *
 * @return Channel object or NULL if descriptor is invalid.
 */
//==============================================================================
static channel_t *get_channel(u32_t dmad)
{
        u32_t n = GETCHANNEL(dmad);

        if (channels and dmad and (n < CHANNEL_COUNT) and (channels[n].dmad == dmad)) {
                return &channels[n];
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Check if memory is accessed by the AHB bus of the core (ITCM, DTCM).
 *
 * @param  address      address to check
 *
 * @return True if address belongs to ITCM or DTCM.
 */
//==============================================================================
static bool is_TCM(u32_t address)
{
        return ((address >> 24) == 0x00) or ((address >> 24) == 0x20);
}

//==============================================================================
/**
 * @brief  Clean and invalidate cache lines of the memory block.
 *
 * @param  addr         block address
 * @param  size         block size (0: nothing to do)
 */
//==============================================================================
static void flush_dcache(void *addr, size_t size)
{
        if (size >= DCACHE_SIZE) {
                sys_dcache_flush(NULL, 0);
        } else if (size > 0) {
                size_t offset = cast(u32_t, addr) & (_CPUCTL_CACHE_ALIGN - 1);
                sys_dcache_flush(cast(u8_t *, addr) - offset, size + offset);
        }
}

//==============================================================================
/**
 * @brief  Disable the channel and its interrupts.
 *
 * @param  reg          channel registers
 *
 * @return True if channel is disabled.
 */
//==============================================================================
static bool disable_channel(MDMA_Channel_TypeDef *reg)
{
        CLEAR_BIT(reg->CCR, IE_ALL);
        CLEAR_BIT(reg->CCR, MDMA_CCR_EN);

        for (u32_t i = 0; (i < DISABLE_POLL_LOOPS) and (reg->CCR & MDMA_CCR_EN); i++) {
                __DSB();
        }

        return not(reg->CCR & MDMA_CCR_EN);
}

//==============================================================================
/**
 * @brief  Memory-to-memory block finished.
 *
 * @param  reg          channel registers
 * @param  arg          M2M_t object
 *
 * @return True if yield needed, false otherwise.
 */
//==============================================================================
static bool M2M_finished(MDMA_Channel_TypeDef *reg, void *arg)
{
        UNUSED_ARG1(reg);

        M2M_t *m2m = arg;
        bool yield = false;

        m2m->err = ESUCC;
        sys_semaphore_signal_from_ISR(m2m->sem, &yield);

        return yield;
}

//==============================================================================
/**
 * @brief  Memory-to-memory transfer error.
 *
 * @param  reg          channel registers
 * @param  arg          M2M_t object
 *
 * @return True if yield needed, false otherwise.
 */
//==============================================================================
static bool M2M_error(MDMA_Channel_TypeDef *reg, void *arg)
{
        UNUSED_ARG1(reg);

        M2M_t *m2m = arg;
        bool yield = false;

        m2m->err = EIO;
        sys_semaphore_signal_from_ISR(m2m->sem, &yield);

        return yield;
}

//==============================================================================
/**
 * @brief  Handle interrupt of the channel. Callbacks of the end of the transfer are
 *         called when the channel is disabled, so they can start a new transfer.
 *
 * @param  n            channel number
 *
 * @return True if yield needed, false otherwise.
 */
//==============================================================================
static bool IRQ_handle(u32_t n)
{
        MDMA_Channel_TypeDef *reg = CHANNEL_REG(n);
        channel_t *ch = &channels[n];

        bool yield = false;
        u32_t CCR = reg->CCR;
        u32_t CISR = reg->CISR;

        reg->CIFCR = CISR & (MDMA_CIFCR_CLTCIF | MDMA_CIFCR_CBTIF | MDMA_CIFCR_CBRTIF);

        if ((CCR & MDMA_CCR_TCIE) and (CISR & MDMA_CISR_TCIF) and ch->cb_buffer) {
                yield |= ch->cb_buffer(reg, ch->user_ctx);
        }

        if ((CCR & MDMA_CCR_BTIE) and (CISR & MDMA_CISR_BTIF) and ch->cb_block) {
                yield |= ch->cb_block(reg, ch->user_ctx);
        }

        if ((CCR & MDMA_CCR_BRTIE) and (CISR & MDMA_CISR_BRTIF) and ch->cb_block_repeat) {
                yield |= ch->cb_block_repeat(reg, ch->user_ctx);
        }

        if (CISR & (MDMA_CISR_CTCIF | MDMA_CISR_TEIF)) {
                bool error = CISR & MDMA_CISR_TEIF;
                _MDMA_cb_t callback = error ? ch->cb_error : ch->cb_channel;
                void *user_ctx = ch->user_ctx;

                disable_channel(reg);

                /* flag of error is cleared after the callback: CESR register is valid */
                reg->CIFCR = MDMA_CIFCR_CCTCIF;

                flush_dcache(ch->flush_addr, ch->flush_size);
                ch->flush_size = 0;

                if (ch->release) {
                        ch->release = false;
                        ch->dmad = 0;
                }

                if (callback) {
                        yield |= callback(reg, user_ctx);
                }

                /* flags are already cleared if a new transfer was started by the callback */
                if (not(reg->CCR & MDMA_CCR_EN)) {
                        reg->CIFCR = FLAGS_ALL;
                }
        }

        return yield;
}

//==============================================================================
/**
 * @brief MDMA IRQ (common for all channels).
 */
//==============================================================================
void MDMA_IRQHandler(void)
{
        bool yield = false;
        u32_t GISR = MDMA->GISR0;

        for (u32_t i = 0; i < CHANNEL_COUNT; i++) {
                if (GISR & (1 << i)) {
                        yield |= IRQ_handle(i);
                }
        }

        sys_thread_yield_from_ISR(yield);
}

/*==============================================================================
  End of file
==============================================================================*/
