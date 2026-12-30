#!/usr/bin/env python3
"""Send a signed MCUboot image to stm32f4demo over USB CDC using YMODEM."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

try:
    import serial
except ImportError:
    sys.stderr.write("pyserial is required: python3 -m pip install pyserial\n")
    sys.exit(1)

SOH = 0x01
STX = 0x02
EOT = 0x04
ACK = 0x06
NAK = 0x15
CAN = 0x18
CRC_MODE = 0x43

IMAGE_MAGIC = 0x96F3B83D
DEFAULT_PORT = "/dev/ttyACM0"


def crc16(data: bytes) -> int:
    crc = 0
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def mcuboot_root() -> Path:
    return Path(__file__).resolve().parents[2] / "stm32f4mcuboot"


def is_signed_image(path: Path) -> bool:
    data = path.read_bytes()[:4]
    return len(data) == 4 and int.from_bytes(data, "little") == IMAGE_MAGIC


def sign_image(src: Path, version: str) -> Path:
    out = src.with_suffix(src.suffix + ".signed.bin")
    sign_sh = mcuboot_root() / "scripts" / "sign.sh"
    env = os.environ.copy()
    env.setdefault("SLOT_SIZE", "0x60000")
    subprocess.check_call([str(sign_sh), str(src), str(out), version, "test"], env=env)
    return out


class SerialBuf:
    def __init__(self, port: serial.Serial):
        self.port = port
        self.buf = bytearray()

    def read_byte(self, timeout: float) -> int | None:
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.buf:
                return self.buf.pop(0)
            data = self.port.read(1)
            if data:
                return data[0]
        return None

    def read_some(self, size: int = 64) -> bytes:
        if self.buf:
            chunk = bytes(self.buf[:size])
            del self.buf[:size]
            return chunk
        return self.port.read(size)

    def unread(self, data: bytes) -> None:
        self.buf[0:0] = data


class YmodemSender:
    def __init__(self, reader: SerialBuf):
        self.reader = reader
        self.port = reader.port

    def _read_byte(self, timeout: float) -> int | None:
        return self.reader.read_byte(timeout)

    def _wait_for(self, expected: set[int], timeout: float) -> int:
        deadline = time.time() + timeout
        while time.time() < deadline:
            value = self._read_byte(deadline - time.time())
            if value is None:
                break
            if value in expected:
                return value
            if value == CAN:
                raise RuntimeError("receiver cancelled YMODEM")
        raise TimeoutError(f"timeout waiting for {expected!r}")

    def _send_packet(self, blk: int, payload: bytes) -> None:
        header = SOH if len(payload) == 128 else STX
        crc = crc16(payload)
        packet = bytes([header, blk & 0xFF, (~blk) & 0xFF]) + payload
        packet += bytes([(crc >> 8) & 0xFF, crc & 0xFF])

        for _ in range(10):
            self.port.write(packet)
            self.port.flush()
            deadline = time.time() + 15.0
            while time.time() < deadline:
                reply = self._read_byte(deadline - time.time())
                if reply is None:
                    break
                if reply == ACK:
                    return
                if reply == NAK:
                    break
                if reply == CAN:
                    raise RuntimeError("receiver cancelled YMODEM")
        raise TimeoutError(f"no ACK for block {blk}")

    def send(self, path: Path) -> None:
        data = path.read_bytes()
        self._wait_for({CRC_MODE}, 20.0)

        header = f"{path.name}\0{len(data)}\0".encode("ascii")
        header = header.ljust(128, b"\0")
        self._send_packet(0, header)
        self._wait_for({CRC_MODE}, 10.0)

        offset = 0
        blk = 1
        while offset < len(data):
            chunk = data[offset : offset + 1024]
            offset += len(chunk)
            if len(chunk) < 1024:
                chunk = chunk.ljust(1024, b"\x1a")
            self._send_packet(blk, chunk)
            blk = (blk + 1) & 0xFF
            print(f"\rsent {min(offset, len(data))}/{len(data)} bytes", end="", flush=True)
        print()

        for attempt in range(10):
            self.port.write(bytes([EOT]))
            self.port.flush()
            reply = self._read_byte(3.0)
            if reply == NAK and attempt == 0:
                continue
            if reply == ACK:
                break
        else:
            raise TimeoutError("no ACK after EOT")

        # End of batch: empty header after receiver sends 'C' again.
        reply = self._read_byte(3.0)
        if reply == CRC_MODE:
            self._send_packet(0, bytes(128))


def wait_ready(reader: SerialBuf, timeout: float) -> None:
    deadline = time.time() + timeout
    buf = bytearray()
    while time.time() < deadline:
        chunk = reader.read_some(64)
        if chunk:
            buf.extend(chunk)
            text = buf.decode("latin1")
            sys.stdout.write(chunk.decode("ascii", "replace"))
            sys.stdout.flush()
            idx = text.find("READY")
            if idx >= 0:
                leftover = buf[idx + len("READY") :]
                if leftover.startswith(b"\r"):
                    leftover = leftover[1:]
                if leftover.startswith(b"\n"):
                    leftover = leftover[1:]
                reader.unread(bytes(leftover))
                return
            if "ERR " in text:
                raise RuntimeError("device reported an error before YMODEM")
        else:
            time.sleep(0.05)
    raise TimeoutError("device did not report READY")


def wait_done(reader: SerialBuf, timeout: float) -> None:
    deadline = time.time() + timeout
    buf = bytearray()
    while time.time() < deadline:
        try:
            chunk = reader.read_some(64)
        except serial.SerialException:
            return
        if chunk:
            buf.extend(chunk)
            text = buf.decode("ascii", "replace")
            sys.stdout.write(chunk.decode("ascii", "replace"))
            sys.stdout.flush()
            if "REBOOT" in text or "DONE" in text:
                return
            if "ERR " in text:
                raise RuntimeError("device reported an error after YMODEM")
        else:
            time.sleep(0.05)
    raise TimeoutError("device did not report DONE/REBOOT")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path, help="signed .bin or raw application .bin")
    parser.add_argument("--port", default=DEFAULT_PORT)
    parser.add_argument("--version", default="1.3.0", help="version used when signing a raw image")
    parser.add_argument("--baud", type=int, default=115200)
    args = parser.parse_args()

    image = args.image
    if not image.is_file():
        sys.stderr.write(f"missing image: {image}\n")
        return 1

    if not is_signed_image(image):
        print(f"signing {image} as {args.version} test")
        image = sign_image(image, args.version)

    print(f"opening {args.port}")
    with serial.Serial(args.port, args.baud, timeout=0.2, write_timeout=5.0) as port:
        port.reset_input_buffer()
        reader = SerialBuf(port)
        port.write(b"firmware update\r")
        port.flush()
        wait_ready(reader, 40.0)
        YmodemSender(reader).send(image)
        wait_done(reader, 10.0)

    print("upgrade transfer finished; MCU should reboot into MCUboot")
    return 0


if __name__ == "__main__":
    sys.exit(main())
