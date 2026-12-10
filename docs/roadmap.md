# Roadmap: stages 0–2 — skeleton, loopback driver, single-device engine

Last updated **December 2026**. Details stages 0–2 from the [design, §7](design.md#7-roadmap) and records what was built and measured. Estimates are guidelines, not commitments.

**Where things stand:** stages 0–2 are done, except for the checks that need hardware or a person (listed at the end of stages 1 and 2). Our virtual input exists in the system, and a command-line engine captures one input device, mixes any of its channels into stereo and feeds the virtual input. Next is stage 3: several devices on different clocks.

## Development requirements

- macOS 14 or later, Apple Silicon or Intel.
- Xcode 26 (Apple clang, Swift 6) and its command-line tools.
- Administrator rights to install the driver locally.
- No code-signing identity: an ad-hoc signature is enough for development (step 1.1).

## Stage 0. Repository skeleton (0.5–1 day)

### Layout

```
Driver/                 C11 AudioServerPlugIn → AudioMixer.driver
  Sources/plugin.c      the whole driver, one file
  Info.plist.in         filled in from Shared/Identity.h by the Makefile
Shared/
  Identity.h            names, UIDs, bundle IDs, driver version — in one place
  TestSignal.h          test signal whose samples say which channel and frame they are
Engine/                 C++ engine (stage 2)
  Sources/              FrameFifo, Mixer, EngineCore — no Core Audio; Hal, Session — the HAL side
  Tests/                engine tests, no hardware needed
Tools/
  hal-harness/          loads the driver with a fake host, no sudo
  probe/                checks the installed driver end to end
  mixer/                the engine as a command-line tool
App/                    (stage 5) SwiftUI app
scripts/
  install-driver-dev.sh, uninstall-driver-dev.sh
  test-e2e.sh           routing test through the installed driver
Makefile
.github/workflows/ci.yml
```

### Build

- **Make + clang** for the driver, the engine and the tools. None of them has dependencies; an Xcode project would be overkill and reads poorly in diffs.
- Flags: `-std=c11` (driver, C tools) or `-std=c++20` (engine), `-Wall -Wextra -Werror -O2`, universal (`-arch arm64 -arch x86_64`), `-mmacosx-version-min=14.0`.
- Targets: `make` (everything), `make test` (`test-driver` + `test-engine`), `make test-e2e`, `make install-driver`, `make uninstall-driver`, `make clean`. `make test-engine SANITIZE=thread` builds and runs the engine tests under a sanitizer.
- **How to build the app** (Xcode project, XcodeGen or SwiftPM) is decided when the SwiftUI app starts in stage 5. Stage 2 turned out not to need Swift.

### Identifiers

All names live in `Shared/Identity.h` and are not repeated anywhere else. Working values until a name is chosen:

| | Value |
|---|---|
| Driver bundle ID | `io.github.joeyave.audiomixer.driver` |
| Visible input | "Audio Mixer Out", UID `AudioMixerOut_UID` |
| Hidden output | "Audio Mixer Sink", UID `AudioMixerSink_UID` |

Zoom and other apps remember a device **by UID**. The UID must therefore be final before the first public release; it cannot change afterwards.

### CI

GitHub Actions, `macos-15` runner: build everything, run the driver against the fake host, run the engine tests three times (plain, ThreadSanitizer, AddressSanitizer + UBSan), then ad-hoc sign the driver. CI has no audio devices and cannot install a driver, so loading into a real `coreaudiod` and `make test-e2e` are checked locally.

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
- Writer and reader run on different IO threads and never block each other. A stereo Float32 frame is 8 bytes and is stored as **one atomic 64-bit word**, so a frame with L and R from different moments cannot exist. Each slot also works as a small sequence lock (invalidate tag → store frame → publish tag; the reader checks the tag before and after loading the frame), so a reader never takes a frame that belongs to another sample time.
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

**Result (November 2026):** 582 checks pass, repeatably. After the December review below: 600.

### Driver review (December 2026)

A second, careful read of the driver before building on it. Nothing was found that had caused wrong audio, but four things were tightened:

| Finding | Change |
|---|---|
| The ring copied samples with `memcpy` from two threads at once. That is a data race by the letter of the C standard; it only worked because the compiler happened not to reorder the reads around the tag checks | Frames are stored as atomic 64-bit words with the orderings from Boehm's seqlock paper. Correct by construction, and torn frames are impossible rather than detected |
| The "empty slot" tag was −1, but sample times can be slightly negative right after the first `StartIO`, so −1 is a real sample time | The tag is now `INT64_MIN`; the fake host also tests a loop across time zero |
| The timeline origin was a plain variable read on the IO threads | Atomic |
| The install script checked the signature of the source bundle and then copied it; the source could change in between | It now verifies the root-owned copy it is about to install, and installs nothing if that fails |

Also added: the driver reports its version (`kAudioObjectPropertyFirmwareVersion`), which is what lets the app offer an update without guessing ([design, §5](design.md#updates)).

Checked along the way and left as is: the timeline is never reset, so a sample time is never reused and stale ring contents can never match a later read; the ring (16,384 frames) is long enough for the largest IO buffers the HAL allows (4,096 frames) on both sides at once; sleep does not break the timeline because the host clock stops with it.

Verification: 600 fake-host checks pass on arm64, on the x86_64 slice under Rosetta, and with AddressSanitizer + UBSan. A build without the reader's second tag check still fails the race test with hundreds of wrong frames, so that test still earns its place.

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

## Stage 2. Engine with one input device (December 2026)

**Goal:** capture one device in full, build mono and stereo strips from any of its channels, mix them into stereo and play the mix into the hidden sink, so that "Audio Mixer Out" carries it. The virtual device is the master clock. No resampler yet: the input device has to run at 48 kHz.

### What was built

- **`FrameFifo`** — lock-free FIFO of interleaved frames between the capture thread and the master thread.
- **`Mixer`** — strips to a stereo bus. A mono strip is panned with a constant-power law (−3 dB at the centre, full level and exact silence at the ends). A stereo strip has balance and never blends its sides; alone at 0 dB and centred it passes its two channels through bit for bit.
- **`EngineCore`** — capture → FIFO → mix, with peak meters and counters. It contains no Core Audio, so the tests drive it directly.
- **`Hal` / `Session`** — find devices, set IO buffer sizes, run the two IO callbacks. Handles devices that present their channels as one stream or as several.
- **`mixer`** — the command-line tool: `mixer devices`, `mixer run --input … --strip …`. Prints the FIFO fill, events, measured clock drift and levels every second.
- **Test signal** (`Shared/TestSignal.h`) — every sample encodes its source channel and frame number exactly. A recording of the mix therefore shows which channel went where and whether a single frame was lost or repeated. `mixer run --test-input 8` generates it as a stand-in for an 8-channel interface, and `probe --decode L,R` checks the recording.

### Two clocks without a resampler

The input device and the virtual device both run "at 48 kHz", but on different clocks, so they drift apart by a few frames per second. Stage 2 only absorbs this for a while:

- The mix starts once the FIFO holds a cushion of one master buffer + one capture buffer + a slack (default 128 frames). With 256-frame buffers that is 640 frames, 13.3 ms.
- If the input is slower, the FIFO eventually runs dry: the mix goes silent for a few milliseconds while the cushion is rebuilt, then continues with the very next frame.
- If the input is faster, the FIFO grows; past a high mark the oldest frames are dropped.

Both are audible and both are counted. How often they happen depends on the drift and on the slack: at the 6 ppm measured below, about every 20 minutes; at 50 ppm, every 2–3 minutes. Stage 3 replaces this with a resampler that follows the drift, and then neither happens.

### Verification

| Check | Result |
|---|---|
| Engine tests (`make test-engine`), no hardware | 132 checks pass; also under ThreadSanitizer and AddressSanitizer + UBSan |
| Every one of 8 channels, hard left and hard right | It appears on that side only, untouched; the other side is exactly silent |
| Every ordered pair of 8 channels as a stereo strip | Left carries the first, right the second, bit for bit — including non-neighbouring and swapped pairs |
| L-only source through a stereo strip | Nothing in the right side |
| Mix of several strips with gains and pans | Matches a double-precision reference within 2·10⁻⁶ |
| Simulated clocks: equal rates with five block-size combinations, late capture callbacks | No frame lost in two simulated minutes each |
| Simulated clocks: input 100 ppm fast or slow for ten minutes | Only the expected trims or gaps; every frame is whole and in order between them |
| Capture and master on real threads, starved and flooded at random | Millions of frames, none torn |
| **Through the real HAL and the installed driver** (`make test-e2e`): 24 routing cases with the 8-channel test source, recorded from "Audio Mixer Out" | All pass: the expected channel on each side, every frame in order, about 96,000 frames per case. A deliberately wrong expectation fails |
| Real device: MacBook Air microphone → mono strip → "Audio Mixer Out" | Five minutes, 14.5 million frames, no gap and no skip. The mix sits 3.0 dB below the input on both sides, as the pan law says. The HAL measures the microphone's clock at **+6.4 ppm** against the virtual device (5.7–7.4 over the run): one frame gained about every 3 s. At that rate the FIFO would be trimmed roughly every 20 minutes — calculated, not observed |
| Refusals | A 44.1 kHz device, the mixer's own output as input, and a strip beyond the device's channels are each rejected with an explanation |

### Still to check

- **With an HX Stomp connected** (none was available): `mixer devices` shows 8 inputs; `mixer run --input "HX Stomp" --strip stereo:1/2` carries the guitar in stereo; each of the 8 channels shows up on its own meter; the measured drift.
- By ear in Zoom or QuickTime: the mix is clean between the counted events.
- A long run on real hardware to see how often gaps and skips actually occur.

## After stage 2

Stage 3 from the [design](design.md#7-roadmap): several devices at once, each on its own clock and possibly at its own rate — a FIFO, a drift controller and a windowed-sinc resampler per device. This is what makes "HX Stomp + a separate microphone" work, and it removes the periodic gap or skip of stage 2.
