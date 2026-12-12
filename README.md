<div align="center">
  <img src="App/Icon/AppIcon-1024.png" width="96" height="96" alt="Brooky app icon" />
  <h1>Brooky</h1>
  <p><strong>A free, native macOS audio mixer for calls.</strong></p>
  <p>
    Mix your microphone, any channels from multichannel audio interfaces, individual apps, and system audio into one
    uncompressed 48 kHz stereo virtual microphone for Zoom, Teams, Google Meet, OBS, Discord, and browser calls — with a separate mix for your headphones.
  </p>
  <p>
    <a href="https://brookyapp.github.io">Website</a> ·
    <a href="#install">Install</a> ·
    <a href="#features">Features</a> ·
    <a href="#faq">FAQ</a> ·
    <a href="#building-from-source">Build from Source</a>
  </p>
  <p>
    <img src="https://img.shields.io/badge/macOS-14.0%2B-black?logo=apple" alt="macOS 14.0+" />
    <img src="https://img.shields.io/badge/Arch-Apple%20Silicon%20%26%20Intel-blue" alt="Apple Silicon and Intel" />
    <img src="https://img.shields.io/badge/License-GPLv3-green.svg" alt="License: GPLv3" />
  </p>
</div>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="Distribution/site/src/assets/shots/main-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="Distribution/site/src/assets/shots/main-light.png" />
    <img src="Distribution/site/src/assets/shots/main-light.png" alt="Brooky main mixer window" width="760" />
  </picture>
</p>

---

## How it works

1. **Add your inputs.** A microphone, any mono channel or stereo pair from an audio interface, a specific app (like a browser or music player), or everything your Mac plays.
2. **Set two mixes.** One goes to the call (**Brooky Out**), and a separate one goes to your headphones (**Ears**). Each strip has its own level in both.
3. **Pick `Brooky Out`.** Select it as your microphone in Zoom, Microsoft Teams, Google Meet, OBS, Discord, or any app that lets you choose a microphone. Mixing starts automatically when a call listens.

**No BlackHole, no Audio MIDI Setup aggregate devices, and no changes to macOS security (SIP).** Brooky ships with its own lightweight user-space audio driver and installs it in one click.

---

## Install

Requires **macOS 14 Sonoma or later** (Apple silicon and Intel). Capturing individual apps or system audio requires **macOS 14.2+**.

### Homebrew (recommended)

```bash
brew install --cask brookyapp/tap/brooky
```

### Terminal

Downloads Brooky, verifies it, and installs it into `/Applications`:

```bash
curl -fsSL https://brookyapp.github.io/install.sh | bash
```

### Direct download (DMG)

