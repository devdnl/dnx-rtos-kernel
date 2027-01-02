/*==============================================================================
File    luks1.c

Author  Daniel Zorychta

Brief   LUKS1 volume header of the CRYPT driver (format of Linux cryptsetup):
        format, open, key slots.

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

/*
 * LUKS1 header (big endian, 592 bytes, sector 0):
 *   magic "LUKS\xBA\xBE", version 1, cipher name, cipher mode, hash
 *   (32 bytes each), data offset [sectors], volume key size [bytes], volume
 *   key digest (PBKDF2, 20 bytes), its salt and iterations, UUID (40 bytes),
 *   8 key slots: state, PBKDF2 iterations and salt, offset of key material
 *   [sectors], number of stripes (4000).
 *
 * Key material of slot: volume key split by the anti-forensic splitter (AF:
 * 4000 stripes of volume key size, hash diffusion between stripes), encrypted
 * by the cipher of volume with the key derived from passphrase by PBKDF2
 * (sector numbers from the beginning of key material).
 *
 * Layout created by format is the same as of cryptsetup: key material of
 * slots aligned to 4096 bytes after the header, data aligned to 1 MiB.
 */

/*==============================================================================
  Include files
==============================================================================*/
#include "crypt.h"

/*==============================================================================
  Local macros
==============================================================================*/
#define HDR_SIZE          592
#define SLOT_OFFSET       208
#define SLOT_SIZE         48
#define SLOT_ACTIVE       0x00AC71F3
#define SLOT_INACTIVE     0x0000DEAD
#define STRIPES           4000
#define DIGEST_SIZE       20
#define SALT_SIZE         32
#define NAME_SIZE         32
#define UUID_SIZE         40
#define ALIGN_KEYSLOTS    8    /* sectors (4096 bytes) */
#define DEFAULT_ALIGN     2048 /* sectors (1 MiB) */
#define DEFAULT_ITER_TIME 1000 /* ms */
#define MIN_ITERATIONS    1000
#define BENCHMARK_TIME    100 /* ms */
#define DEFAULT_CIPHER    "aes-xts-plain64"
#define DEFAULT_HASH      "sha256"

/*==============================================================================
  Local object types
==============================================================================*/
typedef struct {
        u32_t active;
        u32_t iterations;
        u8_t salt[SALT_SIZE];
        u32_t offset;
        u32_t stripes;
} slot_t;

typedef struct {
        char cipher_name[NAME_SIZE + 1];
        char cipher_mode[NAME_SIZE + 1];
        char hash[NAME_SIZE + 1];
        u32_t payload;
        u32_t key_bytes;
        u8_t mk_digest[DIGEST_SIZE];
        u8_t mk_salt[SALT_SIZE];
        u32_t mk_iterations;
        char uuid[UUID_SIZE + 1];
        slot_t slot[CRYPT_SLOTS];
        _crypto_hash_alg_t alg;
        crypt_mode_t mode;
        bool supported;
} hdr_t;

/** Work memory of operation. */
typedef struct {
        hdr_t hdr;
        crypt_cipher_t cipher; /* cipher of key material */
        u8_t raw[HDR_SIZE];
        u8_t mk[CRYPT_MAX_KEY_BYTES];      /* volume key */
        u8_t derived[CRYPT_MAX_KEY_BYTES]; /* key of key material */
        u8_t af[CRYPT_MAX_KEY_BYTES];      /* AF: diffused stripes */
        u8_t stripe[CRYPT_MAX_KEY_BYTES];  /* AF: stripe divided by buffers */
        u8_t digest[_CRYPTO_HASH_MAX_SIZE];
        u8_t block[4 + _CRYPTO_HASH_MAX_SIZE]; /* AF: block number and block of diffusion */
        kfile_t *random;
} work_t;

/** Progress of AF merge or split (stripes divided by work buffers). */
typedef struct {
        u32_t stripe; /* stripe number */
        size_t pos;   /* position in stripe */
} af_t;

/*==============================================================================
  Local function prototypes
==============================================================================*/

/*==============================================================================
  Local objects
==============================================================================*/
MODULE_NAME(CRYPT);

static const u8_t MAGIC[6] = {'L', 'U', 'K', 'S', 0xBA, 0xBE};

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Function definitions
==============================================================================*/

//==============================================================================
/**
 * @brief  Function reads big-endian 32-bit number.
 */
//==============================================================================
static u32_t get_be32(const u8_t *p)
{
        return (cast(u32_t, p[0]) << 24) | (cast(u32_t, p[1]) << 16) | (cast(u32_t, p[2]) << 8) | p[3];
}

