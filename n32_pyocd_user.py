"""pyOCD target hooks for N32G45x wireless flashing."""

DBGMCU_CTRL = 0xE0042004
DBG_IWDG_STOP = 0x00000100


def _stop_iwdg_when_halted(target) -> None:
    try:
        target.write32(DBGMCU_CTRL, DBG_IWDG_STOP | 0x207)
        LOG.info("N32 DBGMCU_CTRL=%#010x (IWDG stopped while halted)",
                 target.read32(DBGMCU_CTRL))
    except Exception as err:
        LOG.warning("failed to enable IWDG debug-stop: %s", err)


def did_connect(board) -> None:
    _stop_iwdg_when_halted(board.target)


def did_reset(core, reset_type) -> None:
    _stop_iwdg_when_halted(core)