1. Download the latest DMG from [brookyapp.github.io](https://brookyapp.github.io/#install) or [Releases](https://github.com/brookyapp/brooky/releases).
2. Drag **Brooky** into `/Applications`.
3. On first launch, macOS will block the app because early builds are not notarized by Apple yet. Open **System Settings › Privacy & Security** and click **Open Anyway** *(Homebrew and Terminal installs skip this step)*.
4. Let Brooky install its virtual audio device — it asks for your administrator password once.

---

## Features

- **Two independent mixes** — Send one balance to the call (**Call**) and monitor a completely different balance in your headphones (**Ears**), e.g., hear your guitar and backing track without hearing your own mic latency.
- **Any channel count → uncompressed stereo output** — Works with multichannel USB audio interfaces of any channel count (not just inputs 1–2). Pull any mono channel or stereo pair with pan/balance, fader, mute, and live level meters, mixed end-to-end into an uncompressed 48 kHz stereo PCM signal on `Brooky Out`.
- **Apps & system audio as inputs** *(macOS 14.2+)* — Mix in a single app (YouTube in a browser, DAW, media player) or all Mac audio. When capturing the whole Mac, Brooky and call apps are automatically excluded to prevent echo.
- **Starts with the call** — Mixing starts automatically as soon as an app listens to `Brooky Out`, and stops a few seconds after the call ends.
- **Menu bar mixer** — Close the main window and keep mixing; adjust Call/Ears levels or mute any strip directly from the menu bar.
- **Different devices & sample rates together** — Combine a USB audio interface and the built-in Mac microphone even when they run on different clocks and sample rates (e.g. 44.1 kHz, 48 kHz, 96 kHz). Continuous clock-drift resampling keeps them in sync without clicks or dropouts.
- **Unplugging is fine** — If a device is unplugged mid-call, it falls silent while the rest of the mix keeps playing, and smoothly fades back in when reconnected.
- **Built-in virtual audio device** — No BlackHole or third-party drivers needed, and no System Integrity Protection (SIP) changes.
- **Remembers your setup** — Inputs, strips, levels, and headphone routing are saved automatically. Supports **Open at Login** and automatic updates.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="Distribution/site/src/assets/shots/mixes-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="Distribution/site/src/assets/shots/mixes-light.png" />
    <img src="Distribution/site/src/assets/shots/mixes-light.png" alt="Separate Call and Ears headphone mix" width="480" />
  </picture>
  &nbsp;
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="Distribution/site/src/assets/shots/menubar-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="Distribution/site/src/assets/shots/menubar-light.png" />
    <img src="Distribution/site/src/assets/shots/menubar-light.png" alt="Brooky menu bar mixer" width="260" />
  </picture>
</p>

---

## FAQ

<details>
<summary><strong>Which apps work with Brooky?</strong></summary>

Any app that lets you choose a microphone: Zoom, Microsoft Teams, Google Meet, Discord, OBS, browser calls, recording and streaming apps. Just pick **Brooky Out** as your microphone.
</details>

<details>
<summary><strong>Can I send a guitar or keyboard from an audio interface in stereo along with my voice?</strong></summary>

Yes. Create a stereo strip from any pair of channels on your interface, and a mono strip for your voice from another channel or your laptop microphone. The call receives them mixed together in stereo, while you hear your own headphone balance.
</details>

<details>
<summary><strong>Can it add the sound of one app, like YouTube or a music player?</strong></summary>

Yes, on macOS 14.2 or later. Add the app (or the whole Mac) as an input. macOS asks once to allow System Audio Recording. The app continues playing on its normal output as well.
</details>

<details>
<summary><strong>Do I need BlackHole, Loopback, or to turn off System Integrity Protection (SIP)?</strong></summary>

No. Brooky installs its own user-space `AudioServerPlugIn` virtual device. It asks for your administrator password once and briefly restarts Core Audio. Nothing else changes in macOS.
</details>

<details>
<summary><strong>Why does macOS warn the first time I open the downloaded DMG?</strong></summary>

Early releases are not notarized by Apple yet. Open **System Settings › Privacy & Security** and click **Open Anyway**, or install via Homebrew or the Terminal script, which skip this step.
</details>

---

## Building from Source

Requires **macOS 14+** and **Xcode command-line tools**.

```bash
make               # build the driver, engine, CLI tools, and Brooky.app into build/
make test          # run driver tests (fake Core Audio host) + engine tests; no install or hardware needed
make run-app       # build and launch build/Brooky.app
make dmg           # package build/Brooky-VERSION.dmg with the embedded driver
```

The first `make app` downloads [Sparkle](https://sparkle-project.org) into `build/` and verifies its digest.

### Developing in Xcode

Open `App/Brooky.xcodeproj` to edit SwiftUI views with live previews or run under the debugger. Both Xcode and `make app` build the same sources and read metadata from `App/Brooky.xcconfig`.

For driver-only development without the app:

```bash
make install-driver     # sign, copy to /Library/Audio/Plug-Ins/HAL, restart coreaudiod
make test-e2e           # route test audio through the installed driver (channels, resampler, monitor bus)
make uninstall-driver
```

### Command-line engine

With the driver installed, `build/mixer` lets you run the mixing engine directly from the terminal:

```bash
build/mixer devices
build/mixer run --input "HX Stomp" --strip stereo:1/2 --input "MacBook" --strip mono:1:gain=-6:mon=off --monitor "HX Stomp"
```

### Architecture & Documentation

- [Design](docs/design.md) — virtual device architecture, multichannel capture, clock-drift resampling, and monitoring
- [Roadmap](docs/roadmap.md) — implementation stages and measurements
- [Research](docs/research.md) — system APIs, existing tools, and technical trade-offs

---

## License

Brooky is free software created by [@joeyave](https://github.com/joeyave) and licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE) for details.
