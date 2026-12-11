// StripView.swift — one strip: its channels, gain, pan or balance, mute, and
// how much of it goes into each bus.

import SwiftUI

struct StripView: View {
    @Binding var strip: StripSettings
    let channels: Int
    let onRemove: () -> Void

    var body: some View {
        Grid(alignment: .leading, horizontalSpacing: 10, verticalSpacing: 8) {
            GridRow {
                header.gridCellColumns(3)
            }
            fader("Gain", value: $strip.gainDb, enabled: true)
            GridRow {
                Text(strip.stereo ? "Balance" : "Pan")
                    .foregroundStyle(.secondary)
                Slider(value: $strip.pan, in: -1 ... 1) { Text(strip.stereo ? "Balance" : "Pan") }
                    .labelsHidden()
                Text(panText)
                    .monospacedDigit()
                    .frame(width: 52, alignment: .trailing)
                    .onTapGesture(count: 2) { strip.pan = 0 }
                    .help("Double-click to centre")
            }
            busRow("Send", on: $strip.send, level: $strip.sendDb,
                   help: "Into “Audio Mixer Out”, which Zoom, OBS and other apps record")
            busRow("Monitor", on: $strip.monitor, level: $strip.monitorDb,
                   help: "Into the monitor mix on your headphones or speakers")
        }
        .controlSize(.small)
    }

    private var header: some View {
        HStack(spacing: 10) {
            Picker("Kind", selection: kindBinding) {
                Text("Mono").tag(false)
                Text("Stereo").tag(true)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .fixedSize()
            .disabled(channels < 2)

            channelPicker(strip.stereo ? "L" : "Channel", selection: $strip.left)
            if strip.stereo {
                channelPicker("R", selection: $strip.right)
            }

            Spacer(minLength: 8)

            Toggle(isOn: $strip.mute) {
                Label(strip.mute ? "Muted" : "Mute", systemImage: strip.mute ? "speaker.slash.fill" : "speaker.wave.2")
            }
            .toggleStyle(.button)
            .tint(.red)
            .help("Silence this strip in both mixes")

            Button(role: .destructive, action: onRemove) {
                Image(systemName: "trash")
            }
            .buttonStyle(.borderless)
            .help("Remove this strip")
            .accessibilityLabel("Remove strip")
        }
    }

    private var kindBinding: Binding<Bool> {
        Binding(get: { strip.stereo }, set: { stereo in
            strip.stereo = stereo
            if stereo, strip.right == strip.left {
                // The natural partner: 1 → 1/2, 4 → 3/4.
                strip.right = strip.left % 2 == 0 ? min(strip.left + 1, channels - 1) : strip.left
                if strip.right == strip.left { strip.left = max(strip.left - 1, 0) }
            }
        })
    }

    private func channelPicker(_ title: String, selection: Binding<Int>) -> some View {
        HStack(spacing: 4) {
            Text(title).foregroundStyle(.secondary)
            Picker(title, selection: selection) {
                ForEach(0..<channels, id: \.self) { Text("\($0 + 1)").tag($0) }
            }
            .labelsHidden()
            .fixedSize()
        }
    }

    private func fader(_ title: String, value: Binding<Float>, enabled: Bool) -> some View {
        GridRow {
            Text(title).foregroundStyle(.secondary)
            Slider(value: value, in: -60 ... 12) { Text(title) }
                .labelsHidden()
                .disabled(!enabled)
            Text("\(dbText(value.wrappedValue)) dB")
                .monospacedDigit()
                .frame(width: 52, alignment: .trailing)
                .foregroundStyle(enabled ? .primary : .secondary)
                .onTapGesture(count: 2) { value.wrappedValue = 0 }
                .help("Double-click for 0 dB")
        }
    }

    private func busRow(_ title: String, on: Binding<Bool>, level: Binding<Float>, help: String) -> some View {
        GridRow {
            Toggle(title, isOn: on)
                .toggleStyle(.checkbox)
                .help(help)
            Slider(value: level, in: -60 ... 12) { Text("\(title) level") }
                .labelsHidden()
                .disabled(!on.wrappedValue)
            Text(on.wrappedValue ? "\(dbText(level.wrappedValue)) dB" : "off")
                .monospacedDigit()
                .frame(width: 52, alignment: .trailing)
                .foregroundStyle(on.wrappedValue ? .primary : .secondary)
                .onTapGesture(count: 2) { level.wrappedValue = 0 }
        }
    }

    private var panText: String {
        let value = Int((strip.pan * 100).rounded())
        if value == 0 { return "C" }
        return value < 0 ? "L\(-value)" : "R\(value)"
    }
}

#if DEBUG
#Preview("Stereo") {
    @Previewable @State var strip = StripSettings.previewGuitar
    StripView(strip: $strip, channels: 4) {}
        .padding()
        .frame(width: 680)
}

#Preview("Mono, muted") {
    @Previewable @State var strip: StripSettings = {
        var strip = StripSettings.previewVocal
        strip.mute = true
        return strip
    }()
    StripView(strip: $strip, channels: 4) {}
        .padding()
        .frame(width: 680)
}
#endif
