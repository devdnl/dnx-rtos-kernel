/*==============================================================================
File    crypto.c

Author  Daniel Zorychta

Brief   Cryptographic functions for applications (/dev/crypto, cryptodev API).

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
#include "crypto_int.h"
#include "crypto_ioctl.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define MUTEX_TIMEOUT_ms _MAX_DELAY_MS
#define DEFAULT_SESSIONS 16
#define MAX_SESSIONS     256

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct session {
        struct session *next;
        u32_t id;
        dev_lock_t owner;     /* process of session */
        u32_t cipher;         /* enum cryptodev_crypto_op_t or 0 */
        u32_t mac;            /* enum cryptodev_crypto_op_t or 0 */
        _crypto_aes_t *aes;   /* cipher key */
        _crypto_hash_t *hash; /* hash of multi-part data (created at first use) */
        u8_t *mackey;         /* HMAC key */
        u32_t mackeylen;
} session_t;

typedef struct {
        kmtx_t *mutex;
        session_t *sessions;
        u32_t next_id;
        u16_t count;
        u16_t max;
} CRYPTO_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/
static int configure_str(CRYPTO_t *hdl, const char *str);
static void session_free(CRYPTO_t *hdl, session_t **ses);

/*==============================================================================
  Local object
==============================================================================*/
MODULE_NAME(CRYPTO);

/*==============================================================================
  Exported object
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief Initialize device.
 *
 * @param[out]          **device_handle        device allocated memory
 * @param[in ]            major                major device number
 * @param[in ]            minor                minor device number
 * @param[in ]            config               configuration string (NULL: not given)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_INIT(CRYPTO, void **device_handle, u8_t major, u8_t minor, const char *config)
{
        UNUSED_ARG2(major, minor);

        int err = sys_zalloc(sizeof(CRYPTO_t), device_handle);
        if (!err) {
                CRYPTO_t *hdl = *device_handle;
                hdl->max = DEFAULT_SESSIONS;
                hdl->next_id = 1;

                err = sys_mutex_create(KMTX_TYPE_RECURSIVE, &hdl->mutex);
                if (!err && config) {
                        err = configure_str(hdl, config);
                }

                if (err) {
                        if (hdl->mutex) {
                                sys_mutex_destroy(hdl->mutex);
                        }
                        sys_free(device_handle);
                } else {
                        /* hardware is checked at initialization (message of results) */
                        _CRYPTO_DDI_get_hw();
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief Release device.
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_RELEASE(CRYPTO, void *device_handle)
{
        CRYPTO_t *hdl = device_handle;

        int err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT_ms);
        if (!err) {
                while (hdl->sessions) {
                        session_free(hdl, &hdl->sessions);
                }

                sys_mutex_unlock(hdl->mutex);
                sys_mutex_destroy(hdl->mutex);
                sys_free(cast(void **, &hdl));
        }

        return err;
}

//==============================================================================
/**
 * @brief Open device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           flags                  file operation flags (O_RDONLY, O_WRONLY, O_RDWR)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_OPEN(CRYPTO, void *device_handle, u32_t flags)
{
        UNUSED_ARG2(device_handle, flags);
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function releases sessions of processes that do not exist.
 *
 * @param  hdl          device handle (locked)
 */
//==============================================================================
static void collect_sessions(CRYPTO_t *hdl)
{
        session_t **s = &hdl->sessions;

        while (*s) {
                if (!drv_process_exists((*s)->owner)) {
                        session_free(hdl, s);
                } else {
                        s = &(*s)->next;
                }
        }
}

//==============================================================================
/**
 * @brief Close device.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           force                  device force close (true)
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_CLOSE(CRYPTO, void *device_handle, bool force)
{
        UNUSED_ARG1(force);

        CRYPTO_t *hdl = device_handle;

        if (sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT_ms) == ESUCC) {
                collect_sessions(hdl);
                sys_mutex_unlock(hdl->mutex);
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief Write data to device.
 */
//==============================================================================
API_MOD_WRITE(CRYPTO, void *device_handle, const u8_t *src, size_t count, fpos_t *fpos, size_t *wrcnt,
        enum vfs_wr_mode mode)
{
        UNUSED_ARG6(device_handle, src, count, fpos, wrcnt, mode);
        return ENOTSUP;
}

