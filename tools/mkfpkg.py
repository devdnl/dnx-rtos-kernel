#!/usr/bin/env python3
"""
Create FPKG container (dnx RTOS romfs image) from a directory tree.

Container layout (little endian):
    0x00            "FPKG\\n" + padding to 64 bytes
    0x40            u32 total file size
    0x44            [descriptor 32 B][name][content]   (each aligned to 4 B)
    ...             file entries, 16 B each            (aligned to 4 B)
    EOF-24          container header, 20 B
    EOF-4           u32 CRC32 of entire file

Permissions: descriptor flags FLAG_MODE (bit 1) and file mode in bits 16..24,
entry "reserved" word uid (bits 0..15) and gid (bits 16..31), container header
flags FLAG_DIR_MODE (bit 2) and mode of directories in bits 16..24 (directories
exist only as parts of paths, they are owned by root). Images without the flags
are read as files 0444 and directories 0444 of root.

File names are absolute paths ("/dir/file"), UTF-8 (raw bytes on POSIX), and
entries are sorted by name bytes (FLAG_SORTED), so romfs can use binary search.

Compression (-c, optional): content of a file is split into blocks (-b, 512 B
to 32 KiB, the same for the whole image) compressed by FastLZ level 2, so a
block can be read without reading the file from its beginning. Compressed file:
descriptor flag FLAG_COMPRESSED (bit 2), file size is the size of uncompressed
data, content (and its CRC32 and encryption) is the stored data:

    u32 offsets[n + 1]      offsets of blocks relative to the content, offsets[n]
                            is the size of stored data (n = number of blocks)
    blocks                  block of the same size as uncompressed data is stored
                            raw, a smaller block is compressed

Container header flags: FLAG_COMPRESSED (bit 3) when at least one file is
compressed, block size is 2^(bits 8..11). A file that does not get smaller is
stored as before, so an image without compressed files is the same as without
the -c option. romfs decodes a block in place: compressed data at the end of the
buffer of block size + margin (block size / 32 + 16 B), decoded data from its
beginning; a block that cannot be decoded so is stored raw.

Identical files (-l, optional): the first file (in name order) holds the
content, each next file with the same content has descriptor flag FLAG_FILE_LINK
(bit 3) and its content is u32 address of the descriptor of that first file.
File size is the size of the first file, CRC32 (and encryption) cover the
address. Name, mode, UID and GID are of the link itself.

NOTE: -e is an obfuscation only. All seeds are stored in the container and no
      key is needed to decode it.
"""

import argparse
import binascii
import os
import secrets
import sys
from fnmatch import fnmatchcase
from struct import pack
from urllib.parse import unquote

FILE_DESCRIPTOR_MAGIC  = 0x43534446
FILE_ENTRY_MAGIC       = 0x544E4546
CONTAINER_HEADER_MAGIC = 0x474B5046
HEADER_SIZE            = 64
ALIGN                  = 4

FLAG_ENCRYPTED         = 1 << 0
FLAG_SORTED            = 1 << 1            # container header
FLAG_DIR_MODE          = 1 << 2            # container header: mode of directories in bits 16..24
FLAG_MODE              = 1 << 1            # file descriptor: mode of file in bits 16..24
FLAG_FILE_COMPRESSED   = 1 << 2            # file descriptor: content is compressed
FLAG_FILE_LINK         = 1 << 3            # file descriptor: content is address of descriptor of identical file
FLAG_COMPRESSED        = 1 << 3            # container header: compressed files, block size 2^(bits 8..11)
BLOCK_SHIFT_SHIFT      = 8
BLOCK_SHIFT_MIN        = 9                 # 512 B
BLOCK_SHIFT_MAX        = 15                # 32 KiB
BLOCK_SIZE_DEFAULT     = 2048
MODE_SHIFT             = 16
MODE_MASK              = 0o777
ID_MAX                 = 0xFFFF

MAX_NAME_LEN           = 510            # romfs: NAME_BUF_LEN (512) - '/' - '\0'
U32_MASK               = 0xFFFFFFFF


def crc32(data):
    return binascii.crc32(data) & U32_MASK


def prng(seed):
    return (1103515245 * seed + 12345) & U32_MASK


def xcrypt(data, seed):
    out = bytearray(len(data))
    for i, byte in enumerate(data):
        seed = prng(seed)
        out[i] = byte ^ (seed & 0xFF)
    return bytes(out)


def random_seed():
    # seed 0 means "not encrypted" in container header
    while True:
        seed = secrets.randbits(32)
        if seed:
            return seed


