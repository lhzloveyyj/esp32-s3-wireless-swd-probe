#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ELF_FILE="${1:-/home/lhz/workspace/BedCleanerSortware_N32/rt-thread.elf}"
PACK_FILE="$ROOT_DIR/NSING.N32G45x_DFP.1.0.7.pack"
TARGET="${N32_TARGET:-n32g457vel7}"
SPEED="${N32_SWD_SPEED:-750k}"

PYTHON_BIN="${N32_PYTHON:-}"
if [[ -z "$PYTHON_BIN" || ! -x "$PYTHON_BIN" ]]; then
    for candidate in \
        /home/lhz/workspace/miniconda3/bin/python3 \
        /home/lhz/miniconda3/bin/python3 \
        "$(command -v python3 2>/dev/null || true)" \
        "$(command -v python 2>/dev/null || true)"; do
        if [[ -n "$candidate" && -x "$candidate" ]] &&
            "$candidate" -c 'import pyocd, elftools, serial' >/dev/null 2>&1; then
            PYTHON_BIN="$candidate"
            break
        fi
    done
fi
if [[ -z "$PYTHON_BIN" || ! -x "$PYTHON_BIN" ]]; then
    echo "No Python with pyocd, pyelftools and pyserial found." >&2
    echo "Set N32_PYTHON to the correct python3 executable." >&2
    exit 1
fi
export N32_PYTHON="$PYTHON_BIN"

TRANSPORT="${N32_TRANSPORT:-lan}"
if [[ "$TRANSPORT" == "lan" || "$TRANSPORT" == "usb" ]]; then
    XRDAP_HOST="${XRDAP_HOST:-192.168.4.1}"
    XRDAP_PORT="${XRDAP_PORT:-3241}"
    export XRDAP_HOST XRDAP_PORT
    if [[ "$TRANSPORT" == "lan" ]] &&
        [[ "$XRDAP_HOST" == "192.168.4.1" ]] &&
        ! ping -c 1 -W 1 "$XRDAP_HOST" >/dev/null 2>&1; then
        if command -v nmcli >/dev/null 2>&1; then
            wifi_dev="$(nmcli -t -f DEVICE,TYPE device status |
                awk -F: '$2 == "wifi" { print $1; exit }')"
            if [[ -n "$wifi_dev" ]]; then
                nmcli connection up "XR-DAP-S3" ifname "$wifi_dev" >/dev/null 2>&1 ||
                    nmcli device wifi connect "XR-DAP-S3" password "12345678" \
                        ifname "$wifi_dev" >/dev/null
            fi
        fi
    fi
    export N32_ELF="$ELF_FILE"
    export N32_PACK="$PACK_FILE"
    export N32_TARGET="$TARGET"
    export N32_SWD_SPEED="$SPEED"
    if [[ "${N32_FAST_FLASH:-1}" == "1" ]]; then
        exec "$PYTHON_BIN" "$ROOT_DIR/n32_fast_flash.py" "$ELF_FILE"
    fi
    exec "$PYTHON_BIN" "$ROOT_DIR/lan_flash_n32.py"
fi

if [[ ! -f "$ELF_FILE" ]]; then
    echo "N32 firmware not found: $ELF_FILE" >&2
    exit 1
fi

if [[ ! -f "$PACK_FILE" ]]; then
    echo "N32 CMSIS pack not found: $PACK_FILE" >&2
    exit 1
fi

PYOCD_ARGS=(
    flash
    -O load.pre_reset=off
    -O smart_flash=False
    --pack "$PACK_FILE"
    --target "$TARGET"
    --frequency "$SPEED"
    --connect attach
    --erase sector
    --format elf
    --no-reset
    "$ELF_FILE"
)

# Direct USB access works after installing 70-xrdap.rules. This host currently
# needs a privileged container because the rule cannot be installed without a
# sudo terminal.
if pyocd list 2>/dev/null | grep -q "XR-DAP-S3 CMSIS-DAP"; then
    exec pyocd "${PYOCD_ARGS[@]}"
fi

if ! command -v docker >/dev/null 2>&1; then
    echo "CMSIS-DAP is not accessible; install 70-xrdap.rules in /etc/udev/rules.d." >&2
    exit 1
fi

printf -v PYOCD_CMD '%q ' /home/lhz/workspace/miniconda3/bin/python3 -m pyocd "${PYOCD_ARGS[@]}"
exec docker run --rm --privileged -e HOME=/home/lhz -v /:/host \
    "${PYOCD_DOCKER_IMAGE:-ubuntu-npu:v2.0.10.2}" \
    chroot /host /bin/bash -lc "cd '$PWD' && $PYOCD_CMD"
