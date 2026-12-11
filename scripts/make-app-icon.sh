#!/bin/bash
# Makes App/Resources/AppIcon.icns from the 1024 × 1024 master,
# App/Icon/AppIcon-1024.png (transparent, the tile on Apple's icon grid).
# Run it after changing the master; both builds copy the .icns as it is.
set -euo pipefail

MASTER="${1:-App/Icon/AppIcon-1024.png}"
OUT="${2:-App/Resources/AppIcon.icns}"
SET="$(mktemp -d)/AppIcon.iconset"
mkdir -p "$SET"

for size in 16 32 128 256 512; do
    sips -z "$size" "$size" "$MASTER" --out "$SET/icon_${size}x${size}.png" >/dev/null
    double=$((size * 2))
    sips -z "$double" "$double" "$MASTER" --out "$SET/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$SET" -o "$OUT"
rm -rf "$(dirname "$SET")"
echo "wrote $OUT"
