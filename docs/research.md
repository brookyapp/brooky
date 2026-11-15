# Research: a multichannel mixer and virtual input for macOS

Last checked: **15 November 2026**.

## 1. Summary

The required functionality can be built on public macOS APIs. The local signal path can carry uncompressed PCM, keep stereo, and route any input channel anywhere. **End-to-end lossless audio through a regular Zoom meeting is not possible:** even Zoom's music mode uses lossy encoding.

The closest existing open-source application found is **Splitwave**. It already supports per-channel routing and its own virtual devices, and it is worth testing with an HX Stomp + separate microphone + Zoom before writing new software. Reasons to build a separate project are a simpler interface, predictable low latency, recovery after disconnects, and transparent control over audio processing. The research does not support the claim that "no open-source software like this exists".

The second practical candidate is the free **Ladiocast**, which can select input channels and has a Loopback Streamer feature. No source code or open-source license for the app itself was found in its official materials. [Splitwave](https://github.com/Horuse/Splitwave), [Ladiocast](https://apps.apple.com/us/app/ladiocast/id411213048).

**Scope of the check:** official documentation, READMEs, licenses, releases, issues and selected parts of source code were reviewed. No applications or drivers were installed, and neither a physical HX Stomp nor a two-party Zoom call was tested. "Supported according to documentation" below does not mean "verified on real hardware". Time estimates and the proposed architecture are engineering estimates.

## 2. Requirements

Minimal scenario:

1. Open a separate microphone and an HX Stomp at the same time.
2. See every available input channel of each device.
3. Pick a single channel or a stereo pair; control gain, mute and routing to output buses.
4. Keep L/R separation of the music signal. Place a mono microphone explicitly in the centre.
5. Build a stereo mix for the call and control monitoring separately.
6. Publish an audio input that can be selected in Zoom and other Core Audio applications.
7. Apply no lossy codec, automatic downmix, AGC, noise suppression or dynamic compression unless the user explicitly enables it.

This calls for **multichannel capture and routing**, even if the final mix has only two channels. For example, eight HX channels plus one microphone become a stereo bus. All of those channels cannot be sent to Zoom as separate tracks through a standard microphone path; an additional multichannel output for DAWs can be added later.

A regular **Aggregate Device** combines the channels of several devices into one device. On its own it does not produce the required stereo mix and does not replace a mixer. A Multi-Output Device solves a different problem: playback through several devices. [Apple: Aggregate Device](https://support.apple.com/en-us/102171).

## 3. HX Stomp: channels and sample rate

The HX Stomp 3.80 manual lists these sources **on the computer's input side**:

| USB channels | What the Mac receives |
|---|---|
| 1–2 | Processed Path A output |
| 3–4 | Processed Path B output |
| 5–6 | Dry main inputs L/MONO and RIGHT |
| 7–8 | Dry Return/Aux L/MONO and RIGHT |

The data model therefore needs **eight USB input channels**, not a fixed six. The opposite direction, computer → HX, has a different map; the interface must not mix the two directions. **48 kHz** is reasonable for the first prototype: the manual describes Mac operation without the extra Line 6 driver at that rate; other rates need the driver and a compatibility check with the specific macOS version. This is not a confirmation that every driver version works with the current system. [Line 6: manual 3.80, USB Audio section](https://line6.com/data/6/0a00051afdda673cccdb61c9c/application/pdf/HX%20Stomp%203.80%20Owner%27s%20Manual%20-%20English%20.pdf).

Starting preset: HX 1 → L, HX 2 → R, microphone → centre. Dry channels 5–8 stay off until explicitly added. Mixing the processed guitar with its own dry copy can change the tone and phase relationships. The meaning of the remaining pairs depends on the HX preset; a channel being present does not guarantee it carries a useful signal.

## 4. Existing solutions

### Comparison

| Solution | Openness | Stereo / channel selection | Virtual input | Fit and limitations |
|---|---|---|---|---|
| **Splitwave** | MIT, source published | Yes; per-channel routing | Own HAL driver | Closest ready-made candidate; latency and stability need measuring |
| **Ladiocast** | Free; open-source status not confirmed | Stereo input-channel selection; 4 input strips | Loopback Streamer in recent versions; an external cable also works | Strong option for this task; limited strip count and permission caveats |
| **BlackHole + a separate mixer** | BlackHole source is GPLv3 | The cable can be multichannel; selection and mixing are done by another app | Yes | Good MVP infrastructure; does not solve the task alone |
| **Ardour + BlackHole** | Ardour GPL-2.0-or-later | Full tracks, buses and routing matrix | Via BlackHole | Functionally suitable toolkit; a DAW is heavier than a small utility |
| **CamillaDSP + Aggregate + BlackHole** | MPL-2.0 or GPLv3; build composition matters | Multichannel matrix and DSP | Via BlackHole | Technically suitable, but needs configuration and separate components |
| **OBS + BlackHole** | OBS GPL-2.0-or-later | Stereo mixer; arbitrary hardware channels need extra checking/routing | Via BlackHole | Working setup for calls; Virtual Camera does not carry audio itself |
| **OpenConnct** | MIT | 2-channel virtual device, but sources are summed to mono | Own HAL driver | Does not preserve a stereo guitar |
| **SignalWeave** | Source public; no project-wide license found | Several hardware/virtual strips and buses | Own HAL driver | Alpha; full channel selection for an interface not confirmed |
| **MixedCaptureAudio / mca** | Source public; no project-wide license found | Stereo sum of system audio + one microphone | Own HAL driver | Useful architecture example, not a general multichannel mixer |
| **Background Music** | GPLv2 | Per-app volume and system-audio capture | Has a virtual device | Different main use case: no matrix of physical sources |
| **Soundflower** | MIT | Historically 2/64 ch | Kext | Main repository deprecated; no Apple Silicon support |
| **Loopback** | Proprietary, $99 | Arbitrary routing; up to 64 output channels | Yes | Fits functionally, but not on price or openness |

Sources and details per row follow. This compares architectures and stated capabilities; it is not a sound-quality ranking.

### Splitwave: first candidate for a practical test

MIT license, a graph of sources and outputs, gain/mute, separate connections per channel, configurable virtual devices. The latest stable release found is **v1.5.0 of 1 November 2026**, with DMGs for Apple Silicon and Intel. Per-channel routing arrived in 1.0 and is listed in the release changelog. [README](https://github.com/Horuse/Splitwave), [changelog](https://github.com/Horuse/Splitwave/blob/main/CHANGELOG.md), [release](https://github.com/Horuse/Splitwave/releases/tag/v1.5.0).

The main risk for a musician is latency. In open issue #63 a user reported a round trip above 200 ms with no effects. The author described ongoing improvements and an estimate of 58 ms in a different configuration; that is neither an independent measurement nor a guarantee for a release, and future improvements should not be attributed to the stable build. [Latency discussion](https://github.com/Horuse/Splitwave/issues/63).

The README states that the macOS build is not notarized and describes issues with the Screen Recording permission not persisting across updates. The virtual driver has to be installed separately for testing. These inconveniences do not change the functional fit, but leave room for a smoother product. [macOS instructions](https://github.com/Horuse/Splitwave#macos).

### Ladiocast: a free alternative with an important new mechanism

The current store listing describes 4 inputs, 4 outputs, levels and channel selection for multichannel devices. The new Loopback Streamer feature publishes a **Ladiocast Loopback** input without installing a driver, starting with macOS 14.2. [App Store](https://apps.apple.com/us/app/ladiocast/id411213048).

The official documentation lists significant limitations: the receiving application needs the System Audio Recording permission, and without it the result may be silence with no error. The device cannot be the system default input, although it can be selected inside applications; it disappears when Ladiocast quits normally. After a crash, a leftover aggregate may remain. [Loopback Streamer guide](https://ladiocast-docs.kawauso.com/guide/usage).

Four strips are not enough to represent all four HX stereo pairs and a separate microphone at once. For the typical "processed stereo guitar + voice" case the limit looks sufficient; reusing one device in several strips and the input's visibility in a specific Zoom version need checking. No public source code for the mixer was found: being free does not mean having a confirmed open license.

### BlackHole: a cable that is often mistaken for a mixer

BlackHole moves PCM between applications, supports multichannel and 32-bit float. It has no user-facing mixer for physical sources. For Zoom a **2-channel** output of a finished mix is convenient, while internal capture can stay 8/16-channel. The "zero additional latency" claim refers to the driver, not to the whole chain. [README and FAQ](https://github.com/ExistentialAudio/BlackHole).

The LICENSE marks the source as GPLv3, while official binaries/installers and branding are described separately. For an MVP it is therefore preferable for the user to install the official driver themselves; its installer or code should not be bundled into an MIT project. "Our app outputs to an installed BlackHole" and including someone else's code in the product are different kinds of integration. [LICENSE text](https://github.com/ExistentialAudio/BlackHole/blob/master/LICENSE).

### Ardour, CamillaDSP and OBS: building it from components

**Ardour** provides multichannel inputs, mono/stereo tracks, levels, buses and a routing grid. A possible setup: Aggregate of HX and microphone → Ardour tracks → stereo master → BlackHole → Zoom. It needs input monitoring and a correct port map. The source is free; full prebuilt binaries are distributed on a pay-the-developers model. [Ardour routing](https://manual.ardour.org/ardours-interface/audio-midi-mixer-strips/), [download](https://community.ardour.org/download).

**CamillaDSP** is especially interesting for its matrices, sample-rate conversion and clock-drift correction. It runs as capture → pipeline → playback; several physical inputs are conveniently presented as an Aggregate Device. It is a configurable DSP engine, not a simple macOS utility for calls. The current documentation offers MPL-2.0/GPLv3; individual backends have their own terms. [Description and licenses](https://github.com/HEnquist/camilladsp), [Core Audio backend](https://github.com/HEnquist/camilladsp/blob/master/backend_coreaudio.md).

**OBS + BlackHole** is an officially documented way to send a mix to a calling app through the monitoring device. For a physical multichannel interface, access to the needed channels must be checked separately: a regular OBS source is not a general HX matrix. Surround support or multiple recording tracks do not prove it. [OBS: Video Call Streaming Tutorial](https://obsproject.com/kb/video-call-streaming-tutorial/), [OBS license](https://github.com/obsproject/obs-studio/blob/master/COPYING).

### OpenConnct: a stereo device can carry mono

OpenConnct is genuinely open source and has its own virtual input. However, its README explicitly describes summing stereo microphones to mono and writing one sum identically to L and R. For a guitar with a stereo delay this loses the stereo image, despite "2 channels" in Audio MIDI Setup. A useful idea from the project is drift management for independent USB devices. [README, limitations and architecture](https://github.com/trsdn/OpenConnct).

### Other projects and false positives

**SignalWeave** is a Swift/C++ alpha with several inputs/outputs, a HAL driver and shared memory; the author openly describes it as unfinished, with no notarized release and incomplete recovery paths. The reviewed root has no project-wide LICENSE; THIRD_PARTY_NOTICES does not replace the project's own license. Treat it as public technical material, not as a confirmed freely licensed product. [Repository](https://github.com/CipherAtlas/SignalWeave).

**MixedCaptureAudio** separates the app, a Rust mixer and a shared-memory HAL reader; 48 kHz stereo Float32 is stated. The use case is system/app audio plus one microphone, not an arbitrary matrix of all channels. No project-wide license was found in the reviewed root. [Repository](https://github.com/billzter/mca).

**Soundboard** is Apache-2.0 and describes mic + system audio, monitoring, WAV and its own loopback. Its documents on shared memory and fader smoothing are useful; support for arbitrary channels of several physical devices is not established. At the time of the API check no published release was found, despite download instructions in the README. [Repository](https://github.com/BorisVanin/soundboard).

**Background Music** is a useful example of a virtual device and per-app control, but does not provide an HX + mic matrix. **Soundflower**'s main repository is deprecated and does not support Apple Silicon. [Background Music](https://github.com/kyleneideck/BackgroundMusic), [Soundflower](https://github.com/mattingalls/Soundflower).

**AudioMixer by m1koz** and **LitLink** have GitHub repositories, but their LICENSE/README explicitly call the applications proprietary. They illustrate why a GitHub URL alone is not enough to conclude something is open source. [AudioMixer LICENSE](https://github.com/m1koz/audio-mixer/blob/main/LICENSE), [LitLink LICENSE](https://github.com/linguaholic/litlink-app/blob/main/LICENSE).

For a commercial comparison, **Loopback** costs $99 and supports up to 64 channels and a manual channel map. **CASTER Free** should not be considered equivalent to the full version: the manual places adding hardware input tracks and several routings in CASTER Live. [Loopback: features](https://rogueamoeba.com/loopback/), [price](https://rogueamoeba.com/loopback/buy.php), [CASTER manual](https://www.gingeraudio.com/manuals/caster).

## 5. What "lossless" means here

Three properties need to be separated:

| Property | Achievable? |
|---|---|
| No MP3/AAC/Opus or other lossy codec inside the local path | Yes: linear PCM |
| L/R and selected channels are preserved, no hidden processing | Yes: explicit matrix and optional DSP |
| Every input sample stays bit-identical when levels change and signals are mixed | No: these operations change samples by definition |

32-bit float can exactly represent normalized 24-bit integer samples. But gain, summing and resampling can introduce rounding. So "no perceptual compression" is an honest general promise; "bit-perfect" is valid only for a verified single-source path at unity gain, without DSP/SRC and with matching formats. [BlackHole: bit depth](https://github.com/ExistentialAudio/BlackHole#what-bit-depth-does-blackhole-use-and-can-i-change-it).

The same nominal rate does not synchronize physical clocks. Two USB devices can both be set to 48 kHz and still drift by a small constant amount. They cannot be mixed indefinitely without correction, dropped/repeated samples, or shared hardware sync. Either clock sync is delegated to the system through an Aggregate Device, or adaptive SRC is used. SRC changes samples, but it is not a lossy audio codec. [Apple: synchronization settings](https://support.apple.com/guide/audio-midi-setup/set-aggregate-device-settings-ams094c7edb4/mac), [CamillaDSP: rate adjust](https://github.com/HEnquist/camilladsp#rate-adjust-what-problem-it-solves-and-how-it-works).

Clipping must be handled separately: the sum of several sources can exceed 0 dBFS. A float engine has internal headroom, but that does not remove the limits of the output path. Meters and a clip indicator are mandatory; a limiter is opt-in processing only. A dynamic compressor and codec compression are different things, and both can be absent from the path.

## 6. Zoom limitations

For High-fidelity music mode Zoom documents **48 kHz, 96 kbit/s mono or 192 kbit/s stereo**. That is not lossless. For comparison, stereo PCM at 48 kHz / 24 bit is 2,304 kbit/s before network overhead. Even a perfect local mixer does not control the codec at the next stage. [Zoom: professional audio](https://support.zoom.com/hc/en/article?id=zm_kb&sysparm_article=KB0059985).

For testing: enable Original sound for musicians, High-fidelity music mode and Stereo audio, and disable automatic volume adjustment where available. Check the active mode inside the call; use headphones when echo cancellation is off. Do not route the Zoom return back into the Send bus.

A separate Zoom article requires a **Pro, Business, Education or Enterprise** account and the desktop client for stereo microphone audio; mobile stereo is not supported. It also warns about mono in recordings. So a stereo virtual device does not guarantee stereo at the far end or in the recording: the plan, client and actual result must be checked separately. [Zoom: enabling stereo audio](https://support.zoom.com/hc/en/article?id=zm_kb&sysparm_article=KB0063292).

If the original must be preserved, record local PCM WAV/CAF in parallel and share the file separately. That preserves the original recording; it does not make Zoom a lossless transport.

## 7. Architecture of a custom application

### Engine and inputs

Proposed stack: **SwiftUI/AppKit for the UI, C++ for the real-time core and the HAL part**. Rust would also work for the core, but for a macOS-only start it adds FFI and toolchain overhead; the benefit depends on the team's experience. The choice of language by itself gives no real-time guarantees.

Hardware capture can use AUHAL (`kAudioUnitSubType_HALOutput`) or HAL `AudioDeviceCreateIOProcID` / `AudioDeviceStart`. The code must read stream configurations and formats, support interleaved and non-interleaved data, map channels and listen for device changes. The UI stores stable UIDs, not transient AudioObjectIDs or names. [Apple: AUHAL device input](https://developer.apple.com/library/archive/technotes/tn2091/), [IOProc](https://developer.apple.com/documentation/coreaudio/audiodeviceioproc), [AudioDeviceStart](https://developer.apple.com/documentation/coreaudio/audiodevicestart(_:_:)).

Internal format: planar Float32, 48 kHz for the first scenario. A channel is identified as `(device UID, stream, channel index)`, numbered from 1 in the UI. The matrix is `output[j] = sum(gain[i,j] * input[i])` — the standard formulation, not borrowed from any implementation.

For an MVP a private Aggregate Device of the HX, the microphone and optionally the output device could be used: pick one clock source and enable drift correction on the others. Combining input and output in one I/O aggregate is a hypothesis for a PoC; supported subdevice combinations and stable channel offsets need checking. The alternative is independent capture streams, bounded FIFOs and an adaptive SRC per independent clock domain.

### Three ways to publish the result

| Approach | Pros | Cost / limitations |
|---|---|---|
| **External BlackHole** | Fast PoC; a ready, visible Core Audio input | Separate install; synchronization with its output; cannot be presented as our own device |
| **Own AudioServerPlugIn** | Own name, a fixed stereo bus and future multichannel endpoints | Signing, installer, stream properties, timing, IPC, recovery and compatibility |
| **Public process tap + aggregate** | Output without a separate HAL driver; Ladiocast shows it can be a product feature | Extra permissions in the receiving app, default-input, lifecycle and compatibility limitations |

**HAL variant:** the app captures and mixes, writes PCM to a bounded shared-memory ring; a minimal driver publishes an input stream and reads the data. When the producer stops or crashes, the driver outputs silence and does not repeat old audio. UIDs and names are our own, separate from Loopback and BlackHole.

Apple publishes a sample virtual AudioServerPlugIn with stereo Float32. Apple recommends this path for virtual devices; **AudioDriverKit is for physical devices**. No kext is needed. libASPL shows how to remove HAL boilerplate; it is a possible separate dependency (MIT plus Apple notices) if libraries are allowed later. The current plan includes no third-party code. [Apple: virtual driver](https://developer.apple.com/documentation/coreaudio/creating-an-audio-server-driver-plug-in), [Apple: AudioDriverKit scope](https://developer.apple.com/documentation/audiodriverkit/creating-an-audio-device-driver), [libASPL](https://github.com/gavv/libASPL).

**Driverless variant:** experimentally, play only the final mix from a dedicated output process of our own, create a stereo process tap of it and put the tap into a public aggregate. Apple describes public/private taps and aggregate inputs, but a complete compatible product does not follow automatically. This is a hypothesis, **not a claim about how Ladiocast works internally**. To check: visibility in Zoom, permissions, audio leaking to the physical output, independent monitoring and cleanup after a crash. [Apple: taps](https://developer.apple.com/documentation/coreaudio/capturing-system-audio-with-core-audio-taps), [Ladiocast: limitations](https://ladiocast-docs.kawauso.com/guide/usage).

Process taps also suit future per-app audio capture. Successfully capturing system audio does not mean an arbitrary virtual microphone is ready: the output endpoint is a separate part of the architecture.

### Real-time and lifecycle

In the audio callback: no memory allocation, no waiting on mutexes, no logging or file I/O, no UI calls. Buffers are preallocated; bounded SPSC rings and atomic parameters sit at thread boundaries. Gain changes are smoothed, routes are updated consistently at block boundaries. Overruns and underruns are counted. Transfer and drop whole frames, never an arbitrary number of samples, or channels will shift.

For a small mixer, start with DSP in a single I/O callback. If auxiliary real-time threads appear, look at Audio Workgroups. Sleep/wake, USB hot-plug, rate/clock changes, coreaudiod restarts, a disappearing microphone and recovery by UID need explicit handling. [Apple: real-time performance](https://developer.apple.com/documentation/audiotoolbox/analyzing-audio-performance-with-instruments), [Audio Workgroups](https://developer.apple.com/documentation/audiotoolbox/adding-parallel-real-time-threads-to-audio-workgroups).

## 8. Approaches worth studying

No code or interface from these projects is copied into this one. The research produces a list of techniques and requirements that can be implemented independently from public documentation.

| Source | What to study | How to use the result |
|---|---|---|
| Splitwave | Per-channel graph, separate virtual-device backend, resampling policy | Our own routing model; do not assume a device is always stereo |
| BlackHole | HAL stream properties, virtual clock, Float32 format | Understand the virtual-cable contract; do not carry over sources or branding |
| CamillaDSP | Separation of fixed SRC and adaptive rate adjustment | A separate policy per independent clock domain |
| OpenConnct | FIFO-fill correction and drift diagnostics | Keep synchronization while avoiding its mono policy |
| mca / Soundboard | App/engine/driver separation, shared ring, silence on failure, gain smoothing | Design a small, bounded PCM protocol independently |
| libASPL / Apple sample | HAL object/property model and callbacks | Base the driver spec on official APIs |
| Ladiocast | Driverless loopback as a user-facing feature | A separate public-tap PoC; the app's implementation is not known |

Public code without a license is not assumed to be open source. Protocols, matrices, FIFOs and standard APIs can be described in our own words; specific texts, assets, interfaces and implementations are not carried over. Licenses of external dependencies are recorded when exact versions are chosen, before they enter the build.

For reproducibility: Splitwave `main` was reviewed at commit `e8b228deb88af24d5e655f3d7cd8c6ee1eb50786`, with README/changelog/selected backend files of tag v1.5.0 checked separately. SignalWeave was reviewed at `70cd611d2e6b1b18d8172e16a6f428680efa19fb`. No code from these projects is included here. Current `main` behaviour should not be assumed for stable releases.

## 9. Complexity and effort

Estimates for one developer experienced in native macOS and real-time audio, with an HX and a test microphone available. Not a commercial quote or a deadline. Initial scope: hardware inputs, channel matrix, levels, stereo send and monitoring; no plug-ins, network transport or full per-app capture.

| Stage | Estimate | Outcome |
|---|---|---|
| Testing Splitwave / Ladiocast | 0.5–2 working days | Measurements on the target setup; a decision on whether to build |
| PoC: mic + HX → stereo PCM → external BlackHole | 3–10 working days | Channels, synchronization and the path verified without a lossy codec |
| Public tap → visible input investigation | Another 3–10 working days | Go/no-go for the driverless option |
| User MVP with an external virtual device | About 4–8 weeks total | UI, routing, mute/gain, presets, monitoring, basic reconnect |
| Own HAL endpoint and convenient distribution | About 3–6 months total | A standalone product with installer, recovery and compatibility tests |
| Breadth and maturity on par with Loopback | 6–12 months and ongoing maintenance | More apps/devices/OS versions, complex graphs, updates, user support |

For a first encounter with Core Audio the timeline grows substantially. The summing arithmetic is simple; most of the time goes to clocking, latency, device errors, privacy permissions and packaging.

**Cost:** an open-source product can be free for users. Signed and notarized macOS releases usually require the Apple Developer Program — currently **$99 per year** — plus possible test hardware and maintenance. That is a publisher cost, not a per-user one. [Apple: membership](https://developer.apple.com/help/account/membership/program-enrollment), [notarization](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution/).

## 10. Proposed MVP and acceptance criteria

Initial UI: a device list, mono/stereo strips with explicit channel selection, linked gain for pairs, mute, L/R peak meters, clip indicator, Send and Monitor. Music inputs are unprocessed by default; the microphone is explicitly placed in the centre. The matrix must allow arbitrary pairs, not only 1–2, 3–4.

Output: **one stereo virtual input** compatible with Zoom, and a separate monitor path. The internal engine supports at least eight HX channels plus a microphone. An extra multichannel virtual output for DAWs can come later. MVP rate is 48 kHz; buffers of 128/256 frames are candidates for measurement, not latency guarantees: 128 frames at 48 kHz is 2.67 ms for one block only.

| Check | What must be shown |
|---|---|
| L-only / R-only test | The left signal never appears in the right channel and vice versa |
| Every HX input channel in turn | No pair is missing, swapped or captured silently |
| Mono mic + stereo guitar | Voice in the centre, music L/R stay distinct |
| Unity passthrough | For a predefined common format, without SRC/DSP, samples match after latency compensation |
| Gain/mix math | Result matches a computed reference within the agreed float precision |
| 1–2 hours with two devices | No growing latency, no regular silent drops/repeats, no FIFO overflow |
| Digital loop / impulse measurement | Actual latency and jitter are measured; an internal badge is not the only source |
| USB disconnect, sleep/wake, rate change | Predictable silence/recovery, settings are kept |
| Producer quits / coreaudiod restart | The virtual input does not repeat old audio; the app reconnects |
| Zoom with another participant | Actual stereo delivery and account settings are verified; a local meter does not prove it |
| Mix-minus | The remote party's voice does not get back into Send |

The target for our own wired monitor chain is about 10 ms of added latency or less, if hardware and configuration allow. This target still needs measuring and excludes Zoom's network latency. When the guitar is monitored in hardware through the HX, the send latency matters less, but hardware and software monitoring must not be blindly combined.

The next decision after this research: run a short practical test of Splitwave. If it covers the task with acceptable latency, building our own becomes a product and convenience choice. Otherwise, start a bounded independent PoC and choose the virtual-output method based on measurements.
