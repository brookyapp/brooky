# Roadmap: stages 0–5 — skeleton, loopback driver, engine, several devices, monitoring, the app

Last updated **December 2026**. Details stages 0–5 from the [design, §7](design.md#7-roadmap) and records what was built and measured. Estimates are guidelines, not commitments.

**Where things stand:** stages 0–4 are done, except for the checks that need hardware or a person (listed at the end of each stage). Our virtual input exists in the system, and a command-line engine captures several input devices at once — each on its own clock and at its own sample rate — mixes any of their channels into stereo, feeds the virtual input and plays a separate monitor mix on headphones or speakers. Stage 5 has begun: a first SwiftUI app drives that engine, and strips can be changed while audio runs. Presets, the in-app driver installer, surviving device disconnects and a multi-rate driver remain.

## Development requirements

- macOS 14 or later, Apple Silicon or Intel.
- Xcode 26 (Apple clang, Swift 6) and its command-line tools.
- Administrator rights to install the driver locally.
- No code-signing identity: an ad-hoc signature is enough for development (step 1.1).

## Stage 0. Repository skeleton (0.5–1 day)

### Layout

```
Driver/                 C11 AudioServerPlugIn → Brooky.driver
  Sources/plugin.c      the whole driver, one file
  Info.plist.in         filled in from Shared/Identity.h by the Makefile
Shared/
  Identity.h            the driver's names, UIDs, bundle ID and version — in one place
  TestSignal.h          test signal whose samples say which channel and frame they are
Engine/                 C++ engine (stages 2–5)
  Sources/              FrameFifo, Mixer, Resampler, DriftController, EngineCore, StereoOut,
                        LoopProbe — no Core Audio; Hal, Session — the HAL side
  Bridge/               the engine as a small C interface, and the module map Swift imports it by
  Tests/                engine tests, no hardware needed
Tools/
  hal-harness/          loads the driver with a fake host, no sudo
  probe/                checks the installed driver end to end
  mixer/                the engine as a command-line tool
App/                    SwiftUI app (stage 5): built by the Makefile with swiftc, or by Xcode
  Sources/              model, engine wrapper, views, preview samples
  Brooky.xcodeproj      the same app as an Xcode project, for editing with live previews
  Brooky.xcconfig       the app's name, bundle ID and version, and its Xcode settings
  Info.plist, Brooky.entitlements
  Icon/                 the app icon's 1024 px master
  Resources/            AppIcon.icns, made from it; copied into the app by both builds
scripts/
  install-driver-dev.sh, uninstall-driver-dev.sh
  make-app-icon.sh      AppIcon.icns from the master
  test-e2e.sh           routing, resampling and monitoring test through the installed driver
Makefile
.github/workflows/ci.yml
```

### Build

- **Make + clang** for the driver, the engine and the tools. None of them has dependencies; an Xcode project would be overkill and reads poorly in diffs.
- Flags: `-std=c11` (driver, C tools) or `-std=c++20` (engine), `-Wall -Wextra -Werror -O2`, universal (`-arch arm64 -arch x86_64`), `-mmacosx-version-min=14.0`.
- Targets: `make` (everything), `make test` (`test-driver` + `test-engine`), `make test-e2e`, `make install-driver`, `make uninstall-driver`, `make clean`. `make test-engine SANITIZE=thread` builds and runs the engine tests under a sanitizer; `make test-engine-long` adds two simulated hours of drifting clocks.
- **The app** is built by `make app` with `swiftc`, like everything else. `App/Brooky.xcodeproj` builds the same sources in Xcode, for SwiftUI previews and the debugger; `make xcode` checks that it still builds.

### Identifiers

The driver's names live in `Shared/Identity.h`, the app's in `App/Brooky.xcconfig` (read by both Xcode and the Makefile); none is repeated anywhere else. The project is called **Brooky** (a small brook: several sources flowing into one). Until December 2026 it had the working name "Audio Mixer"; this document uses the new names throughout, also for the stages built before the rename.

| | Value |
|---|---|
| App | Brooky, bundle ID `io.github.joeyave.brooky` |
| Driver bundle ID | `io.github.joeyave.brooky.driver` |
| Visible input | "Brooky Out", UID `BrookyOut_UID` |
| Hidden output | "Brooky Sink", UID `BrookySink_UID` |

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

**Result (November 2026):** option 1 works. On macOS 15.8.3 (Apple Silicon) the ad-hoc signed probe driver loads, "Brooky Out" appears as a 2-channel 48 kHz virtual input, and a client capturing from it receives about 48,000 frames per second of silence. The fake host passes all 245 checks. Development continues with ad-hoc signing.

### 1.2 Objects and properties (2–3 days)

The driver publishes:

| Object | Key properties |
|---|---|
| Plug-in | device list, UID → device translation, resource bundle |
| **Brooky Out** (input) | name, manufacturer, UID, transport = Virtual, can be default device (yes), default system device (no), latency, safety offset, rate 48 kHz, available rates, `ZeroTimeStampPeriod`, preferred stereo channels 1–2 |
| **Brooky Sink** (output) | the same, plus `IsHidden = 1`, cannot be a default device |
| Each device's stream | direction, terminal type (microphone for the input), starting channel, format: 2 channels, Float32, 48 kHz, interleaved |

A hidden device is not included in the regular device list and cannot be a default device; it can only be found by UID (`kAudioHardwarePropertyTranslateUIDToDevice`). Users therefore cannot pick it as speakers, while our app finds it without trouble.

The devices have no volume or mute controls: levels belong to the app.

**Result (November 2026):** both devices are published. The fake host passes 474 checks, including a shared timeline for the two devices and a deliberately broken build (sink not hidden) that the tests catch. On macOS 15.8.3, "Brooky Out" is listed by the system and in System Information, "Brooky Sink" is not, both are found by UID, and both run I/O at about 48,000 frames per second. The input still delivers silence; the ring buffer comes in step 1.3.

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

A utility that loads `Brooky.driver` as a regular library and calls its functions the way `coreaudiod` does. Runs without `sudo` or installation, and in CI.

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

Also added: the driver reports its version, which is what lets the app offer an update without guessing ([design, §5](design.md#updates)). (As `kAudioObjectPropertyFirmwareVersion` at first, which the HAL turned out not to pass on from a plug-in; replaced by a custom property in stage 5.)

Checked along the way and left as is: the timeline is never reset, so a sample time is never reused and stale ring contents can never match a later read; the ring (16,384 frames) is long enough for the largest IO buffers the HAL allows (4,096 frames) on both sides at once; sleep does not break the timeline because the host clock stops with it.

Verification: 600 fake-host checks pass on arm64, on the x86_64 slice under Rosetta, and with AddressSanitizer + UBSan. A build without the reader's second tag check still fails the race test with hundreds of wrong frames, so that test still earns its place.

### 1.5 `probe` utility and installation (1–2 days)

- `scripts/install-driver-dev.sh`: build → sign (method from step 1.1) → `sudo` copy into `/Library/Audio/Plug-Ins/HAL` → `sudo killall coreaudiod`. Plus a matching uninstall script.
- `probe` (C CLI, `make probe`):
  - finds the hidden output by UID and plays a pseudo-random stereo signal into it, derived from the frame index;
  - records from "Brooky Out" at the same time and checks every frame as it arrives, using the two devices' shared sample time to line them up — no correlation search, constant memory for runs of any length;
  - prints bit-exact / dropped / wrong frames, loop latency in frames and ms, and the actual input rate;
  - `probe --listen` only records and reports anything non-silent.

### 1.6 Manual checks (0.5 day)

| Check | Expected result |
|---|---|
| Audio MIDI Setup | "Brooky Out" is an input, 2 channels, 48 kHz; Sink is not visible |
| System Settings → Sound → Input | "Brooky Out" can be selected |
| QuickTime recording from "Brooky Out" while `probe` plays a tone | A clean tone, no clicks |
| Zoom → Settings → Audio → Microphone | The device is listed and the level meter reacts |
| `probe` killed mid-write (`kill -9`) | Within ≤ 200 ms the input returns silence, no looping audio |
| `sudo killall coreaudiod` while `probe` runs | The device comes back; `probe` reconnects and writes again |
| 30 minutes of continuous `probe` | Bit-exact match, latency does not grow |

**Results so far (November 2026, macOS 15.8.3):**

- 30 minutes of `probe 1800`: 86,400,512 frames compared, **all bit-exact**, 0 dropped, 0 wrong; input rate 48,000.3 frames/s; loop latency 1,024 frames at the start and nothing dropped afterwards.
- `probe` killed with `kill -9` mid-write, then `probe --listen`: the input is silent, no looping audio.
- System Information lists "Brooky Out" (2 channels, 48 kHz, Virtual); the sink is not listed.
- Still to check by hand: Audio MIDI Setup, System Settings, QuickTime, Zoom, and a `coreaudiod` restart while `probe` runs.

### Done when

- `make test-driver` is green locally and in CI;
- `probe` shows a bit-exact match and stable latency for 30 minutes;
- QuickTime and Zoom see and record "Brooky Out";
- the development signing method is known and recorded in the design.

## Stage 1 risks

| Risk | Mitigation |
|---|---|
| The plug-in does not load without Developer ID | Step 1.1 first; a decision on a paid account if needed |
| A driver bug kills audio system-wide | Minimal driver code, the fake host, an uninstall script at hand |
| `coreaudiod` does not pick up a new version | `killall coreaudiod`; reboot as a last resort |
| Conflict with an installed Loopback (ARK) | Unique UIDs and bundle ID; check both sets of devices are visible at once |

## Stage 2. Engine with one input device (December 2026)

**Goal:** capture one device in full, build mono and stereo strips from any of its channels, mix them into stereo and play the mix into the hidden sink, so that "Brooky Out" carries it. The virtual device is the master clock. No resampler yet: the input device has to run at 48 kHz.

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
| **Through the real HAL and the installed driver** (`make test-e2e`): 24 routing cases with the 8-channel test source, recorded from "Brooky Out" | All pass: the expected channel on each side, every frame in order, about 96,000 frames per case. A deliberately wrong expectation fails |
| Real device: MacBook Air microphone → mono strip → "Brooky Out" | Five minutes, 14.5 million frames, no gap and no skip. The mix sits 3.0 dB below the input on both sides, as the pan law says. The HAL measures the microphone's clock at **+6.4 ppm** against the virtual device (5.7–7.4 over the run): one frame gained about every 3 s. At that rate the FIFO would be trimmed roughly every 20 minutes — calculated, not observed |
| Refusals | A 44.1 kHz device, the mixer's own output as input, and a strip beyond the device's channels are each rejected with an explanation |

### Still to check

- **With an HX Stomp connected** (none was available): `mixer devices` shows 8 inputs; `mixer run --input "HX Stomp" --strip stereo:1/2` carries the guitar in stereo; each of the 8 channels shows up on its own meter; the measured drift.
- By ear in Zoom or QuickTime: the mix is clean between the counted events.
- A long run on real hardware to see how often gaps and skips actually occur.

## Stage 3. Several devices on their own clocks (December 2026)

**Goal:** mix any number of input devices at once, each running on its own clock and possibly at its own sample rate, with nothing dropped or repeated however long it runs. This is what makes "an interface plus a separate microphone" work, and it removes the periodic gap or skip of stage 2.

The mechanism and the chosen parameters are described in the [design, §4 "As built"](design.md#as-built-stage-3). In short: each device's audio waits in its own ring; a resampler reads it at a ratio that a PI controller keeps adjusting by a few parts per million so that the amount waiting stays constant.

### What was built

- **`Resampler`** — windowed-sinc, 64 taps, variable ratio from 1/8 to 8. All channels of a device share one position, so a stereo pair cannot slip.
- **`DriftController`** — the PI controller. It learns a device's drift in about a minute and holds its cushion steady afterwards.
- **`EngineCore`** — now takes several sources. Each has its own ring, controller and resampler; each capture thread also reports when its block arrived, which is what lets the controller see a smooth quantity instead of a staircase of blocks. Gaps and skips remain as counted fallbacks for a device that stalls.
- **`Session` / `mixer`** — several `--input` devices, each with its own strips; a device's buffer is asked for in the same duration as the mix's, at the device's own rate. Devices are no longer required to run at 48 kHz, and none is reconfigured. The status shows, per device, the distance from its intended cushion and the clock difference the engine has learned next to the one the HAL reports — two independent measurements of the same thing.
- **Tone test source** (`mixer run --test-tone RATE`) — a pretend device at any rate, carrying a 997 Hz tone on one channel and a 1499 Hz tone on the other, and **`probe --tone L,R`**, which fits a sine to the recording and reports pitch, level and the *residual*: everything in the recording that is not the tone. The coded test signal of stage 2 cannot be used here, because it does not survive resampling.

### How it is tested without hardware

The engine core contains no Core Audio, so the tests run it against simulated devices: each has a true rate that differs from its nominal one, delivers blocks at the times its own clock dictates (optionally late by a random amount, as real callbacks are), and records a real tone — one whose phase follows real time, not the device's count of frames. The master asks for blocks on its own schedule. Two simulated hours take under a minute.

What comes out is measured, not just counted: a sine is fitted to stretches of the mix, and the residual shows distortion, noise, images and any wobble of pitch at once.

### Verification

| Check | Result |
|---|---|
| Engine tests (`make test-engine`), no hardware | 343 checks pass; also under ThreadSanitizer and AddressSanitizer + UBSan |
| **Resampler alone**, a tone at 17 combinations of rates and pitches | Level within 0.001 dB (0.01 dB at 20 kHz from a 44.1 kHz device). Residual below −105 dB at 1 kHz and 10 kHz for a 48 kHz device and below −98 dB at 20 kHz; below −95 dB up to 18 kHz for a 44.1 kHz device |
| Lowering the rate: a tone above what the output can carry (28–70 kHz into 48 kHz) | Comes through at −95 dB or less |
| A constant signal | Stays constant within 2·10⁻⁶ at every position between frames |
| The same signal on two channels of a device; a channel next to different neighbours | Identical to the last bit: a channel's output never depends on its neighbours, and a pair never comes apart |
| **Controller alone**: a 100 ppm drift it has not seen | Learned to 0.1 ppm within two minutes; the cushion moves by under 0.45 ms on the way and does not swing back |
| Controller with measurements jittering by ±100 µs | The correction moves by under 2 ppm; a drift beyond the ±1000 ppm limit pins the correction there and control returns cleanly afterwards |
| **One simulated device**, 48 kHz at +50 or −120 ppm, ideal timing | Nothing dropped or repeated. Residual below −115 dB, pitch within 0.04 ppm, cushion within 0.04 frames, drift learned exactly |
| The same with callbacks up to 300 µs late on both sides | Residual −105 dB, pitch within 2.4 ppm (0.004 cents) |
| Devices at 44.1, 96, 16 and 24 kHz, drifting ±20…100 ppm | Residual below −112 dB each, nothing dropped |
| **Two devices at once**, +60 and −40 ppm, one at 44.1 kHz | Each kept in step on its own; neither is heard in the other's side |
| Stereo strip from a drifting device | Each side carries only its own tone, residual below −100 dB |
| Latency, for devices at 48, 44.1 and 96 kHz | Equals the figure the engine reports (14.0 ms at default buffers for 48 kHz) within 25 µs, and is the same after four minutes as at the start |
| A crystal that warms up (drift wandering by ±10 ppm) | Followed; the cushion stays within 1.4 frames |
| One device stops delivering for half a second | It goes silent once and returns by itself with its drift still known; the device next to it never notices |
| The master misses one block / is held up for 100 ms | One block: worked off through the ratio, no skip. 100 ms: the excess is skipped at once, exactly once |
| A device 0.5 % off its nominal rate | Correction stops at its limit, the excess is skipped now and then and counted; nothing breaks |
| **Two simulated hours** (`make test-engine-long`), two devices, 48 kHz at +37 ppm and 44.1 kHz at −61 ppm, callbacks up to 200 µs late | 347 and 319 million frames captured; **no gap, no skip, nothing dropped**. The cushions never moved by more than about 10 frames, which is the lateness of the callbacks themselves |
| **Through the real HAL and the installed driver** (`make test-e2e`), 33 cases | All pass. The 24 routing cases of stage 2 are still bit-exact. Tone sources at 16, 44.1, 48, 88.2, 96 and 192 kHz arrive at "Brooky Out" at 997 and 1499 Hz (within 4 ppm in the first seconds after starting) with a residual below −110 dB, sides kept apart or swapped as asked. A coded source and a resampled tone in one mix: the coded side is still bit-exact |
| **Two real devices at once**: MacBook Air microphone (48 kHz) and a virtual device at 44.1 kHz | Six minutes, 18.4 and 16.9 million frames captured: **no gap, no skip, nothing dropped**. The engine learned the microphone's clock as **+5.8 ppm** against the virtual device; the HAL, measuring independently, reports +5.8 as well (5.80 and 5.85 averaged over the last two minutes). Once learned, the distance from the intended cushion, sampled every second, stayed between −2.3 and +1.2 frames, and never moved by more than 4.3 frames within a second. The virtual 44.1 kHz device shares the Mac's clock and reads 0.0 ppm. The mixer used about 1.4 % of one core. At this drift a stage 2 engine would reach its first skip after about 22 minutes, so this run is too short to show the difference on its own; the two simulated hours do |

### Limits and things left for later

- **Learning takes about a minute.** Until the drift is known the cushion is off by a few frames (measured: under half a millisecond for 100 ppm). Nothing is dropped meanwhile.
- **A device that changes its sample rate while running, or is unplugged, stops the session** with a message saying so. Carrying on with the remaining devices and picking the device up again when it returns belongs to stage 5.
- **Devices that share a clock** are still followed separately. Correct, but one resampler more than strictly needed.
- **The measured quantity jittered with the callbacks.** In stage 3 the time of a block was read from a clock inside the callback, so with real devices the distance from the cushion moved by a few frames from block to block; the smoothing kept that out of the ratio (see the 300 µs row above). Stage 4 takes the time from the HAL instead, which roughly halved the movement.

### Still to check

- **With an HX Stomp connected** (none was available): `mixer devices` shows 8 inputs; `mixer run --input "HX Stomp" --strip stereo:1/2 --input "MacBook" --strip mono:1` carries the guitar in stereo with the voice in the centre; the drift the engine learns agrees with the HAL's; nothing is played out of the HX's own outputs.
- A Bluetooth headset as the microphone (16 or 24 kHz): the rates are covered by the tests, the device's behaviour is not.
- By ear in Zoom or QuickTime.
- A real run of half an hour or more — long enough that stage 2 would have skipped — and then two real hours, to go with the two simulated ones.

## Stage 4. Monitoring (December 2026)

**Goal:** hear the mix on headphones or speakers, separately from what goes to the call, with as little delay as the system allows — and know how much that is.

The design and the reasons for it are in the [design, §4 "Monitoring as built"](design.md#monitoring-as-built-stage-4). In short: the Monitor bus is a second instance of the engine core, paced by the output device it plays on; every input is followed towards that clock as well; an input that belongs to the monitor device itself goes straight through.

### What was built

- **Per-bus levels on strips** — `send=DB`, `send=off`, `mon=DB`, `mon=off` on top of a strip's own gain, pan and mute. At 0 dB a strip is still passed through bit for bit.
- **A second `EngineCore` for the Monitor bus**, mastered by the monitor device and running at that device's rate. Each input's callback hands its block to both cores.
- **In-step sources** in the core: a source on the master's own device, delivered block for block, kept without any cushion.
- **`Session`** — finds the output device, plays the Monitor mix on the device's preferred stereo pair (any channel layout; a single-channel device gets both sides at half level), from the device's own callback. If the device is also an input, the same callback delivers its recording and takes the mix. The session reports, per input, how long the way to the monitor is: the part in the computer, and with the devices' reported latencies.
- **Cycle times from the HAL** instead of a clock read inside the callback, for all controllers of both buses.
- **`LoopProbe` and `mixer loop`** — measure the loop from the monitor output back in through an input by playing six short sweeps and finding them in the monitor mix. The mix itself is not played while measuring, so nothing can feed back.
- **`mixer run --monitor DEVICE [--monitor-gain DB]`**, with status lines for each input against the monitor's clock next to those for the Send bus.

### Where the HAL puts the buffers

How long the way through the computer is depends on when the HAL hands over a recorded block and when it plays one. Measured with a callback that only looks at the timestamps, 512-frame buffers:

| Device | Safety offset in / out | Recorded block starts before "now" by | Block to play starts after "now" by |
|---|---|---|---|
| Brooky Sink | 0 / 0 | — | 512 |
| Brooky Out | 0 / 0 | 512 | — |
| MacBook Air microphone | 50 / — | 562 | — |
| MacBook Air speakers | — / 73 | — | 585 |

So a recorded block is handed over when it is complete (its end is one safety offset in the past), and a block to play is asked for one whole buffer, plus the safety offset, ahead. A program that plays back what it records on one device can therefore not be faster than **two buffers** plus the safety offsets; that is what an in-step input costs, and nothing more. For another device the engine's cushion comes on top, and one buffer of the monitor device.

### Verification

| Check | Result |
|---|---|
| Engine tests (`make test-engine`), no hardware | 409 checks pass; also under ThreadSanitizer and AddressSanitizer + UBSan, and as x86-64 under Rosetta |
| Strip options for the two buses; the same 4-channel input mixed for both | Each bus carries its own mix; a pair at unity is bit-exact in both; `send=off` and `mon=off` remove a strip from one bus only |
| **In-step source**, 400 blocks of random size from 1 to 4096 frames | Every block comes out in the same call, bit for bit, from the first one; nothing waits, nothing is dropped. A cycle without input is silent and the next is straight through again |
| Placing the mix: stereo device, six channels with the pair on 4/3, one buffer per channel, one-channel device, short and missing buffers | Right channels, right level, nothing written anywhere else |
| **A master at another rate with its own drift** (44.1 kHz, −50 ppm; inputs at 48 kHz +30 ppm and 44.1 kHz −50 ppm) | Learned +80.00 and 0.00 ppm — each input's rate against that master. Residual −119.6 / −136.1 dB, pitch within 0.01 ppm, nothing dropped |
| **Loop probe alone**, an echo after a known delay, at 16, 44.1, 48 and 96 kHz | Delay found within 0.002 ms |
| The echo inverted, 40 dB down, with noise as loud as itself | Found, within 0.02 ms |
| Nothing comes back: silence, or noise only | Reported as not heard; no number is invented |
| **Loop through the engine, same device**, buffers of 64, 256 and 1024 frames, 37 frames of "cable" | 3.438, 11.438 and 43.438 ms: exactly two buffers plus the cable |
| **Loop through the engine, another device**, three combinations of buffer sizes | Equals the engine's stated cushion plus one buffer plus the cable, within one frame |
| **Through the real HAL and the installed driver** (`make test-e2e`), 39 cases | All pass. The Monitor bus is pointed at the hidden sink, so nothing is heard: a 44.1 kHz tone with `send=off` arrives at "Brooky Out" at exactly 997 / 1499 Hz with a residual of −118 dB; with one strip `mon=off` and the other `send=off`, each side carries the tone of its own bus; with both off, silence |
| **Loop measured through the driver** (`mixer loop`, sink → "Brooky Out" → engine) | All six sweeps found, agreeing within 0.01 ms: **19.35 ms** with 256-frame buffers, where the session expects 19.3 (14.0 for the cushion, 5.3 for the one buffer); **7.35 ms** with 64-frame buffers, expected 7.3 |
| The same with a tone source and no way back | "None of the test sounds came back", exit status 1 |
| **Monitor bus on real speakers** (MacBook Air speakers as master; MacBook microphone, a virtual device at 44.1 kHz and a tone source; every strip `mon=off`, so the speakers play digital silence), 150 s | No gap, no skip, nothing dropped on either bus. The speakers run 6.4 ppm apart from the system clock: the engine learned −6.3 to −6.6 ppm for the two sources on that clock, the HAL says −6.4. The microphone shares the speakers' clock: 0.0 and 0.0. Once learned, the distance from the cushion read within 1.1 frames every second and never moved beyond 2.5 |
| Real microphone, cycle times from the HAL instead of a clock read in the callback | The furthest the distance from the cushion gets within a second: 0.7 frames on average and 2.3 at worst over 90 s; in the stage 3 run it was 1.5 and 4.3. In the end-to-end test the monitored tone, whose source and master run on different threads, went from up to 16 ppm off pitch in its first seconds to 0.00 |

### Limits and things left for later

- **Not heard yet.** Everything above is measured, on tones and test sounds, into a virtual device or with a silent mix. Nobody has listened to a monitor mix.
- **The in-step path has not run on a real device**: no interface with both inputs and outputs was connected. It is covered by the engine tests and by the session's code for the shared callback, which the other paths exercise in part.
- **A monitor device that also has inputs** gets its input streams opened even when it is not used as an input.
- **Feedback** is not prevented, only documented: `mon=off` on a microphone near the speakers.
- **Estimates rely on what devices report.** The built-in microphone reports about 31 ms of its own, the built-in speakers about 23 ms; whether that is true is what `mixer loop` is for.
- **A monitor device that is unplugged or changes its rate stops the session**, like an input. Stage 5.

### Still to check

- **With an HX Stomp**: `mixer run --input "HX Stomp" --strip stereo:1/2 --monitor "HX Stomp" --buffer 64` — the guitar in its own headphones, by ear and with `mixer loop` and a cable from an output to an input; expected about 2.7 ms plus the device's own latency.
- `mixer loop --input "MacBook" --monitor "Speakers"` on this machine: plays six chirps aloud, so it was not run unattended. The devices' own figures predict about 73 ms.
- Headphones on Bluetooth as the monitor: expect a loop of 150 ms or more, all of it the headphones'.
- By ear: the monitor mix while talking in a call; a microphone with `mon=off`.

## Stage 5. The app — first part (December 2026)

**Goal:** a first working macOS app that drives the engine: choose input devices, build strips, set levels while listening, watch meters, pick where to monitor. Not yet the whole of stage 5; what remains is listed at the end.

### What was built

- **Live control in the engine.** A strip's gain, pan or balance, mute, its Send and Monitor levels and on/off, its channels, and the set of strips itself can all change while audio runs. Each bus's `Mixer` has 64 strip slots. The app's thread fills a spare copy of the whole table and swaps it in; the audio thread takes the newest copy at its next block. Neither side waits for the other, locks or allocates (a triple buffer of fixed tables).
- **Ramps instead of steps.** Every change reaches its new gains in a straight line over 10 ms (480 frames at 48 kHz, scaled to each bus's rate), so nothing clicks. A strip that is muted, switched off or removed fades out and then leaves the mix entirely; a new strip fades in; a strip whose channels change fades out on the old ones and in on the new ones, never playing both. When a ramp ends the gains are exactly the values asked for, so a stereo strip at unity is bit for bit again.
- **`Session`** — `addStrip`, `setStrip`, `removeStrip`, by strip id, reaching both buses. Devices still cannot change while running: another set of inputs or another monitor device means a new session.
- **A C interface for the app** (`Engine/Bridge/BrookyEngine.h`): list devices, the driver's state, build a session from inputs, strips and a monitor device, start and stop it, change strips, read meters (input channels, both mixes), per-input status (running, gaps, skips, learned and HAL drift, latency) and the session's problem. Plain C, so Swift imports it through a module map with no C++ interoperability settings; under 300 lines that only translate types and turn exceptions into messages.
- **The app** (`App/`), SwiftUI, macOS 14+, universal. Built by `make app` (part of `make`) with `swiftc` directly: the engine and the bridge go into a static library, the Swift sources are compiled once per architecture against it, then `lipo`, the bundle, `Info.plist` filled in from `App/Brooky.xcconfig`, and an ad-hoc signature with the hardened runtime and the audio-input entitlement. No third-party tools.
  - Input devices in a sidebar, each added with one click; "Brooky Out" itself is never offered as an input.
  - Per input: a level meter for every channel, its strips, and while running how it keeps up with each bus (learned drift, latency, gaps and skips).
  - Per strip: mono or stereo, channel pickers, gain, pan (mono) or balance (stereo), mute, and Send and Monitor each with on/off and a level. Changes go to the running engine as they are made.
  - The two buses at the bottom: Send to "Brooky Out" and Monitor with a device picker, each with stereo meters.
  - Start and stop in the toolbar. Microphone permission is asked for at the first start, not at launch; when it is refused, the app says so and opens the right page of System Settings.
  - Warnings: the driver missing, or a different build from the one this app was made with; the session's problem text when a device goes away or changes its rate, with Start Again.
  - Settings are kept by device UID (design §6); the built-in microphone starts out of the monitor mix, where it would feed back through the built-in speakers.
  - For development: `--args -ShowTestDevices YES` offers a test tone as an input and the driver's hidden sink as a silent monitor; `--args -SnapshotPath FILE.png` keeps a picture of the window in a file.
- **An Xcode project** (`App/Brooky.xcodeproj`) for working on the app with SwiftUI previews and the debugger. It builds the same files as `make app` — the Swift sources, the engine and the bridge, all in one target — from folders Xcode follows by itself, so a new source file needs no change to the project. Name, bundle ID, version, signing and compiler settings are in `App/Brooky.xcconfig`, which the Makefile reads too, so the two builds cannot drift apart; `App/Info.plist` uses Xcode's `$(SETTING)` placeholders, filled in the same way by both.
  - Previews of the whole window (mixing, empty, driver missing, a device gone), an input, a strip and the meters. They run on made-up devices and levels (`PreviewSamples.swift`, `MixerModel.preview`) and never touch Core Audio. All of it is under `#if DEBUG`, so the app `make` builds has none of it.
  - The shared scheme has two arguments to switch on: `-ShowTestDevices YES`, and `-PreviewData YES`, which opens the Debug app on the previews' made-up mix.

### Verification

| Check | Result |
|---|---|
| Engine tests (`make test-engine`), no hardware | 441 checks pass (32 new); also under ThreadSanitizer and AddressSanitizer + UBSan |
| A gain change on a steady signal | Falls in a straight line over exactly 480 frames, never by more than one 480th of the change per frame, then holds exactly the new gain |
| Back to 0 dB; a strip added live; channels changed live | Bit-exact again once the ramp is over |
| Mute, then a unity strip on another input carrying negative zero and other edge values | Faded out, then left out of the mix entirely: the other strip's bits pass untouched |
| Pan centre → hard left on a mono strip | Ends at exactly full level on the left and nothing on the right |
| Channels changed in place | The old channels fade to silence first, then the new ones fade in; the two are never heard together, and nothing jumps |
| 1500 random changes of gain, balance and mute, one every 32 frames — far more often than a ramp lasts | The level never moves faster than one ramp allows |
| Refused changes (a channel or input that does not exist, a strip id beyond the last) | Refused with a message; the mix is unchanged |
| A control thread changing four strips as fast as it can while the master thread renders 60 000 blocks of random size | Every frame finite and in bounds; no data race under ThreadSanitizer; once the changes stop, the remaining unity strip is bit-exact frame for frame |
| Existing tests and tools | Unchanged results; `mixer` builds and behaves as before |
| **Through the C interface on the real HAL**, a 44.1 kHz test tone, the monitor on the hidden sink so nothing is heard | Each change shows in both buses' meters to 0.01 dB: −20 dB, mute (silence), unmute, Send off (Send silent, Monitor unchanged), Monitor −12 dB (exactly 12 dB under Send), balance hard left (right silent), strip removed (both silent), a mono strip added on channel 2 hard right. No gap, no skip. Bad channel and bad id refused with a message |
| The same, recorded from "Brooky Out" by `probe --tone` | 0.00 dB before, **−20.00 dB** after the live change; pitch exact, residual −118 / −128 dB both times |
| Through the C interface with the **MacBook Air microphone** | Room sound on the meters; every change above shows in both buses the same way; no gap, no skip |
| **The app driven by hand** with the MacBook Air microphone, the monitor set to None so nothing could be heard | The microphone added from the sidebar, Start, the microphone prompt answered with Allow: "Mixing into Brooky Out", the input meter and both Send meters following the room, Send at 48 kHz with a 256-frame buffer, learned drift +5…+6 ppm, 14.0 ms. Gain moved live to −21.6 dB: the input meter unchanged, the Send meters about 25 dB lower on the −60…0 dB scale (room sound, so read by eye). Mute: the Send meters empty while the input meter kept moving. Unmuted and back to 0 dB: the Send meters back where they were. No gap or skip shown at any point. Stop |
| The Xcode project (`make xcode`, Debug, previews compiled in) | Builds with no warnings; all engine sources, the bridge and the Swift files are compiled, the module map is not copied into the bundle; `Info.plist` and the entitlements match `make app`'s; signed ad hoc — without the hardened runtime, which Xcode drops from ad-hoc signatures (with a team set it stays; `make app` always has it). Opened with `-PreviewData YES`, the window shows the previews' made-up mix: two inputs with their strips, channel meters, drift and latency, both buses' meters. `make app` still builds, with none of the preview code |
| The app builds universal (`make app`), launches, lists the devices | Window checked from its own snapshot: input devices in the sidebar (the microphone, the Loopback device, the test tone with `-ShowTestDevices`), "Brooky Out" left out, and the Send/Monitor bar |
| The driver's version as the app sees it | First wrong: the app warned "out of date" even with the current driver installed. The driver reported its version as `kAudioObjectPropertyFirmwareVersion`, which the fake host in `hal-harness` answers but the real HAL never passes on from a plug-in (no device on the machine has it). Now a custom property (`'amvr'`, listed in `kAudioObjectPropertyCustomPropertyInfoList` as a CFString), checked by `hal-harness` (612 checks). After `make install-driver`: `mixer devices` and the app read "0.1.0", and the warning is gone |

The driver-version check above is the other bug found by looking at the real thing. The window snapshot found one before anyone saw it: a banner's text asked for its full height at any width, so SwiftUI computed a window over 2000 points tall and pushed the banner and the bottom bar out of sight. Fixed.

### Not checked

- **The rest of the app by hand**: the start, gain and mute above were driven in the app; pan, the Send and Monitor levels, mono/stereo, the channel pickers, Add Strip and the monitor device picker were not operated in the app (the same engine calls were checked through the C interface). The microphone-denied banner was not seen.
- **Listening.** Every check is a measurement; nobody has heard a ramp, a fade or the monitor mix.
- **An HX Stomp** (none was connected): eight channels on screen, a stereo strip from 1/2 next to the microphone, and the monitor on the HX's own headphones.
- **Device changes while the app runs**: the problem banner is wired to `Session::problem()`, which the CLI showed earlier, but no device was unplugged during an app session.
- The build on the CI runner's Xcode (the code was built with Xcode 26 here), including the new `make xcode` step.
- **The previews in Xcode's canvas.** They compile, and the same made-up model was looked at in the running app; Xcode itself was not opened.

### Limits

- **Devices are fixed while running.** Adding or removing an input or changing the monitor device restarts the session: a moment of silence in the call.
- **A device that goes away stops the session**, as before; the app says why and offers to start again.
- **Settings are not saved** between launches yet.
- **Meters show peaks per input channel and per bus**, not per strip.
- The app is a window; closing it quits and stops mixing.

## Stage 5. The app — second part: the console (December 2026)

**Goal:** a look worth building on before more features arrive: a window laid out like a mixing desk, with faders, knobs and meters, in light and dark; a small mixer in the menu bar; and the headphone mix as something to turn on, not something everyone has to deal with.

Three directions were drawn first as mockups (a dark studio console, a light "one mix at a time" view, a menu-bar mixer), after looking at how existing mixer apps lay out per-channel mixes and monitor sends. The console became the window and the menu-bar mixer its companion. The drawings are original; no other app's look was copied.

### What was built

- **The window as a console** (`ContentView.swift`, `StripView.swift`, `MixesPanel.swift`). Strips stand side by side, grouped under their input device; the mixes are on the right.
  - Per input: a health dot (green while it keeps up, yellow after a gap or skip, grey while waiting, red when unplugged) with drift and latency in its tooltip, a thin meter for every channel, and a menu to add a strip or remove the input.
  - Per strip: a colour along the top, a name (double-click to rename; it shows the channels until named), the channels as a menu (any channel mono, any neighbouring pair stereo), a pan or balance knob, mute, and a fader from −60 to +12 dB with the scale beside it and a meter. With the headphone mix on, two knobs and two buttons more: how much of the strip goes into each mix, and whether it goes at all.
  - The mixes: Call (to "Brooky Out") and Ears (to a chosen output), each with its own fader and stereo meter, and the latency into each.
  - The toolbar: a status pill (rate, buffer, dropouts), Add Input and Start/Stop.
- **The headphone mix is optional** (the Headphone mix switch). Off, the app makes only the mix for the call: one fader per strip, no second set of controls. On, it picks the output last used, or else the first one that is not the Mac's own (headphones are likelier on an interface, and the Mac's speakers sit next to its microphone).
- **A level for each mix.** The engine has no master level; the app adds a mix's level to every strip's level for that mix, which reaches the engine through the same live strip changes, so it moves in the same 10 ms ramps.
- **Strip meters**: the strip's channels as the input meters see them, plus its gain; silent when muted. Pan and the mixes' levels are left out, so the meter shows what the fader does.
- **The controls** (`Controls.swift`): knobs and faders are dragged up and down from where they are, never jumping to the click; double-click resets (0 dB, centre); the arrow keys move them when focused; VoiceOver can adjust them. Faders and meters share one scale that gives the top 38 % to −10…+12 dB, as desks do.
- **The menu bar mixer** (`MenuBarMixer.swift`): a row per strip with its meter, mute and its levels as sliders (Call and Ears with the headphone mix on, one level without), Start/Stop, the headphone switch, Add Input and Open Full Mixer. Closing the window no longer quits: mixing goes on, and the menu bar brings the window back or quits.
- **Light and dark themes** (`Theme.swift`): every colour has both shades; the app follows the Mac unless View › Appearance says Light or Dark. The mixes' orange and blue are darker in the light theme so their text still reads on white.
- **A name and an icon.** The project is now Brooky: the app, the driver (`Brooky.driver`), the input apps see ("Brooky Out") and the bundle IDs. `make install-driver` removes the old `AudioMixer.driver`, so the two never publish devices side by side. The icon is a knob: a level ring open at the bottom, its filled part in the Call orange, and a sound wave in the Ears cyan across the knob. The menu bar has the same picture as a one-colour template image drawn in code (`MenuBarGlyph.swift`), so macOS tints it for any menu bar.
- For development: `-PreviewEars NO` opens the made-up mix without the headphone mix, `-PreviewMenuBar YES` shows the menu bar mixer in the window (for snapshots), `-Appearance light|dark` picks the theme.

### Verification

| Check | Result |
|---|---|
| `make app`, `make xcode` | Build with no warnings; the release app has none of the preview code and keeps the hardened runtime |
| Engine tests and `hal-harness` | 441 and 612 checks pass; the engine is unchanged |
| Snapshots on the made-up mix: headphone mix on and off, the menu bar mixer, light and dark | As drawn. Two faults found and fixed: the first strip's name field took the keyboard at launch and showed selected (now a label, renamed on double-click), and an input's heading pushed the Add column away (each input now as wide as it needs) |
| Fader, knob, mute and the headphone switch driven with the mouse (computer use) on the made-up mix | Fader to +10.2 dB, a Call knob to −17.2 dB, Mute, headphone mix off and back on: each as expected. A fader cap near the top overlapped the Mute button above it; the scale now leaves half a cap of room at each end |
| The rename and the icon | `make`, `make test` and `make xcode` pass with no warnings; both app bundles carry `AppIcon.icns` and `CFBundleIconFile`, the driver's `Info.plist` names `Brooky_Create`. Checked by eye at 128, 64, 32 and 16 px: the ring and the wave still read at 16; the menu bar glyph in black and white at 1×, 2× and 4×; the menu bar mixer's header shows the icon |
| **Real mixing** with the test tone, headphone mix off so nothing was heard | Test Tone added from the Add Input menu, Start: "Mixing · 48 kHz · buffer 256 · no dropouts", strip and Call meters moving. The Call fader dragged to −23.8 dB: the Call meter fell by about as much, the strip meter stayed where it was. Stop |

### Not checked

- **The new driver installed** (`make install-driver` with the old one still there), and how macOS 26 shows an icon made as an `.icns` rather than with Icon Composer.
- **The menu bar itself**: the mixer was looked at in a window (`-PreviewMenuBar`), not opened from the menu bar; reopening the window from it, and Quit, were not tried.
- **A real input through the new window** (microphone, HX Stomp) and the Ears mix on real headphones; renaming a strip, the channel menu and the monitor menu by hand.
- **VoiceOver and keyboard use** of the knobs and faders: written for, not tried.
- Narrow windows and many strips (the strips scroll sideways; not looked at with more than four).

### Limits

- Stereo strips are offered only on neighbouring channels (1–2, 2–3, …), not any two.
- Turning the headphone mix on or off, or changing its output, restarts mixing: a moment of silence in the call, as any device change.
- The mixes' levels and the strip names are not saved between launches, like the rest of the settings (saved since the third part).

## Stage 5. The app — third part: installing and opening (December 2026)

**Goal:** an app people can install like any other: drag it from a disk image, let it put the audio device in place with one password, keep the setup between launches, and be there in the menu bar after login.

### What was built

- **The driver inside the app.** `make app` copies the signed `Brooky.driver` into `Brooky.app/Contents/Library/Audio` before signing the app, so the app's signature seals it.
- **Install, update and remove from the app** (`DriverInstaller.swift`, design §5). One administrator password through macOS's own dialog (`osascript … with administrator privileges`). The root steps are written in the app's code, not read from a file: copy into a staging folder in `/Library/Audio/Plug-Ins/HAL` that only root can write to, check the signature there against the driver's bundle ID, swap with the old copy, remove the former `AudioMixer.driver`, restart `coreaudiod`. Every `rm` refuses to run if the folder variable is empty.
  - The window's banner: **Install…** when the driver is missing; **Update Now…** and **Later** when it differs from the app's. The menu bar mixer shows the missing driver with its own Install button.
  - The Brooky menu: Install (or Reinstall) Audio Device, and Remove Audio Device after a confirmation.
  - Mixing stops for the restart and starts again once the new driver is there (the app looks for it every half second for up to ten seconds).
  - A build without the driver inside (Xcode's) keeps the `make install-driver` text.
- **The setup is saved** (`MixerModel.swift`): inputs and strips, the mixes' levels, the headphone output and the last one used, and whether it was mixing, as JSON in the app's defaults, half a second after the last change. Restored at launch. If it was mixing, it starts again, but only when that asks for nothing: the microphone permission already given and the driver installed.
- **Open at Login** (`SMAppService.mainApp`), in the Brooky menu and the menu bar mixer. Opened at login, the app closes its window and stays in the menu bar. If macOS wants the user's approval, the app says so and opens Login Items in System Settings.
- **`make dmg`**: `build/Brooky-VERSION.dmg` with the app and a link to Applications, checked with `hdiutil verify`. Not signed with a Developer ID or notarized (no account yet), so on another Mac it needs right-click › Open the first time.
- **Warmer light theme.** The light theme's greys leaned blue; they now lean warm, like paper. Text contrast stays above 4.5:1 on every background. The dark theme and the mixes' colours are unchanged.

### Verification

| Check | Result |
|---|---|
| `make`, `make test`, `make xcode`, `make dmg` | Build with no warnings; 612 and 441 checks pass. The app's signature verifies with the driver inside; the driver inside satisfies the requirement the installer checks; the DMG mounts with `Brooky.app` and the Applications link |
| The install steps, run without root on a scratch folder (the exact text the app builds, less `chown` and `killall`) | An old `Brooky.driver` replaced and a former `AudioMixer.driver` removed; a driver with a changed `Info.plist` refused with "not signed as expected", the installed one left alone |
| A saved setup restored | A setup written to the defaults (a renamed strip at −7.5 dB, Call at −3 dB) came back in the window and in the menu bar mixer |
| The menus and banners | The Brooky menu lists Open at Login, Install Audio Device… and Remove Audio Device…; the window shows the Install banner, the menu bar mixer the missing-driver row and Open at Login |

### Not checked

- **The real install with a password**, the update from the old `AudioMixer.driver`, and Remove: they restart Core Audio, so they are left to the user.
- **Open at Login** switched on, and a real login; whether macOS accepts an ad-hoc signed app as a login item without approval.
- The DMG on another Mac (Gatekeeper with a downloaded, quarantined, ad-hoc signed app).
- Starting again after login with the microphone permission given.

### Limits

- No automatic updates yet: a new version is a new DMG (design §9).
- Not signed with a Developer ID or notarized.

## Stage 5. The app — fourth part: apps as inputs (December 2026)

**Goal:** mix an app's sound (a music player, a browser) or the whole Mac's into the call next to the microphone, with no Loopback and no change to the driver; and an input picker that shows what each choice is.

### What was built

- **An app's or the whole Mac's sound as an input** (`AppAudio.swift`). macOS 14.2 and later can tap the sound chosen processes play (Core Audio process taps). Brooky puts the tap in a private aggregate device that only it can see, and the engine reads that device like any other input: on its own clock, resampled and followed for drift.
  - Unmuted: the app is still heard as before; Brooky only listens. A new app strip starts out of the headphone mix, since the app is heard directly anyway.
  - The tap is made when the input is added, so an app can be added before it plays. An app may play from several processes, and browsers start their audio helper only at the first sound. So the processes are looked up again every two seconds; when they change, a new tap replaces the old one inside the same device, and mixing goes on without a restart.
  - A process is attributed to the app whose bundle holds it (Chrome's and Electron apps' helpers), and WebKit's shared media process to the app it is named after ("Safari Graphics and Media").
  - **Whole Mac** taps everything except Brooky itself (so the headphone mix never comes back in) and known call apps: Zoom, Teams, FaceTime, Discord, Slack, Webex, Skype, WhatsApp, Telegram. A call in a browser is not left out.
  - Saved by the app's bundle ID; at launch the tap is made again.
  - The first time sound is read from a tap, macOS asks to allow System Audio Recording (`NSAudioCaptureUsageDescription`). Microphone permission is asked only when a device is in the mix.
  - A new private device shows up in Core Audio a moment after it is made, so Start waits for it (up to three seconds).
- **A new input picker** (`InputPicker.swift`), a popover from every Add button: a search field; devices with an icon for how they are connected, the connection, channels and rate, and "In the mix" for those already added; then Whole Mac and the running apps with their icons, those with their sound output open first, marked "Sound on" (open is not the same as audible: some apps keep it open while silent). Background processes appear only while they play. The input's heading in the window shows the app's icon.
- **Mixing starts by itself** when another app starts recording from "Brooky Out" (Core Audio's "running somewhere" on that device, watched with a listener), and stops five seconds after the last one stops, so that an app closing and reopening the device does not cut the call. Start still mixes at once and stays on until Stop; Stop while an app listens keeps it off until the app next starts listening. Only Start is remembered for the next launch. The status says "Ready · starts when an app listens" while waiting.
- For development: `-PreviewPicker YES` shows the picker in the window.

### Verification

| Check | Result |
|---|---|
| `make`, `make test`, `make xcode` | Build with no warnings; 612 and 441 checks pass |
| Taps, tried in a separate small program (no sound read, so no permission asked) | A tap of no processes, of one, and a whole-Mac tap are made; a tap-only private aggregate has 2 input channels at 48 kHz; it is found by UID about a second after it is made; replacing the tap in the aggregate's tap list works. Changing a tap's processes in place is refused (`'!hog'`), hence the replacement |
| The process list on this Mac | 34 processes; Claude's and Spokenly's helpers attributed to their apps; Safari's WebKit media process to Safari |
| "Running somewhere" on Brooky Out, with a small program recording from it for 3 s in another process | 0 before, 1 while it records, 0 after |
| **Safari's sound in the real app**, YouTube playing, headphone mix off so nothing was heard | System Audio Recording allowed; Start: "Mixing · 48 kHz · buffer 256 · no dropouts", the Safari strip near −15 dB and the Call meters moving, 14 ms into the call |
| Starting by itself in the real app | "Ready · starts when an app listens"; a program recording from Brooky Out for 15 s: mixing started on its own; 5 s after it stopped, back to Ready |
| The picker, snapshot in light and dark | Devices with icons and details, Whole Mac, running apps only; a first version listed background helpers (Claude Helper, Control Center), now left out unless playing |

### Not checked

- A browser starting its helper while mixing, and the whole Mac with a call app left out.
- Drift and latency of a tap over a long run.
- Mixing starting and stopping by itself with a real call app (it was tried with a small program recording from Brooky Out).

### Limits

- The app being captured is still heard on its own output; there is no "only through Brooky" (muted tap) yet.
- macOS 14.2 and later; earlier versions show only devices.

## Stage 5. The app — fifth part: devices coming and going, and updates (December 2026)

**Goal:** a device unplugged in the middle of a call must not stop the call; and the app updates itself.

### What was built

- **A device that goes away no longer ends the session** (`Session.cpp`). An input that is unplugged, or changes its sample rate, falls silent and the rest goes on. Its engine source runs dry as any source can, so nothing new was needed on the audio threads. A monitor device that goes away stops only the headphone mix. Only the driver going away, or a device that is both an input and the headphones, still ends the session.
- **Picking it up again**: `Session::reopenInput()` / `reopenMonitor()` attach to the device again under the same UID while everything else keeps running, provided it came back with the same rate and channels. The app tries every half second once the device is listed again. An input comes back muted and fades in (over the usual 10 ms ramp) once its sound flows, so it does not start with a click. A device that came back different, after three failed tries, gets a rebuilt session: a moment of silence.
- **Starting without a device**: Start mixes the inputs that are there; one that is missing joins when it turns up (the session is rebuilt then). The headphone mix likewise waits for its device.
- If the session does end (driver gone), the app rebuilds it once without what is missing; only if that fails within five seconds does it stop and say why.
- **Updates with Sparkle 2.10.1** (design §9). `make app` downloads it, checks the digest, embeds the framework without its XPC services (only sandboxed apps use them) and signs it like the app. Brooky › Check for Updates…; Sparkle offers automatic checks from the second launch. `make update-key`, `make release` (zip, dmg, `appcast.xml` signed with the key) and `make publish` (below). The app has an updater only when built with the key.
- **Publishing** (design §9): `make dist` fills in `Distribution/`, and `make publish` pushes it to the public GitHub organization brookyapp: the site brookyapp.github.io (page, `install.sh`, `appcast.xml`) and the Homebrew tap, whose releases hold the zip and dmg; then a private release here as the archive. `install.sh` checks the zip's sha256 and the app's signature and installs without quarantine; the cask removes the quarantine after Homebrew checks its sha256, and on uninstall removes the driver too.
- **One signature for every build**: `make signing-cert` makes a certificate, "Brooky Local Signing", in a keychain of its own; when it is there, `make` signs with it instead of ad hoc, so macOS keeps Brooky's permissions across updates.
- The input heading is now as wide as its strips: a long device name is cut short, with the full name in its tooltip, instead of leaving a gap after a single strip.

### Verification

| Check | Result |
|---|---|
| `make`, `make test`, `make xcode`, `make dmg` | Build with no warnings; 612 and 441 checks pass |
| **An input device removed under a running session**, in a separate program: a private aggregate device made and destroyed, next to the coded test signal, with a monitor | The session went on (no problem reported); the test signal kept mixing with no gaps; the removed input counted one gap. Reopening while it was gone: refused. Made again under the same UID: reopened, its audio flowed again |
| **The monitor device removed and made again**, the same way | The Monitor bus stopped while the Send bus went on; reopened, the Monitor bus played again |
| Sparkle under the hardened runtime, ad-hoc signed | Refused to load (different team IDs) until library validation was turned off; loads with it off |
| **A whole update**, with a test app built the same way (own bundle ID, a throwaway key, an appcast served from this Mac) | Version 1 found 2, downloaded, installed and relaunched as 2; the installed app's signature verifies |
| An update signed with another key | Refused: "The update is improperly signed"; version 1 stayed |
| `make release` with no key | Stops: "There is no update key yet" |
| **A whole update between two builds signed with the certificate**, the same test app | Installed and relaunched as version 2; still signed "Brooky Local Signing" |
| `install.sh` against a local copy of the zip, into a scratch folder | Installed, no quarantine attribute, signed with the certificate, feed brookyapp.github.io; with one byte added to the zip it stops: "the download is not the published archive", nothing installed |
| The cask, `brew style` | No offenses |

### Not checked

- Unplugging a real device while the Brooky app mixes, and the fade-in when it is back: the engine part was tried with made-up devices, the app's side was not run.
- An update from one published version to the next: 0.1.0 is the first, so there is nothing to update to yet.

### Limits

- The first install from a DMG downloaded in a browser still needs Open Anyway; `install.sh`, Homebrew and updates do not.
- Whether macOS really keeps the permissions across an update signed with the same certificate is expected from how it identifies apps (by the designated requirement), but not seen yet: there has been no second published version.

## Rest of stage 5

From the [design](design.md#7-roadmap), still to do:

- **Presets**: named setups to switch between; the HX Stomp preset (1–2 as one stereo strip). The current setup is already saved.
- **A multi-rate driver**: 44.1 / 48 / 88.2 / 96 kHz and the configuration change that goes with it.
- **Developer ID signing and notarization** once there is an account; with it, library validation back on.