//==============================================================================
/**
 * @brief Read data from device.
 */
//==============================================================================
API_MOD_READ(CRYPTO, void *device_handle, u8_t *dst, size_t count, fpos_t *fpos, size_t *rdcnt, enum vfs_rd_mode mode)
{
        UNUSED_ARG6(device_handle, dst, count, fpos, rdcnt, mode);
        return ENOTSUP;
}

//==============================================================================
/**
 * @brief  Function releases session.
 *
 * @param  hdl          device handle (locked)
 * @param  ses          pointer of session in list (next session on return)
 */
//==============================================================================
static void session_free(CRYPTO_t *hdl, session_t **ses)
{
        session_t *s = *ses;
        *ses = s->next;

        _CRYPTO_DDI_aes_destroy(&s->aes);
        _CRYPTO_DDI_hash_destroy(&s->hash);

        if (s->mackey) {
                _CRYPTO_wipe(s->mackey, s->mackeylen);
                sys_free(cast(void **, &s->mackey));
        }

        sys_free(cast(void **, &s));

        if (hdl->count) {
                hdl->count--;
        }
}

//==============================================================================
/**
 * @brief  Function finds session of current process.
 *
 * @param  hdl          device handle (locked)
 * @param  id           session identifier
 *
 * @return Pointer of session in list, NULL when not found.
 */
//==============================================================================
static session_t **session_find(CRYPTO_t *hdl, u32_t id)
{
        for (session_t **s = &hdl->sessions; *s; s = &(*s)->next) {
                if (((*s)->id == id) && (drv_check_access(&(*s)->owner) == ESUCC)) {
                        return s;
                }
        }

        return NULL;
}

//==============================================================================
/**
 * @brief  Function checks that session identifier is used (any process).
 *
 * @param  hdl          device handle (locked)
 * @param  id           session identifier
 *
 * @return true when used.
 */
//==============================================================================
static bool session_exists(CRYPTO_t *hdl, u32_t id)
{
        for (session_t *s = hdl->sessions; s; s = s->next) {
                if (s->id == id) {
                        return true;
                }
        }

        return false;
}

//==============================================================================
/**
 * @brief  Function returns hash algorithm of session.
 *
 * @param  mac          algorithm (enum cryptodev_crypto_op_t)
 * @param  hmac         HMAC algorithm
 *
 * @return Hash algorithm.
 */
//==============================================================================
static _crypto_hash_alg_t hash_alg(u32_t mac, bool *hmac)
{
        *hmac = (mac == CRYPTO_SHA1_HMAC) || (mac == CRYPTO_SHA2_256_HMAC);
        return ((mac == CRYPTO_SHA1) || (mac == CRYPTO_SHA1_HMAC)) ? _CRYPTO_HASH__SHA1 : _CRYPTO_HASH__SHA256;
}

//==============================================================================
/**
 * @brief  Function creates session (CIOCGSESSION).
 *
 * @param  hdl          device handle (locked)
 * @param  op           session parameters
 *
 * @return One of errno value.
 */