def pad_to_align(img):
    img += bytes((-len(img)) % ALIGN)


# --------------------------------------------------------------------------------------------------
# FastLZ level 2 (port of FastLZ 0.5.0 by Ariya Hidayat, MIT License, https://github.com/ariya/FastLZ):
# output is the same as fastlz_compress_level(2) of the C library (32-bit CPU), so images are
# reproducible; Python only, no compiled module is needed.
# --------------------------------------------------------------------------------------------------
FLZ_MAX_COPY        = 32
FLZ_MAX_L2_DISTANCE = 8191
FLZ_MAX_FARDISTANCE = 65535 + FLZ_MAX_L2_DISTANCE - 1
FLZ_HASH_LOG        = 13
FLZ_HASH_MASK       = (1 << FLZ_HASH_LOG) - 1


def flz_hash(v):
    return ((v * 2654435769) & U32_MASK) >> (32 - FLZ_HASH_LOG) & FLZ_HASH_MASK


def flz_literals(out, src, start, runs):
    while runs >= FLZ_MAX_COPY:
        out.append(FLZ_MAX_COPY - 1)
        out += src[start:start + FLZ_MAX_COPY]
        start += FLZ_MAX_COPY
        runs -= FLZ_MAX_COPY

    if runs > 0:
        out.append(runs - 1)
        out += src[start:start + runs]


def flz2_match(out, length, distance):
    distance -= 1

    if distance < FLZ_MAX_L2_DISTANCE:
        if length < 7:
            out.append((length << 5) + (distance >> 8))
        else:
            out.append((7 << 5) + (distance >> 8))
            length -= 7
            while length >= 255:
                out.append(255)
                length -= 255
            out.append(length)
        out.append(distance & 255)
    else:
        distance -= FLZ_MAX_L2_DISTANCE
        if length < 7:
            out.append((length << 5) + 31)
        else:
            out.append((7 << 5) + 31)
            length -= 7
            while length >= 255:
                out.append(255)
                length -= 255
            out.append(length)
        out.append(255)
        out.append(distance >> 8)
        out.append(distance & 255)


def fastlz2_compress(data):
    length = len(data)
    ip_bound = length - 4
    ip_limit = length - 12 - 1
    out = bytearray()
    htab = [0] * (1 << FLZ_HASH_LOG)

    def u32(p):
        return data[p] | (data[p + 1] << 8) | (data[p + 2] << 16) | (data[p + 3] << 24)

    anchor = 0
    ip = 2

    while ip < ip_limit:
        # find potential match
        while True:
            seq = u32(ip) & 0xFFFFFF
            h = flz_hash(seq)
            ref = htab[h]
            htab[h] = ip
            distance = ip - ref
            cmp = (u32(ref) & 0xFFFFFF) if distance < FLZ_MAX_FARDISTANCE else 0x1000000
            if ip >= ip_limit:
                break
            ip += 1
            if seq == cmp:
                break

        if ip >= ip_limit:
            break

        ip -= 1

        # far, needs at least 5-byte match
        if distance >= FLZ_MAX_L2_DISTANCE:
            if data[ref + 3] != data[ip + 3] or data[ref + 4] != data[ip + 4]:
                ip += 1
                continue

        if ip > anchor:
            flz_literals(out, data, anchor, ip - anchor)

        # flz_cmp(ref + 3, ip + 3, ip_bound): the first different byte is counted too
        p, q = ref + 3, ip + 3
        while q < ip_bound:
            p += 1
            q += 1
            if data[p - 1] != data[q - 1]:
                break

        match_len = p - (ref + 3)
        flz2_match(out, match_len, distance)

        # update the hash at match boundary
        ip += match_len
        seq = u32(ip)
        htab[flz_hash(seq & 0xFFFFFF)] = ip
        ip += 1
        htab[flz_hash(seq >> 8)] = ip
        ip += 1
        anchor = ip

    flz_literals(out, data, anchor, length - anchor)

    # marker of level 2
    out[0] |= 1 << 5

    return bytes(out)


