/*==============================================================================
File    irq.c

Author  Daniel Zorychta

Brief   This driver support external interrupts (EXTI).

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
        file: doc/license.txt.

==============================================================================*/

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"
#include "stm32fx/irq_cfg.h"
#include "../irq_ioctl.h"
#include "../irq_ddi.h"

#if defined(ARCH_stm32f1)
#define IRQ_CLOCK_ENABLE() SET_BIT(RCC->APB2ENR, RCC_APB2ENR_AFIOEN)
#define IRQCFG             AFIO
#elif defined(ARCH_stm32f3) || defined(ARCH_stm32f4) || defined(ARCH_stm32f7)
#define IRQ_CLOCK_ENABLE() SET_BIT(RCC->APB2ENR, RCC_APB2ENR_SYSCFGEN)
#define IRQCFG             SYSCFG
#elif defined(ARCH_stm32h7)
#define IRQ_CLOCK_ENABLE() SET_BIT(RCC->APB4ENR, RCC_APB4ENR_SYSCFGEN)
#define IRQCFG             SYSCFG
#endif

/* EXTI registers of lines 0-15 (STM32H7: registers of CPU1 core) */
#if defined(ARCH_stm32h7)
#define EXTI_RTSR  EXTI->RTSR1
#define EXTI_FTSR  EXTI->FTSR1
#define EXTI_SWIER EXTI->SWIER1
#define EXTI_IMR   EXTI_D1->IMR1
#define EXTI_EMR   EXTI_D1->EMR1
#define EXTI_PR    EXTI_D1->PR1
#else
#define EXTI_RTSR  EXTI->RTSR
#define EXTI_FTSR  EXTI->FTSR
#define EXTI_SWIER EXTI->SWIER
#define EXTI_IMR   EXTI->IMR
#define EXTI_EMR   EXTI->EMR
#define EXTI_PR    EXTI->PR
#endif

/*==============================================================================
  Local symbolic constants/macros
==============================================================================*/
#define NUMBER_OF_IRQs   16
#define NUMBER_OF_PORTS  11 /* PA-PK, 4 bits of EXTICR field */
#define LINE(minor)      (1UL << (minor))
#define LINES_9_5_MASK   (0x1FUL << 5)
#define LINES_15_10_MASK (0x3FUL << 10)
#define PRIORITY_KEEP    0xFF

/*==============================================================================
  Local types, enums definitions
==============================================================================*/
typedef struct {
        union {
                ksem_t *sem; /* semaphore of IRQ device (driver_init()) */
                void *arg;   /* argument of callback (_IRQ_DDI_attach()) */
        } line[NUMBER_OF_IRQs];
        _IRQ_DDI_cb_t cb[NUMBER_OF_IRQs]; /* callback, line is used by other driver */
        u32_t counter[NUMBER_OF_IRQs];
} IRQ_t;

typedef struct {
        enum _IRQ_MODE mode;
} default_cfg_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static IRQn_Type IRQ_minor_to_NVIC_IRQn(u8_t minor);
static int IRQ_configure(u8_t minor, enum _IRQ_MODE mode, u8_t priority);
static bool IRQ_handler(u8_t minor);
static int IRQ_alloc(void);
static void IRQ_free_if_unused(void);
static int configure_str(u8_t minor, const char *str);

/*==============================================================================
  Local object definitions
==============================================================================*/
MODULE_NAME(IRQ);

static const default_cfg_t DEFAULT_CONFIG[NUMBER_OF_IRQs] = {{.mode = _IRQ_LINE_0_MODE}, {.mode = _IRQ_LINE_1_MODE},
        {.mode = _IRQ_LINE_2_MODE}, {.mode = _IRQ_LINE_3_MODE}, {.mode = _IRQ_LINE_4_MODE}, {.mode = _IRQ_LINE_5_MODE},
        {.mode = _IRQ_LINE_6_MODE}, {.mode = _IRQ_LINE_7_MODE}, {.mode = _IRQ_LINE_8_MODE}, {.mode = _IRQ_LINE_9_MODE},
        {.mode = _IRQ_LINE_10_MODE}, {.mode = _IRQ_LINE_11_MODE}, {.mode = _IRQ_LINE_12_MODE},
        {.mode = _IRQ_LINE_13_MODE}, {.mode = _IRQ_LINE_14_MODE}, {.mode = _IRQ_LINE_15_MODE}};

