# macOS Audio Mixer

An open-source mixer for macOS (in design): several physical audio sources → channel selection and mixing → a virtual audio input for Zoom, OBS, DAWs and any other app.

**Status: early development.** The virtual-device driver works (stage 1), and a command-line engine mixes one input device into it (stage 2). Mixing several devices, monitoring and the app itself are still to come. See the [design](docs/design.md) and the [roadmap](docs/roadmap.md).

## Why

The main use case is mixing a voice from a separate microphone with stereo audio from a USB-connected multichannel device such as a Line 6 HX Stomp, while keeping full control over which input channels are used and at what level.

Planned features:

- Capture several physical devices at once, all of their channels.
- Mono strips from any channel and stereo strips from any pair of channels.
- Levels, pan, mute, routing and separate monitoring.
- Stereo preserved end to end; uncompressed PCM in the local path.
- Devices with different sample rates and independent clocks working together.
- A built-in virtual input that apps can select — no BlackHole or other third-party drivers, and no need to disable SIP.

## Documents

- [Research](docs/research.md) (checked 15 November 2026): existing solutions and their limits, system APIs, architecture options, effort estimates, acceptance criteria.
- [Design](docs/design.md): a standalone app with its own virtual device installed without SIP changes, multichannel capture, clock domains and sample-rate handling, lessons from OpenConnct.
- [Roadmap](docs/roadmap.md): stages 0–2 — repository skeleton, the loopback driver that publishes the virtual input, and the single-device engine — with what was built and measured.

Key findings so far:

- Splitwave is the closest ready-made open-source candidate; its latency on the target hardware is worth measuring.
- A virtual device can be shipped as a user-space AudioServerPlugIn: one administrator password at install, no SIP or Reduced Security — the same approach Loopback uses today.
- An uncompressed local path is realistic, but Zoom itself encodes transmitted audio lossily.
- The hard parts are device synchronization, latency and recovery after disconnects — not the mixing arithmetic.

All code in this repository is original. Other projects are studied for ideas only; their code, texts and interfaces are not copied.

## Building

Requires macOS 14+ and Xcode 26 command-line tools.

```bash
make               # build the driver, the engine and the tools into build/
make test          # driver against a fake Core Audio host + engine tests; no install, no hardware
```

Installing the development driver needs an administrator password and briefly restarts Core Audio. Running it again later updates the installed driver in place.

```bash
make install-driver     # ad-hoc sign, copy to /Library/Audio/Plug-Ins/HAL, restart coreaudiod
make test-e2e           # route test audio through the installed driver and check every channel
make uninstall-driver
```

With the driver installed, `build/mixer` mixes one input device into the virtual input "Audio Mixer Out", which any app can then select as its microphone:

```bash
build/mixer devices                                        # what is connected
build/mixer run --input "HX Stomp" --strip stereo:1/2      # a stereo pair, left and right kept apart
build/mixer run --input "MacBook" --strip mono:1:gain=-6   # a mono source in the centre, 6 dB down
```

A strip is `mono:CH` or `stereo:L/R` with optional `:gain=DB`, `:pan=P` (−1 left … 1 right) and `:mute`; any channels of the device can be used, and `--strip` can be repeated. The input device has to run at 48 kHz for now, and because its clock and the virtual device's drift apart there is a short gap or skip from time to time (about every 20 minutes with a MacBook's built-in microphone). The resampler in stage 3 removes both limits.

## License

[MIT](LICENSE).
