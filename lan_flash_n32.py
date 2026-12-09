#!/usr/bin/env python3
"""Run pyOCD against a CMSIS-DAP over TCP probe without USB/USB-IP."""

from __future__ import annotations

import atexit
import os
import socket
import struct
import sys
import time
from collections import Counter

from pyocd.probe.pydapaccess.interface.interface import Interface
from pyocd.probe.pydapaccess import dap_access_cmsis_dap


class TcpDapInterface(Interface):
    SERIAL = "XRobot-XRDAP-C49E7E10497C"
    HEADER_LEN = 8
    MAGIC = b"DAP\0"
    REQUEST = 1
    RESPONSE = 2

    def __init__(self, host: str, port: int) -> None:
        super().__init__()
        self.host = host
        self.port = port
        self.vid = 0x1D50
        self.pid = 0x6199
        self.vendor_name = "XRobot"
        self.product_name = "XR-DAP-S3 CMSIS-DAP"
        self.serial_number = self.SERIAL
        self.packet_size = 1024
        self.packet_count = 1
        self._sock: socket.socket | None = None
        self._stats_enabled = os.environ.get("XRDAP_STATS") == "1"
        self._started = time.monotonic()
        self._request_count = 0
        self._request_bytes = 0
        self._response_bytes = 0
        self._network_read_s = 0.0
        self._commands: Counter[int] = Counter()
        self._requested_clock_hz: int | None = None

    @property
    def is_bulk(self) -> bool:
        return True

    def open(self) -> None:
        if self._sock is None:
            self._started = time.monotonic()
            self._request_count = 0
            self._request_bytes = 0
            self._response_bytes = 0
            self._network_read_s = 0.0
            self._commands.clear()
            self._requested_clock_hz = None
            last_error: OSError | None = None
            for attempt in range(5):
                try:
                    self._sock = socket.create_connection(
                        (self.host, self.port),
                        timeout=10,
                    )
                    break
                except OSError as err:
                    last_error = err
                    if attempt != 4:
                        time.sleep(1 + attempt)
            if self._sock is None:
                raise RuntimeError("TCP DAP connection failed") from last_error
            self._sock.settimeout(20)

    def close(self) -> None:
        if self._sock is None:
            return
        self._sock.close()
        self._sock = None
        if self._stats_enabled:
            elapsed = time.monotonic() - self._started
            commands = " ".join(
                f"{command:02x}:{count}"
                for command, count in sorted(self._commands.items())
            )
            print(
                "XRDAP stats: "
                f"elapsed={elapsed:.3f}s requests={self._request_count} "
                f"request={self._request_bytes}B response={self._response_bytes}B "
                f"network_read={self._network_read_s:.3f}s "
                f"clock={self._requested_clock_hz or 'unknown'}Hz commands=[{commands}]",
                file=sys.stderr,
            )

    def write(self, data) -> None:
        if self._sock is None:
            raise RuntimeError("TCP DAP is not open")
        payload = bytes(data)
        header = self.MAGIC + struct.pack("<HBB", len(payload), self.REQUEST, 0)
        self._request_count += 1
        self._request_bytes += len(payload)
        if payload:
            self._commands[payload[0]] += 1
            if payload[0] == 0x11 and len(payload) >= 5:
                self._requested_clock_hz = struct.unpack_from("<I", payload, 1)[0]
        self._sock.sendall(header + payload)

    def _read_exact(self, size: int) -> bytes:
        if self._sock is None:
            raise RuntimeError("TCP DAP is not open")
        chunks = bytearray()
        while len(chunks) < size:
            part = self._sock.recv(size - len(chunks))
            if not part:
                raise RuntimeError("TCP DAP closed the connection")
            chunks.extend(part)
        return bytes(chunks)

    def read(self):
        started = time.monotonic()
        header = self._read_exact(self.HEADER_LEN)
        if header[:4] != self.MAGIC:
            raise RuntimeError(f"invalid TCP DAP header: {header.hex()}")
        length, frame_type, _ = struct.unpack("<HBB", header[4:])
        if frame_type != self.RESPONSE:
            raise RuntimeError(f"unexpected TCP DAP frame type {frame_type}")
        payload = self._read_exact(length)
        self._network_read_s += time.monotonic() - started
        self._response_bytes += len(payload)
        return payload

    def read_swo(self):
        return bytearray()


def main() -> None:
    host = os.environ.get("XRDAP_HOST", "192.168.4.1")
    port = int(os.environ.get("XRDAP_PORT", "3241"))
    interface = TcpDapInterface(host, port)
    atexit.register(interface.close)
    dap_access_cmsis_dap._get_interfaces = lambda: [interface]

    root = os.path.dirname(os.path.abspath(__file__))
    elf = os.environ.get(
        "N32_ELF",
        "/home/lhz/workspace/BedCleanerSortware_N32/rt-thread.elf",
    )
    pack = os.environ.get(
        "N32_PACK",
        os.path.join(root, "NSING.N32G45x_DFP.1.0.7.pack"),
    )

    sys.argv = [
        "pyocd",
        "flash",
        "--script",
        os.path.join(root, "n32_pyocd_user.py"),
        "-O",
        "smart_flash=False",
        "--pack",
        pack,
        "--target",
        os.environ.get("N32_TARGET", "n32g457vel7"),
        "--frequency",
        os.environ.get("N32_SWD_SPEED", "750k"),
        "--connect",
        "attach",
        "--erase",
        "sector",
        "--format",
        "elf",
        "--no-reset",
        elf,
    ]
    from pyocd.__main__ import main as pyocd_main

    pyocd_main()


if __name__ == "__main__":
    main()