static IRQ_t *IRQ;

/*==============================================================================
  Exported object definitions
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Initialize device
 *
 * @param[out]          **device_handle        device allocated memory
 * @param[in ]            major                major device number
 * @param[in ]            minor                minor device number
 * @param[in ]            config               configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_INIT(IRQ, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        int err = ENODEV;

        if (major == 0 && minor < NUMBER_OF_IRQs) {
                err = IRQ_alloc();

                if (!err && IRQ->cb[minor]) {
                        err = EADDRINUSE; // line used by other driver (_IRQ_DDI_attach())
                }

                if (!err) {
                        err = sys_semaphore_create(1, 0, &IRQ->line[minor].sem);
                        if (!err) {
                                // device's minor number is used as identifier
                                *device_handle = cast(void *, cast(u32_t, minor));

                                IRQ_configure(minor, DEFAULT_CONFIG[minor].mode, _CPU_IRQ_SAFE_PRIORITY_);

                                if (config) {
                                        err = configure_str(minor, config);
                                        if (err) {
                                                IRQ_configure(minor, _IRQ_MODE_DISABLED, PRIORITY_KEEP);
                                                sys_semaphore_destroy(IRQ->line[minor].sem);
                                                IRQ->line[minor].sem = NULL;
                                                IRQ_free_if_unused();
                                        }
                                }
                        } else {
                                IRQ_free_if_unused();
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Release device
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_RELEASE(IRQ, void *device_handle)
{
        u8_t minor = cast(u32_t, device_handle);

        IRQ_configure(minor, _IRQ_MODE_DISABLED, PRIORITY_KEEP);

        int err = sys_semaphore_destroy(IRQ->line[minor].sem);
        if (!err) {
                IRQ->line[minor].sem = NULL;
                IRQ_free_if_unused();
        }

        return err;
}

//==============================================================================
/**
 * @brief Open device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           flags                  file operation flags (O_RDONLY, O_WRONLY, O_RDWR)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_OPEN(IRQ, void *device_handle, u32_t flags)
{
        UNUSED_ARG2(device_handle, flags);

        return ESUCC;
}

//==============================================================================
/**
 * @brief Close device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           force                  device force close (true)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_CLOSE(IRQ, void *device_handle, bool force)
{
        UNUSED_ARG2(device_handle, force);

        return ESUCC;
}

//==============================================================================
/**
 * @brief Write data to device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]          *src                    data source
 * @param[in ]           count                  number of bytes to write
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *wrcnt                  number of written bytes
 * @param[in ]           fattr                  file attributes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_WRITE(IRQ, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        struct vfs_fattr fattr)
{
        UNUSED_ARG6(device_handle, src, count, fpos, wrcnt, fattr);

        return ENOTSUP;
}

//==============================================================================
/**
 * @brief Read data from device
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *dst                    data destination
 * @param[in ]           count                  number of bytes to read
 * @param[in ][out]     *fpos                   file position
 * @param[out]          *rdcnt                  number of read bytes
 * @param[in ]           fattr                  file attributes
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_READ(IRQ, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, struct vfs_fattr fattr)
{
        UNUSED_ARG6(device_handle, dst, count, fpos, rdcnt, fattr);

        return ENOTSUP;
}

//==============================================================================
/**
 * @brief IO control
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_IOCTL(IRQ, void *device_handle, int request, void *arg)
{
        u8_t minor = cast(u32_t, device_handle);
        int err = EINVAL;

        if (arg) {
                switch (request) {
                case IOCTL_IRQ__CATCH: {
                        const u32_t *timeout = arg;
                        if (IRQ->line[minor].sem) {
                                err = sys_semaphore_wait(IRQ->line[minor].sem, *timeout);
                        } else {
                                err = ENODEV;
                        }
                        break;
                }

                case IOCTL_IRQ__TRIGGER: {
                        WRITE_REG(EXTI_SWIER, LINE(minor));
                        err = ESUCC;
                        break;
                }

                case IOCTL_IRQ__CONFIGURE: {
                        const IRQ_config_t *cfg = arg;
                        err = IRQ_configure(minor, cast(enum _IRQ_MODE, *cfg), PRIORITY_KEEP);
                        break;
                }

                case IOCTL_IRQ__CONFIGURE_STR:
                        err = configure_str(minor, arg);
                        break;

                case IOCTL_IRQ__GET_COUNTER: {
                        u32_t *counter = arg;
                        *counter = IRQ->counter[minor];
                        err = ESUCC;
                        break;
                }

                default:
                        err = EBADRQC;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Flush device
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_FLUSH(IRQ, void *device_handle)
{
        UNUSED_ARG1(device_handle);

        return ESUCC;
}

//==============================================================================
/**
 * @brief Device information
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *device_stat            device status
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
API_MOD_STAT(IRQ, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);

        device_stat->st_size = 0;

        return ESUCC;
}

//==============================================================================
/**
 * @brief Converts minor IRQ number (0-15) to NVIC IRQ number
 *
 * @param minor         device minor number
 *
 * @return On success, NVIC IRQ number is returned, otherwise 0.
 */
