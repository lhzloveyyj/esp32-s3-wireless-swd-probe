#!/usr/bin/env python3
"""Two-stage N32 flasher: stable pyOCD erase, then a RAM programming loop."""

from __future__ import annotations

import os
import struct
import subprocess
import sys
import time

from elftools.elf.elffile import ELFFile
from pyocd.core import exceptions
from pyocd.core.helpers import ConnectHelper
from pyocd.core.target import Target
from pyocd.probe.pydapaccess import dap_access_cmsis_dap

from lan_flash_n32 import TcpDapInterface
from n32_progress import N32Progress

APP_START = 0x08020000
FLASH_END = 0x08080000
DBGMCU_CTRL = 0xE0042004
LOADER_ADDRESS = 0x2000E000
CHECKSUM_ADDRESS = LOADER_ADDRESS + 0x96
STACK_TOP = 0x2000D000
CALL_STUB = 0x2000F000
CHUNK_BUFFERS = (0x20010000, 0x20018000)
CHUNK_SIZE = 0x8000
LOADER_HEX = (
    "2de9f04304464518164642f20007c4f2020743f20008c4f2000840f22310c4f2"
    "6750786048f6ab10ccf6ef507860f86850f01400f860ac4220d214f50069a945"
    "00d9a9464af6aa20c8f80000386950f0010038614c450cd256f8040b44f8040b"
    "f86810f001010029fad110f0140007d1f0e7386930f001003861dce7002004e0"
    "f86850f01400f8600120396931f001013961bde8f08370b50446451849f6c552"
    "c8f21c120023ac4209d254f8040b424040f29311c0f200114a431b18f3e792ea"
    "030070bd"
)


def image_from_elf(path: str, page_size: int) -> tuple[int, bytearray]:
    with open(path, "rb") as stream:
        elf = ELFFile(stream)
        chunks = []
        for segment in elf.iter_segments():
            if segment["p_type"] != "PT_LOAD" or segment["p_filesz"] == 0:
                continue
            address = segment["p_paddr"]
            data = segment.data()
            if APP_START <= address < FLASH_END:
                chunks.append((address, data))
    if not chunks:
        raise ValueError("ELF has no application data")
    start = min(address for address, _ in chunks)
    end = max(address + len(data) for address, data in chunks)
    end = (end + page_size - 1) // page_size * page_size
    image = bytearray([0xFF]) * (end - start)
    for address, data in chunks:
        image[address - start:address - start + len(data)] = data
    return start, image


def image_from_firmware(path: str, page_size: int) -> tuple[int, bytearray]:
    if not path.lower().endswith(".bin"):
        start, image = image_from_elf(path, page_size)
        if start + len(image) > FLASH_END:
            raise ValueError(
                f"ELF image {len(image)} bytes at {start:#010x} "
                f"does not fit below {FLASH_END:#010x}"
            )
        return start, image

    start = int(os.environ.get("N32_BIN_ADDRESS", hex(APP_START)), 0)
    if start < APP_START or start >= FLASH_END:
        raise ValueError(
            f"BIN start address {start:#010x} is outside "
            f"{APP_START:#010x}..{FLASH_END:#010x}"
        )
    with open(path, "rb") as stream:
        image = bytearray(stream.read())
    if not image:
        raise ValueError("BIN file is empty")
    padded_size = (len(image) + page_size - 1) // page_size * page_size
    if start + padded_size > FLASH_END:
        raise ValueError(
            f"BIN image {len(image)} bytes does not fit from {start:#010x}"
        )
    image.extend(b"\xFF" * (padded_size - len(image)))
    return start, image


def checksum(data: bytearray) -> int:
    value = 0x811C9DC5
    total = 0
    for (word,) in struct.iter_unpack("<I", data):
        value = ((value ^ word) * 0x01000193) & 0xFFFFFFFF
        total = (total + word) & 0xFFFFFFFF
    return value ^ total


def wait_for_halt(core, timeout: float) -> int:
    deadline = time.monotonic() + timeout
    while True:
        try:
            if core.get_state() == Target.State.HALTED:
                return core.read_core_register("r0")
        except exceptions.TransferError:
            pass
        if time.monotonic() >= deadline:
            core.halt()
            return core.read_core_register("r0")
        time.sleep(0.02)


