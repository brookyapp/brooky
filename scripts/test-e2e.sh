#!/bin/bash
# End-to-end routing test through the installed driver and the real HAL:
#   scripts/test-e2e.sh build/mixer build/probe      (or: make test-e2e)
#
# For each case it runs the mixer with the synthetic 8-channel test source and
# a set of strips, records "Audio Mixer Out" with `probe --decode` and checks
# that the left and right of the mix carry exactly the expected source
# channels, every frame in order. Needs the driver installed and microphone
# access for the app this is started from. Takes about a minute.
set -uo pipefail

MIXER="${1:?usage: $0 path/to/mixer path/to/probe}"
PROBE="${2:?usage: $0 path/to/mixer path/to/probe}"
failures=0

# check "L,R" strip...   — expected source channels, then the mixer's strips
check() {
    local expected="$1"; shift
    local strips=()
    for s in "$@"; do strips+=(--strip "$s"); done

    "$MIXER" run --test-input 8 "${strips[@]}" --quiet >/dev/null 2>&1 &
    local mixer_pid=$!
    sleep 1
    local output
    if output="$("$PROBE" --decode "$expected" 2 2>&1)"; then
        printf 'ok    %-28s -> %s\n' "$*" "$expected"
    else
        printf 'FAIL  %-28s -> %s\n%s\n' "$*" "$expected" "$output"
        failures=$((failures + 1))
    fi
    kill -INT "$mixer_pid" 2>/dev/null
    wait "$mixer_pid" 2>/dev/null
}

# Every channel in turn, hard left then hard right.
for ch in 1 2 3 4 5 6 7 8; do
    check "$ch,0" "mono:$ch:pan=-1"
    check "0,$ch" "mono:$ch:pan=1"
done

# Stereo pairs, including ones that are not neighbours and a swapped pair.
check "1,2" "stereo:1/2"
check "3,4" "stereo:3/4"
check "7,8" "stereo:7/8"
check "2,7" "stereo:2/7"
check "2,1" "stereo:2/1"

# A muted strip adds nothing; balance hard to one side silences the other.
check "5,6" "stereo:5/6" "stereo:1/2:mute"
check "5,0" "stereo:5/6:pan=-1"
check "0,0" "stereo:1/2:mute"

if [[ "$failures" -eq 0 ]]; then
    echo "PASS"
else
    echo "FAIL: $failures case(s)"
    exit 1
fi
