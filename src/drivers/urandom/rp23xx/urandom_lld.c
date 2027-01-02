/*==============================================================================
File    urandom_lld.c

Author  Daniel Zorychta

Brief   Random number generator: entropy source of RP2350 (TRNG)

        Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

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
#include "../urandom.h"
#include "rp23xx/misc/misc.h"
#include "hardware/regs/resets.h"
#include "hardware/regs/trng.h"
#include "hardware/structs/resets.h"
#include "hardware/structs/trng.h"

/*==============================================================================
  Local macros
==============================================================================*/
/* period of the ring oscillator sampling [cycles of clk_sys] (1.3 us at 150 MHz) */
#define SAMPLE_PERIOD 200

/* number of 192-bit samples XORed into each output block. Hardware tests and balancer of bits are
 * bypassed (as in Pico SDK): the failed test stops the generator, bits are mixed by the driver */
#define OVERSAMPLING 2

#define WORDS      (sizeof(trng_hw->ehr_data) / sizeof(u32_t))
#define TIMEOUT_MS 10

/*==============================================================================
  Local objects
==============================================================================*/
static URANDOM_source_t source;
static kmtx_t *mtx;
static u8_t users;
static u32_t last_word;

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Read one sample (192 bits). The next sample is collected from the read of
 *         the last word.
 *
 * @param  data         words XORed with the sample
 *
 * @return One of errno value, EIO when oscillator does not work.
 */
//==============================================================================
static int read_sample(u32_t data[WORDS])
{
        clock_t tref = sys_get_uptime_ms();

        while (trng_hw->trng_busy || !(trng_hw->trng_valid & TRNG_TRNG_VALID_BITS)) {
                if (sys_is_time_expired(tref, TIMEOUT_MS)) {
                        return EIO;
                }
        }

        int err = ESUCC;

        for (size_t i = 0; i < WORDS; i++) {
                u32_t word = trng_hw->ehr_data[i];

                /* probability of the same value in the correct sequence is 2^-32 */
                if (word == last_word) {
                        err = EIO;
                }

                last_word = word;
                data[i] ^= word;
        }

        return err;
}

//==============================================================================
/**
 * @brief  Enable entropy source and check if it works.
 */
//==============================================================================
URANDOM_source_t _URANDOM_LLD__init(void)
{
        if (users++ == 0) {
                SET_BIT(resets_hw->reset, RESETS_RESET_TRNG_BITS);
                CLEAR_BIT(resets_hw->reset, RESETS_RESET_TRNG_BITS);
                while (!(resets_hw->reset_done & RESETS_RESET_DONE_TRNG_BITS)) {
                }

                trng_hw->trng_debug_control = TRNG_TRNG_DEBUG_CONTROL_BITS;
                trng_hw->sample_cnt1 = SAMPLE_PERIOD;
                trng_hw->rng_icr = TRNG_RNG_ICR_BITS;
                trng_hw->rnd_source_enable = TRNG_RND_SOURCE_ENABLE_BITS;

                u32_t data[WORDS] = {0};

                source = ((sys_mutex_create(KMTX_TYPE_NORMAL, &mtx) == ESUCC) && (read_sample(data) == ESUCC))
                        ? URANDOM_SOURCE__HARDWARE
                        : URANDOM_SOURCE__WEAK;
        }

        return source;
}

//==============================================================================
/**
 * @brief  Disable entropy source.
 */
//==============================================================================
void _URANDOM_LLD__deinit(void)
{
        if (users && (--users == 0)) {
                trng_hw->rnd_source_enable = 0;
                SET_BIT(resets_hw->reset, RESETS_RESET_TRNG_BITS);

                if (mtx) {
                        sys_mutex_destroy(mtx);
                        mtx = NULL;
                }
        }
}

//==============================================================================
/**
 * @brief  Read entropy.
 */
//==============================================================================
int _URANDOM_LLD__read(u8_t *dst, size_t len)
{
        if (source != URANDOM_SOURCE__HARDWARE) {
                return EIO;
        }

        int err = sys_mutex_lock(mtx, _WAIT_FOREVER_MS);
        if (!err) {
                while (!err && len) {
                        u32_t data[WORDS] = {0};

                        for (int i = 0; !err && (i < OVERSAMPLING); i++) {
                                err = read_sample(data);
                        }

                        size_t n = min(len, sizeof(data));
                        memcpy(dst, data, n);
                        dst += n;
                        len -= n;
                }

                sys_mutex_unlock(mtx);
        }

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
