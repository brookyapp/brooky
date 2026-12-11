// MenuBarMixer.swift — the small mixer in the menu bar, for changing a level
// during a call without the main window: a row per strip with its levels,
// mute, and a meter.

import AppKit
import SwiftUI

struct MenuBarMixer: View {
    @Environment(MixerModel.self) private var model
    @Environment(\.openWindow) private var openWindow

    var body: some View {
        @Bindable var model = model
        VStack(alignment: .leading, spacing: 12) {
            header
            if model.driver == .missing {
                driverNotice
            }
            legend
            if model.inputs.isEmpty {
                Text("Nothing in the mix yet. Add an input here or in the full mixer.")
                    .font(.system(size: 12))
                    .foregroundStyle(Palette.secondary)
                    .padding(.vertical, 8)
            } else {
                ScrollView {
                    VStack(spacing: 8) {
                        ForEach($model.inputs) { $input in
                            ForEach($input.strips) { $strip in
                                MiniStrip(strip: $strip, input: input, tag: tag(of: strip.id))
                            }
                        }
                    }
                }
                .frame(maxHeight: 440)
                .fixedSize(horizontal: false, vertical: true)
            }
            HStack(spacing: 8) {
                AddInputMenu {
                    Label("Add Input", systemImage: "plus")
                }
                .frame(maxWidth: .infinity)
                Button {
                    openWindow(id: "main")
                    NSApp.activate()
                } label: {
                    Text("Open Full Mixer").frame(maxWidth: .infinity)
                }
                .buttonStyle(.borderedProminent)
                .tint(Palette.raised)
            }
            .controlSize(.large)
            Divider()
            HStack {
                Toggle("Open at Login", isOn: Binding(get: { model.openAtLogin },
                                                      set: { model.setOpenAtLogin($0) }))
                    .toggleStyle(.checkbox)
                    .font(.system(size: 12))
                    .foregroundStyle(Palette.secondary)
                Spacer()
                Button("Quit Brooky") { NSApp.terminate(nil) }
                    .buttonStyle(.plain)
                    .font(.system(size: 12))
                    .foregroundStyle(Palette.tertiary)
            }
        }
        .padding(14)
        .frame(width: 360)
        .background(Palette.window)
        .foregroundStyle(Palette.text)
    }

    /// Without the audio device there is nowhere to send the mix.
    private var driverNotice: some View {
        HStack(spacing: 10) {
            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(Palette.mute)
            Text("The audio device “\(Engine.virtualInputName)” is not installed.")
                .font(.system(size: 12))
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 4)
            if DriverInstaller.canInstall {
                Button(model.changingDriver ? "Installing…" : "Install…") { Task { await model.installDriver() } }
                    .disabled(model.changingDriver)
                    .controlSize(.small)
            }
        }
        .padding(10)
        .background(Palette.mute.opacity(0.12), in: RoundedRectangle(cornerRadius: 8, style: .continuous))
    }

    private var header: some View {
        HStack(spacing: 10) {
            AppMark()
            VStack(alignment: .leading, spacing: 1) {
                Text("Brooky").font(.system(size: 15, weight: .bold))
                Text(status)
                    .font(.system(size: 12).monospacedDigit())
                    .foregroundStyle(Palette.secondary)
            }
            Spacer()
            Toggle("Mixing", isOn: Binding(get: { model.running }, set: { on in
                if on { Task { await model.startByUser() } } else { model.stop() }
            }))
            .toggleStyle(.switch)
            .labelsHidden()
            .tint(Palette.running)
            .disabled(!model.running && !model.canStart)
            .help(model.running ? "Stop mixing" : "Start mixing")
        }
    }

    private var legend: some View {
        HStack(spacing: 14) {
            mark("Call", Palette.call)
            if model.earsOn { mark("Ears", Palette.ears) }
            Spacer()
            ColorSwitch(title: "Headphone mix", isOn: Binding(get: { model.earsOn }, set: { model.setEars($0) }),
                        color: Palette.ears)
        }
    }

    private func mark(_ title: String, _ color: Color) -> some View {
        HStack(spacing: 6) {
            Capsule().fill(color).frame(width: 14, height: 4)
            Text(title).font(.system(size: 12)).foregroundStyle(Palette.secondary)
        }
    }

    private var status: String {
        if model.starting { return "Starting…" }
        guard model.running else { return model.idleStatus }
        var parts = ["Mixing"]
        if let bus = model.sendBus { parts.append(String(format: "%g kHz", bus.rate / 1000)) }
        if let ms = model.latency(.send) { parts.append(String(format: "%.0f ms", ms)) }
        return parts.joined(separator: " · ")
    }

    private func tag(of id: UUID) -> Color {
        let index = model.inputs.flatMap(\.strips).firstIndex { $0.id == id } ?? 0
        return Palette.tags[index % Palette.tags.count]
    }
}

