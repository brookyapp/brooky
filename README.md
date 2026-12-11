# Brooky

An open-source audio mixer for macOS: several physical audio sources → channel selection and mixing → a virtual audio input for Zoom, OBS, DAWs and any other app.

**Status: early development.** The virtual-device driver works (stage 1), and an engine mixes several input devices into it, each on its own clock and at its own sample rate, with a separate monitor mix on headphones or speakers (stages 2–4). The Brooky app drives the engine from a console window or a mixer in the menu bar, in light and dark: add devices, build strips, set levels with faders and knobs while listening, watch the meters (stage 5). The app installs its driver, keeps mixing when a device is unplugged and picks it up when it is back, and updates itself. Install it from [brookyapp.github.io](https://brookyapp.github.io), with `curl -fsSL https://brookyapp.github.io/install.sh | bash`, or with `brew install --cask brookyapp/tap/brooky`. Presets are still to come. See the [design](docs/design.md) and the [roadmap](docs/roadmap.md).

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
- [Roadmap](docs/roadmap.md): stages 0–5 — repository skeleton, the loopback driver that publishes the virtual input, the engine, mixing several devices on their own clocks, monitoring, and the first part of the app — with what was built and measured.

Key findings so far:

- Splitwave is the closest ready-made open-source candidate; its latency on the target hardware is worth measuring.
- A virtual device can be shipped as a user-space AudioServerPlugIn: one administrator password at install, no SIP or Reduced Security — the same approach Loopback uses today.
- An uncompressed local path is realistic, but Zoom itself encodes transmitted audio lossily.
- The hard parts are device synchronization, latency and recovery after disconnects — not the mixing arithmetic.

All code in this repository is original. Other projects are studied for ideas only; their code, texts and interfaces are not copied.

## Building

Requires macOS 14+ and Xcode 26 command-line tools.

```bash
make               # build the driver, the engine, the tools and the app into build/
make test          # driver against a fake Core Audio host + engine tests; no install, no hardware
make dmg           # build/Brooky-VERSION.dmg: the app with the driver inside, to drag into Applications
```

The first `make app` downloads [Sparkle](https://sparkle-project.org) 2.10.1 from its GitHub release into `build/` and checks it against GitHub's digest. Sparkle updates the app.

Releasing, for the maintainer:

```bash
make signing-cert  # once per Mac: the certificate builds are signed with, in a keychain of its own
make update-key    # once: the key that signs updates goes into the login keychain, its public half into App/Brooky.xcconfig
make release       # build/release: Brooky-VERSION.zip (the update), the dmg (a first install) and appcast.xml
make publish       # the site, the Homebrew tap and the downloads on GitHub, and a private release vVERSION as the archive
```

Raise `MARKETING_VERSION` and `CURRENT_PROJECT_VERSION` in `App/Brooky.xcconfig` before each release, and write `docs/releases/VERSION.md`, which the app also shows when it offers the update. What users get is public, in the GitHub organization [brookyapp](https://github.com/brookyapp); this repository stays private. `Distribution/` holds both public repositories as templates that `make dist` fills in: `brookyapp.github.io` (the page, an Astro project described in [its README](Distribution/site/README.md) that needs npm, plus `install.sh`, and `appcast.xml`, where the app looks for updates) and `homebrew-tap` (the cask; its releases hold each version's zip and dmg). `make publish` needs `gh`, logged in with access to the organization.

Builds are signed with the certificate from `make signing-cert`, the same in every build, so macOS keeps Brooky's microphone and System Audio Recording permissions across updates. Keep a copy of it (`scripts/make-signing-cert.sh --export FILE`) and of the update key: with a new certificate every user is asked for the permissions again, and without the key there are no more updates. Without the certificate, builds are signed ad hoc.

The app is not signed with a Developer ID or notarized yet, so a dmg downloaded in a browser opens only after System Settings › Privacy & Security › Open Anyway (or right-click › Open on macOS 14). `install.sh` and the cask skip that: what curl downloads is not quarantined, and the cask removes the quarantine after checking the download's sha256.

The app installs the driver itself (below). Without the app, installing the development driver needs an administrator password and briefly restarts Core Audio. Running it again later updates the installed driver in place.

```bash
make install-driver     # sign, copy to /Library/Audio/Plug-Ins/HAL, restart coreaudiod
make test-e2e           # route test audio through the installed driver: every channel, the resampler, the monitor bus
make uninstall-driver
```

## The app

Open the app, or drag it from the DMG into Applications:

```bash
make run-app            # builds build/Brooky.app and opens it
```

The driver ships inside the app. When it is not installed, the window and the menu bar mixer offer **Install…**: one administrator password, and all sound on the Mac stops for about a second while Core Audio restarts. When the app brings a newer driver than the one installed, it offers **Update Now…** or **Later**; mixing works with the older one meanwhile. The Brooky menu has Install (or Reinstall) and Remove Audio Device, and **Open at Login**, which is also in the menu bar mixer.

Add inputs with **+**: an input device, an app (a music player, a browser) or the whole Mac's sound, then press Start. An app's sound needs macOS 14.2 or later, and macOS asks once to allow System Audio Recording; the app is still heard as before. The whole Mac leaves out Brooky and call apps such as Zoom.

Mixing starts by itself when an app (Zoom, OBS, …) starts using "Brooky Out" as its microphone, and stops a few seconds after it stops, so the microphone indicator is on only during the call. **Start** mixes right away, for setting levels without a call; Stop keeps it off until the app next starts listening. Each device gets a group of strips side by side, like a mixing desk: which channels (mono or stereo), pan (or balance for a stereo strip), mute, and a fader with its meter. Everything goes into **Call**, the mix apps record from "Brooky Out". Turn on **Headphone mix** for a second mix, **Ears**, played on headphones or speakers of your choice; each strip then gets a knob for each mix. Both mixes have their own fader. Changes take effect while mixing, without clicks. Adding or removing a device, or turning the headphone mix on or off, restarts mixing for a moment.

Closing the window keeps mixing: the menu bar icon has a small mixer with the same strips, Start/Stop, and the way back to the window. View › Appearance picks light, dark or the Mac's own.

- The first Start with a device in the mix asks for microphone access; without it macOS gives the app only silence.
- The built-in microphone starts out of the monitor mix, so that it does not feed back through the built-in speakers.
- A banner says when the driver is missing or older than the app.
- A device that is unplugged while mixing falls silent and the rest goes on; when it is back it joins again by itself, fading in. A device missing at Start joins when it turns up. If it comes back at another sample rate, mixing restarts with a moment of silence.
- Brooky › Check for Updates… looks for a newer version; from the second launch on Sparkle offers to look by itself. Builds without the update key (and the Xcode build) have no updater.
- The setup is saved as you change it and restored at the next launch: the inputs and their strips, the mixes' levels, the headphone output, and whether it was mixing. Opened at login, Brooky stays in the menu bar and starts mixing again if it was, unless that would ask for a permission.

For development, `open build/Brooky.app --args -ShowTestDevices YES` also offers a test tone as an input and the driver's hidden sink as a silent monitor, so the app can be tried without making a sound.

### Working on the app in Xcode

`App/Brooky.xcodeproj` is the same app as an Xcode project: open it to edit the SwiftUI views with live previews and to run the app under the debugger. It builds the same files as `make app`, and both read the app's name, bundle ID and version from `App/Brooky.xcconfig`. The previews use made-up devices and levels, so they need no driver and make no sound. `make xcode` builds the project from the command line. The Xcode build has no driver inside, so its Install buttons are replaced by a note to run `make install-driver`. The Debug app takes `-PreviewData YES` to open on that made-up mix, with `-PreviewEars NO` (no headphone mix), `-PreviewMenuBar YES` (the menu bar mixer in the window), `-PreviewPicker YES` (the input picker) and `-Appearance light` or `dark`.

## The command-line engine

With the driver installed, `build/mixer` mixes input devices into the virtual input "Brooky Out", which any app can then select as its microphone:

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