//==============================================================================
/**
 * @brief  Function writes big-endian 32-bit number.
 */
//==============================================================================
static void put_be32(u8_t *p, u32_t v)
{
        p[0] = v >> 24;
        p[1] = v >> 16;
        p[2] = v >> 8;
        p[3] = v;
}

//==============================================================================
/**
 * @brief  Function reads data of device.
 *
 * @param  io           device and buffer
 * @param  offset       offset [bytes]
 * @param  buf          buffer
 * @param  len          number of bytes
 *
 * @return One of errno value.
 */
//==============================================================================
static int dev_read(const crypt_luks1_io_t *io, u64_t offset, u8_t *buf, size_t len)
{
        size_t rdcnt = 0;
        int err = sys_fseek(io->dev, offset, VFS_SEEK_SET);
        if (!err) {
                err = sys_fread(buf, len, &rdcnt, io->dev);
        }

        return err ? err : ((rdcnt == len) ? ESUCC : EIO);
}

//==============================================================================
/**
 * @brief  Function writes data to device.
 *
 * @param  io           device and buffer
 * @param  offset       offset [bytes]
 * @param  buf          buffer
 * @param  len          number of bytes
 *
 * @return One of errno value.
 */
//==============================================================================
static int dev_write(const crypt_luks1_io_t *io, u64_t offset, const u8_t *buf, size_t len)
{
        size_t wrcnt = 0;
        int err = sys_fseek(io->dev, offset, VFS_SEEK_SET);
        if (!err) {
                err = sys_fwrite(buf, len, &wrcnt, io->dev);
        }

        return err ? err : ((wrcnt == len) ? ESUCC : EIO);
}

//==============================================================================
/**
 * @brief  Function reads random data.
 *
 * @param  w            work memory (random source opened)
 * @param  buf          buffer
 * @param  len          number of bytes
 *
 * @return One of errno value.
 */
