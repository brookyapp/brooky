#!/bin/bash
# End-to-end test through the installed driver and the real HAL:
#   scripts/test-e2e.sh build/mixer build/probe      (or: make test-e2e)
#
# Each case runs the mixer with synthetic sources, records "Audio Mixer Out"
# with `probe` and checks what arrived.
#
#   --test-input 8   an 8-channel source of coded samples on the mix's clock.
#                    `probe --decode L,R` checks that each side carries exactly
#                    the expected source channel, every frame in order.
#   --test-tone R    a 2-channel source at R Hz, so it goes through the
#                    resampler. `probe --tone L,R` checks the pitch on each
#                    side and that nothing but the tone is there.
#
# Needs the driver installed and microphone access for the app this is started
# from. Takes about two minutes.
set -uo pipefail

MIXER="${1:?usage: $0 path/to/mixer path/to/probe}"
PROBE="${2:?usage: $0 path/to/mixer path/to/probe}"
failures=0
mixer_pid=""

start_mixer() {
    "$MIXER" run "$@" --quiet >/dev/null 2>&1 &
    mixer_pid=$!
    sleep 1
}

stop_mixer() {
    kill -INT "$mixer_pid" 2>/dev/null
    wait "$mixer_pid" 2>/dev/null
}

# expect LABEL PROBE-ARGS...   — run the probe against the running mixer
expect() {
    local label="$1"; shift
    local output
    if output="$("$PROBE" "$@" 2>&1)"; then
        printf 'ok    %-58s %s\n' "$label" "$*"
        # For tones, show what was measured: pitch, level and residual.
        if [[ "$1" == "--tone" ]]; then grep ': tone at' <<<"$output" | sed 's/^/        /'; fi
    else
        printf 'FAIL  %-58s %s\n%s\n' "$label" "$*" "$output"
        failures=$((failures + 1))
    fi
}

# routes "L,R" STRIP...   — the coded source with these strips
routes() {
    local expected="$1"; shift
    local args=(--test-input 8)
    for s in "$@"; do args+=(--strip "$s"); done
    start_mixer "${args[@]}"
    expect "$*" --decode "$expected" 2
    stop_mixer
}

# tones RATE "L,R" STRIP...   — the tone source at RATE with these strips
tones() {
    local rate="$1" expected="$2"; shift 2
    local args=(--test-tone "$rate")
    for s in "$@"; do args+=(--strip "$s"); done
    start_mixer "${args[@]}"
    expect "tone at $rate Hz: $*" --tone "$expected" 3
    stop_mixer
}

# Every channel in turn, hard left then hard right.
for ch in 1 2 3 4 5 6 7 8; do
    routes "$ch,0" "mono:$ch:pan=-1"
    routes "0,$ch" "mono:$ch:pan=1"
done

# Stereo pairs, including ones that are not neighbours and a swapped pair.
routes "1,2" "stereo:1/2"
routes "3,4" "stereo:3/4"
routes "7,8" "stereo:7/8"
routes "2,7" "stereo:2/7"
routes "2,1" "stereo:2/1"

# A muted strip adds nothing; balance hard to one side silences the other.
routes "5,6" "stereo:5/6" "stereo:1/2:mute"
routes "5,0" "stereo:5/6:pan=-1"
routes "0,0" "stereo:1/2:mute"

# Resampled sources: the left tone is 997 Hz, the right one 1499 Hz. Rates
# below, at and above the mix's 48 kHz; sides kept apart, swapped, one alone.
tones 44100 "997,1499" "stereo:1/2"
tones 48000 "997,1499" "stereo:1/2"
tones 96000 "1499,997" "stereo:2/1"
tones 16000 "997,0"    "mono:1:pan=-1"
tones 192000 "0,1499"  "mono:2:pan=1"
tones 88200 "997,1499" "stereo:1/2:gain=-12"

# Two sources in one mix: the coded one on the left stays bit-exact while a
# resampled tone plays on the right.
start_mixer --test-input 8 --strip "mono:3:pan=-1" --test-tone 44100 --strip "mono:2:pan=1"
expect "coded left + resampled tone right" --decode "3,x" 2
expect "coded left + resampled tone right" --tone "x,1499" 3
stop_mixer

# Two resampled sources at different rates, one per side.
start_mixer --test-tone 44100 --strip "mono:1:pan=-1" --test-tone 96000 --strip "mono:2:pan=1"
expect "two tone sources, 44.1 kHz left and 96 kHz right" --tone "997,1499" 3
stop_mixer

if [[ "$failures" -eq 0 ]]; then
    echo "PASS"
else
    echo "FAIL: $failures case(s)"
    exit 1
fi
