#!/bin/bash
# Installs Brooky @VERSION@ into /Applications:
#
#   curl -fsSL https://brookyapp.github.io/install.sh | bash
#
# Brooky updates itself after that. BROOKY_APPDIR=~/Applications installs it
# there instead.
#
# A file that curl downloads is not marked as coming from the internet, so
# macOS does not stop Brooky the first time, as it does after a download in a
# browser. This script is what you trust instead: it checks that the archive
# is the one published with it, and that the app is signed.

set -euo pipefail

VERSION="@VERSION@"
ZIP_URL="@ZIP_URL@"
ZIP_SHA256="@ZIP_SHA256@"
MIN_MACOS="@MIN_MACOS@"
BUNDLE_ID="@BUNDLE_ID@"
APPDIR="${BROOKY_APPDIR:-/Applications}"
APP="$APPDIR/Brooky.app"

fail() { echo "Brooky: $*" >&2; exit 1; }

[ "$(uname -s)" = Darwin ] || fail "Brooky runs on macOS only."
macos=$(sw_vers -productVersion)
lowest=$(printf '%s\n%s\n' "$MIN_MACOS" "$macos" | sort -t. -k1,1n -k2,2n -k3,3n | head -1)
[ "$lowest" = "$MIN_MACOS" ] || fail "Brooky needs macOS $MIN_MACOS or later; this Mac has $macos."
mkdir -p "$APPDIR"
[ -w "$APPDIR" ] || fail "$APPDIR is not writable by you. Try BROOKY_APPDIR=~/Applications."

work=$(mktemp -d)
trap 'rm -rf "${work:?}"' EXIT

echo "Downloading Brooky $VERSION…"
curl -fL --progress-bar -o "$work/Brooky.zip" "$ZIP_URL"
[ "$(shasum -a 256 "$work/Brooky.zip" | cut -d' ' -f1)" = "$ZIP_SHA256" ] \
    || fail "the download is not the published archive. Nothing was installed."

ditto -x -k "$work/Brooky.zip" "$work"
[ -d "$work/Brooky.app" ] || fail "the archive has no Brooky.app in it. Nothing was installed."
codesign --verify --strict -R="identifier \"$BUNDLE_ID\"" "$work/Brooky.app" 2>/dev/null \
    || fail "Brooky.app is not signed as it should be. Nothing was installed."

if pgrep -xq Brooky; then
    echo "Quitting Brooky…"
    osascript -e "tell application id \"$BUNDLE_ID\" to quit" >/dev/null 2>&1 || true
    for _ in $(seq 1 50); do pgrep -xq Brooky || break; sleep 0.2; done
    pgrep -xq Brooky && fail "Brooky is still running. Quit it, then run this again."
fi

rm -rf "${APP:?}"
ditto "$work/Brooky.app" "$APP"
# One more in the daily total of installs: the version, and nothing about you or this Mac.
curl -fs -m 3 -o /dev/null -d "kind=terminal&version=$VERSION" https://brooky-api.pages.dev/hit || true
echo "Installed Brooky $VERSION in $APPDIR. Opening it…"
open "$APP"
