// ContentView.swift — the main window, laid out like a mixing desk: the
// inputs' strips side by side, grouped by device, and the mixes on the right.

import SwiftUI

struct ContentView: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        VStack(spacing: 0) {
            Banners()
            HStack(spacing: 0) {
                Console()
                MixesPanel()
            }
        }
        .background(Palette.window)
        .foregroundStyle(Palette.text)
        .navigationTitle("Brooky")
        .toolbarBackground(Palette.panel, for: .windowToolbar)
        .toolbar {
            ToolbarItem(placement: .principal) {
                StatusPill()
            }
            ToolbarItemGroup(placement: .primaryAction) {
                AddInputMenu {
                    Label("Add Input", systemImage: "plus")
                }
                .help("Add an input device to the mix")
                StartStopButton()
            }
        }
    }
}

/// Mixing or not, at what rate, and whether any sound was lost.
struct StatusPill: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        HStack(spacing: 8) {
            Circle()
                .fill(color)
                .frame(width: 8, height: 8)
                .shadow(color: model.running ? color : .clear, radius: 4)
            Text(text)
                .font(.system(size: 12).monospacedDigit())
                .foregroundStyle(Palette.secondary)
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 5)
        .background(Palette.groove.opacity(0.6), in: Capsule())
        .overlay(Capsule().strokeBorder(Palette.line))
        .help(help)
    }

    private var color: Color {
        if !model.running { return Palette.tertiary }
        return model.dropouts > 0 ? Palette.meterMid : Palette.running
    }

    private var text: String {
        if model.starting { return "Starting…" }
        guard model.running else { return "Stopped" }
        var parts = ["Mixing"]
        if let bus = model.sendBus {
            parts.append(String(format: "%g kHz", bus.rate / 1000))
            parts.append("buffer \(bus.bufferFrames)")
        }
        let lost = model.dropouts
        parts.append(lost == 0 ? "no dropouts" : "\(lost) dropout\(lost == 1 ? "" : "s")")
        return parts.joined(separator: "  ·  ")
    }

    private var help: String {
        guard model.running else { return "Press Start to begin mixing into “\(Engine.virtualInputName)”" }
        return "Mixing into “\(Engine.virtualInputName)”. A dropout is a moment of sound lost or repeated "
            + "while an input kept up with the mix."
    }
}

struct StartStopButton: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        if model.running {
            Button {
                model.stop()
            } label: {
                Label("Stop", systemImage: "stop.fill")
            }
            .help("Stop mixing")
        } else {
            Button {
                Task { await model.start() }
            } label: {
                Label("Start", systemImage: "play.fill")
            }
            .disabled(!model.canStart)
            .help("Start mixing into “\(Engine.virtualInputName)”")
        }
    }
}

/// A menu of the input devices not yet in the mix.
struct AddInputMenu<Label: View>: View {
    @Environment(MixerModel.self) private var model
    @ViewBuilder var label: Label

    var body: some View {
        let free = model.inputDevices.filter { device in !model.inputs.contains { $0.uid == device.uid } }
        Menu {
            Section("Input Devices") {
                ForEach(free) { device in
                    Button("\(device.name)  ·  \(device.inputChannels) ch") { model.add(device) }
                }
                if free.isEmpty {
                    Text(model.inputDevices.isEmpty ? "No input devices" : "Every input device is in the mix")
                }
            }
        } label: {
            label
        }
    }
}

// MARK: The strips

struct Console: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        @Bindable var model = model
        if model.inputs.isEmpty {
            EmptyConsole()
        } else {
            GeometryReader { geometry in
                ScrollView(.horizontal) {
                    HStack(alignment: .top, spacing: 14) {
                        ForEach($model.inputs) { $input in
                            InputGroup(input: $input, firstTag: firstTag(of: input))
                        }
                        AddColumn()
                    }
                    .padding(16)
                    .frame(minWidth: geometry.size.width, minHeight: geometry.size.height,
                           maxHeight: geometry.size.height, alignment: .topLeading)
                }
            }
        }
    }

    /// Strips are coloured in order across all inputs.
    private func firstTag(of input: InputSettings) -> Int {
        model.inputs.prefix { $0.uid != input.uid }.reduce(0) { $0 + $1.strips.count }
    }
}

/// The dashed place at the end of the strips for adding another input.
struct AddColumn: View {
    var body: some View {
        AddInputMenu {
            VStack(spacing: 6) {
                Image(systemName: "plus").font(.system(size: 22, weight: .light))
                Text("Add a device").font(.system(size: 12))
            }
            .foregroundStyle(Palette.tertiary)
            .frame(width: 120)
            .frame(maxHeight: .infinity)
            .contentShape(Rectangle())
        }
        .menuStyle(.button)
        .buttonStyle(.plain)
        .menuIndicator(.hidden)
        .overlay(RoundedRectangle(cornerRadius: 10, style: .continuous)
            .strokeBorder(Palette.tick, style: StrokeStyle(lineWidth: 1, dash: [4, 4])))
        .padding(.top, 28)
    }
}

struct EmptyConsole: View {
    var body: some View {
        VStack(spacing: 14) {
            Image(systemName: "slider.vertical.3")
                .font(.system(size: 40, weight: .light))
                .foregroundStyle(Palette.tertiary)
            Text("Nothing to mix yet").font(.console(26))
            Text("Add an input: a microphone, an audio interface such as an HX Stomp, or any other input device. "
                + "Each one gets its own strips here.")
                .font(.system(size: 13))
                .foregroundStyle(Palette.secondary)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 380)
            AddInputMenu {
                Text("Add an Input")
            }
            .fixedSize()
            .controlSize(.large)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .overlay(RoundedRectangle(cornerRadius: 12, style: .continuous)
            .strokeBorder(Palette.tick, style: StrokeStyle(lineWidth: 1, dash: [5, 5]))
            .padding(16))
    }
}

