// MixesPanel.swift — the two mixes, at the right of the window: what goes to
// the call, and what you hear. The second is optional; without it the app
// makes only the first.

import SwiftUI

struct MixesPanel: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        @Bindable var model = model
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Mixes").font(.console(15))
                Spacer()
                ColorSwitch(title: "Headphone mix",
                            isOn: Binding(get: { model.earsOn }, set: { model.setEars($0) }),
                            color: Palette.ears)
                    .help("A second mix, just for your headphones. Turning it on or off restarts mixing for a moment.")
            }
            .frame(height: 24)

            HStack(spacing: 10) {
                BusColumn(title: "Call", color: Palette.call, level: $model.sendLevelDb, levels: model.meters.send) {
                    Text("→ \(Engine.virtualInputName)")
                        .font(.system(size: 12))
                        .foregroundStyle(Palette.secondary)
                    Text("Zoom, OBS, …")
                        .font(.system(size: 12))
                        .foregroundStyle(Palette.tertiary)
                }
                if model.earsOn {
                    BusColumn(title: "Ears", color: Palette.ears, level: $model.monitorLevelDb,
                              levels: model.meters.monitor) {
                        MonitorPicker()
                        Text("only you")
                            .font(.system(size: 12))
                            .foregroundStyle(Palette.tertiary)
                    }
                } else {
                    EarsOff()
                }
            }

            Grid(horizontalSpacing: 8) {
                GridRow {
                    figure("To the call", model.latency(.send))
                    figure("In your ears", model.earsOn ? model.latency(.monitor) : nil,
                           none: model.earsOn ? "—" : "off")
                }
            }
        }
        .padding(16)
        .frame(width: 320)
        .frame(maxHeight: .infinity)
        .background(Palette.side)
        .overlay(alignment: .leading) { Palette.line.frame(width: 1) }
    }

    private func figure(_ title: String, _ ms: Double?, none: String = "—") -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(title).foregroundStyle(Palette.tertiary)
            Text(ms.map { String(format: "%.1f ms", $0) } ?? none).fontWeight(.semibold)
        }
        .font(.system(size: 12).monospacedDigit())
        .padding(.horizontal, 10)
        .padding(.vertical, 8)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Palette.panel, in: RoundedRectangle(cornerRadius: 8, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 8, style: .continuous).strokeBorder(Palette.line))
        .help("How long sound takes from an input into this mix, for the slowest input")
    }
}

/// A mix: its name, where it goes, its own fader and meter.
struct BusColumn<Destination: View>: View {
    let title: String
    let color: Color
    @Binding var level: Float
    let levels: [Float]
    @ViewBuilder var destination: Destination

    var body: some View {
        VStack(spacing: 0) {
            color.frame(height: 4)
            VStack(alignment: .leading, spacing: 1) {
                Text(title).font(.console(19, weight: .bold)).foregroundStyle(color)
                destination
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 8)
            .frame(maxWidth: .infinity, alignment: .leading)
            Fader(db: $level, label: "\(title) mix level", mark: color, capHeight: 48) {
                LevelBars(levels: levels, spacing: 3).frame(width: 20)
            }
            .frame(width: 110)
            .padding(.vertical, 6)
            Divider().overlay(Palette.line)
            Text("\(dbText(level)) dB")
                .font(.console(16).monospacedDigit())
                .padding(.vertical, 7)
                .onTapGesture(count: 2) { level = 0 }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .background(Palette.panel)
        .clipShape(RoundedRectangle(cornerRadius: 10, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 10, style: .continuous).strokeBorder(Palette.line))
    }
}

/// Where the headphone mix plays.
struct MonitorPicker: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        let devices = model.outputDevices.filter { !$0.isMixerOutput }
        Menu {
            ForEach(devices) { device in
                Button(device.name) { model.monitorUID = device.uid }
            }
        } label: {
            Text("→ " + (devices.first { $0.uid == model.monitorUID }?.name ?? "Choose…"))
                .font(.system(size: 12))
                .lineLimit(1)
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.visible)
        .foregroundStyle(Palette.secondary)
        .help("Where you hear the headphone mix. Changing it restarts mixing for a moment.")
    }
}

/// In place of the headphone mix while it is off.
struct EarsOff: View {
    @Environment(MixerModel.self) private var model

    var body: some View {
        VStack(spacing: 10) {
            Image(systemName: "headphones")
                .font(.system(size: 28, weight: .light))
                .foregroundStyle(Palette.tertiary)
            Text("Ears · off").font(.console(19, weight: .bold)).foregroundStyle(Palette.secondary)
            Text("Turn on to hear your own mix in headphones, like a backing track louder than the call gets it.")
                .font(.system(size: 12))
                .foregroundStyle(Palette.tertiary)
                .multilineTextAlignment(.center)
                .fixedSize(horizontal: false, vertical: true)
            Button("Turn On") { model.setEars(true) }
                .controlSize(.small)
        }
        .padding(14)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .overlay(RoundedRectangle(cornerRadius: 10, style: .continuous)
            .strokeBorder(Palette.tick, style: StrokeStyle(lineWidth: 1, dash: [4, 4])))
    }
}
