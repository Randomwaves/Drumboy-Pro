#!/usr/bin/env python3
import argparse
import binascii
import struct
from pathlib import Path

HEADER = b"RW_DRUMBOY_PRO_FIRMWARE "
APP_ADDRESS = 0x08020000
MAX_PAYLOAD = 917440


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify a Drumboy Pro SD-card firmware package")
    parser.add_argument("package", type=Path)
    parser.add_argument("--application", type=Path)
    parser.add_argument("--version", help="Expected numeric version, e.g. 1.18")
    args = parser.parse_args()

    package = args.package.read_bytes()
    if len(package) < 44 or package[:24] != HEADER:
        raise SystemExit("invalid Drumboy Pro package header")
    major, minor, payload_size, expected_crc = struct.unpack_from("<HHII", package, 24)
    version = f"{major}.{minor:02d}"
    if major >= 10 or minor >= 100:
        raise SystemExit(f"invalid firmware version {version}")
    if args.version and version != args.version:
        raise SystemExit(f"expected V{args.version}, found V{version}")
    if args.version:
        expected_name = f"Drumboy_Pro_Fw_{major:02d}_{minor:02d}.bin"
        if args.package.name != expected_name:
            raise SystemExit(f"expected package filename {expected_name}")
    payload = package[36:]
    if payload_size != len(payload):
        raise SystemExit(f"payload size mismatch: header {payload_size}, file {len(payload)}")
    if payload_size > MAX_PAYLOAD or payload_size % 32:
        raise SystemExit(f"unsafe payload size: {payload_size}")
    actual_crc = binascii.crc32(payload) & 0xFFFFFFFF
    if actual_crc != expected_crc:
        raise SystemExit(f"CRC mismatch: header {expected_crc:08x}, actual {actual_crc:08x}")

    stack, reset = struct.unpack_from("<II", payload, 0)
    stack_ok = (0x20000000 < stack <= 0x20020000) or (0x24000000 < stack <= 0x24050000)
    reset_ok = bool(reset & 1) and APP_ADDRESS < reset < APP_ADDRESS + payload_size
    if not stack_ok or not reset_ok:
        raise SystemExit(f"invalid vectors: SP {stack:08x}, reset {reset:08x}")

    if args.application:
        application = args.application.read_bytes()
        padded = application + b"\xff" * ((32 - len(application) % 32) % 32)
        if padded != payload:
            raise SystemExit("package payload does not match application binary plus 0xFF padding")

    print(
        f"verified {args.package.name}: V{major}.{minor:02d}, {payload_size} byte payload, "
        f"CRC {actual_crc:08x}, SP {stack:08x}, reset {reset:08x}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