//==============================================================================
static IRQn_Type IRQ_minor_to_NVIC_IRQn(u8_t minor)
{
        switch (minor) {
        case 0 ... 4:
                return EXTI0_IRQn + minor;
        case 5 ... 9:
                return EXTI9_5_IRQn;
        case 10 ... 15:
                return EXTI15_10_IRQn;
        default:
                return 0;
        }
}

//==============================================================================
/**
 * @brief Function enable or disable selected EXTI interrupt
 *
 * @param minor         IRQ minor number (0-15)
 * @param mode          IRQ mode (edge detector configuration)
 * @param priority      IRQ priority (PRIORITY_KEEP: not changed)
 *
 * @return None
 */
//==============================================================================
static int IRQ_configure(u8_t minor, enum _IRQ_MODE mode, u8_t priority)
{
        IRQn_Type IRQn = IRQ_minor_to_NVIC_IRQn(minor);
        int err = ENODEV;

        if (IRQn != 0) {
                if (mode == _IRQ_MODE_DISABLED) {
                        CLEAR_BIT(EXTI_IMR, LINE(minor));
                        CLEAR_BIT(EXTI_EMR, LINE(minor));

                        switch (IRQn) {
                        case EXTI9_5_IRQn:
                                if ((EXTI_IMR & LINES_9_5_MASK) == 0) {
                                        NVIC_DisableIRQ(IRQn);
                                }
                                break;

                        case EXTI15_10_IRQn:
                                if ((EXTI_IMR & LINES_15_10_MASK) == 0) {
                                        NVIC_DisableIRQ(IRQn);
                                }
                                break;

                        default:
                                NVIC_DisableIRQ(IRQn);
                                break;
                        }

                        err = ESUCC;
                } else {
                        switch (mode) {
                        case _IRQ_MODE_FALLING_EDGE:
                                SET_BIT(EXTI_FTSR, LINE(minor));
                                CLEAR_BIT(EXTI_RTSR, LINE(minor));
                                err = ESUCC;
                                break;

                        case _IRQ_MODE_RISING_EDGE:
                                CLEAR_BIT(EXTI_FTSR, LINE(minor));
                                SET_BIT(EXTI_RTSR, LINE(minor));
                                err = ESUCC;
                                break;

                        case _IRQ_MODE_FALLING_AND_RISING_EDGE:
                                SET_BIT(EXTI_FTSR, LINE(minor));
                                SET_BIT(EXTI_RTSR, LINE(minor));
                                err = ESUCC;
                                break;

                        default:
                                err = ENOTSUP;
                                break;
                        }

                        if (err == ESUCC) {
                                SET_BIT(EXTI_IMR, LINE(minor));
                                SET_BIT(EXTI_EMR, LINE(minor));

                                if (priority != PRIORITY_KEEP) {
                                        NVIC_SetPriority(IRQn, priority);
                                }
                                NVIC_EnableIRQ(IRQn);
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Handle interrupts for selected EXTI line
 *
 * @param minor         IRQ minor number
 *
 * @return true if task woken, otherwise false
 */
//==============================================================================
static bool IRQ_handler(u8_t minor)
{
        if (IRQ && (EXTI_PR & LINE(minor))) {

                WRITE_REG(EXTI_PR, LINE(minor));

                IRQ->counter[minor]++;

                if (IRQ->cb[minor]) {
                        return IRQ->cb[minor](minor, IRQ->line[minor].arg);
                }

                bool woken = false;
                if (IRQ->line[minor].sem) {
                        sys_semaphore_signal_from_ISR(IRQ->line[minor].sem, &woken);
                }
                return woken;
        }

        return false;
}

//==============================================================================
/**
 * @brief Function allocates module memory and configures EXTI ports
 *        (configuration of IRQ module) when module is used first time.
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
static int IRQ_alloc(void)
{
        if (IRQ) {
                return ESUCC;
        }

        int err = sys_zalloc(sizeof(IRQ_t), cast(void *, &IRQ));
        if (!err) {
                IRQ_CLOCK_ENABLE();

                IRQCFG->EXTICR[0] = _IRQ_EXTI0_PORT | _IRQ_EXTI1_PORT | _IRQ_EXTI2_PORT | _IRQ_EXTI3_PORT;
                IRQCFG->EXTICR[1] = _IRQ_EXTI4_PORT | _IRQ_EXTI5_PORT | _IRQ_EXTI6_PORT | _IRQ_EXTI7_PORT;
                IRQCFG->EXTICR[2] = _IRQ_EXTI8_PORT | _IRQ_EXTI9_PORT | _IRQ_EXTI10_PORT | _IRQ_EXTI11_PORT;
                IRQCFG->EXTICR[3] = _IRQ_EXTI12_PORT | _IRQ_EXTI13_PORT | _IRQ_EXTI14_PORT | _IRQ_EXTI15_PORT;
        }

        return err;
}

//==============================================================================
/**
 * @brief Function releases module memory when no line is used.
 */
//==============================================================================
static void IRQ_free_if_unused(void)
{
        if (IRQ) {
                for (int i = 0; i < NUMBER_OF_IRQs; i++) {
                        if (IRQ->line[i].sem || IRQ->cb[i]) {
                                return;
                        }
                }

                sys_free(cast(void *, &IRQ));
        }
}

//==============================================================================
/**
 * @brief  Function attaches callback to EXTI line and enables the line
 *         (driver interface, irq_ddi.h).
 *
 * @param  line         EXTI line (0-15)
 * @param  port         GPIO port of line: 0 for PA, 1 for PB, ...
 * @param  mode         trigger
 * @param  cb           callback
 * @param  arg          callback argument
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _IRQ_DDI_attach(u8_t line, u8_t port, IRQ_config_t mode, _IRQ_DDI_cb_t cb, void *arg)
{
        if ((line >= NUMBER_OF_IRQs) || (port >= NUMBER_OF_PORTS) || (cb == NULL) ||
                (mode == IRQ_CONFIG__IRQ_DISABLED) || (mode > IRQ_CONFIG__TRIGGER_ON_BOTH_EDGES)) {
                return EINVAL;
        }

        int err = IRQ_alloc();
        if (err) {
                return err;
        }

        sys_critical_section_begin();
        {
                if (IRQ->cb[line] || IRQ->line[line].sem) {
                        err = EADDRINUSE;
                } else {
                        IRQ->line[line].arg = arg;
                        IRQ->cb[line] = cb;

                        u32_t shift = (line % 4) * 4;
                        IRQCFG->EXTICR[line / 4] = (IRQCFG->EXTICR[line / 4] & ~(0xFUL << shift)) | ((u32_t)port << shift);
                }
        }
        sys_critical_section_end();

        if (!err) {
                err = IRQ_configure(line, cast(enum _IRQ_MODE, mode), _CPU_IRQ_SAFE_PRIORITY_);
                if (err) {
                        _IRQ_DDI_detach(line);
                }
        } else {
                IRQ_free_if_unused();
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function disables EXTI line and detaches its callback (driver
 *         interface, irq_ddi.h).
 *
 * @param  line         EXTI line (0-15)
 *
 * @return One of errno value (errno.h)
 */
//==============================================================================
int _IRQ_DDI_detach(u8_t line)
{
        if ((line >= NUMBER_OF_IRQs) || (IRQ == NULL) || (IRQ->cb[line] == NULL)) {
                return EINVAL;
        }

        IRQ_configure(line, _IRQ_MODE_DISABLED, PRIORITY_KEEP);

        sys_critical_section_begin();
        {
                IRQ->cb[line] = NULL;
                IRQ->line[line].arg = NULL;
        }
        sys_critical_section_end();

        IRQ_free_if_unused();

        return ESUCC;
}

//==============================================================================
/**
 * @brief EXTI0 IRQ Handler
 */
//==============================================================================
void EXTI0_IRQHandler(void)
{
        sys_thread_yield_from_ISR(IRQ_handler(0));
}

//==============================================================================
/**
 * @brief EXTI1 IRQ Handler
 */
//==============================================================================
void EXTI1_IRQHandler(void)
{
        sys_thread_yield_from_ISR(IRQ_handler(1));
}

//==============================================================================
/**
 * @brief EXTI2 IRQ Handler
 */
//==============================================================================
void EXTI2_IRQHandler(void)
{
        sys_thread_yield_from_ISR(IRQ_handler(2));
}

//==============================================================================
/**
 * @brief EXTI3 IRQ Handler
 */
//==============================================================================
void EXTI3_IRQHandler(void)
{
        sys_thread_yield_from_ISR(IRQ_handler(3));
}

//==============================================================================
/**
 * @brief EXTI4 IRQ Handler
 */
//==============================================================================
void EXTI4_IRQHandler(void)
{
        sys_thread_yield_from_ISR(IRQ_handler(4));
}

//==============================================================================
/**
 * @brief EXTI5-9 IRQ Handler
 */
//==============================================================================
void EXTI9_5_IRQHandler(void)
{
        bool woken = false;

        for (uint i = 5; i <= 9; i++) {
                woken |= IRQ_handler(i);
        }

        sys_thread_yield_from_ISR(woken);
}

//==============================================================================
/**
 * @brief EXTI10-15 IRQ Handler
 */
//==============================================================================
void EXTI15_10_IRQHandler(void)
{
        bool woken = false;

        for (uint i = 10; i <= 15; i++) {
                woken |= IRQ_handler(i);
        }

        sys_thread_yield_from_ISR(woken);
}

//==============================================================================
/**
 * @brief  Function configures interrupt line by configuration string.
 *
 * @param  minor        interrupt line
 * @param  str          configuration string (IOCTL_IRQ__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(u8_t minor, const char *str)
{
        static const char *const TRIGGER[] = {
                [IRQ_CONFIG__IRQ_DISABLED] = "disabled",
                [IRQ_CONFIG__TRIGGER_ON_FALLING_EDGE] = "falling",
                [IRQ_CONFIG__TRIGGER_ON_RISING_EDGE] = "rising",
                [IRQ_CONFIG__TRIGGER_ON_BOTH_EDGES] = "both",
                [IRQ_CONFIG__TRIGGER_ON_LOW_LEVEL] = "low",
                [IRQ_CONFIG__TRIGGER_ON_HIGH_LEVEL] = "high",
        };

        int trigger = sys_opt_get_enum(str, "trigger", TRIGGER, ARRAY_SIZE(TRIGGER), -1);
        if (trigger < 0) {
                return EINVAL;
        }

        return IRQ_configure(minor, cast(enum _IRQ_MODE, trigger), PRIORITY_KEEP);
}

/*==============================================================================
  End of file
==============================================================================*/