def fastlz2_decompress(data, size, buf_size):
    """Decode block as romfs does: data at the end of buffer of buf_size bytes, output of size bytes
    from the buffer start. Returns None when data is incorrect or output would overwrite data not
    read yet."""
    ip, ip_limit = 0, len(data)
    if ip_limit == 0 or (data[0] >> 5) != 1:
        return None

    base = buf_size - ip_limit
    if base < 0:
        return None

    out = bytearray()
    ctrl = data[ip] & 31
    ip += 1

    while True:
        if ctrl >= 32:
            match_len = (ctrl >> 5) - 1
            ofs = (ctrl & 31) << 8
            ref = len(out) - ofs - 1
            if match_len == 7 - 1:
                while True:
                    if ip > ip_limit - 2:
                        return None
                    code = data[ip]
                    ip += 1
                    match_len += code
                    if code != 255:
                        break
            if ip >= ip_limit:
                return None
            code = data[ip]
            ip += 1
            ref -= code
            match_len += 3
            # match from 16-bit distance
            if code == 255 and ofs == (31 << 8):
                if ip >= ip_limit - 2:
                    return None
                ofs = (data[ip] << 8) + data[ip + 1]
                ip += 2
                ref = len(out) - ofs - FLZ_MAX_L2_DISTANCE - 1
            if len(out) + match_len > size or ref < 0:
                return None
            for k in range(match_len):
                out.append(out[ref + k])
        else:
            ctrl += 1
            if len(out) + ctrl > size or ip + ctrl > ip_limit:
                return None
            out += data[ip:ip + ctrl]
            ip += ctrl

        if len(out) > base + ip:
            return None  # output overwrites input

        if ip >= ip_limit:
            break

        ctrl = data[ip]
        ip += 1

    return bytes(out)


def block_buffer_size(block_size):
    """Buffer of block decoded in place by romfs (block size + margin)."""
    return block_size + (block_size >> 5) + 16


def compress_content(data, block_size):
    """Returns stored content of compressed file, or None when the file does not get smaller."""
    if not data:
        return None

    buf_size = block_buffer_size(block_size)
    blocks = []

    for pos in range(0, len(data), block_size):
        block = data[pos:pos + block_size]
        packed = fastlz2_compress(block)

        if (len(packed) >= len(block)) or (fastlz2_decompress(packed, len(block), buf_size) != block):
            packed = block  # stored raw (the same size as uncompressed block)

        blocks.append(packed)

    offsets = [4 * (len(blocks) + 1)]
    for block in blocks:
        offsets.append(offsets[-1] + len(block))

    if offsets[-1] >= len(data):
        return None

    return pack('<%uI' % len(offsets), *offsets) + b''.join(blocks)


def parse_exclude_list(spec):
    """Patterns separated by spaces -> [(pattern, True: excluded, False: included)].

    Characters of pattern are encoded as in URL: %20 space, %25 '%', %21 '!'.
    """
    patterns = []
    for item in spec.split():
        include = item.startswith('!')
        pattern = unquote(item[1:] if include else item, errors='strict')
        if not pattern.strip('/'):
            sys.exit('error: invalid pattern of excluded files: ' + item)
        patterns.append((pattern, not include))
    return patterns


def is_excluded(name, patterns, used=None):
    """Check path in the image (e.g. "init/net.driver"): the last matching pattern decides.

    Pattern matches file or directory (with its content): name without '/' at any level, path with '/' from
    the root of the image. Indexes of matching patterns are added to the set used.
    """
    excluded = False
    parts = name.strip('/').split('/')
    for n, (pattern, exclude) in enumerate(patterns):
        if '/' in pattern:
            items = ['/'.join(parts[:i + 1]) for i in range(len(parts))]
        else:
            items = parts
        if any(fnmatchcase(item, pattern.strip('/')) for item in items):
            excluded = exclude
            if used is not None:
                used.add(n)
    return excluded


def collect_files(root, exclude, patterns=()):
    files = []
    used = set()

    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()

        if not dirnames and not filenames and os.path.abspath(dirpath) != os.path.abspath(root):
            print('warning: empty directory skipped (not representable): ' + dirpath, file=sys.stderr)

        for filename in filenames:
            path = os.path.join(dirpath, filename)

            if os.path.abspath(path) == exclude:
                continue

            rel = os.path.relpath(path, root).replace(os.sep, '/')

            if is_excluded(rel, patterns, used):
                continue

            name = b'/' + os.fsencode(rel)

            if len(name) > MAX_NAME_LEN:
                sys.exit('error: name too long ({} > {} bytes): {}'.format(len(name), MAX_NAME_LEN, path))

            files.append((name, path))

    for n, (pattern, excluded) in enumerate(patterns):
        if n not in used:
            # misspelled '!' would silently remove needed files
            text = 'pattern of excluded files does not match any file: ' + ('' if excluded else '!') + pattern
            if not excluded:
                sys.exit('error: ' + text)
            print('warning: ' + text, file=sys.stderr)

    # byte order, the same as strcmp() in romfs
    files.sort(key=lambda f: f[0])

    return files


