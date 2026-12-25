#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Print the SHA-256 digest of an APK's v2 first-signer certificate.

The kernel manager authenticator parses the APK Signing Block v2 entry in
the same way: first signer -> signed data -> certificates -> first
certificate DER bytes -> SHA-256.  Keeping this implementation independent
of apksigner lets anybody verify that the pinned value matches what the
kernel will extract.

Usage: cert_sha256.py APK
"""

import hashlib
import struct
import sys

APK_SIG_BLOCK_MAGIC = b"APK Sig Block 42"
APK_SIGNATURE_SCHEME_V2_ID = 0x7109871A
EOCD_MAGIC = b"PK\x05\x06"

BLOCK_MAX = 4 * 1024 * 1024
TAIL_MAX = 65535 + 22


class ApkError(Exception):
    pass


def u16(data, off):
    if off < 0 or off + 2 > len(data):
        raise ApkError("truncated uint16")
    return struct.unpack_from("<H", data, off)[0]


def u32(data, off):
    if off < 0 or off + 4 > len(data):
        raise ApkError("truncated uint32")
    return struct.unpack_from("<I", data, off)[0]


def u64(data, off):
    if off < 0 or off + 8 > len(data):
        raise ApkError("truncated uint64")
    return struct.unpack_from("<Q", data, off)[0]


def find_eocd(f, file_size):
    tail_len = min(file_size, TAIL_MAX)
    f.seek(file_size - tail_len)
    tail = f.read(tail_len)
    if len(tail) != tail_len:
        raise ApkError("cannot read APK tail")
    start = tail_len - 22
    for pos in range(start, -1, -1):
        if tail[pos:pos + 4] != EOCD_MAGIC:
            continue
        comment_len = u16(tail, pos + 20)
        if pos + 22 + comment_len == tail_len:
            return file_size - tail_len + pos
    raise ApkError("end of central directory not found")


def extract_v2_cert(apk_path):
    with open(apk_path, "rb") as f:
        f.seek(0, 2)
        file_size = f.tell()
        if file_size < 32:
            raise ApkError("file is too small to be an APK")
        eocd_abs = find_eocd(f, file_size)

        f.seek(eocd_abs)
        eocd = f.read(22)
        if len(eocd) != 22:
            raise ApkError("truncated EOCD")
        cd_off = u32(eocd, 16)
        cd_size = u32(eocd, 12)
        if (cd_off == 0xFFFFFFFF or cd_size == 0xFFFFFFFF or
                cd_off > eocd_abs or cd_off + cd_size != eocd_abs or
                cd_off < 32):
            raise ApkError("bad central directory bounds (zip64 is not supported)")

        # The APK Signing Block ends exactly where the central directory starts.
        f.seek(cd_off - 24)
        footer = f.read(24)
        if len(footer) != 24 or footer[8:] != APK_SIG_BLOCK_MAGIC:
            raise ApkError("APK Signing Block not found (APK is not v2 signed?)")
        block_size = u64(footer, 0)
        if (block_size < 24 or block_size > BLOCK_MAX or
                block_size > cd_off - 8):
            raise ApkError("invalid APK Signing Block size")
        total = block_size + 8
        block_off = cd_off - total
        f.seek(block_off)
        block = f.read(total)
        if len(block) != total:
            raise ApkError("truncated APK Signing Block")
        if u64(block, 0) != block_size or block[-16:] != APK_SIG_BLOCK_MAGIC:
            raise ApkError("corrupt APK Signing Block header/footer")

        pos = 8
        end = total - 24
        value = None
        while pos + 8 <= end:
            pair_len = u64(block, pos)
            pos += 8
            if pair_len < 4 or pair_len > end - pos:
                raise ApkError("corrupt APK Signing Block pair")
            pair_id = u32(block, pos)
            if pair_id == APK_SIGNATURE_SCHEME_V2_ID:
                value = block[pos + 4:pos + pair_len]
                break
            pos += pair_len
        if value is None:
            raise ApkError("APK Signature Scheme v2 block not found")

        # v2 block: signers -> first signer -> signed data -> digests,
        # certificates -> first certificate.
        p = 0
        signers_len = u32(value, p)
        p += 4
        if signers_len < 4 or p + signers_len > len(value):
            raise ApkError("bad v2 signers length")
        signer_end = p + signers_len

        signer_len = u32(value, p)
        p += 4
        if signer_len < 4 or p + signer_len > signer_end:
            raise ApkError("bad v2 signer length")
        signer_end = p + signer_len

        signed_len = u32(value, p)
        p += 4
        if signed_len < 8 or p + signed_len > signer_end:
            raise ApkError("bad v2 signed-data length")
        signed_end = p + signed_len

        digests_len = u32(value, p)
        p += 4
        if digests_len > signed_end - p:
            raise ApkError("bad v2 digests length")
        p += digests_len

        certs_len = u32(value, p)
        p += 4
        if certs_len < 4 or p + certs_len > signed_end:
            raise ApkError("bad v2 certificates length")
        certs_end = p + certs_len

        cert_len = u32(value, p)
        p += 4
        if cert_len == 0 or cert_len > certs_end - p:
            raise ApkError("bad v2 certificate length")
        return value[p:p + cert_len]


def main(argv):
    if len(argv) != 2 or argv[1] in ("-h", "--help"):
        print("Usage: cert_sha256.py APK", file=sys.stderr)
        return 0 if len(argv) == 2 else 2
    try:
        cert = extract_v2_cert(argv[1])
    except (OSError, ApkError) as exc:
        print(f"cert-sha256: {argv[1]}: {exc}", file=sys.stderr)
        return 1
    print(hashlib.sha256(cert).hexdigest())
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