/// The app's sign: three bars, the outer two in the mixes' colours.
struct AppMark: View {
    var body: some View {
        Image(nsImage: NSImage(named: "AppIcon") ?? NSApp?.applicationIconImage ?? NSImage())
            .resizable()
            .frame(width: 34, height: 34)
            .accessibilityHidden(true)
    }
}

/// One strip as a row: its levels as sliders on the faders' scale.
struct MiniStrip: View {
    @Environment(MixerModel.self) private var model
    @Binding var strip: StripSettings
    let input: InputSettings
    let tag: Color

    var body: some View {
        VStack(spacing: 8) {
            HStack(spacing: 10) {
                Text(String(strip.title.prefix(1)).uppercased())
                    .font(.system(size: 14, weight: .bold))
                    .foregroundStyle(Palette.onTag)
                    .frame(width: 28, height: 28)
                    .background(tag, in: RoundedRectangle(cornerRadius: 7, style: .continuous))
                VStack(alignment: .leading, spacing: 1) {
                    Text(strip.title).font(.system(size: 14, weight: .semibold)).lineLimit(1)
                    Text("\(input.name) · \(strip.channelText)")
                        .font(.system(size: 11))
                        .foregroundStyle(Palette.tertiary)
                        .lineLimit(1)
                }
                Spacer(minLength: 0)
                StripMeter(strip: strip, uid: input.uid).frame(width: 10, height: 24)
                ChipToggle(title: strip.mute ? "Muted" : "Mute", isOn: $strip.mute, color: Palette.mute)
                    .frame(width: 58)
            }
            if model.earsOn {
                row("Call", $strip.sendDb, Palette.call, on: $strip.send)
                row("Ears", $strip.monitorDb, Palette.ears, on: $strip.monitor)
            } else {
                row("Level", $strip.gainDb, Palette.call, on: nil)
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 10)
        .background(Palette.panel, in: RoundedRectangle(cornerRadius: 12, style: .continuous))
    }

    private func row(_ title: String, _ db: Binding<Float>, _ color: Color, on: Binding<Bool>?) -> some View {
        let active = on?.wrappedValue ?? true
        return HStack(spacing: 8) {
            if let on {
                Button(title) { on.wrappedValue.toggle() }
                    .buttonStyle(.plain)
                    .font(.system(size: 11))
                    .foregroundStyle(active ? color : Palette.tertiary)
                    .frame(width: 40, alignment: .leading)
                    .help(active ? "Take this strip out of the \(title.lowercased()) mix" : "Put this strip into the \(title.lowercased()) mix")
            } else {
                Text(title).font(.system(size: 11)).foregroundStyle(Palette.tertiary).frame(width: 40, alignment: .leading)
            }
            Slider(value: Binding(get: { Double(LevelScale.position(db.wrappedValue)) },
                                  set: { db.wrappedValue = (LevelScale.level(CGFloat($0)) * 10).rounded() / 10 }),
                   in: 0 ... 1) { Text("\(strip.title) \(title.lowercased())") }
                .labelsHidden()
                .controlSize(.small)
                .tint(color)
                .disabled(!active)
            Text(active ? dbText(db.wrappedValue) : "off")
                .font(.system(size: 12).monospacedDigit())
                .foregroundStyle(active ? Palette.text : Palette.tertiary)
                .frame(width: 44, alignment: .trailing)
        }
    }
}

#if DEBUG
#Preview("Menu bar, headphone mix on") {
    MenuBarMixer().environment(MixerModel.preview())
}

#Preview("Menu bar, call only") {
    MenuBarMixer().environment(MixerModel.preview(ears: false))
}
#endif