def parse_permissions(spec, uid, gid, mode):
    """Exceptions "path:mode[:uid[:gid]]" separated by spaces -> {name: (mode, uid, gid)}.

    Characters of path are encoded as in URL: %20 space, %3A ':', %25 '%'.
    """
    perms = {}
    for item in spec.split():
        fields = item.split(':')
        if not 2 <= len(fields) <= 4 or not fields[0].startswith('/'):
            sys.exit('error: invalid permissions (path:mode[:uid[:gid]]): ' + item)
        fields[0] = unquote(fields[0], errors='strict')
        try:
            p_mode = int(fields[1], 8)
            p_uid = int(fields[2]) if len(fields) > 2 else uid
            p_gid = int(fields[3]) if len(fields) > 3 else gid
        except ValueError:
            sys.exit('error: invalid permissions: ' + item)
        check_ids(p_uid, p_gid, p_mode)
        perms[os.fsencode(fields[0])] = (p_mode, p_uid, p_gid)
    return perms


def check_ids(uid, gid, mode):
    if not (0 <= uid <= ID_MAX and 0 <= gid <= ID_MAX and 0 <= mode <= MODE_MASK):
        sys.exit('error: invalid user ID, group ID or mode: {} {} {:o}'.format(uid, gid, mode))


def make_image(files, encrypted, uid=0, gid=0, file_mode=0o444, dir_mode=0o555, perms=None, block_size=0,
               stats=None, link=False):
    """Create image; block_size > 0 compresses files, link stores identical files once, stats (list) gets
    (name, size, stored size, name of linked file or None)."""
    perms = dict(perms or {})
    desc_seed = random_seed() if encrypted else 0
    flags = FLAG_SORTED | FLAG_DIR_MODE | (dir_mode << MODE_SHIFT) | (FLAG_ENCRYPTED if encrypted else 0)
    compressed_files = 0
    stored_files = {}                                   # content -> (address of descriptor, name)

    img = bytearray(b'FPKG\n')
    img += bytes(HEADER_SIZE - len(img))
    img += bytes(4)                                     # total size, set later

    entries = bytearray()

    for n, (name, path) in enumerate(files):
        with open(path, 'rb') as f:
            data = f.read()

        # unencrypted image is reproducible
        seed = random_seed() if encrypted else 0

        pad_to_align(img)
        address = len(img)

        mode, f_uid, f_gid = perms.pop(name, (file_mode, uid, gid))
        desc_flags = (FLAG_ENCRYPTED if encrypted else 0) | FLAG_MODE | (mode << MODE_SHIFT)

        # size is the size of file, CRC32 of stored content
        size = len(data)
        target = stored_files.get(data) if link else None

        if target is not None:
            content = pack('<I', target[0])
            desc_flags |= FLAG_FILE_LINK
        else:
            if link and size > 4:
                stored_files[data] = (address, name)

            content = compress_content(data, block_size) if block_size else None
            if content is None:
                content = data
            else:
                desc_flags |= FLAG_FILE_COMPRESSED
                compressed_files += 1

        if stats is not None:
            stats.append((name, size, len(content), target[1] if target else None))

        data = content

        desc_data = pack('<IIIIII', len(name), crc32(name), size, crc32(data), seed, desc_flags)
        desc = pack('<II', FILE_DESCRIPTOR_MAGIC, crc32(desc_data)) + desc_data

        entry_data = pack('<II', address, f_uid | (f_gid << 16))
        entry = pack('<II', FILE_ENTRY_MAGIC, crc32(entry_data)) + entry_data

        if encrypted:
            desc  = xcrypt(desc, desc_seed)
            name  = xcrypt(name, seed)
            data  = xcrypt(data, seed)
            entry = xcrypt(entry, (desc_seed + n) & U32_MASK)

        img += desc + name + data
        entries += entry

    pad_to_align(img)
    img += entries

    if compressed_files:
        flags |= FLAG_COMPRESSED | ((block_size.bit_length() - 1) << BLOCK_SHIFT_SHIFT)

    hdr_data = pack('<III', desc_seed, len(files), flags)
    hdr_crc = crc32(hdr_data)

    if encrypted:
        hdr_data = pack('<III', desc_seed,
                        len(files) ^ prng((desc_seed + 1) & U32_MASK),
                        flags ^ prng((desc_seed + 2) & U32_MASK))

    img += pack('<II', CONTAINER_HEADER_MAGIC, hdr_crc) + hdr_data

    total_size = len(img) + 4
    if total_size > U32_MASK:
        sys.exit('error: image too big ({} bytes)'.format(total_size))

    img[HEADER_SIZE:HEADER_SIZE + 4] = pack('<I', total_size)
    img += pack('<I', crc32(img))

    return img


