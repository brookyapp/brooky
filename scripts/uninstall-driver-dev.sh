#!/bin/bash
# Removes the development driver. Run as root:
#   sudo scripts/uninstall-driver-dev.sh AudioMixer.driver
set -euo pipefail

HAL_DIR="/Library/Audio/Plug-Ins/HAL"
NAME="${1:?usage: $0 Name.driver}"

if [[ "$(id -u)" -ne 0 ]]; then
    echo "error: run as root (sudo)" >&2
    exit 1
fi
if [[ "$NAME" != *.driver || "$NAME" == */* ]]; then
    echo "error: expected a bundle name like AudioMixer.driver" >&2
    exit 1
fi

if [[ -e "$HAL_DIR/$NAME" ]]; then
    rm -rf "$HAL_DIR/$NAME"
    killall coreaudiod 2>/dev/null || true
    echo "removed $HAL_DIR/$NAME and restarted coreaudiod"
else
    echo "$HAL_DIR/$NAME is not installed"
fi
