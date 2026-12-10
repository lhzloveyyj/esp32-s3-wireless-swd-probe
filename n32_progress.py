"""Send N32 SWD flashing progress to the ESP32 dashboard."""

from __future__ import annotations

import os
import socket
import threading
import time


class N32Progress:
    """Best-effort UDP reporter; firmware flashing never depends on it."""

    def __init__(self) -> None:
        self._host = os.environ.get("XRDAP_HOST", "192.168.4.1")
        self._port = int(os.environ.get("XRDAP_PROGRESS_PORT", "3242"))
        try:
            self._socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        except OSError as error:
            self._socket = None
            print(f"[进度] UDP 状态上报不可用: {error}")
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._state = "XRFLASH SWD PREPARE 0 0 0"
        self._warned = False
        self._thread = threading.Thread(
            target=self._heartbeat,
            name="n32-progress",
            daemon=True,
        )
        self._thread.start()

    def update(self, phase: str, done: int = 0, total: int = 0) -> None:
        percent = min(100, int(done * 100 / total)) if total > 0 else 0
        packet = f"XRFLASH SWD {phase} {percent} {done} {total}"
        with self._lock:
            self._state = packet
        self._send(packet)

    def close(self, success: bool) -> None:
        self.update("DONE" if success else "FAIL")
        self._stop.set()
        self._thread.join(timeout=1.0)
        if self._socket is not None:
            self._socket.close()

    def _heartbeat(self) -> None:
        while not self._stop.wait(1.0):
            with self._lock:
                packet = self._state
            self._send(packet)

    def _send(self, packet: str) -> None:
        if self._socket is None:
            return
        try:
            self._socket.sendto(packet.encode("ascii"), (self._host, self._port))
        except OSError as error:
            if not self._warned:
                self._warned = True
                print(f"[进度] UDP 状态上报不可用: {error}")