// MARK: Banners

/// Things the user has to know about, most serious first.
struct Banners: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        VStack(spacing: 8) {
            DriverBanner()
            if let problem = model.problem {
                Banner(kind: .error, title: "Mixing stopped", message: problem + ". Start again when the device is back.") {
                    Button("Start Again") { Task { await model.start() } }
                        .disabled(!model.canStart)
                    Button("Dismiss") { model.dismissProblem() }
                }
            }
            if let error = model.error {
                Banner(kind: .error, title: "Could not do that", message: error) {
                    if model.microphone == .denied {
                        Button("Open Privacy Settings") { MicrophoneAccess.openSettings() }
                    }
                    Button("Dismiss") { model.error = nil }
                }
            } else if model.microphone == .denied, model.inputs.contains(where: { $0.testToneRate == nil }) {
                Banner(kind: .warning, title: "Microphone access is off",
                       message: "Without it macOS gives Brooky only silence from input devices.") {
                    Button("Open Privacy Settings") { MicrophoneAccess.openSettings() }
                }
            }
        }
        .padding(.horizontal, 16)
        .padding(.top, model.hasBanners ? 12 : 0)
    }
}

/// What to do about the audio device, when there is something to do.
struct DriverBanner: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        switch model.driver {
        case .missing:
            if DriverInstaller.canInstall {
                Banner(kind: .error, title: "Install the audio device",
                       message: "Brooky sends the mix to “\(Engine.virtualInputName)”, a microphone that Zoom, OBS "
                           + "and other apps can pick. Installing it asks for your password once; all sound on "
                           + "this Mac stops for about a second.") {
                    Button(model.changingDriver ? "Installing…" : "Install…") { Task { await model.installDriver() } }
                        .disabled(model.changingDriver)
                }
            } else {
                Banner(kind: .error, title: "The audio device is not installed",
                       message: "“\(Engine.virtualInputName)” does not exist yet, so there is nowhere to send the mix. "
                           + "This build has no audio device inside: install it with `make install-driver` in the "
                           + "project folder.")
            }
        case .different(let installed):
            if !model.driverUpdateLater {
                let installedText = installed.isEmpty ? "an older build" : installed
                if DriverInstaller.canInstall {
                    Banner(kind: .warning, title: "Update the audio device",
                           message: "Installed: \(installedText); this version of Brooky comes with "
                               + "\(Engine.buildDriverVersion). Mixing works in the meantime. Updating stops all sound "
                               + "on this Mac for about a second, so pick a moment when you are not in a call.") {
                        Button(model.changingDriver ? "Updating…" : "Update Now…") { Task { await model.installDriver() } }
                            .disabled(model.changingDriver)
                        Button("Later") { model.driverUpdateLater = true }
                    }
                } else {
                    Banner(kind: .warning, title: "The audio device is out of date",
                           message: "Installed: \(installedText); this app comes with \(Engine.buildDriverVersion). "
                               + "Mixing works with it. To update, run `make install-driver`; it restarts all audio "
                               + "on the Mac for a second.") {
                        Button("Later") { model.driverUpdateLater = true }
                    }
                }
            }
        case .current:
            EmptyView()
        }
    }
}

extension MixerModel {
    var driverNeedsAttention: Bool {
        switch driver {
        case .current: false
        case .missing: true
        case .different: !driverUpdateLater
        }
    }

    var hasBanners: Bool {
        driverNeedsAttention || problem != nil || error != nil ||
            (microphone == .denied && inputs.contains { $0.testToneRate == nil })
    }
}

struct Banner<Actions: View>: View {
    enum Kind { case error, warning }

    let kind: Kind
    let title: String
    let message: String
    @ViewBuilder var actions: Actions

    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            Image(systemName: kind == .error ? "exclamationmark.octagon.fill" : "exclamationmark.triangle.fill")
                .foregroundStyle(color)
                .font(.title3)
            VStack(alignment: .leading, spacing: 3) {
                Text(title).font(.headline)
                Text(.init(message)).font(.callout).foregroundStyle(Palette.secondary)
            }
            Spacer(minLength: 12)
            HStack { actions }.controlSize(.small)
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(color.opacity(0.12), in: RoundedRectangle(cornerRadius: 8, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 8, style: .continuous).strokeBorder(color.opacity(0.4)))
    }

    private var color: Color { kind == .error ? Palette.mute : Palette.meterMid }
}

extension Banner where Actions == EmptyView {
    init(kind: Kind, title: String, message: String) {
        self.init(kind: kind, title: title, message: message) { EmptyView() }
    }
}

#if DEBUG
#Preview("Mixing, headphone mix on") {
    ContentView()
        .environment(MixerModel.preview())
        .frame(width: 1280, height: 800)
}

#Preview("Mixing, call only") {
    ContentView()
        .environment(MixerModel.preview(ears: false))
        .frame(width: 1280, height: 800)
}

#Preview("Nothing added yet") {
    ContentView()
        .environment(MixerModel.preview(inputs: [], running: false))
        .frame(width: 1080, height: 760)
}

#Preview("Driver missing") {
    ContentView()
        .environment(MixerModel.preview(inputs: [], running: false, driver: .missing))
        .frame(width: 1080, height: 760)
}

#Preview("A device went away") {
    ContentView()
        .environment(MixerModel.preview(running: false,
                                        problem: "“USB Audio Interface” stopped: the device is no longer there."))
        .frame(width: 1080, height: 760)
}
#endif
