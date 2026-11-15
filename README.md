# macOS Audio Mixer

An open-source mixer for macOS (in research): several physical audio sources → channel selection and mixing → a virtual audio input for Zoom and other apps.

**Status: research.** There is no application code yet. The architecture, the way the virtual device is published and the license are not chosen yet.

## Why

The main use case is mixing a voice from a separate microphone with stereo audio from a USB-connected multichannel device such as a Line 6 HX Stomp, while keeping full control over which input channels are used and at what level.

Planned features:

- Capture several physical devices at once.
- Select individual channels and arbitrary stereo pairs.
- Levels, mute, routing and separate monitoring.
- Stereo preserved; uncompressed PCM in the local path.
- A virtual input that can be selected in calling and recording apps.

## Research

[Full research](docs/research.md), checked 15 November 2026: existing solutions and their limits, system APIs, architecture options, effort estimates and acceptance criteria.

Key findings:

- Splitwave is the closest ready-made open-source candidate; its latency on the target hardware is worth measuring.
- Ladiocast is a free alternative with stereo channel selection and a loopback feature; its open-source status is not confirmed.
- An uncompressed local path is realistic, but Zoom itself encodes transmitted audio lossily.
- The hardest parts of a custom implementation are device synchronization, latency, the virtual output and recovery after disconnects.

The research is based on documentation and selected source code. No hardware tests have been run yet. No third-party code or interfaces are included in this repository.
