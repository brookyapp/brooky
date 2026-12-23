# Design: architecture of the first version

Living document, last updated **December 2026**. Builds on the [research](research.md) and records decisions and open questions. The driver (stage 1), an engine that mixes several devices, each on its own clock and at its own rate, into the virtual input and into a separate monitor output (stages 2–4), and a first SwiftUI app that drives it with strips changed live (stage 5, first part) exist; what was built and measured is in the [roadmap](roadmap.md). Sections about later stages are still plans.

## 1. Goals

1. **A standalone app.** Users install one application. No BlackHole, Loopback or other third-party drivers. No need to disable SIP. Like Loopback: install, enter the administrator password once, grant microphone access — done.
2. **Stereo and multichannel.** Each device is captured in full, all channels. Any channel or any stereo pair can become a mixer strip. A stereo strip stays stereo all the way to the output.
3. **Any sample rate.** Devices running at different rates (44.1 / 48 / 96 kHz) and on different physical clocks work together without clicks and without accumulating latency.
4. **A virtual input** "Brooky Out" that Zoom, OBS, DAWs and any Core Audio app can select. The receiving app needs no extra permissions.
5. **Separate monitoring** to headphones/speakers, independent of what goes to the call.

Non-goals for the first version: effect plug-ins, network transport, Windows/Linux. Capturing an app's or the whole system's sound (process taps) was one at first; it is built since stage 5 ([roadmap](roadmap.md#stage-5-the-app--fourth-part-apps-as-inputs-december-2026)), with private taps that only Brooky sees, unlike the driverless option below.

## 2. Lessons from OpenConnct

[OpenConnct](https://github.com/trsdn/OpenConnct) (MIT) is the closest existing app in spirit: a single install with its own virtual input, but mono output. Its `main` branch was reviewed at commit `1c5d2b3` (22 Sep 2026). No code is copied (see §8); the techniques are described below in our own words.

### How it works

```mermaid
flowchart LR
    MicA[USB mic A] --> InA[AUHAL input A<br/>clock A] --> DownA[downmix to mono] --> RingA[ring A]
    MicB[USB mic B] --> InB[AUHAL input B<br/>clock B] --> DownB[downmix to mono] --> RingB[ring B]
    RingA --> SRC_A[PI controller +<br/>resampler] --> Mix[mono sum]
    RingB --> SRC_B[PI controller +<br/>resampler] --> Mix
    Mix --> Out[AUHAL output<br/>master clock, 48 kHz] --> Sink
    subgraph drv [OpenConnct.driver in coreaudiod]
      Sink[hidden output Sink] --> Ring[ring, 16384 frames] --> VMic[visible input Mic]
    end
    VMic --> Zoom
```

### Why it is mono

Mono is a design choice, not a macOS limitation:

- the input callback **averages all channels of a device into one** before the ring buffer;
- the rest of the path is single-channel: strip, fader, sum;
- the stereo virtual device receives **the same sum in L and R**.

The README states this under Known limitations: panning and separate buses are not planned. The driver itself is stereo (2 channels, Float32), so stereo only requires a different engine in the app.

### What we adopt

| Technique | Why |
|---|---|
| **A logic-free driver.** An AudioServerPlugIn in C, no DSP, no dependencies, no Swift/ObjC. It only holds the ring and answers HAL property queries. All processing lives in the app | A fault in `coreaudiod` kills audio system-wide; an app crash is safe |
| **A pair of devices: hidden output + visible input** sharing one ring inside the driver. The app writes to the hidden output through a regular AUHAL unit; Zoom reads the visible input | No IPC, shared memory or Mach services between the app and `coreaudiod`. The hidden output cannot be picked as speakers, so no feedback loop |
| **A shared timeline** for both devices derived from `mach_absolute_time()`; ring position = sample time modulo ring length | Writer and reader line up without a handshake |
| **Silence on a stale writer**: once the app stops writing, the input returns zeros | Old audio does not loop after the app crashes. We get there differently, see the next table |
| **One ring and one PI controller per device**; the error is ring fill vs. target. The correction factor multiplies the nominal rate ratio and drives a fractional resampler | Correct clock-drift handling without an Aggregate Device |
| Controller tuned for **damping ≈ 0.9**, with anti-windup and clamps on the integrator, ratio and slew rate | Per their measurements, a one-period step settles in < 90 s without overshooting into an underrun |
| **Priming:** a strip is only read once its ring holds a full cushion. An empty ring resets the strip and controller and primes again | Otherwise underruns never stop |
| **A muted strip keeps draining its ring and tracking drift**; only DSP is skipped | After unmute you hear the present, not a backlog |
| **A newly seen device starts muted**; settings are stored by UID and survive reconnects | No sudden doubled voice in a call |
| **Driver installation from within the app**: the driver ships inside the `.app`; on first launch a banner offers to install it, one password prompt, signature check, atomic swap, `coreaudiod` restart | Loopback-like UX without a separate `.pkg` |
| Test tools: the driver against a fake HAL host, a "tone into output → capture from input" probe, simulated drift over hours | Test the driver without `sudo` and drift without waiting in real time |

### What we do differently

| OpenConnct | Here | Why |
|---|---|---|
| The whole device is downmixed to mono | The device is captured in full; strips are built from any channels | Stereo guitar and 8 HX channels |
| One resampler per mono channel | **One resampler per device**, all channels sharing one phase | Otherwise L and R of a pair can drift apart in phase |
| Cubic (Catmull–Rom) interpolation | Polyphase windowed-sinc with a variable ratio; bypass when the ratio is exactly 1 | Cubic is fine for voice but rolls off highs and aliases on music |
| Ring fill target of 1536 frames (32 ms at 48 kHz) | Target derived from the actual buffer sizes: one master block, one capture block and a slack. 14 ms with the default 256-frame buffers, about 4 ms with 64-frame ones | 32 ms per device is a lot for a musician |
| 48 kHz everywhere | Session rate is selectable; the driver supports several rates (see §4) | Requirement: any sample rate |
| No monitoring | A separate Monitor bus to any output device | Hear your own mix |
| Silence after a stale writer via a 200 ms timer | Every ring slot is tagged with its sample time; a frame is returned only if its tag matches | Also covers never-written and overwritten frames, and needs no timer |
| Level via the microphone's hardware gain | Kept as an option for microphones; never touched on the HX | HX levels are set in the unit itself |

## 3. Architecture

```mermaid
flowchart LR
    subgraph hw [Physical devices]
      HX[HX Stomp<br/>8 inputs, own clock]
      Mic[USB microphone<br/>1–2 inputs, own clock]
      Phones[Headphones / speakers]
    end
    subgraph app [Application]
      direction LR
      CapHX[HX capture]
      CapMic[mic capture]
      CapHX --> FS1[ring + resampler<br/>to the virtual device's clock]
      CapMic --> FS2[ring + resampler<br/>to the virtual device's clock]
      FS1 --> Send[Send bus:<br/>strips at their send levels]
      FS2 --> Send
      CapHX --> FM1[ring + resampler<br/>to the headphones' clock]
      CapMic --> FM2[ring + resampler<br/>to the headphones' clock]
      FM1 --> Mon[Monitor bus:<br/>strips at their monitor levels]
      FM2 --> Mon
      Send --> OutV[hidden output]
      Mon --> OutM[headphones' output]
    end
    subgraph drv [Driver in coreaudiod]
      Hidden[hidden output] --> DRing[ring] --> VIn[virtual input<br/>Brooky Out]
    end
    HX --> CapHX
    Mic --> CapMic
    OutV --> Hidden
    VIn --> Zoom[Zoom / OBS / DAW]
    OutM --> Phones
```

Components:

- **Driver** — C, AudioServerPlugIn, no logic (as in OpenConnct). Publishes the "hidden output + visible input" pair. Stereo in v1, multichannel later.
- **Engine** — C++ real-time part plus a thin control layer. Per-device capture; for each bus, a ring, drift controller and resampler per device, then the strips at that bus's levels, and meters. Each bus is paced by the device it plays to (§4, "Monitoring as built"). Real-time rules as in the [research, §7](research.md#7-architecture-of-a-custom-application). The core that moves and mixes samples contains no Core Audio calls, so it is tested without hardware; a thin layer connects it to the HAL. Strips change while audio runs (see "Live control as built" below). The engine also runs as a command-line tool, `mixer`.
- **Control layer** — a small C interface over the engine's `Session` (`Engine/Bridge`): devices, the driver's state, a session built from inputs, strips and a monitor device, live strip changes, meters and status. Plain C rather than Swift's C++ interoperability: Swift imports it through a module map, the app's build needs no C++ settings, and the boundary stays narrow enough to read in one sitting. Everything is called from the app's main thread; none of it waits for the audio threads.
- **UI** — SwiftUI (`App/`). Devices, strips with channel selection, Send/Monitor, meters. A modern interface of our own.

### Live control as built (stage 5)

Strips are not fixed when a session starts. Each bus's mixer has a fixed table of 64 strip slots; a strip lives in one, by id, in both buses at once.

- **Handing over a change.** The control thread writes the whole table into a spare copy and swaps it with the copy in between; the audio thread, at the start of each block, swaps that one with its own if it is newer. Three copies, two atomic exchanges, no lock, no allocation, and the audio thread always sees a complete table, never half of one change.
- **Applying it.** A change never takes effect in one step, which would click. Each slot's left and right gains move in a straight line to their new values over 10 ms at the bus's rate. A muted, switched-off or removed strip fades to zero and then leaves the mix altogether, so it adds nothing — not even zeros — to the others. A strip whose channels change fades out on the old channels, is silent for at most the rest of that block, and fades in on the new ones. When a ramp ends the gain is exactly the value asked for, so a stereo strip at unity is bit for bit again.
- **What still needs a new session:** another set of input devices, or another monitor device. The app rebuilds the session for those, which costs a moment of silence.
- **Driver installer** — inside the app (see §5).

## 4. Sample rates and clocks

Key idea: **a nominal rate and a physical clock are different things.** Two devices "at 48 kHz" with different crystals still drift apart by tens of ppm. So the design is built around **clock domains** from the start, and different nominal rates are a special case of the same mechanism.

### Terms

- **Session rate** — the rate the engine computes at and the virtual input runs at. Chosen by the user: 44.1 / 48 / 88.2 / 96 kHz. Default **48 kHz**, the native rate of Zoom and most calling apps.
- **Clock domain** — a device with its own clock. Devices sharing the same non-zero `kAudioDevicePropertyClockDomain` (e.g. parts of one interface) are one domain; 0 means "unknown, assume separate".
- **Master clock** — the domain the engine counts blocks by. All other domains follow it.

### Rule

For every follower domain:

```
ratio = (device nominal rate / session rate) × PI controller correction
```

The same resampler covers both cases:

- **44.1 kHz microphone in a 48 kHz session:** nominal ratio 0.91875, the controller adds ± tens of ppm.
- **96 kHz interface:** 2.0 × correction. Downsampling needs an anti-aliasing filter, which the windowed-sinc provides.
- **Same 48 kHz, different clock:** 1.0 × correction.

Any combination of devices therefore works **without changing the devices' own settings**. A "Switch HX to 48 kHz" button appears only when the device supports the session rate (`kAudioDevicePropertyAvailableNominalSampleRates`). We never change another device's rate automatically: that affects other apps.

### Master clock

| Option | How | Pros | Cons | When |
|---|---|---|---|---|
| **A. Virtual device clock** (as in OpenConnct) | The engine ticks from the AUHAL output into the driver's hidden output; the driver derives time from `mach_absolute_time()` | Never disappears: any USB cable can be pulled and the call continues | **Every** physical device is resampled, including the main HX | PoC and MVP |
| **B. Clock of a chosen device** ("Clock: HX Stomp") | The app measures the HX's actual rate and passes it to the driver; the driver timestamps the virtual input at that rate | The HX → Send path has **no SRC at all**: at unity gain and matching rate, samples are untouched | The driver gets more complex (needs an app → driver channel); falling back to A when the HX disconnects | After MVP, if measurements show SRC is audible |

Monitoring was first planned as one more follower: the finished Monitor mix written to a ring and resampled to the headphones' clock. It was built the other way round — the headphones' clock paces the Monitor bus and every input follows it — because that costs one cushion on the way to the ears instead of two, and none at all for an input on the headphones' own device. See "Monitoring as built" below.

### Rate changes at runtime

- **A device changes rate** (listener on `kAudioDevicePropertyNominalSampleRate`): only its domain restarts — ring, resampler, controller, priming. Other strips keep playing; that device's strips fade to silence during the restart.
- **The user changes the session rate:** a short fade-out of the whole engine, rebuild, fade-in. The call hears a moment of silence, not a click.
- **Someone changes the virtual input's rate** (e.g. a DAW via Audio MIDI Setup): the driver performs a standard configuration change and notifies the app, which adopts it as the new session rate.

### Phasing

- **PoC:** the driver runs at 48 kHz only, like OpenConnct — this keeps the configuration-change state machine out of the first driver. But **the engine and data model are rate-agnostic from day one**: nominal ratios, one resampler per domain, no 48000 constants outside configuration.
- **MVP:** the driver advertises 44.1 / 48 / 88.2 / 96 kHz and supports configuration changes.
- **After MVP:** master clock option B.

### As built (stage 3)

The engine implements the rule above with the virtual device as master (option A). What follows describes the code as it is; measurements are in the [roadmap](roadmap.md#stage-3-several-devices-on-their-own-clocks-december-2026).

**One follower per device.** Every input device gets its own ring, controller and resampler, even if two devices report the same clock domain. Grouping devices that share a clock is an optimization left for later; treating them separately is always correct, it only costs a second resampler.

**What the controller holds constant** is the distance, in device frames, from the device's "now" to the position the resampler reads at:

```
distance = frames written to the ring − frames taken from it
         + frames the device has recorded since its last callback   (time since then × its rate)
         + frames the resampler already holds ahead of its read position
```

The middle term matters. Audio arrives in whole blocks, so the ring's fill alone is a staircase; a controller fed with it is kicked by a whole block every time the two devices' callbacks slide past each other. Adding what the device has recorded but not yet delivered turns the staircase into a smooth line. It needs only a timestamp from each capture callback.

The intended distance is one master block's worth of input + one capture block + a slack (default 128 frames) + half the filter length. The first three guarantee that a full master block can always be read; the slack absorbs late callbacks.

**The controller** is a PI controller on that distance. Its integral part converges on the device's actual drift; the proportional part removes the remaining error. Chosen values:

| Parameter | Value | Why |
|---|---|---|
| Natural frequency, damping | 0.1 rad/s, critical | Settles in about a minute without overshoot. A 100 ppm drift it has not learned yet moves the cushion by under half a millisecond |
| Smoothing of the measured error | two stages at 0.2 Hz | Callback times jitter by tens of microseconds; unsmoothed, that jitter would reach the ratio and wobble the pitch |
| Correction limit | ±1000 ppm | Under 2 cents of pitch: inaudible. No healthy device drifts that far |
| While pinned at the limit | the integral stops growing | Otherwise it takes as long again to unwind |

Corrections are a few parts per million, changing over seconds. That is some four orders of magnitude below the smallest change of pitch a person can hear.

**When control is lost** the engine falls back to what stage 2 did, per device and counted: a ring that runs dry gives silence until its cushion is rebuilt (a *gap*; the drift learned so far is kept), and a ring holding far too much — more than about one extra block plus slack, e.g. after the master thread was held up — drops the excess at once (a *skip*), because working it off through the ratio would take long. One extra block is worked off through the ratio without a skip. A device in trouble never disturbs the others.

**The resampler** is a windowed-sinc filter evaluated at a fractional position that advances by the ratio:

| Parameter | Value |
|---|---|
| Filter length | 64 taps (32 input frames to each side) when not lowering the rate; proportionally longer when lowering it, with the cutoff moved down to the output's limit |
| Window | Kaiser, β = 10 |
| Table | 1024 positions between two input frames, linear interpolation between neighbouring positions, every position normalized to exactly unit gain |
| Channels | all channels of a device share one position and one set of coefficients, so a stereo pair cannot slip |
| Rates | any ratio from 1/8 to 8: a 16 kHz headset microphone or a 192 kHz interface in a 48 kHz session |

- **Measured quality** (tests, no hardware): response flat within 0.002 dB to 20 kHz; a tone comes out with everything else about 100 dB or more below it for a 48 kHz device, and more than 95 dB up to 18 kHz for a 44.1 kHz device; when the rate is lowered, frequencies clear of the output's limit (28 kHz and up for a 96 kHz device) are rejected by more than 95 dB. Only the top of the band of a 44.1 kHz device is weaker: a 20 kHz tone leaves an image at −74 dB, at 23.9 kHz, where nothing is audible.
- **Bypass:** a source produced on the master clock at the session rate (today only the synthetic test source) is copied without the resampler, bit for bit. A real device is always resampled, even at the same nominal rate, because its clock is its own. This changes with master option B.
- **Latency** through the engine is the intended distance above: 672 device frames, 14.0 ms, with the default 256-frame buffers on both sides at 48 kHz; 0.67 ms of it is the filter. Smaller buffers shorten it (6.0 ms with 64-frame buffers; the slack does not shrink with them). The tests check that the real delay equals this figure and is the same after minutes as at the start. It does not include the device's own input latency, the output device's one buffer of lead, or the virtual device's ring.

### Monitoring as built (stage 4)

**Two buses, two masters.** The Send bus is paced by the virtual device, the Monitor bus by the device it plays on. Each is a complete instance of the same engine core: the input devices' callbacks hand every recorded block to both, and each core follows every input with a ring, controller and resampler of its own, towards its own master. Nothing is shared between the buses but the captured audio, so the monitor device's clock, rate and troubles never touch what goes to the call, and the other way round.

What it costs is a second resampler per input. What it buys:

| | Mix once, then resample the mix to the headphones (the original plan) | A bus per master (built) |
|---|---|---|
| Cushions between an input and the ears | Two: input → virtual clock, then mix → headphones' clock | One: input → headphones' clock |
| An input on the headphones' own device | Still both cushions | None |
| The virtual device restarts or hiccups | The monitor hears it | The monitor does not notice |

**The input that is the monitor device.** An interface with a guitar on its inputs and headphones on its outputs is one device with one clock, and the HAL calls the app once per cycle with both what was recorded and room for what is to be played. That input is marked *in step*: its blocks go into the Monitor mix as they arrive, sample for sample, with no ring, no resampler and no delay added. What remains is what the HAL itself imposes on any program: a recorded block is handed over only when it is complete, and a block to play is asked for one buffer ahead — two buffers in all, plus the device's safety offsets. Where the HAL places the buffers in time was measured on four devices here; two buffers are 2.7 ms with 64-frame buffers at 48 kHz and 10.7 ms with the default 256.

**Every other input** reaches the monitor through its cushion for that bus, as it reaches Send: 14 ms at default buffers, plus the monitor device's one buffer.

**Strips** have a level and an on/off switch per bus on top of their own gain, pan and mute (`send=`, `mon=` on the command line). Typical: the guitar in both; the voice in Send only, since hearing your own voice late is worse than not hearing it.

**Where the mix lands.** On the two channels the output device names as its stereo pair (`kAudioDevicePropertyPreferredChannelsForStereo`), wherever they are among its channels and buffers; a device with a single channel gets both sides at half level. The other channels are left silent. The device keeps its sample rate; the Monitor bus runs at it.

**Timing comes from the HAL.** The controllers need to know when each block arrived. Since stage 4 they use the cycle time the HAL passes to each callback, which follows the device's clock evenly, instead of reading a clock inside the callback, which is late by however long the thread took to wake up. With real devices the measured distance from the cushion moves about half as much as before: typically by under one frame within a second, at worst by 2.3, where it was 1.5 and 4.3.

**The loop is measured, not only estimated.** `mixer loop` plays six short sweeps on the monitor device instead of the mix and looks for them in the mix that would have been played. If the sound gets back in — speakers to microphone, or a cable from an output to an input — it appears there later by the whole loop: output device, air or cable, input device, engine. Because the mix itself is not played meanwhile, nothing can feed back. The session also prints an estimate from the figures the devices report; devices are not always truthful there, which is why there is a measurement.

**Feedback** is the user's to avoid for now: a microphone that hears the monitor speakers and is in the monitor mix will howl. On the command line that is `mon=off` on its strip. The app starts the built-in microphone out of the monitor mix, since it sits next to the built-in speakers; telling headphones from speakers, and doing the same for other microphones, is still to come.

## 5. A virtual device without SIP

### How Loopback does it

Since version 2.4 (June 2024), Loopback on macOS 14.5+ installs with one administrator password for the ARK component, then the "System Audio Access" and "Microphone Access" permissions. Rogue Amoeba state explicitly: no security-setting changes, no system extensions, no restarts; devices exist even when Loopback is not running. Earlier versions (the ACE component) required Reduced Security in Recovery and restarts — which is where the "you have to disable SIP" impression comes from. [Rogue Amoeba, June 2024](https://weblog.rogueamoeba.com/2024/06/07/now-you-can-install-loopback-in-under-one-minute/), [Loopback manual](https://rogueamoeba.com/support/manuals/loopback/), [release notes](https://rogueamoeba.com/loopback/releasenotes.php).

Rogue Amoeba do not describe ARK's internals publicly, but on a machine with Loopback installed it is directly visible: `/Library/Audio/Plug-Ins/HAL/ARK.driver` is a regular **AudioServerPlugIn** (CFPlugIn type `443ABAB8-…`, the Core Audio server plug-in type), signed with Developer ID and the hardened runtime, version 13.5.6. Its `Info.plist` declares the Mach service `com.rogueamoeba.ARK.driver`, and its resources contain a helper app: the driver talks to its host process over IPC, apparently to create devices on the fly. The System Audio Access permission is most likely needed for per-app capture. We do not need that: we only capture physical inputs, for which microphone access is enough.

### Our approach

An AudioServerPlugIn is a user-space plug-in loaded by `coreaudiod` (in a separate helper process on current macOS). It is neither a kext nor a DriverKit extension, and Apple recommends this path for virtual devices. SIP and Reduced Security are **not needed** — those are required for kexts and the old ACE. [Apple: virtual driver](https://developer.apple.com/documentation/coreaudio/creating-an-audio-server-driver-plug-in), [BlackHole](https://github.com/ExistentialAudio/BlackHole), [Apple DTS on DriverKit](https://developer.apple.com/forums/thread/775341).

What the user sees:

1. Installs the app (DMG, drag to Applications).
2. On first launch, an "Install audio device" banner and **one** administrator password prompt.
3. Microphone access permission (to capture the HX and the microphone).
4. Selects "Brooky Out" in Zoom. Zoom needs no extra permissions — to Zoom it is a regular microphone.

What the installer does (the OpenConnct and Splitwave scheme, both via `osascript … with administrator privileges`):

- the driver ships inside the `.app`, in `Contents/Library/Audio`, and the app's signature covers it;
- the steps that run as root are written in the app's code (`DriverInstaller.swift`), not read from a script file, so nothing a user could change on disk is run with the password;
- running as root, they copy the driver into a staging folder only root can write to, re-verify its signature there (it must be the driver's own bundle ID), then swap it with the old one;
- restarts `coreaudiod` with `killall coreaudiod` (`launchctl kickstart` is refused since macOS 14.4, [Apple forums](https://developer.apple.com/forums/thread/748228));
- this repeats only when the driver is updated. So the driver is kept as simple and stable as possible: the less it changes, the fewer password prompts.

The alternative is an `SMAppService` daemon: also supported, but it adds a Login Items approval and a permanent root process. OpenConnct deliberately avoided it; we start with the one-shot script too.

### Updates

Updating must never mean removing or reinstalling anything by hand. There are two things to update, and they are deliberately separate.

**The driver.** It has its own version number, independent of the app's. The loaded driver reports it (a custom property, `'amvr'`, on both devices: the HAL passes on only the custom properties a device lists in `kAudioObjectPropertyCustomPropertyInfoList`, and not `kAudioObjectPropertyFirmwareVersion`), so the app compares what is actually running with the driver it ships:

- Same version — nothing to do. This is the usual case: most app updates do not touch the driver, so they need no password.
- Different version — the app shows "Update audio device". One click and one administrator password run the same installer as the first install: verify the signature, copy next to the old bundle, swap atomically, restart `coreaudiod`. The old bundle is replaced in place; the device UIDs stay the same, so Zoom and other apps keep their selection.

Restarting `coreaudiod` interrupts all audio on the Mac for about a second, which would be rude in the middle of a call. So the app never does it on its own: the user chooses "Now" or "Later", and the app keeps working with the older driver in the meantime. That is possible because the driver's contract is tiny — two devices, one ring — and it is a rule that a new app must keep working with any released driver unless a release note says otherwise.

Removing the driver is one menu item ("Remove audio device") using the same mechanism.

**The app.** Replacing the `.app` bundle is all an app update is; settings live in the user's Library and are untouched. It updates itself with Sparkle (§9): Brooky › Check for Updates…, or by itself once the user agrees. A new app may carry a newer driver; the app then offers to update the driver as above.

For development the same holds already: `make install-driver` replaces an installed driver in place.

**Dynamic devices without a password.** Splitwave keeps the list of virtual devices in a root-owned configuration file that the driver reads: adding a device needs neither a password nor a `coreaudiod` restart. Not needed for v1 with one fixed stereo input, but worth planning for a multichannel DAW output.

**Signing.** Apple does not publish explicit signing requirements for HAL plug-ins, and reports differ (OpenConnct states that a plug-in without Developer ID is silently not loaded). Verified in stage 1.1 on macOS 15.8.3 (Apple Silicon): a locally built, **ad-hoc signed** driver with the hardened runtime, installed into `/Library/Audio/Plug-Ins/HAL`, **is loaded** by `coreaudiod` in its own helper process ("Core Audio Driver (Brooky.driver)"), even though Gatekeeper (`spctl`) rejects the bundle. The device appears system-wide and runs I/O at 48 kHz. So development needs no paid Apple account.

Not verified: a downloaded, quarantined ad-hoc bundle on another machine, and other macOS versions. Releases are still signed with Developer ID and notarized, so that users never depend on this.

**Driver sandbox.** The plug-in cannot call the client HAL API, can only write to temporary directories, and can only use Mach services declared in `AudioServerPlugIn_MachServices` ([QA1811](https://developer.apple.com/library/archive/qa/qa1811/_index.html)). The "hidden output + visible input" scheme needs no IPC at all, so this restriction does not affect us.

### The driverless option — fallback only

Process tap + public aggregate (apparently how Ladiocast's Loopback Streamer works): no installation, but **every receiving app** (Zoom etc.) needs the System Audio Recording permission, the device disappears when our app quits, a crash leaves a stale aggregate behind, and the rate follows the output device. That is worse than one password at install. Not planned; possibly an experiment later. [Apple: taps](https://developer.apple.com/documentation/coreaudio/capturing-system-audio-with-core-audio-taps), [Ladiocast](https://apps.apple.com/us/app/ladiocast/id411213048).

## 6. Data model

```
Device      UID, name, clock domain, nominal rate, input channel count
Strip       source (device UID + channel indices), kind mono | stereo,
            gain (dB), pan (mono) or balance/width (stereo), mute, solo,
            sends: Send (on/level), Monitor (on/level)
Bus         Send → virtual input; Monitor → chosen output device
Session     rate, master clock, strips, preset
```

- Channels are numbered from 1 in the UI and from 0 in the model. HX preset: 1–2 stereo "HX Path A"; other pairs available but off.
- A mono strip is placed with a constant-power pan: at the centre it is 3 dB down in both sides (so its loudness does not change as it moves), and at either end it is at full level in one side and absent from the other.
- A stereo strip has balance instead of pan: at the centre both sides pass at full level, untouched; off centre the opposite side is turned down. Its two sides are never blended.
- Everything is stored by device UID, not by `AudioObjectID` or name.
- In the app (`App/Sources/Model.swift`) an input is a device UID with its strips; a strip has a name, kind, channels, gain, pan, mute and a level and on/off per bus. Each bus has its own level too, which the app adds to every strip's level for that bus (the engine has no master level). No monitor device means no Monitor bus at all: the app then makes only the Send mix. Solo, the session rate and master-clock choice are not there yet. The session the engine runs is built from this model, and every later change of a strip or a bus level is passed to it live.

## 7. Roadmap

| Stage | Outcome | Verification |
|---|---|---|
| **0. Skeleton** | Repository layout, build system, CI, license | A universal binary builds |
| **1. Loopback driver** | "Hidden output + visible input", 2 channels, 48 kHz; fake-host tests; "tone → input" probe | Bit-exact samples through the loop; the input is visible in Zoom |
| **2. Engine, one domain** | One input device → strips → Send into the driver; master clock = virtual device; no resampler yet | L-only/R-only test; all 8 channels in turn |
| **3. Several devices** | Any number of input devices, each on its own clock and at its own rate; a ring, a PI controller and a sinc resampler per device | 2 hours with no growing latency or drop/repeat; resampler frequency response and distortion |
| **4. Monitoring** | A Monitor bus on any output device, paced by that device; per-bus levels on every strip; no added delay for an input on the monitor device itself | Loop latency measured |
| **5. MVP** | UI with strips changed live, saved setup and driver installer (done), presets, device reconnects, multi-rate driver, an app's or the system's sound as an input | Checklist from the [research, §10](research.md#10-proposed-mvp-and-acceptance-criteria) |
| **6. Beyond** | Device master clock (option B), multichannel virtual output for DAWs | Based on measurements |

Stages 0–4 and the parts of stage 5 done so far are detailed in the [roadmap](roadmap.md), with what was built and measured.

## 8. Decisions

- **All code is our own.** From OpenConnct and other projects we take only ideas and techniques (§2), described in our own words and implemented from Apple's public documentation. Their source code, texts and interfaces are not copied — even where the license would allow it.
- **License: MIT.** Anyone may use, modify and redistribute the code, including in closed products, as long as the copyright notice is kept. No third-party GPL code (e.g. BlackHole) is included, so nothing conflicts with MIT.
- **Languages.** Driver in C, engine in C++, app and its control layer in Swift/SwiftUI. Code on an audio thread may not allocate or wait for a lock; C and C++ make that easy to guarantee, Swift's runtime does not.
- **Pan law: −3 dB constant power** for mono strips; balance for stereo strips (§6).
- **Updates never need manual steps** (§5): the driver is versioned separately and replaced in place with one password, at a moment the user chooses.
- **Every device is resampled to the master clock** by its own windowed-sinc resampler under a PI controller (§4, "As built"). Nothing is dropped or repeated to stay in step; that happens only as a counted fallback when a device stalls.
- **The app is built by the Makefile with `swiftc`**, like everything else: no XcodeGen, no SwiftPM. The engine goes into a static library; the Swift sources are compiled per architecture against it and joined with `lipo`; the bundle is assembled and signed by the same Makefile. `make` builds everything from the command line. **An Xcode project sits next to it** (`App/Brooky.xcodeproj`) for SwiftUI previews and the debugger. It follows the source folders by itself, so it lists no files, and its settings are in `App/Brooky.xcconfig`, which the Makefile reads for the app's name, bundle ID and version: one place for each value, and two builds of the same files.
- **The app reaches the engine through a plain C interface** (§3), not Swift's C++ interoperability.
- **Each bus is paced by the device it plays to** (§4, "Monitoring as built"): Send by the virtual device, Monitor by the headphones or speakers. Inputs are followed once per bus. An input on the monitor device itself is passed to the monitor without a cushion.

## 9. Open questions

- **Apple Developer Program ($99/year)** — needed for Developer ID signing and notarization of releases. Not needed for development: an ad-hoc signed driver loads locally (see §5).
- **How app updates reach users** — decided: Sparkle 2 (MIT-licensed, the project's first third-party dependency, downloaded by the Makefile and checked against GitHub's digest, not kept in the repository). The repository stays private for now; what users get is public, in a GitHub organization of its own, `brookyapp`, with no code in it: the site `brookyapp.github.io` (GitHub Pages: a page, `install.sh`, and `appcast.xml`, which the app reads) and a Homebrew tap, `brookyapp/homebrew-tap`, whose releases hold each version as a zip (the update) and a DMG (a first install). Three ways in: the DMG, `curl -fsSL https://brookyapp.github.io/install.sh | bash` (checks the zip's sha256 and the app's signature), and `brew install --cask brookyapp/tap/brooky` (marked `auto_updates`, so Homebrew leaves updating to Sparkle). GitHub rather than the maintainer's own server: nothing to keep running, and whoever controls the site controls what `install.sh` installs, so it lives where it is hardest to tamper with. Releases are built on the maintainer's Mac, not on hosted CI runners. Every version also goes to the private repository's releases, as the archive. The feed address is in every installed copy, so it must keep working: up to 0.1.1 it is `brookyapp.github.io/appcast.xml`, after that `brooky-api.pages.dev/appcast.xml`, which counts the check by version and country (`Distribution/counter`) and redirects to the first; a domain of its own can be added to GitHub Pages later, which then redirects the old address. Updates are signed with an EdDSA key that stays in the maintainer's keychain, and the app accepts only updates signed with it.
- **Signing until there is a Developer ID** — decided: a self-made certificate (`make signing-cert`, in a keychain of its own), not ad hoc. macOS recognises an ad-hoc signed app by its exact build, so it would ask for microphone and System Audio Recording permission again after every update; with the same certificate in every build it keeps them. Gatekeeper does not trust the certificate, so a DMG from a browser still needs Open Anyway once; `install.sh` and the cask avoid quarantine. Neither ad hoc nor the certificate has a team, so the app turns library validation off to load Sparkle; a Developer ID build turns it back on.
