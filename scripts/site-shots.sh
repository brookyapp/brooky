#!/bin/bash
# Takes the pictures of Brooky that the site shows:
#
#   scripts/site-shots.sh APP SNAPSHOT_DIR
#
# APP is a Debug build (make xcode), which can open on the previews' made-up
# mix and keep a picture of its window (-SnapshotPath, App/Sources/BrookyApp.swift).
# It runs as a second copy next to an installed Brooky: the made-up mix plays
# no sound and saves nothing. Each view is taken in dark and in light.
#
# Distribution/site/scripts/crop-shots.mjs then cuts them for the site.

set -euo pipefail

APP=${1:?usage: site-shots.sh APP SNAPSHOT_DIR}
OUT=${2:?usage: site-shots.sh APP SNAPSHOT_DIR}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
BIN="$APP/Contents/MacOS/Brooky"

stop() { pkill -f "$BIN" || true; }
trap stop EXIT

shoot() {
    local name=$1; shift
    rm -f "$OUT/$name.png"
    # -n: a copy of its own even if Brooky is running; ignoring the saved
    # state makes it open its window even if the window was closed last time.
    open -n "$APP" --args -PreviewData YES -ApplePersistenceIgnoreState YES \
        -SnapshotPath "$OUT/$name.png" "$@"
    for _ in $(seq 1 20); do
        [ -s "$OUT/$name.png" ] && break
        sleep 1
    done
    [ -s "$OUT/$name.png" ] || { echo "No picture of $name." >&2; exit 1; }
    # The meters settle after the first second; the picture is renewed every second.
    sleep 3
    stop
    sleep 1
}

stop
for theme in dark light; do
    shoot "main-$theme" -Appearance "$theme"
    shoot "menubar-$theme" -Appearance "$theme" -PreviewMenuBar YES
    shoot "picker-$theme" -Appearance "$theme" -PreviewPicker YES
done
echo "Snapshots in $OUT"
