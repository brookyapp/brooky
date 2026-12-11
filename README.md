# macOS Audio Mixer

An open-source mixer for macOS (in design): several physical audio sources → channel selection and mixing → a virtual audio input for Zoom, OBS, DAWs and any other app.

**Status: early development.** The virtual-device driver works (stage 1), and a command-line engine mixes several input devices into it, each on its own clock and at its own sample rate, with a separate monitor mix on headphones or speakers (stages 2–4). The app itself is still to come. See the [design](docs/design.md) and the [roadmap](docs/roadmap.md).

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
- [Roadmap](docs/roadmap.md): stages 0–4 — repository skeleton, the loopback driver that publishes the virtual input, the engine, mixing several devices on their own clocks, and monitoring — with what was built and measured.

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
make test-e2e           # route test audio through the installed driver: every channel, the resampler, the monitor bus
make uninstall-driver
```

With the driver installed, `build/mixer` mixes input devices into the virtual input "Audio Mixer Out", which any app can then select as its microphone:

```bash
build/mixer devices                                        # what is connected
build/mixer run --input "HX Stomp" --strip stereo:1/2      # a stereo pair, left and right kept apart
build/mixer run --input "HX Stomp" --strip stereo:1/2 --input "MacBook" --strip mono:1:gain=-6
```

The last line is the main use case: a stereo guitar from an interface plus a separate microphone in the centre, 6 dB down.

- `--input` takes a device's UID or part of its name and can be repeated. Each device keeps its own sample rate — a 44.1 kHz microphone, a 16 kHz headset and a 96 kHz interface mix together — and none of them is reconfigured.
- A strip is `mono:CH` or `stereo:L/R` with optional `:gain=DB`, `:pan=P` (−1 left … 1 right) and `:mute`. It takes its channels from the `--input` before it; any channels can be used, and `--strip` can be repeated.
- `:send=DB` and `:mon=DB` set a strip's level separately in what apps record and in the monitor mix; `:send=off` and `:mon=off` keep it out of one of them.
- Every device runs on its own clock. The engine follows each one by resampling it by a few parts per million, so nothing is dropped or repeated however long it runs. The status lines show, per device, how far it is from its intended cushion and the clock difference the engine has measured.

To hear the mix, add `--monitor` with an output device:

```bash
build/mixer run --input "HX Stomp" --strip stereo:1/2 --input "MacBook" --strip mono:1:gain=-6:mon=off --monitor "HX Stomp"
build/mixer loop --input "MacBook" --monitor "Speakers"    # measure the delay from microphone to speakers
```

- The monitor mix is separate from what apps record: here the guitar is in both, the voice only in the call.
- An input that is the monitor device itself — a guitar and headphones on the same interface — is heard with no delay added by the mixer; `--buffer 64` shortens what the system itself adds. Other inputs reach the monitor about 14 ms later at the default buffer.
- A microphone that can hear the monitor speakers will feed back unless its strip has `:mon=off`.
- `loop` plays six short chirps on the monitor device and times how long they take to come back in through the input. It needs a way back: speakers to a microphone, or a cable from an output to an input.

`make test-engine-long` adds a simulated two-hour run to the engine tests.

## License

[MIT](LICENSE).
