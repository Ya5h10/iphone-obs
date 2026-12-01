#!/usr/bin/env python3
"""Round-trip a hello and one video message, and match the C framer byte-for-byte."""

import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

MAX_PAYLOAD = 8 * 1024 * 1024
ROOT = Path(__file__).resolve().parent

EXTRA = bytes(
    [
        0x01,
        0x42,
        0x00,
        0x1E,
        0xFF,
        0xE1,
        0x00,
        0x08,
        0x67,
        0x42,
        0x00,
        0x1E,
        0x8D,
        0x8D,
        0x40,
        0x50,
        0x01,
        0x00,
        0x04,
        0x68,
        0xCE,
        0x38,
        0x80,
    ]
)
NAL = bytes([0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x00])
ANNEXB = bytes(
    [
        0x00,
        0x00,
        0x00,
        0x01,
        0x67,
        0x42,
        0x00,
        0x1E,
        0x8D,
        0x8D,
        0x40,
        0x50,
        0x00,
        0x00,
        0x00,
        0x01,
        0x68,
        0xCE,
        0x38,
        0x80,
    ]
)


def u16(n: int) -> bytes:
    return struct.pack("<H", n)


def u32(n: int) -> bytes:
    return struct.pack("<I", n)


def u64(n: int) -> bytes:
    return struct.pack("<Q", n)


def frame(payload: bytes) -> bytes:
    if not payload or len(payload) > MAX_PAYLOAD:
        raise ValueError("bad payload")
    return u32(len(payload)) + payload


def hello(width: int, height: int, fps: int, extra: bytes) -> bytes:
    payload = bytes([1]) + u16(width) + u16(height) + u16(fps) + u32(len(extra)) + extra
    return frame(payload)


def video(pts: int, flags: int, nal: bytes) -> bytes:
    payload = bytes([2]) + u64(pts) + u32(flags) + u32(len(nal)) + nal
    return frame(payload)


def bye() -> bytes:
    return frame(bytes([3]))


def beacon(port: int, width: int, height: int, fps: int, name: bytes) -> bytes:
    if len(name) > 255:
        raise ValueError("name")
    return b"IOBS" + bytes([1]) + u16(port) + u16(width) + u16(height) + u16(fps) + bytes([len(name)]) + name


def take_frame(buf: bytes):
    if len(buf) < 4:
        return None
    n = struct.unpack_from("<I", buf, 0)[0]
    if n == 0 or n > MAX_PAYLOAD:
        raise ValueError("illegal length")
    if len(buf) < 4 + n:
        return None
    return buf[4 : 4 + n], 4 + n


def parse(payload: bytes):
    kind = payload[0]
    if kind == 1:
        if len(payload) < 11:
            raise ValueError("hello short")
        width, height, fps, elen = struct.unpack_from("<HHHI", payload, 1)
        if 11 + elen != len(payload):
            raise ValueError("hello length")
        return ("hello", width, height, fps, payload[11:])
    if kind == 2:
        if len(payload) < 17:
            raise ValueError("video short")
        pts, flags, nlen = struct.unpack_from("<QII", payload, 1)
        if nlen == 0 or 17 + nlen != len(payload):
            raise ValueError("video length")
        return ("video", pts, flags, payload[17:])
    if kind == 3:
        if len(payload) != 1:
            raise ValueError("bye")
        return ("bye",)
    raise ValueError("type")


def assert_offsets(h: bytes, v: bytes, b: bytes, bc: bytes) -> None:
    assert struct.unpack_from("<I", h, 0)[0] == 11 + len(EXTRA)
    assert h[4] == 1
    assert struct.unpack_from("<H", h, 5)[0] == 1920
    assert struct.unpack_from("<H", h, 7)[0] == 1080
    assert struct.unpack_from("<H", h, 9)[0] == 30
    assert struct.unpack_from("<I", h, 11)[0] == len(EXTRA)
    assert h[15 : 15 + len(EXTRA)] == EXTRA

    assert v[4] == 2
    assert struct.unpack_from("<Q", v, 5)[0] == 1_000_000
    assert struct.unpack_from("<I", v, 13)[0] == 1
    assert struct.unpack_from("<I", v, 17)[0] == len(NAL)
    assert v[21 : 21 + len(NAL)] == NAL

    assert struct.unpack_from("<I", b, 0)[0] == 1 and b[4] == 3 and len(b) == 5

    assert bc[:4] == b"IOBS" and bc[4] == 1
    assert struct.unpack_from("<H", bc, 5)[0] == 5000
    assert struct.unpack_from("<H", bc, 7)[0] == 1920
    assert struct.unpack_from("<H", bc, 9)[0] == 1080
    assert struct.unpack_from("<H", bc, 11)[0] == 30
    assert bc[13] == 3 and bc[14:] == b"Cam"


def round_trip(blob: bytes, expected: int) -> None:
    acc = b""
    count = 0
    for byte in blob:
        acc += bytes([byte])
        while True:
            try:
                got = take_frame(acc)
            except ValueError:
                raise AssertionError("illegal frame while streaming") from None
            if got is None:
                break
            payload, size = got
            parse(payload)
            acc = acc[size:]
            count += 1
    assert count == expected and acc == b""


def build_c_test() -> Path:
    # Build outside the tree so the binary can run on a noexec checkout.
    out_dir = Path(tempfile.gettempdir()) / "iphone-obs-protocol"
    out_dir.mkdir(parents=True, exist_ok=True)
    out = out_dir / "test_roundtrip"
    srcs = [ROOT / "test_roundtrip.c", ROOT / "framing.c"]
    if out.exists() and all(out.stat().st_mtime >= src.stat().st_mtime for src in srcs):
        return out
    cc = shutil.which("cc") or shutil.which("gcc")
    if not cc:
        raise SystemExit("cc not found")
    subprocess.check_call(
        [cc, "-Wall", "-Wextra", "-Werror", "-o", str(out), *[str(s) for s in srcs], "-I", str(ROOT)],
    )
    return out


def main() -> int:
    h = hello(1920, 1080, 30, EXTRA)
    v = video(1_000_000, 1, NAL)
    b = bye()
    bc = beacon(5000, 1920, 1080, 30, b"Cam")
    assert_offsets(h, v, b, bc)

    rest = h + v + b
    seen = []
    while rest:
        got = take_frame(rest)
        assert got is not None
        payload, size = got
        seen.append(parse(payload))
        rest = rest[size:]
    assert seen == [
        ("hello", 1920, 1080, 30, EXTRA),
        ("video", 1_000_000, 1, NAL),
        ("bye",),
    ]
    round_trip(h + v, 2)

    try:
        take_frame(struct.pack("<I", 0))
        raise AssertionError("zero length accepted")
    except ValueError:
        pass
    try:
        take_frame(struct.pack("<I", MAX_PAYLOAD + 1))
        raise AssertionError("oversize accepted")
    except ValueError:
        pass

    binary = build_c_test()
    proc = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
    lines = {}
    for line in proc.stdout.splitlines():
        key, value = line.split(" ", 1)
        lines[key] = value
    assert lines["HELLO"] == h.hex()
    assert lines["VIDEO"] == v.hex()
    assert lines["BYE"] == b.hex()
    assert lines["BEACON"] == bc.hex()
    assert lines["ANNEXB"] == ANNEXB.hex()
    print("ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