//==============================================================================
static int get_random(work_t *w, u8_t *buf, size_t len)
{
        while (len) {
                size_t rdcnt = 0;
                int err = sys_fread(buf, len, &rdcnt, w->random);
                if (err) {
                        return err;
                }
                if (rdcnt == 0) {
                        return EIO;
                }
                buf += rdcnt;
                len -= rdcnt;
        }

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function copies text field of header (NUL terminated).
 */
//==============================================================================
static void get_text(char *dst, const u8_t *src, size_t size)
{
        memcpy(dst, src, size);
        dst[size] = '\0';
}

//==============================================================================
/**
 * @brief  Function compares memory in constant time.
 *
 * @return true when equal.
 */
//==============================================================================
static bool equal(const u8_t *a, const u8_t *b, size_t len)
{
        u8_t diff = 0;
        while (len--) {
                diff |= *a++ ^ *b++;
        }
        return diff == 0;
}

//==============================================================================
/**
 * @brief  Function returns number of sectors of key material.
 *
 * @param  key_bytes    volume key size
 *
 * @return Number of sectors.
 */
//==============================================================================
static u32_t material_sectors(u32_t key_bytes)
{
        return (key_bytes * STRIPES + CRYPT_SECTOR_SIZE - 1) / CRYPT_SECTOR_SIZE;
}

//==============================================================================
/**
 * @brief  Function reads and checks header of volume.
 *
 * @param  io           device and buffer
 * @param  w            work memory (hdr: header)
 *
 * @return One of errno value (EMEDIUMTYPE: not a LUKS1 volume).
 */
//==============================================================================
static int read_header(const crypt_luks1_io_t *io, work_t *w)
{
        int err = dev_read(io, 0, w->raw, HDR_SIZE);
        if (err) {
                return err;
        }

        const u8_t *raw = w->raw;
        hdr_t *hdr = &w->hdr;

        if ((memcmp(raw, MAGIC, sizeof(MAGIC)) != 0) || (raw[6] != 0) || (raw[7] != 1)) {
                return EMEDIUMTYPE;
        }

        get_text(hdr->cipher_name, &raw[8], NAME_SIZE);
        get_text(hdr->cipher_mode, &raw[40], NAME_SIZE);
        get_text(hdr->hash, &raw[72], NAME_SIZE);
        hdr->payload = get_be32(&raw[104]);
        hdr->key_bytes = get_be32(&raw[108]);
        memcpy(hdr->mk_digest, &raw[112], DIGEST_SIZE);
        memcpy(hdr->mk_salt, &raw[132], SALT_SIZE);
        hdr->mk_iterations = get_be32(&raw[164]);
        get_text(hdr->uuid, &raw[168], UUID_SIZE);

        for (int i = 0; i < CRYPT_SLOTS; i++) {
                const u8_t *s = &raw[SLOT_OFFSET + i * SLOT_SIZE];
                slot_t *slot = &hdr->slot[i];

                slot->active = get_be32(&s[0]);
                slot->iterations = get_be32(&s[4]);
                memcpy(slot->salt, &s[8], SALT_SIZE);
                slot->offset = get_be32(&s[40]);
                slot->stripes = get_be32(&s[44]);
        }

        hdr->supported = (hdr->key_bytes > 0) && (hdr->key_bytes <= CRYPT_MAX_KEY_BYTES) &&
                (_CRYPT_HASH__get_alg(hdr->hash, &hdr->alg) == ESUCC) &&
                (_CRYPT_CIPHER__get_mode(hdr->cipher_name, hdr->cipher_mode, hdr->key_bytes, &hdr->mode) == ESUCC);

        return ESUCC;
}

//==============================================================================
/**
 * @brief  Function writes header of volume.
 *
 * @param  io           device and buffer
 * @param  w            work memory (hdr: header)
 *
 * @return One of errno value.
 */
//==============================================================================
static int write_header(const crypt_luks1_io_t *io, work_t *w)
{
        u8_t *raw = w->raw;
        const hdr_t *hdr = &w->hdr;

        memset(raw, 0, HDR_SIZE);
        memcpy(raw, MAGIC, sizeof(MAGIC));
        raw[7] = 1;
        memcpy(&raw[8], hdr->cipher_name, strnlen(hdr->cipher_name, NAME_SIZE));
        memcpy(&raw[40], hdr->cipher_mode, strnlen(hdr->cipher_mode, NAME_SIZE));
        memcpy(&raw[72], hdr->hash, strnlen(hdr->hash, NAME_SIZE));
        put_be32(&raw[104], hdr->payload);
        put_be32(&raw[108], hdr->key_bytes);
        memcpy(&raw[112], hdr->mk_digest, DIGEST_SIZE);
        memcpy(&raw[132], hdr->mk_salt, SALT_SIZE);
        put_be32(&raw[164], hdr->mk_iterations);
        memcpy(&raw[168], hdr->uuid, strnlen(hdr->uuid, UUID_SIZE));

        for (int i = 0; i < CRYPT_SLOTS; i++) {
                u8_t *s = &raw[SLOT_OFFSET + i * SLOT_SIZE];
                const slot_t *slot = &hdr->slot[i];

                put_be32(&s[0], slot->active);
                put_be32(&s[4], slot->iterations);
                memcpy(&s[8], slot->salt, SALT_SIZE);
                put_be32(&s[40], slot->offset);
                put_be32(&s[44], slot->stripes);
        }

        int err = dev_write(io, 0, raw, HDR_SIZE);
        if (!err) {
                err = sys_fflush(io->dev);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function checks that key slot can be used (key material after
 *         header, before data).
 *
 * @param  hdr          header
 * @param  s            slot number
 *
 * @return true when slot is valid.
 */
//==============================================================================
static bool slot_valid(const hdr_t *hdr, int s)
{
        const slot_t *slot = &hdr->slot[s];

        return (slot->stripes == STRIPES) && (slot->offset >= ALIGN_KEYSLOTS) &&
                (cast(u64_t, slot->offset) + material_sectors(hdr->key_bytes) <= hdr->payload);
}

//==============================================================================
/**
 * @brief  Function diffuses buffer by hash (AF of cryptsetup): each block of
 *         digest size is replaced by hash of block number (big endian) and
 *         block, the last block is shortened.
 *
 * @param  w            work memory (header: hash)
 * @param  buf          buffer (volume key size)
 *
 * @return One of errno value.
 */
//==============================================================================
static int diffuse(work_t *w, u8_t *buf)
{
        const size_t hlen = _CRYPTO_DDI_hash_size(w->hdr.alg);
        const size_t size = w->hdr.key_bytes;
        int err = ESUCC;

        for (u32_t i = 0; !err && ((i * hlen) < size); i++) {
                size_t len = min(hlen, size - i * hlen);

                w->block[0] = i >> 24;
                w->block[1] = i >> 16;
                w->block[2] = i >> 8;
                w->block[3] = i;
                memcpy(&w->block[4], &buf[i * hlen], len);

                err = _CRYPTO_DDI_hash(w->hdr.alg, NULL, 0, w->block, 4 + len, w->digest);
                memcpy(&buf[i * hlen], w->digest, len);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function adds bytes of key material to AF merge. Result (volume key
 *         candidate) is in w->af after the last stripe.
 *
 * @param  w            work memory
 * @param  af           progress
 * @param  data         key material (decrypted)
 * @param  len          number of bytes
 *
 * @return One of errno value.
 */
//==============================================================================
static int af_merge(work_t *w, af_t *af, const u8_t *data, size_t len)
{
        const size_t kb = w->hdr.key_bytes;

        int err = ESUCC;

        while (!err && len && (af->stripe < STRIPES)) {
                size_t n = min(len, kb - af->pos);
                for (size_t i = 0; i < n; i++) {
                        w->af[af->pos + i] ^= data[i];
                }

                af->pos += n;
                data += n;
                len -= n;

                if (af->pos == kb) {
                        af->pos = 0;
                        if (af->stripe < (STRIPES - 1)) {
                                err = diffuse(w, w->af);
                        }
                        af->stripe++;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function creates part of key material by AF split of volume key:
 *         random stripes, the last stripe is volume key XORed with diffused
 *         stripes.
 *
 * @param  w            work memory (mk: volume key)
 * @param  af           progress
 * @param  data         buffer of key material (random data on input)
 * @param  len          number of bytes
 *
 * @return One of errno value.
 */
//==============================================================================
static int af_split(work_t *w, af_t *af, u8_t *data, size_t len)
{
        const size_t kb = w->hdr.key_bytes;

        int err = ESUCC;

        while (!err && len && (af->stripe < STRIPES)) {
                size_t n = min(len, kb - af->pos);

                for (size_t i = 0; i < n; i++) {
                        if (af->stripe < (STRIPES - 1)) {
                                w->af[af->pos + i] ^= data[i];
                        } else {
                                data[i] = w->mk[af->pos + i] ^ w->af[af->pos + i];
                        }
                }

                af->pos += n;
                data += n;
                len -= n;

                if (af->pos == kb) {
                        af->pos = 0;
                        if (af->stripe < (STRIPES - 1)) {
                                err = diffuse(w, w->af);
                        }
                        af->stripe++;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function opens key slot by passphrase: volume key in w->mk.
 *
 * @param  io           device and buffer
 * @param  w            work memory (header read)
 * @param  pass         passphrase
 * @param  pass_len     passphrase length
 * @param  s            slot number
 *
 * @return One of errno value (EACCES: wrong passphrase).
 */
//==============================================================================
static int open_slot(const crypt_luks1_io_t *io, work_t *w, const void *pass, size_t pass_len, int s)
{
        const hdr_t *hdr = &w->hdr;
        const slot_t *slot = &hdr->slot[s];
        const size_t kb = hdr->key_bytes;

        if ((slot->active != SLOT_ACTIVE) || !slot_valid(hdr, s) || (slot->iterations == 0)) {
                return EACCES;
        }

        int err = _CRYPTO_DDI_pbkdf2(hdr->alg, pass, pass_len, slot->salt, SALT_SIZE, slot->iterations, w->derived, kb);
        if (!err) {
                err = _CRYPT_CIPHER__init(&w->cipher, hdr->mode, w->derived, kb);
        }

        const u32_t sectors = material_sectors(kb);
        const u32_t chunk = io->buf_size / CRYPT_SECTOR_SIZE;
        size_t material = kb * STRIPES;
        af_t af = {0, 0};

        memset(w->af, 0, sizeof(w->af));

        for (u32_t sec = 0; !err && (sec < sectors); sec += chunk) {
                u32_t n = min(chunk, sectors - sec);

                err = dev_read(io, cast(u64_t, slot->offset + sec) * CRYPT_SECTOR_SIZE, io->buf, n * CRYPT_SECTOR_SIZE);
                if (!err) {
                        err = _CRYPT_CIPHER__crypt(&w->cipher, false, io->buf, n, sec);
                }

                if (!err) {
                        size_t len = min(material, n * CRYPT_SECTOR_SIZE);
                        err = af_merge(w, &af, io->buf, len);
                        material -= len;
                }
        }

        _CRYPT_wipe(io->buf, io->buf_size);

        if (!err) {
                err = _CRYPTO_DDI_pbkdf2(hdr->alg, w->af, kb, hdr->mk_salt, SALT_SIZE, hdr->mk_iterations, w->digest,
                        DIGEST_SIZE);
        }

        if (!err) {
                if (equal(w->digest, hdr->mk_digest, DIGEST_SIZE)) {
                        memcpy(w->mk, w->af, kb);
                } else {
                        err = EACCES;
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function opens any key slot (or selected slot) by passphrase:
 *         volume key in w->mk.
 *
 * @param  io           device and buffer
 * @param  w            work memory (header read)
 * @param  pass         passphrase
 * @param  pass_len     passphrase length
 * @param  slot         slot number (-1: any)
 * @param  opened       opened slot (can be NULL)
 *
 * @return One of errno value (EACCES: wrong passphrase).
 */
//==============================================================================
static int open_any_slot(const crypt_luks1_io_t *io, work_t *w, const void *pass, size_t pass_len, int slot,
        int *opened)
{
        if (!pass || (pass_len == 0) || (pass_len > CRYPT_MAX_PASSPHRASE) || (slot < -1) || (slot >= CRYPT_SLOTS)) {
                return EINVAL;
        }

        if (!w->hdr.supported) {
                return ENOTSUP;
        }

        if ((slot >= 0) && (w->hdr.slot[slot].active != SLOT_ACTIVE)) {
                return ENOENT;
        }

        int err = EACCES;

        for (int s = 0; (s < CRYPT_SLOTS) && (err == EACCES); s++) {
                if (((slot < 0) || (s == slot)) && (w->hdr.slot[s].active == SLOT_ACTIVE)) {
                        err = open_slot(io, w, pass, pass_len, s);
                        if (!err && opened) {
                                *opened = s;
                        }
                }
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function returns PBKDF2 iterations of key slot: selected number or
 *         number measured for selected time.
 *
 * @param  w            work memory (header: hash, volume key size)
 * @param  iterations   selected number of iterations (0: measured)
 * @param  iter_time    time [ms] (0: default)
 * @param  result       number of iterations
 *
 * @return One of errno value.
 */
//==============================================================================
static int get_iterations(work_t *w, u32_t iterations, u32_t iter_time, u32_t *result)
{
        if (iterations) {
                *result = max(iterations, cast(u32_t, MIN_ITERATIONS));
                return ESUCC;
        }

        if (iter_time == 0) {
                iter_time = DEFAULT_ITER_TIME;
        }

        /* derivation of volume key size (as key of slot), iterations doubled until measurable time */
        u32_t n = MIN_ITERATIONS;
        u32_t ms = 0;
        int err = ESUCC;

        while (!err && (ms < BENCHMARK_TIME) && (n < (UINT32_MAX / 2))) {
                n *= 2;
                clock_t t = sys_get_uptime_ms();
                err = _CRYPTO_DDI_pbkdf2(w->hdr.alg, "dnx", 3, w->hdr.mk_salt, SALT_SIZE, n, w->derived,
                        w->hdr.key_bytes);
                ms = sys_get_uptime_ms() - t;
        }

        if (!err) {
                u64_t it = (cast(u64_t, n) * iter_time) / max(ms, cast(u32_t, 1));
                *result = cast(u32_t, max(min(it, cast(u64_t, UINT32_MAX)), cast(u64_t, MIN_ITERATIONS)));
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function writes key slot: key material of volume key (w->mk) and
 *         header (slot state).
 *
 * @param  io           device and buffer
 * @param  w            work memory (header, volume key, random source)
 * @param  s            slot number
 * @param  pass         passphrase
 * @param  pass_len     passphrase length
 * @param  iterations   PBKDF2 iterations
 *
 * @return One of errno value.
 */
//==============================================================================
static int write_slot(const crypt_luks1_io_t *io, work_t *w, int s, const void *pass, size_t pass_len, u32_t iterations)
{
        hdr_t *hdr = &w->hdr;
        slot_t *slot = &hdr->slot[s];
        const size_t kb = hdr->key_bytes;

        int err = get_random(w, slot->salt, SALT_SIZE);
        if (!err) {
                err = _CRYPTO_DDI_pbkdf2(hdr->alg, pass, pass_len, slot->salt, SALT_SIZE, iterations, w->derived, kb);
        }
        if (!err) {
                err = _CRYPT_CIPHER__init(&w->cipher, hdr->mode, w->derived, kb);
        }

        const u32_t sectors = material_sectors(kb);
        const u32_t chunk = io->buf_size / CRYPT_SECTOR_SIZE;
        size_t material = kb * STRIPES;
        af_t af = {0, 0};

        memset(w->af, 0, sizeof(w->af));

        for (u32_t sec = 0; !err && (sec < sectors); sec += chunk) {
                u32_t n = min(chunk, sectors - sec);
                size_t size = n * CRYPT_SECTOR_SIZE;
                size_t len = min(material, size);

                memset(io->buf, 0, size);
                err = get_random(w, io->buf, len);
                if (!err) {
                        err = af_split(w, &af, io->buf, len);
                        material -= len;
                }

                if (!err) {
                        err = _CRYPT_CIPHER__crypt(&w->cipher, true, io->buf, n, sec);
                }

                if (!err) {
                        err = dev_write(io, cast(u64_t, slot->offset + sec) * CRYPT_SECTOR_SIZE, io->buf, size);
                }
        }

        _CRYPT_wipe(io->buf, io->buf_size);

        if (!err) {
                err = sys_fflush(io->dev);
        }

        if (!err) {
                slot->active = SLOT_ACTIVE;
                slot->iterations = iterations;
                err = write_header(io, w);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function allocates work memory and reads header.
 *
 * @param  io           device and buffer
 * @param  w            work memory
 * @param  random       open source of random data
 *
 * @return One of errno value (EMEDIUMTYPE: not a LUKS1 volume).
 */
//==============================================================================
static int begin(const crypt_luks1_io_t *io, work_t **w, bool random)
{
        if (io->buf_size < CRYPT_SECTOR_SIZE) {
                return EINVAL;
        }

        int err = sys_zalloc(sizeof(work_t), cast(void **, w));
        if (err) {
                return err;
        }

        if (random) {
                err = sys_fopen(io->random, O_RDONLY, 0, &(*w)->random);
        }

        if (!err) {
                err = read_header(io, *w);
        }

        return err;
}

//==============================================================================
/**
 * @brief  Function wipes and releases work memory.
 *
 * @param  w            work memory
 */
//==============================================================================
static void end(work_t **w)
{
        if (*w) {
                if ((*w)->random) {
                        sys_fclose((*w)->random);
                }
                _CRYPT_CIPHER__deinit(&(*w)->cipher);
                _CRYPT_wipe(*w, sizeof(work_t));
                sys_free(cast(void **, w));
        }
}

//==============================================================================
/**
 * @brief  Function opens volume: volume key and parameters of data.
 *
 * @param  io           device and buffer
 * @param  pass         passphrase
 * @param  pass_len     passphrase length
 * @param  slot         key slot (-1: any)
 * @param  vol          parameters of opened volume
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPT_LUKS1__open(const crypt_luks1_io_t *io, const void *pass, size_t pass_len, int slot,
        crypt_luks1_volume_t *vol)
{
        work_t *w = NULL;
        int err = begin(io, &w, false);
        if (!err) {
                err = open_any_slot(io, w, pass, pass_len, slot, &vol->slot);
        }

        if (!err) {
                vol->mode = w->hdr.mode;
                vol->key_bytes = w->hdr.key_bytes;
                vol->payload = w->hdr.payload;
                memcpy(vol->key, w->mk, w->hdr.key_bytes);
        }

        end(&w);

        return err;
}

//==============================================================================
/**
 * @brief  Function formats device as LUKS1 volume.
 *
 * @param  io           device and buffer
 * @param  fmt          parameters
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPT_LUKS1__format(const crypt_luks1_io_t *io, const CRYPT_format_t *fmt)
{
        if (!fmt->key || (fmt->key_len == 0) || (fmt->key_len > CRYPT_MAX_PASSPHRASE) ||
                (io->buf_size < CRYPT_SECTOR_SIZE)) {
                return EINVAL;
        }

        work_t *w;
        int err = sys_zalloc(sizeof(work_t), cast(void **, &w));
        if (err) {
                return err;
        }

        hdr_t *hdr = &w->hdr;

        /* cipher specification: <name>-<mode> */
        const char *spec = fmt->cipher ? fmt->cipher : DEFAULT_CIPHER;
        const char *dash = strchr(spec, '-');
        if (!dash || (cast(size_t, dash - spec) > NAME_SIZE) || (strlen(dash + 1) > NAME_SIZE)) {
                err = EINVAL;
        } else {
                memcpy(hdr->cipher_name, spec, dash - spec);
                sys_strlcpy(hdr->cipher_mode, dash + 1, sizeof(hdr->cipher_mode));
        }

        if (!err) {
                bool xts = strncmp(hdr->cipher_mode, "xts", 3) == 0;
                u32_t bits = fmt->key_size ? fmt->key_size : (xts ? 512 : 256);
                hdr->key_bytes = bits / 8;
                err = ((bits % 8) == 0)
                        ? _CRYPT_CIPHER__get_mode(hdr->cipher_name, hdr->cipher_mode, hdr->key_bytes, &hdr->mode)
                        : EINVAL;
        }

        if (!err) {
                sys_strlcpy(hdr->hash, fmt->hash ? fmt->hash : DEFAULT_HASH, sizeof(hdr->hash));
                err = _CRYPT_HASH__get_alg(hdr->hash, &hdr->alg);
        }

        /* layout: key material of slots aligned to 4096 bytes, data aligned */
        struct stat st;
        if (!err) {
                u32_t align = fmt->align ? fmt->align : DEFAULT_ALIGN;
                u32_t step = (material_sectors(hdr->key_bytes) + ALIGN_KEYSLOTS - 1) / ALIGN_KEYSLOTS * ALIGN_KEYSLOTS;
                u32_t end = ALIGN_KEYSLOTS + CRYPT_SLOTS * step;

                for (int i = 0; i < CRYPT_SLOTS; i++) {
                        hdr->slot[i].active = SLOT_INACTIVE;
                        hdr->slot[i].offset = ALIGN_KEYSLOTS + i * step;
                        hdr->slot[i].stripes = STRIPES;
                }

                hdr->payload = (end + align - 1) / align * align;

                err = sys_fstat(io->dev, &st);
                if (!err && (cast(u64_t, st.st_size) <= cast(u64_t, hdr->payload) * CRYPT_SECTOR_SIZE)) {
                        err = ENOSPC;
                }
        }

        if (!err) {
                err = sys_fopen(io->random, O_RDONLY, 0, &w->random);
        }

        /* volume key, its digest and UUID (version 4) */
        u8_t uuid[16];
        if (!err) {
                err = get_random(w, w->mk, hdr->key_bytes);
        }
        if (!err) {
                err = get_random(w, hdr->mk_salt, SALT_SIZE);
        }
        if (!err) {
                err = get_random(w, uuid, sizeof(uuid));
        }

        u32_t iterations = 0;
        if (!err) {
                err = get_iterations(w, fmt->iterations, fmt->iter_time, &iterations);
        }

        if (!err) {
                hdr->mk_iterations = max(iterations / 8, cast(u32_t, MIN_ITERATIONS));
                err = _CRYPTO_DDI_pbkdf2(hdr->alg, w->mk, hdr->key_bytes, hdr->mk_salt, SALT_SIZE, hdr->mk_iterations,
                        w->digest, DIGEST_SIZE);
                memcpy(hdr->mk_digest, w->digest, DIGEST_SIZE);

                uuid[6] = (uuid[6] & 0x0F) | 0x40;
                uuid[8] = (uuid[8] & 0x3F) | 0x80;
                sys_strfmt(hdr->uuid, sizeof(hdr->uuid),
                        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", uuid[0], uuid[1],
                        uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7], uuid[8], uuid[9], uuid[10], uuid[11],
                        uuid[12], uuid[13], uuid[14], uuid[15]);
        }

        /* header area is cleared (old header and key material) */
        memset(io->buf, 0, io->buf_size);
        const u32_t chunk = io->buf_size / CRYPT_SECTOR_SIZE;
        for (u32_t sec = 0; !err && (sec < hdr->payload); sec += chunk) {
                u32_t n = min(chunk, hdr->payload - sec);
                err = dev_write(io, cast(u64_t, sec) * CRYPT_SECTOR_SIZE, io->buf, n * CRYPT_SECTOR_SIZE);
        }

        if (!err) {
                err = write_slot(io, w, 0, fmt->key, fmt->key_len, iterations);
        }

        end(&w);

        return err;
}

//==============================================================================
/**
 * @brief  Function adds passphrase to key slot.
 *
 * @param  io           device and buffer
 * @param  add          existing and new passphrase, slot
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPT_LUKS1__add_key(const crypt_luks1_io_t *io, CRYPT_add_key_t *add)
{
        if (!add->new_key || (add->new_key_len == 0) || (add->new_key_len > CRYPT_MAX_PASSPHRASE) || (add->slot < -1) ||
                (add->slot >= CRYPT_SLOTS)) {
                return EINVAL;
        }

        work_t *w = NULL;
        int err = begin(io, &w, true);
        if (!err) {
                err = open_any_slot(io, w, add->key, add->key_len, -1, NULL);
        }

        int s = add->slot;
        if (!err) {
                if (s < 0) {
                        for (s = 0; (s < CRYPT_SLOTS) && (w->hdr.slot[s].active == SLOT_ACTIVE); s++) {
                        }
                        err = (s < CRYPT_SLOTS) ? ESUCC : ENOSPC;
                } else if (w->hdr.slot[s].active == SLOT_ACTIVE) {
                        err = EEXIST;
                }
        }

        if (!err && !slot_valid(&w->hdr, s)) {
                err = EINVAL;
        }

        u32_t iterations = 0;
        if (!err) {
                err = get_iterations(w, add->iterations, add->iter_time, &iterations);
        }

        if (!err) {
                err = write_slot(io, w, s, add->new_key, add->new_key_len, iterations);
        }

        if (!err) {
                add->slot = s;
        }

        end(&w);

        return err;
}

//==============================================================================
/**
 * @brief  Function destroys key slot (key material and slot state).
 *
 * @param  io           device and buffer
 * @param  key          passphrase of any slot, slot to destroy
 *
 * @return One of errno value.
 */
//==============================================================================
int _CRYPT_LUKS1__kill_slot(const crypt_luks1_io_t *io, const CRYPT_key_t *key)
{
        if ((key->slot < 0) || (key->slot >= CRYPT_SLOTS)) {
                return EINVAL;
        }

        work_t *w = NULL;
        int err = begin(io, &w, false);

        if (!err && (w->hdr.slot[key->slot].active != SLOT_ACTIVE)) {
                err = ENOENT;
        }

        if (!err) {
                err = open_any_slot(io, w, key->key, key->key_len, -1, NULL);
        }

        if (!err && !slot_valid(&w->hdr, key->slot)) {
                err = EINVAL;
        }

        /* key material is overwritten by zeros */
        if (!err) {
                slot_t *slot = &w->hdr.slot[key->slot];
                const u32_t sectors = material_sectors(w->hdr.key_bytes);
                const u32_t chunk = io->buf_size / CRYPT_SECTOR_SIZE;

                memset(io->buf, 0, io->buf_size);
                for (u32_t sec = 0; !err && (sec < sectors); sec += chunk) {
                        u32_t n = min(chunk, sectors - sec);
                        err = dev_write(io, cast(u64_t, slot->offset + sec) * CRYPT_SECTOR_SIZE, io->buf,
                                n * CRYPT_SECTOR_SIZE);
                }

                if (!err) {
                        slot->active = SLOT_INACTIVE;
                        slot->iterations = 0;
                        memset(slot->salt, 0, SALT_SIZE);
                        err = write_header(io, w);
                }
        }

        end(&w);

        return err;
}

//==============================================================================
/**
 * @brief  Function reads information of volume header.
 *
 * @param  io           device and buffer
 * @param  info         information (header fields)
 *
 * @return One of errno value (not LUKS volume: success, field luks false).
 */
//==============================================================================
int _CRYPT_LUKS1__info(const crypt_luks1_io_t *io, CRYPT_info_t *info)
{
        work_t *w = NULL;
        int err = begin(io, &w, false);

        if (err == EMEDIUMTYPE) {
                info->luks = false;
                err = ESUCC;

        } else if (!err) {
                const hdr_t *hdr = &w->hdr;
                info->luks = true;
                info->supported = hdr->supported;
                sys_strfmt(info->cipher, sizeof(info->cipher), "%s-%s", hdr->cipher_name, hdr->cipher_mode);
                sys_strlcpy(info->hash, hdr->hash, sizeof(info->hash));
                sys_strlcpy(info->uuid, hdr->uuid, sizeof(info->uuid));
                info->key_size = hdr->key_bytes * 8;
                info->payload_offset = hdr->payload;
                info->mk_iterations = hdr->mk_iterations;

                for (int i = 0; i < CRYPT_SLOTS; i++) {
                        info->slot_iterations[i] = (hdr->slot[i].active == SLOT_ACTIVE) ? hdr->slot[i].iterations : 0;
                }

                struct stat st;
                if ((sys_fstat(io->dev, &st) == ESUCC) &&
                        (cast(u64_t, st.st_size) > cast(u64_t, hdr->payload) * CRYPT_SECTOR_SIZE)) {
                        info->size = st.st_size - cast(u64_t, hdr->payload) * CRYPT_SECTOR_SIZE;
                }
        }

        end(&w);

        return err;
}

/*==============================================================================
  End of file
==============================================================================*/
