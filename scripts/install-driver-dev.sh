#!/bin/bash
# Installs a locally built driver for development. Run as root:
#   sudo scripts/install-driver-dev.sh build/Brooky.driver
#
# Copies the bundle into /Library/Audio/Plug-Ins/HAL next to any old copy,
# swaps it in with a rename, then restarts coreaudiod so it loads the new one.
set -euo pipefail

HAL_DIR="/Library/Audio/Plug-Ins/HAL"
SOURCE="${1:?usage: $0 path/to/Name.driver}"
SOURCE="${SOURCE%/}"
NAME="$(basename "$SOURCE")"

if [[ "$(id -u)" -ne 0 ]]; then
    echo "error: run as root (sudo)" >&2
    exit 1
fi
if [[ "$NAME" != *.driver || ! -f "$SOURCE/Contents/Info.plist" ]]; then
    echo "error: $SOURCE is not a .driver bundle" >&2
    exit 1
fi

STAGE="$HAL_DIR/.$NAME.new"
OLD="$HAL_DIR/.$NAME.old"
rm -rf "$STAGE" "$OLD"
ditto "$SOURCE" "$STAGE"
chown -R root:wheel "$STAGE"
chmod -R go-w "$STAGE"

# Verify the root-owned copy, not the source: the source may sit in a
# directory other users can write to, and could change after a check.
if ! codesign --verify --strict "$STAGE"; then
    rm -rf "$STAGE"
    echo "error: $SOURCE has no valid signature; nothing was installed" >&2
    exit 1
fi

if [[ -e "$HAL_DIR/$NAME" ]]; then
    mv "$HAL_DIR/$NAME" "$OLD"
fi
mv "$STAGE" "$HAL_DIR/$NAME"
rm -rf "$OLD"

# The driver was called AudioMixer.driver before the project became Brooky.
# Left in place it would publish a second pair of devices.
for former in AudioMixer.driver; do
    if [[ "$former" != "$NAME" && -e "$HAL_DIR/$former" ]]; then
        rm -rf "$HAL_DIR/$former"
        echo "removed the former $HAL_DIR/$former"
    fi
done

# `launchctl kickstart` of coreaudiod is refused since macOS 14.4; launchd
# restarts it immediately after it is killed.
killall coreaudiod 2>/dev/null || true
echo "installed $HAL_DIR/$NAME and restarted coreaudiod"
