"""CD-ROM EDC and ECC (ECMA-130) for Mode 2 XA sectors.

Raw sector layout (2352 bytes):
    0..11    sync
    12..15   header (MSF + mode)
    16..23   subheader (file, channel, submode, coding, twice)
    24..2071 Form1 user data (2048)         | Form2 user data 24..2347 (2324)
    2072..2075 Form1 EDC                    | Form2 EDC at 2348..2351
    2076..2247 Form1 ECC P (172)
    2248..2351 Form1 ECC Q (104)
"""

# EDC: CRC-32 variant, reflected polynomial 0xD8018001.
_EDC_TABLE = []
for _i in range(256):
    _c = _i
    for _ in range(8):
        _c = (_c >> 1) ^ (0xD8018001 if _c & 1 else 0)
    _EDC_TABLE.append(_c)

# GF(2^8) tables for ECC (primitive polynomial 0x11D).
_F_LUT = [((i << 1) ^ (0x11D if i & 0x80 else 0)) & 0xFF for i in range(256)]
_B_LUT = [0] * 256
for _i in range(256):
    _B_LUT[_i ^ _F_LUT[_i]] = _i


def edc(data: bytes) -> int:
    crc = 0
    table = _EDC_TABLE
    for b in data:
        crc = (crc >> 8) ^ table[(crc ^ b) & 0xFF]
    return crc


def _ecc_block(src, major_count, minor_count, major_mult, minor_inc, dest, dest_off):
    size = major_count * minor_count
    f_lut, b_lut = _F_LUT, _B_LUT
    for major in range(major_count):
        index = (major >> 1) * major_mult + (major & 1)
        a = b = 0
        for _ in range(minor_count):
            t = src[index]
            index += minor_inc
            if index >= size:
                index -= size
            a ^= t
            b ^= t
            a = f_lut[a]
        a = b_lut[f_lut[a] ^ b]
        dest[dest_off + major] = a
        dest[dest_off + major + major_count] = a ^ b


def _ecc(raw) -> bytes:
    """P (172) + Q (104) parity over bytes 12..2075 (+P for Q).

    Mode 2 rule: the 4 header bytes (12..15) are treated as zero.
    """
    src = bytearray(raw[12:2076]) + bytearray(172)
    src[0:4] = b"\x00\x00\x00\x00"
    parity = bytearray(172 + 104)
    _ecc_block(src, 86, 24, 2, 86, parity, 0)
    # Q runs over header..P (2236 bytes), so P must be in src first.
    src[2064:2236] = parity[0:172]
    _ecc_block(src, 52, 43, 86, 88, parity, 172)
    return bytes(parity)


def _check_len(raw):
    if len(raw) != 2352:
        raise ValueError("raw sector must be 2352 bytes, got %d" % len(raw))


def encode_mode2_form1(raw: bytes) -> bytes:
    _check_len(raw)
    out = bytearray(raw)
    out[2072:2076] = edc(raw[16:2072]).to_bytes(4, "little")
    out[2076:2352] = _ecc(out)
    return bytes(out)


def encode_mode2_form2(raw: bytes) -> bytes:
    _check_len(raw)
    out = bytearray(raw)
    out[2348:2352] = edc(raw[16:2348]).to_bytes(4, "little")
    return bytes(out)


def check_form1(raw: bytes) -> bool:
    _check_len(raw)
    return encode_mode2_form1(raw) == bytes(raw)


def check_form2(raw: bytes) -> str:
    """'ok' (EDC matches), 'zero' (EDC field unused), or 'bad'."""
    _check_len(raw)
    stored = bytes(raw[2348:2352])
    if stored == edc(raw[16:2348]).to_bytes(4, "little"):
        return "ok"
    if stored == b"\x00\x00\x00\x00":
        return "zero"
    return "bad"
