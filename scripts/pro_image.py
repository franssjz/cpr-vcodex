"""Read-only validation of local CPR X4 Pro application builds."""
import functools
import hashlib
import operator
import re
import struct

SMALL_SLOT = 0x640000
SLOT = 0x7e0000
LAYOUT = [(1, 2, 0x9000, 0x5000), (1, 0, 0xe000, 0x2000),
          (0, 16, 0x10000, SLOT), (0, 17, 0x7f0000, SLOT),
          (1, 130, 0xfd0000, 0x14000), (1, 3, 0xfe4000, 0x1c000)]
SMALL_LAYOUT = LAYOUT[:2] + [
    (0, 16, 0x10000, SMALL_SLOT), (0, 17, 0x650000, SMALL_SLOT),
    (1, 130, 0xc90000, 0x360000), (1, 3, 0xff0000, 0x10000)]
TAG = b"CROSSPOINT-BOARD-V1:x4pro;"


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def check_table(data, *, installed=False):
    require(len(data) in (3072, 4096), "table size")
    # Only the read-only bench may inspect an existing alternate table.
    # Our own build profile must still match its original table exactly.
    layout = SMALL_LAYOUT if installed and struct.unpack_from("<I", data, 2*32+8)[0] == SMALL_SLOT else LAYOUT
    for i, expected in enumerate(layout):
        magic, kind, subtype, offset, size, _, flags = struct.unpack_from("<HBBII16sI", data, 32*i)
        require(magic == 0x50aa and not flags and (kind, subtype, offset, size) == expected, "partition layout")
    end = len(layout)*32
    require(data[end:end+16] == b"\xeb\xeb"+b"\xff"*14 and
            data[end+16:end+32] == hashlib.md5(data[:end]).digest() and
            data[end+32:] == b"\xff"*(len(data)-end-32), "table footer")
    return layout[2][3]


def application(data, expected):
    require(65536 <= len(data) <= SLOT, "application size")
    require(digest(data) == expected, "external digest")
    require(data[0] == 0xe9 and 1 <= data[1] <= 16 and data[12:14] == b"\x09\x00" and
            data[23] == 1, "ESP32-S3 header")
    require(hashlib.sha256(data[:-32]).digest() == data[-32:], "image trailer")
    position, checksum, tags = 24, 0xef, []
    for i in range(data[1]):
        require(position+8 <= len(data)-32, "segment header")
        _, length = struct.unpack_from("<II", data, position)
        position += 8
        require(not length % 4 and position+length <= len(data)-32, "segment length")
        payload = data[position:position+length]
        if i == 0:
            require(length >= 256 and payload[:4] == b"\x32\x54\xcd\xab" and
                    payload[48:80].split(b"\0")[0] == b"cpr-vcodex", "app descriptor")
        checksum = functools.reduce(operator.xor, payload, checksum)
        tags.extend(re.findall(rb"CROSSPOINT-BOARD-V1:[^;]{1,32};", payload))
        position += length
    require((position | 15) == len(data)-33 and data[-33] == checksum, "image length/checksum")
    require(tags == [TAG] and data.count(b"CROSSPOINT-BOARD-V1:") == 1, "board tag")
