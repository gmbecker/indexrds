#!/usr/bin/env python3
"""Generate BGZF-compressed RDS test fixtures using Python stdlib zlib.

Usage:
  python3 src/src_tests/gen_bgzf_fixtures.py                # regenerate C test fixtures
  python3 src/src_tests/gen_bgzf_fixtures.py <in.rds> <out_bgzf.rds>
"""

import gzip
import struct
import sys
import zlib


def bgzf_block(data: bytes, level: int = 6) -> bytes:
    comp = zlib.compressobj(level, zlib.DEFLATED, -15)
    body = comp.compress(data) + comp.flush()
    bsize = 18 + len(body) + 8 - 1
    hdr = (
        bytes([0x1F, 0x8B, 8, 4, 0, 0, 0, 0, 0, 255])
        + struct.pack("<H", 6)
        + b"BC"
        + struct.pack("<HH", 2, bsize)
    )
    trl = struct.pack("<II", zlib.crc32(data) & 0xFFFFFFFF, len(data))
    return hdr + body + trl


def write_bgzf(raw_bytes: bytes, out_path: str, step: int = 65280, level: int = 6) -> None:
    with open(out_path, "wb") as f:
        for i in range(0, len(raw_bytes), step):
            f.write(bgzf_block(raw_bytes[i : i + step], level=level))
        # Mandatory 28-byte empty BGZF EOF block
        f.write(bgzf_block(b"", level=level))


def main() -> None:
    if len(sys.argv) == 3:
        in_path, out_path = sys.argv[1], sys.argv[2]
        with open(in_path, "rb") as f:
            magic = f.read(2)
            f.seek(0)
            raw_bytes = gzip.decompress(f.read()) if magic == b"\x1f\x8b" else f.read()
        write_bgzf(raw_bytes, out_path)
        return

    with open("src/src_tests/data/test.rds", "rb") as f:
        write_bgzf(f.read(), "src/src_tests/data/test_bgzf.rds")
    with gzip.open("src/src_tests/data/zran_multi_gz.rds", "rb") as f:
        write_bgzf(f.read(), "src/src_tests/data/multi_bgzf.rds")


if __name__ == "__main__":
    main()
