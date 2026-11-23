# Roadmap: stages 0–1 — skeleton and loopback driver

Draft, **November 2026**. Details stages 0 and 1 from the [design, §7](design.md#7-roadmap). Estimates are guidelines, not commitments.

**Goal of these stages:** our virtual input appears in the system. A test utility writes audio into it, and any app (QuickTime, Zoom) records that audio bit-exact. No mixer, UI or device capture yet.

## Development requirements

- macOS 14 or later, Apple Silicon or Intel.
- Xcode 26 (Apple clang, Swift 6) and its command-line tools.
- Administrator rights to install the driver locally.
- A code-signing identity may be required to load the driver — see step 1.1.

## Stage 0. Repository skeleton (0.5–1 day)

### Layout

```
Driver/                 C11 AudioServerPlugIn → AudioMixer.driver
  Sources/              plugin.c, objects.c, io.c, ring.h …
  Info.plist
Shared/
  Identity.h            names, UIDs, bundle IDs — in one place
Tools/
  hal-harness/          loads the driver with a fake host, no sudo
  probe/                tone → hidden output → virtual input → compare
Engine/                 (stage 2) C++ real-time core
App/                    (stage 5) SwiftUI app
scripts/
  install-driver-dev.sh
  uninstall-driver-dev.sh
Makefile
.github/workflows/ci.yml
```

### Build

- **Make + clang** for the driver and tools. The driver is a single C bundle with no dependencies; an Xcode project would be overkill and reads poorly in diffs.
- Driver flags: `-std=c11 -Wall -Wextra -Werror -O2`, universal (`-arch arm64 -arch x86_64`), `-mmacosx-version-min=14.0`.
- Targets: `make driver`, `make test-driver`, `make probe`, `make install-driver`, `make uninstall-driver`, `make clean`.
- **How to build the app** (Xcode project, XcodeGen or SwiftPM) is decided in stage 2, once there is Swift code. Not needed yet.

### Identifiers

All names live in `Shared/Identity.h` and are not repeated anywhere else. Working values until a name is chosen:

| | Value |
|---|---|
| Driver bundle ID | `io.github.joeyave.audiomixer.driver` |
| Visible input | "Audio Mixer Out", UID `AudioMixerOut_UID` |
| Hidden output | "Audio Mixer Sink", UID `AudioMixerSink_UID` |

Zoom and other apps remember a device **by UID**. The UID must therefore be final before the first public release; it cannot change afterwards.

### CI

GitHub Actions, `macos-15` runner: `make driver test-driver probe` without signing. This catches compile errors and driver regressions. CI does not check loading into a real `coreaudiod`.

### Done when

`make driver test-driver` passes locally and in CI; `.gitignore` and the README describe the build.

## Stage 1. Loopback driver (≈ 5–8 working days)

### 1.1 Probe driver and signing — first (0.5–1 day)

A minimal plug-in that publishes one empty input with silence. The goal is to find out **before the main work** whether `coreaudiod` loads our plug-in on a development machine:

1. Ad-hoc signature (`codesign -s -`).
2. If not — a free Apple Development certificate (personal team in Xcode).
3. If not — a paid Apple Developer Program membership ($99/year) with Developer ID.

How to check: the device shows up in Audio MIDI Setup; Console shows no signature-validation errors for `coreaudiod`.

The result is recorded in the [design, §5](design.md#5-a-virtual-device-without-sip). If option 3 is required, that is a decision for the maintainer; stage 1 does not proceed without it.

Releases for users are signed with Developer ID and notarized in any case; the question is only how to develop before then.

**Result (November 2026):** option 1 works. On macOS 15.8.3 (Apple Silicon) the ad-hoc signed probe driver loads, "Audio Mixer Out" appears as a 2-channel 48 kHz virtual input, and a client capturing from it receives about 48,000 frames per second of silence. The fake host passes all 245 checks. Development continues with ad-hoc signing.

### 1.2 Objects and properties (2–3 days)

The driver publishes:

| Object | Key properties |
|---|---|
| Plug-in | device list, UID → device translation, resource bundle |
| **Audio Mixer Out** (input) | name, manufacturer, UID, transport = Virtual, can be default device (yes), default system device (no), latency, safety offset, rate 48 kHz, available rates, `ZeroTimeStampPeriod`, preferred stereo channels 1–2 |
| **Audio Mixer Sink** (output) | the same, plus `IsHidden = 1`, cannot be a default device |
| Each device's stream | direction, terminal type (microphone for the input), starting channel, format: 2 channels, Float32, 48 kHz, interleaved |

A hidden device is not included in the regular device list and cannot be a default device; it can only be found by UID (`kAudioHardwarePropertyTranslateUIDToDevice`). Users therefore cannot pick it as speakers, while our app finds it without trouble.

The devices have no volume or mute controls: levels belong to the app.

**Result (November 2026):** both devices are published. The fake host passes 474 checks, including a shared timeline for the two devices and a deliberately broken build (sink not hidden) that the tests catch. On macOS 15.8.3, "Audio Mixer Out" is listed by the system and in System Information, "Audio Mixer Sink" is not, both are found by UID, and both run I/O at about 48,000 frames per second. The input still delivers silence; the ring buffer comes in step 1.3.

### 1.3 I/O (1–2 days)

- **One timeline** for both devices: both produce timestamps from `mach_absolute_time()` with a common origin set when I/O first starts. The timestamp period equals the ring length (the header requires at least 10,923 frames).
- **Ring** of 16,384 frames × 2 channels (≈ 341 ms at 48 kHz), indexed by sample time modulo length.
- **Write** (hidden output): each frame is stored at its output sample time, and its slot is **tagged with that sample time**.
- **Read** (input): returns the frame for the requested input sample time only if the slot's tag matches. **Silence** otherwise — the frame was never written, was already overwritten, or the writer stopped or crashed.

  The tags make a separate "writer is stale" timer unnecessary: once the input's time passes the last written frame, tags stop matching. They also rule out garbage from stale ring contents at startup or after a pause.
- Writer and reader run on different IO threads. Each slot works as a small sequence lock (invalidate tag → write samples → publish tag; the reader checks the tag before and after copying), so a reader never gets a torn frame with L and R from different moments.
- The ring is cleared when the driver initializes.
- On the I/O path: no allocation, locks, logging or CF calls.

**Result (November 2026):** implemented as above. The loop latency through the real HAL is 1,024 frames (21.3 ms) with the default 512-frame buffers: one buffer of output lead plus one of input lag.

### 1.4 Fake host `hal-harness` (1 day)

A utility that loads `AudioMixer.driver` as a regular library and calls its functions the way `coreaudiod` does. Runs without `sudo` or installation, and in CI.

Checks:

- every declared property is readable with correct data sizes; unknown properties are rejected properly;
- the hidden output is absent from the default device list and can be found by UID;
- writing into the output → reading from the input at the same sample time → **bit-exact match**;
- reading with an offset, wraparound at the end of the ring, overwritten frames → silence;
- frames after the last write (a stopped writer) and never-written frames → silence;
- a stream written in 512-frame blocks and read in 333-frame blocks matches exactly;
- writer and reader on separate threads, including reads at the very edge of the ring: every frame is exact or silent, **never torn**. A build without the reader's second tag check produces hundreds of torn frames per run, so the test does catch the race.

**Result (November 2026):** 582 checks pass, repeatably.

### 1.5 `probe` utility and installation (1–2 days)

- `scripts/install-driver-dev.sh`: build → sign (method from step 1.1) → `sudo` copy into `/Library/Audio/Plug-Ins/HAL` → `sudo killall coreaudiod`. Plus a matching uninstall script.
- `probe` (C CLI, `make probe`):
  - finds the hidden output by UID and plays a pseudo-random stereo signal into it, derived from the frame index;
  - records from "Audio Mixer Out" at the same time and checks every frame as it arrives, using the two devices' shared sample time to line them up — no correlation search, constant memory for runs of any length;
  - prints bit-exact / dropped / wrong frames, loop latency in frames and ms, and the actual input rate;
  - `probe --listen` only records and reports anything non-silent.

### 1.6 Manual checks (0.5 day)

| Check | Expected result |
|---|---|
| Audio MIDI Setup | "Audio Mixer Out" is an input, 2 channels, 48 kHz; Sink is not visible |
| System Settings → Sound → Input | "Audio Mixer Out" can be selected |
| QuickTime recording from "Audio Mixer Out" while `probe` plays a tone | A clean tone, no clicks |
| Zoom → Settings → Audio → Microphone | The device is listed and the level meter reacts |
| `probe` killed mid-write (`kill -9`) | Within ≤ 200 ms the input returns silence, no looping audio |
| `sudo killall coreaudiod` while `probe` runs | The device comes back; `probe` reconnects and writes again |
| 30 minutes of continuous `probe` | Bit-exact match, latency does not grow |

**Results so far (November 2026, macOS 15.8.3):**

- 30 minutes of `probe 1800`: 86,400,512 frames compared, **all bit-exact**, 0 dropped, 0 wrong; input rate 48,000.3 frames/s; loop latency 1,024 frames at the start and nothing dropped afterwards.
- `probe` killed with `kill -9` mid-write, then `probe --listen`: the input is silent, no looping audio.
- System Information lists "Audio Mixer Out" (2 channels, 48 kHz, Virtual); the sink is not listed.
- Still to check by hand: Audio MIDI Setup, System Settings, QuickTime, Zoom, and a `coreaudiod` restart while `probe` runs.

### Done when

- `make test-driver` is green locally and in CI;
- `probe` shows a bit-exact match and stable latency for 30 minutes;
- QuickTime and Zoom see and record "Audio Mixer Out";
- the development signing method is known and recorded in the design.

## Stage 1 risks

| Risk | Mitigation |
|---|---|
| The plug-in does not load without Developer ID | Step 1.1 first; a decision on a paid account if needed |
| A driver bug kills audio system-wide | Minimal driver code, the fake host, an uninstall script at hand |
| `coreaudiod` does not pick up a new version | `killall coreaudiod`; reboot as a last resort |
| Conflict with an installed Loopback (ARK) | Unique UIDs and bundle ID; check both sets of devices are visible at once |

## After stage 1

Stage 2 from the [design](design.md#7-roadmap): the engine with one clock domain — HX Stomp → strips → hidden output, with L-only/R-only tests and all 8 HX channels. It needs an HX Stomp connected.
