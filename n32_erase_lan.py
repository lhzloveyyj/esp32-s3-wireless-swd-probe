#!/usr/bin/env python3
"""Erase an N32 address range through the stable pyOCD erase path."""

from __future__ import annotations

import os
import sys

from pyocd.probe.pydapaccess import dap_access_cmsis_dap

from lan_flash_n32 import TcpDapInterface


def main() -> None:
    root = os.path.dirname(os.path.abspath(__file__))
    interface = TcpDapInterface(
        os.environ.get("XRDAP_HOST", "192.168.4.1"),
        int(os.environ.get("XRDAP_PORT", "3241")),
    )
    dap_access_cmsis_dap._get_interfaces = lambda: [interface]
    start = int(os.environ["N32_ERASE_START"], 0)
    end = int(os.environ["N32_ERASE_END"], 0)
    sys.argv = [
        "pyocd",
        "erase",
        "-q",
        "--script",
        os.path.join(root, "n32_pyocd_user.py"),
        "--pack",
        os.path.join(root, "NSING.N32G45x_DFP.1.0.7.pack"),
        "--target",
        os.environ.get("N32_TARGET", "n32g457vel7"),
        "--frequency",
        os.environ.get("N32_SWD_SPEED", "750k"),
        "--connect",
        "attach",
        "--sector",
        f"{start:#x}-{end:#x}",
    ]
    from pyocd.__main__ import main as pyocd_main

    pyocd_main()


if __name__ == "__main__":
    main()