def main() -> None:
    progress = N32Progress()
    success = False
    started = time.monotonic()
    try:
        root = os.path.dirname(os.path.abspath(__file__))
        elf_path = (
            sys.argv[1]
            if len(sys.argv) > 1
            else os.environ.get(
                "N32_ELF",
                "/home/lhz/workspace/BedCleanerSortware_N32/rt-thread.elf",
            )
        )
        start, image = image_from_firmware(elf_path, 0x800)
        end = start + len(image)
        print(f"image: {elf_path}, {len(image)} bytes at {start:#010x}", flush=True)
        erase_env = os.environ.copy()
        erase_env.update(
            {
                "N32_ERASE_START": hex(start),
                "N32_ERASE_END": hex(end),
                "N32_SWD_SPEED": os.environ.get("N32_SWD_SPEED", "750k"),
            }
        )
        progress.update("ERASE", 0, len(image))
        print(
            f"erase: {start:#010x}..{end:#010x}, starting...",
            flush=True,
        )
        phase = time.monotonic()
        subprocess.run(
            [sys.executable, os.path.join(root, "n32_erase_lan.py")],
            env=erase_env,
            check=True,
        )
        print(f"erase: {time.monotonic() - phase:.2f}s", flush=True)

        interface = TcpDapInterface(
            os.environ.get("XRDAP_HOST", "192.168.4.1"),
            int(os.environ.get("XRDAP_PORT", "3241")),
        )
        dap_access_cmsis_dap._get_interfaces = lambda: [interface]
        session = ConnectHelper.session_with_chosen_probe(
            blocking=False,
            return_first=True,
            auto_open=False,
            options={
                "target_override": os.environ.get("N32_TARGET", "n32g457vel7"),
                "pack": os.path.join(root, "NSING.N32G45x_DFP.1.0.7.pack"),
                "frequency": int(os.environ.get("N32_SWD_SPEED_HZ", "750000")),
                "dap_protocol": "swd",
                "connect_mode": "attach",
                "auto_unlock": False,
            },
        )
        if session is None:
            raise SystemExit("no TCP DAP probe")

        phase = time.monotonic()
        progress.update("PROGRAM", 0, len(image))
        session.open(init_board=False)
        with session:
            target = session.target
            target.init()
            target.selected_core = 0
            core = target.cores[0]
            core.halt()
            target.write32(DBGMCU_CTRL, 0x307)
            target.write_memory_block8(CALL_STUB, b"\x00\xbe\xfe\xe7")
            target.write_memory_block8(LOADER_ADDRESS, bytes.fromhex(LOADER_HEX))

            upload_time = 0.0
            wait_time = 0.0
            pending: tuple[int, int] | None = None
            for index, offset in enumerate(range(0, len(image), CHUNK_SIZE)):
                chunk = image[offset:offset + CHUNK_SIZE]
                address = start + offset
                buffer = CHUNK_BUFFERS[index & 1]
                mark = time.monotonic()
                target.write_memory_block8(buffer, chunk)
                upload_time += time.monotonic() - mark

                if pending is not None:
                    mark = time.monotonic()
                    result = wait_for_halt(core, 30.0)
                    wait_time += time.monotonic() - mark
                    if result != 0:
                        raise RuntimeError(
                            f"RAM programmer failed at {pending[0]:#010x}: {result}"
                        )
                    print(f"program: {pending[1]}/{len(image)} bytes")
                    progress.update("PROGRAM", pending[1], len(image))

                core.write_core_registers_raw(
                    ["pc", "sp", "lr", "r0", "r1", "r2"],
                    [
                        LOADER_ADDRESS | 1,
                        STACK_TOP,
                        CALL_STUB | 1,
                        address,
                        len(chunk),
                        buffer,
                    ],
                )
                core.resume()
                pending = (address, offset + len(chunk))

            if pending is not None:
                mark = time.monotonic()
                result = wait_for_halt(core, 30.0)
                wait_time += time.monotonic() - mark
                if result != 0:
                    raise RuntimeError(
                        f"RAM programmer failed at {pending[0]:#010x}: {result}"
                    )
                print(f"program: {pending[1]}/{len(image)} bytes")
                progress.update("PROGRAM", pending[1], len(image))
            print(
                f"program: {time.monotonic() - phase:.2f}s "
                f"(upload={upload_time:.2f}s, wait={wait_time:.2f}s)"
            )

            progress.update("VERIFY", len(image), len(image))
            core.write_core_registers_raw(
                ["pc", "sp", "lr", "r0", "r1"],
                [
                    CHECKSUM_ADDRESS | 1,
                    STACK_TOP,
                    CALL_STUB | 1,
                    start,
                    len(image),
                ],
            )
            core.resume()
            actual = wait_for_halt(core, 10.0)
            expected = checksum(image)
            if actual != expected:
                raise RuntimeError(
                    f"checksum mismatch: {actual:#010x} != {expected:#010x}"
                )
            print(f"verify: {actual:#010x}")
            progress.update("REBOOT", len(image), len(image))
            core.reset_and_halt()
            core.resume()
            elapsed = time.monotonic() - started
            print(
                f"complete: {elapsed:.3f}s, "
                f"{len(image) / 1024 / elapsed:.2f} KiB/s"
            )
            success = True
    finally:
        progress.close(success)


if __name__ == "__main__":
    main()
