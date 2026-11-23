# macOS Audio Mixer

An open-source mixer for macOS (in design): several physical audio sources → channel selection and mixing → a virtual audio input for Zoom, OBS, DAWs and any other app.

**Status: early development.** The virtual-device driver works as a loopback (stage 1); there is no mixer or app yet. See the [design](docs/design.md) and the [roadmap](docs/roadmap.md).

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
- [Roadmap](docs/roadmap.md): stages 0–1 — repository skeleton and a loopback driver that publishes the virtual input.

Key findings so far:

- Splitwave is the closest ready-made open-source candidate; its latency on the target hardware is worth measuring.
- A virtual device can be shipped as a user-space AudioServerPlugIn: one administrator password at install, no SIP or Reduced Security — the same approach Loopback uses today.
- An uncompressed local path is realistic, but Zoom itself encodes transmitted audio lossily.
- The hard parts are device synchronization, latency and recovery after disconnects — not the mixing arithmetic.

All code in this repository is original. Other projects are studied for ideas only; their code, texts and interfaces are not copied.

## Building

Requires macOS 14+ and Xcode 26 command-line tools.

```bash
make driver        # build/AudioMixer.driver (universal)
make test-driver   # run the driver against a fake Core Audio host, no install needed
make probe         # build/probe: end-to-end loop test of the installed driver
```

Installing the development driver needs an administrator password and briefly restarts Core Audio:

```bash
make install-driver     # ad-hoc sign, copy to /Library/Audio/Plug-Ins/HAL, restart coreaudiod
build/probe 10          # play into the hidden sink, record "Audio Mixer Out", compare bit by bit
make uninstall-driver
```

## License

[MIT](LICENSE).