def main():
    parser = argparse.ArgumentParser(description='Create FPKG container (romfs image) from selected directory.')
    parser.add_argument('-e', action='store_true', help='encrypted (obfuscated) container')
    parser.add_argument('-u', type=int, default=0, help='owner (user ID) of files (default 0)')
    parser.add_argument('-g', type=int, default=0, help='group ID of files (default 0)')
    parser.add_argument('-m', default='0444', help='mode of files, octal (default 0444)')
    parser.add_argument('-d', default='0555', help='mode of directories, octal (default 0555)')
    parser.add_argument('-p', default='', help='permissions of selected files: "path:mode[:uid[:gid]] ..." '
                        '(entries separated by spaces, path in the image, %%20: space, %%3A: colon, %%25: percent)')
    parser.add_argument('-s', default='0', help='size of partition, error when image is bigger (0: not checked)')
    parser.add_argument('-c', action='store_true', help='compress files (FastLZ, romfs reads them when the kernel '
                        'is built with __ROMFS_CFG_COMPRESSION__)')
    parser.add_argument('-b', default=str(BLOCK_SIZE_DEFAULT), help='block size of compression (power of 2, 512 to '
                        '32768, default {})'.format(BLOCK_SIZE_DEFAULT))
    parser.add_argument('-l', action='store_true', help='store identical files once, the next ones are links to '
                        'the first one (romfs and fpkg read them since Dec 2026)')
    parser.add_argument('-x', default='', help='files and directories not added to the image: patterns separated by '
                        'spaces (*, ?, [...]), "!pattern" adds again files excluded by previous patterns, the last '
                        'matching pattern decides, e.g. "init-* !init-board1 README" (%%20: space, %%25: percent, '
                        '%%21: exclamation mark)')
    parser.add_argument('-v', action='store_true', help='print compression and links of each file')
    parser.add_argument('search_path', help='directory with files')
    parser.add_argument('output_file', help='output container')
    args = parser.parse_args()

    if not os.path.isdir(args.search_path):
        sys.exit('error: not a directory: ' + args.search_path)

    try:
        file_mode = int(args.m, 8)
        dir_mode = int(args.d, 8)
    except ValueError:
        sys.exit('error: invalid mode (octal)')

    check_ids(args.u, args.g, file_mode)
    check_ids(args.u, args.g, dir_mode)
    perms = parse_permissions(args.p, args.u, args.g, file_mode)

    block_size = 0
    if args.c:
        try:
            block_size = int(args.b, 0)
        except ValueError:
            block_size = 0
        if (block_size & (block_size - 1)) or not (1 << BLOCK_SHIFT_MIN) <= block_size <= (1 << BLOCK_SHIFT_MAX):
            sys.exit('error: invalid block size (power of 2, {} to {}): {}'.format(
                1 << BLOCK_SHIFT_MIN, 1 << BLOCK_SHIFT_MAX, args.b))

    files = collect_files(args.search_path, os.path.abspath(args.output_file),
                          parse_exclude_list(args.x))
    stats = []
    img = make_image(files, args.e, args.u, args.g, file_mode, dir_mode, perms, block_size, stats, args.l)

    if args.v and (args.c or args.l):
        for name, size, stored, target in stats:
            print('{:>10} {:>10} {:>6.1f}%  {}{}'.format(size, stored, 100.0 * stored / size if size else 100.0,
                                                       os.fsdecode(name),
                                                       ' -> ' + os.fsdecode(target) if target else ''))

    if args.c:
        data = [s for s in stats if s[3] is None]
        size = sum(s[1] for s in data)
        stored = sum(s[2] for s in data)
        print('Compressed {} of {} files, content {} -> {} bytes ({:.1f}%), block size {} B.'.format(
            sum(1 for s in data if s[2] != s[1]), len(data), size, stored, 100.0 * stored / size if size else 100.0,
            block_size))

    if args.l:
        links = [s for s in stats if s[3] is not None]
        print('Linked {} identical files, {} bytes saved.'.format(len(links), sum(s[1] - s[2] for s in links)))

    try:
        partition_size = int(args.s, 0)
    except ValueError:
        sys.exit('error: invalid partition size: ' + args.s)

    if partition_size and (len(img) > partition_size):
        sys.exit('error: image too big for partition ({} > {} bytes)'.format(len(img), partition_size))

    with open(args.output_file, 'wb') as fout:
        fout.write(img)


if __name__ == '__main__':
    main()