//==============================================================================
static int session_create(CRYPTO_t *hdl, struct session_op *op)
{
        bool cipher = (op->cipher == CRYPTO_AES_ECB) || (op->cipher == CRYPTO_AES_CBC) ||
                (op->cipher == CRYPTO_AES_CTR) || (op->cipher == CRYPTO_AES_GCM);
        bool hash = (op->mac == CRYPTO_SHA1) || (op->mac == CRYPTO_SHA2_256);
        bool hmac = (op->mac == CRYPTO_SHA1_HMAC) || (op->mac == CRYPTO_SHA2_256_HMAC);

        /* one algorithm of session */
        if ((cipher && op->mac) || (!cipher && (op->cipher || (!hash && !hmac)))) {
                return EINVAL;
        }

        if (cipher && (!op->key || ((op->keylen != 16) && (op->keylen != 24) && (op->keylen != 32)))) {
                return EINVAL;
        }

        if (hmac && (!op->mackey || (op->mackeylen == 0) || (op->mackeylen > CRYPTO_HMAC_MAX_KEY_LEN))) {
                return EINVAL;
        }

        collect_sessions(hdl);

        if (hdl->count >= hdl->max) {
                return ENOSPC;
        }

        session_t *s;
        int err = sys_zalloc(sizeof(session_t), cast(void **, &s));
        if (err) {
                return err;
        }

        s->cipher = op->cipher;
        s->mac = op->mac;
        drv_lock(&s->owner);

        if (cipher) {
                err = _CRYPTO_DDI_aes_create(&s->aes, op->key, op->keylen);
        } else if (hmac) {
                err = sys_malloc(op->mackeylen, cast(void **, &s->mackey));
                if (!err) {
                        memcpy(s->mackey, op->mackey, op->mackeylen);
                        s->mackeylen = op->mackeylen;
                }
        }

        if (!err) {
                /* identifier not used by other session */
                do {
                        s->id = hdl->next_id++;
                } while ((s->id == 0) || session_exists(hdl, s->id));

                s->next = hdl->sessions;
                hdl->sessions = s;
                hdl->count++;
                op->ses = s->id;
        } else {
                /* session is not counted yet */
                hdl->count++;
                session_free(hdl, &s);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function computes hash or HMAC (CIOCCRYPT of mac session): one
 *         part (flags 0) or multi-part data (COP_FLAG_UPDATE, COP_FLAG_FINAL,
 *         COP_FLAG_RESET) as cryptodev-linux.
 *
 * @param  s            session
 * @param  op           operation
 *
 * @return One of errno value.
 */
//==============================================================================
static int crypt_hash(session_t *s, struct crypt_op *op)
{
        bool hmac;
        _crypto_hash_alg_t alg = hash_alg(s->mac, &hmac);
        const u8_t *key = hmac ? s->mackey : NULL;
        const u16_t multi = COP_FLAG_UPDATE | COP_FLAG_FINAL | COP_FLAG_RESET;

        if ((op->len && !op->src)) {
                return EINVAL;
        }

        bool final = (op->flags & COP_FLAG_FINAL) || !(op->flags & COP_FLAG_UPDATE) || (op->len == 0);
        if (final && !op->mac) {
                return EINVAL;
        }

        /* one part: hardware when present */
        if (!(op->flags & multi) && !s->hash) {
                return _CRYPTO_DDI_hash(alg, key, s->mackeylen, op->src, op->len, op->mac);
        }

        int err = ESUCC;
        if (!s->hash) {
                err = _CRYPTO_DDI_hash_create(&s->hash, alg, key, s->mackeylen);
        }

        if (!err && (!(op->flags & multi) || (op->flags & COP_FLAG_RESET))) {
                err = _CRYPTO_DDI_hash_reset(s->hash);
        }

        if (!err) {
                err = _CRYPTO_DDI_hash_update(s->hash, op->src, op->len);
        }

        if (!err && final) {
                err = _CRYPTO_DDI_hash_final(s->hash, op->mac);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function encrypts or decrypts data (CIOCCRYPT of cipher session).
 *
 * @param  s            session
 * @param  op           operation
 *
 * @return One of errno value.
 */
//==============================================================================
static int crypt_cipher(session_t *s, struct crypt_op *op)
{
        if ((op->len && (!op->src || !op->dst)) || ((op->op != COP_ENCRYPT) && (op->op != COP_DECRYPT))) {
                return EINVAL;
        }

        bool encrypt = op->op == COP_ENCRYPT;
        u8_t iv[_CRYPTO_AES_BLOCK_SIZE];
        int err;

        switch (s->cipher) {
        case CRYPTO_AES_ECB:
                err = (op->len % _CRYPTO_AES_BLOCK_SIZE)
                        ? EINVAL
                        : _CRYPTO_DDI_aes_ecb(s->aes, encrypt, op->src, op->dst, op->len);
                break;

        case CRYPTO_AES_CBC:
        case CRYPTO_AES_CTR:
                if (!op->iv || ((s->cipher == CRYPTO_AES_CBC) && (op->len % _CRYPTO_AES_BLOCK_SIZE))) {
                        err = EINVAL;
                        break;
                }

                memcpy(iv, op->iv, sizeof(iv));

                if (s->cipher == CRYPTO_AES_CBC) {
                        err = _CRYPTO_DDI_aes_cbc(s->aes, encrypt, iv, op->src, op->dst, op->len);
                } else {
                        err = _CRYPTO_DDI_aes_ctr(s->aes, iv, op->src, op->dst, op->len);
                }

                if (!err && (op->flags & COP_FLAG_WRITE_IV)) {
                        memcpy(op->iv, iv, sizeof(iv));
                }
                break;

        default:
                /* GCM: CIOCAUTHCRYPT */
                err = EINVAL;
                break;
        }

        _CRYPTO_wipe(iv, sizeof(iv));

        return err;
}

//==============================================================================
/**
 * @brief  Function encrypts or decrypts data with authentication
 *         (CIOCAUTHCRYPT, AES-GCM).
 *
 * @param  s            session
 * @param  op           operation
 *
 * @return One of errno value.
 */
//==============================================================================
static int auth_crypt(session_t *s, struct crypt_auth_op *op)
{
        u32_t tag_len = op->tag_len ? op->tag_len : _CRYPTO_GCM_TAG_SIZE;
        u32_t iv_len = op->iv_len ? op->iv_len : 12;

        if ((s->cipher != CRYPTO_AES_GCM) || op->flags || !op->iv || (tag_len < 4) ||
                (tag_len > _CRYPTO_GCM_TAG_SIZE) || (op->auth_len && !op->auth_src) || !op->dst ||
                (op->len && !op->src) || ((op->op != COP_ENCRYPT) && (op->op != COP_DECRYPT))) {
                return EINVAL;
        }

        int err;

        if (op->op == COP_ENCRYPT) {
                /* cipher text and tag */
                err = _CRYPTO_DDI_aes_gcm(s->aes, true, op->iv, iv_len, op->auth_src, op->auth_len, op->src, op->dst,
                        op->len, &op->dst[op->len], tag_len);
                op->tag = &op->dst[op->len];
        } else {
                if (op->len < tag_len) {
                        return EINVAL;
                }

                /* tag at the end of source */
                u32_t len = op->len - tag_len;
                u8_t tag[_CRYPTO_GCM_TAG_SIZE];
                memcpy(tag, &op->src[len], tag_len);

                err = _CRYPTO_DDI_aes_gcm(s->aes, false, op->iv, iv_len, op->auth_src, op->auth_len, op->src, op->dst,
                        len, tag, tag_len);
                op->tag = &op->dst[len];
        }

        op->tag_len = tag_len;

        return err;
}

//==============================================================================
/**
 * @brief  Function writes information of session (CIOCGSESSINFO).
 *
 * @param  s            session
 * @param  info         information
 */
//==============================================================================
static void session_info(session_t *s, struct session_info_op *info)
{
        const char *name = "";
        u32_t hw_flag = 0;

        switch (s->cipher ? s->cipher : s->mac) {
        case CRYPTO_AES_ECB:
                name = "ecb(aes)";
                hw_flag = _CRYPTO_HW__AES;
                break;
        case CRYPTO_AES_CBC:
                name = "cbc(aes)";
                hw_flag = _CRYPTO_HW__AES;
                break;
        case CRYPTO_AES_CTR:
                name = "ctr(aes)";
                hw_flag = _CRYPTO_HW__AES_CTR;
                break;
        case CRYPTO_AES_GCM:
                name = "gcm(aes)";
                hw_flag = _CRYPTO_HW__AES_GCM;
                break;
        case CRYPTO_SHA1:
                name = "sha1";
                hw_flag = _CRYPTO_HW__SHA1;
                break;
        case CRYPTO_SHA2_256:
                name = "sha256";
                hw_flag = _CRYPTO_HW__SHA256;
                break;
        case CRYPTO_SHA1_HMAC:
                name = "hmac(sha1)";
                hw_flag = _CRYPTO_HW__SHA1;
                break;
        case CRYPTO_SHA2_256_HMAC:
                name = "hmac(sha256)";
                hw_flag = _CRYPTO_HW__SHA256;
                break;
        }

        bool hw = (_CRYPTO_DDI_get_hw() & hw_flag) != 0;
        struct alg_info *alg = s->cipher ? &info->cipher_info : &info->hash_info;

        memset(&info->cipher_info, 0, sizeof(info->cipher_info));
        memset(&info->hash_info, 0, sizeof(info->hash_info));
        sys_strlcpy(alg->cra_name, name, sizeof(alg->cra_name));
        sys_strfmt(alg->cra_driver_name, sizeof(alg->cra_driver_name), "%s-%s", name, hw ? "stm32" : "dnx");
        info->alignmask = 0;
        info->flags = hw ? SIOP_FLAG_KERNEL_DRIVER_ONLY : 0;
}

//==============================================================================
/**
 * @brief IO control.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[in ]           request                request
 * @param[in ][out]     *arg                    request's argument
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_IOCTL(CRYPTO, void *device_handle, int request, void *arg)
{
        CRYPTO_t *hdl = device_handle;

        if (!arg) {
                return EINVAL;
        }

        int err = sys_mutex_lock(hdl->mutex, MUTEX_TIMEOUT_ms);
        if (err) {
                return err;
        }

        session_t **s = NULL;

        switch (request) {
        case IOCTL_CRYPTO__CONFIGURE_STR:
                err = configure_str(hdl, arg);
                break;

        case IOCTL_CRYPTO__GET_SESSION:
                err = session_create(hdl, arg);
                break;

        case IOCTL_CRYPTO__FREE_SESSION:
                s = session_find(hdl, *cast(u32_t *, arg));
                if (s) {
                        session_free(hdl, s);
                } else {
                        err = EINVAL;
                }
                break;

        case IOCTL_CRYPTO__CRYPT: {
                struct crypt_op *op = arg;
                s = session_find(hdl, op->ses);
                if (!s) {
                        err = EINVAL;
                } else if ((*s)->mac) {
                        err = crypt_hash(*s, op);
                } else {
                        err = crypt_cipher(*s, op);
                }
                break;
        }

        case IOCTL_CRYPTO__AUTH_CRYPT: {
                struct crypt_auth_op *op = arg;
                s = session_find(hdl, op->ses);
                err = s ? auth_crypt(*s, op) : EINVAL;
                break;
        }

        case IOCTL_CRYPTO__GET_SESSION_INFO: {
                struct session_info_op *info = arg;
                s = session_find(hdl, info->ses);
                if (s) {
                        session_info(*s, info);
                } else {
                        err = EINVAL;
                }
                break;
        }

        case IOCTL_CRYPTO__GET_ASYM_FEATURES:
                *cast(u32_t *, arg) = 0;
                break;

        default:
                err = EBADRQC;
                break;
        }

        sys_mutex_unlock(hdl->mutex);

        return err;
}

//==============================================================================
/**
 * @brief Flush device.
 *
 * @param[in ]          *device_handle          device allocated memory
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_FLUSH(CRYPTO, void *device_handle)
{
        UNUSED_ARG1(device_handle);
        return ESUCC;
}

//==============================================================================
/**
 * @brief Device information.
 *
 * @param[in ]          *device_handle          device allocated memory
 * @param[out]          *device_stat            device status
 *
 * @return One of errno value (errno.h).
 */
//==============================================================================
API_MOD_STAT(CRYPTO, void *device_handle, struct vfs_dev_stat *device_stat)
{
        UNUSED_ARG1(device_handle);
        device_stat->st_size = 0;
        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function configures device by configuration string.
 *
 * @param  hdl          device handle
 * @param  str          configuration string (IOCTL_CRYPTO__CONFIGURE_STR)
 *
 * @return One of errno value.
 */
//==============================================================================
static int configure_str(CRYPTO_t *hdl, const char *str)
{
        int sessions = sys_opt_get_int(str, "sessions", DEFAULT_SESSIONS);

        if ((sessions < 1) || (sessions > MAX_SESSIONS)) {
                return EINVAL;
        }

        hdl->max = sessions;
        return ESUCC;
}

/*==============================================================================
  End of file
==============================================================================*/
