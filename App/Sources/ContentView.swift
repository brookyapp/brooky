// ContentView.swift — the window: devices to add on the left, the inputs in
// the mix in the middle, the two buses at the bottom.

import SwiftUI

struct ContentView: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        NavigationSplitView {
            DeviceList()
                .navigationSplitViewColumnWidth(min: 220, ideal: 250, max: 340)
        } detail: {
            MixView()
        }
        .navigationTitle("Audio Mixer")
        .navigationSubtitle(model.running ? "Mixing into “\(Engine.virtualInputName)”" : "Stopped")
        .toolbar {
            ToolbarItem(placement: .primaryAction) {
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
    }
}

/// Input devices that can be added to the mix.
struct DeviceList: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        List {
            Section("Input Devices") {
                ForEach(model.inputDevices) { device in
                    let added = model.inputs.contains { $0.uid == device.uid }
                    HStack(spacing: 8) {
                        Image(systemName: icon(for: device))
                            .foregroundStyle(.secondary)
                            .frame(width: 18)
                        VStack(alignment: .leading, spacing: 1) {
                            Text(device.name).lineLimit(1)
                            Text("\(device.inputChannels) ch · \(String(format: "%g", device.sampleRate / 1000)) kHz · \(device.transport)")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        Spacer()
                        if added {
                            Image(systemName: "checkmark.circle.fill")
                                .foregroundStyle(.green)
                                .help("In the mix")
                        } else {
                            Button {
                                model.add(device)
                            } label: {
                                Image(systemName: "plus.circle")
                            }
                            .buttonStyle(.borderless)
                            .help("Add to the mix")
                            .accessibilityLabel("Add \(device.name)")
                        }
                    }
                    .padding(.vertical, 2)
                }
                if model.inputDevices.isEmpty {
                    Text("No input devices").foregroundStyle(.secondary)
                }
            }
        }
        .listStyle(.sidebar)
    }

    private func icon(for device: AudioDevice) -> String {
        if device.uid == MixerModel.testToneUID { return "waveform" }
        if device.isBuiltIn { return "laptopcomputer" }
        if device.transport == "virtual" || device.transport == "aggregate" { return "point.3.connected.trianglepath.dotted" }
        return device.inputChannels > 2 ? "slider.vertical.3" : "mic"
    }
}

struct MixView: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        @Bindable var model = model
        VStack(spacing: 0) {
            Banners()
            if model.inputs.isEmpty {
                ContentUnavailableView {
                    Label("Nothing to Mix Yet", systemImage: "slider.horizontal.3")
                } description: {
                    Text("Add an input device from the list on the left: a microphone, an audio interface such as an HX Stomp, or any other input.")
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                ScrollView {
                    VStack(spacing: 14) {
                        ForEach($model.inputs) { $input in
                            InputView(input: $input)
                        }
                    }
                    .padding(16)
                }
            }
            Divider()
            BusBar()
        }
    }
}

/// The two mixes: what apps record, and what you hear.
struct BusBar: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        @Bindable var model = model
        HStack(alignment: .top, spacing: 28) {
            VStack(alignment: .leading, spacing: 8) {
                HStack(spacing: 6) {
                    Image(systemName: "arrow.up.forward.app")
                    Text("Send").font(.headline)
                    Text("→ \(Engine.virtualInputName)").foregroundStyle(.secondary)
                }
                StereoMeter(levels: model.meters.send)
                Text(busText(model.sendBus)).font(.caption).foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, alignment: .leading)

            VStack(alignment: .leading, spacing: 8) {
                HStack(spacing: 6) {
                    Image(systemName: "headphones")
                    Text("Monitor").font(.headline)
                    Picker("Monitor", selection: $model.monitorUID) {
                        Text("None").tag(String?.none)
                        Divider()
                        ForEach(model.outputDevices) { device in
                            Text(device.name).tag(Optional(device.uid))
                        }
                    }
                    .labelsHidden()
                    .fixedSize()
                    .controlSize(.small)
                    .help("Where you hear the mix. Changing it while running restarts mixing.")
                }
                StereoMeter(levels: model.meters.monitor)
                Text(model.monitorUID == nil ? "Not monitoring" : busText(model.monitorBus))
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .padding(16)
        .background(.bar)
    }

    private func busText(_ bus: BusInfo?) -> String {
        guard let bus else { return "Not running" }
        let ms = Double(bus.bufferFrames) / bus.rate * 1000
        return String(format: "%g kHz · buffer %d (%.1f ms)", bus.rate / 1000, bus.bufferFrames, ms)
    }
}

/// Things the user has to know about, most serious first.
struct Banners: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        VStack(spacing: 8) {
            switch model.driver {
            case .missing:
                Banner(kind: .error, title: "The audio device is not installed",
                       message: "“\(Engine.virtualInputName)” does not exist yet, so there is nowhere to send the mix. "
                           + "Install it with `make install-driver` in the project folder (it asks for your password once); "
                           + "a later version will install it from here.")
            case .different(let installed):
                Banner(kind: .warning, title: "The audio device is out of date",
                       message: "Installed: \(installed.isEmpty ? "an older build" : installed); this app comes with \(Engine.buildDriverVersion). "
                           + "Mixing works with it. To update, run `make install-driver`; it restarts all audio on the Mac for a second.")
            case .current:
                EmptyView()
            }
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
                       message: "Without it macOS gives Audio Mixer only silence from input devices.") {
                    Button("Open Privacy Settings") { MicrophoneAccess.openSettings() }
                }
            }
        }
        .padding(.horizontal, 16)
        .padding(.top, model.hasBanners ? 12 : 0)
    }
}

extension MixerModel {
    var hasBanners: Bool {
        driver != .current || problem != nil || error != nil ||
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
                Text(.init(message)).font(.callout).foregroundStyle(.secondary)
            }
            Spacer(minLength: 12)
            HStack { actions }.controlSize(.small)
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(color.opacity(0.1), in: RoundedRectangle(cornerRadius: 8, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 8, style: .continuous).strokeBorder(color.opacity(0.35)))
    }

    private var color: Color { kind == .error ? .red : .orange }
}

extension Banner where Actions == EmptyView {
    init(kind: Kind, title: String, message: String) {
        self.init(kind: kind, title: title, message: message) { EmptyView() }
    }
}

#if DEBUG
#Preview("Mixing") {
    ContentView()
        .environment(MixerModel.preview())
        .frame(width: 1080, height: 760)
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
