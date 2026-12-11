// StripView.swift — an input device's group of strips, and one strip: its
// name and channels, pan or balance, its level into each mix, mute, and its
// fader with a meter.

import BrookyEngine
import SwiftUI

/// One input device: a heading over its strips.
struct InputGroup: View {
    @Environment(MixerModel.self) private var model
    @Binding var input: InputSettings
    /// The colour of the first strip, counted across all inputs.
    let firstTag: Int

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            header
            HStack(spacing: 6) {
                ForEach(Array($input.strips.enumerated()), id: \.element.id) { index, $strip in
                    StripView(strip: $strip, input: input, tag: Palette.tags[(firstTag + index) % Palette.tags.count]) {
                        input.strips.removeAll { $0.id == strip.id }
                    }
                }
            }
            .frame(maxHeight: .infinity)
        }
        .fixedSize(horizontal: true, vertical: false)
    }

    /// As wide as the strips below: a long name is cut short (and shown
    /// whole in its tooltip) rather than leaving a gap after the strips.
    private var width: CGFloat {
        let count = CGFloat(max(input.strips.count, 1))
        return count * StripView.width + (count - 1) * 6
    }

    private var header: some View {
        VStack(alignment: .leading, spacing: 3) {
            HStack(spacing: 6) {
                HealthDot(input: input)
                if let capture = input.capture, let icon = capture.icon {
                    Image(nsImage: icon)
                        .resizable()
                        .renderingMode(capture == .system ? .template : .original)
                        .foregroundStyle(Palette.secondary)
                        .frame(width: 16, height: 16)
                        .accessibilityHidden(true)
                }
                Text(input.name)
                    .font(.console(15))
                    .lineLimit(1)
                    .truncationMode(.tail)
                    .help(input.name)
                Spacer(minLength: 4)
                Menu {
                    Button("Add Strip") { input.strips.append(input.nextStrip()) }
                    Divider()
                    Button("Remove \(input.name) from the Mix", role: .destructive) { model.remove(inputUID: input.uid) }
                } label: {
                    Image(systemName: "ellipsis.circle")
                }
                .menuStyle(.borderlessButton)
                .menuIndicator(.hidden)
                .fixedSize()
                .foregroundStyle(Palette.tertiary)
                .help("Add a strip, or remove this input")
                .accessibilityLabel("\(input.name) options")
            }
            .frame(height: 20)
            HStack(spacing: 6) {
                Text(details)
                    .font(.system(size: 11))
                    .foregroundStyle(Palette.tertiary)
                    .lineLimit(1)
                ChannelLevels(uid: input.uid, channels: input.channels)
            }
            .padding(.leading, 13)
        }
        .padding(.horizontal, 4)
        .frame(width: width, alignment: .leading)
    }

    private var details: String {
        var parts = [input.capture == nil ? "\(input.channels) in" : input.capture == .system ? "all sound" : "app"]
        if !model.isConnected(input) { parts.append(input.capture == nil ? "not connected" : "not available") }
        return parts.joined(separator: " · ")
    }
}

/// Green while an input keeps up with the mix, yellow if it lost sound,
/// grey while it waits; the figures are in its tooltip.
struct HealthDot: View {
    @Environment(MixerModel.self) private var model
    let input: InputSettings

    var body: some View {
        let status = model.status[input.uid]
        let all = [status?.send, status?.monitor].compactMap { $0 }
        let running = !all.isEmpty && all.allSatisfy(\.running)
        let lost = all.contains { $0.gaps > 0 || $0.skips > 0 }
        Circle()
            .fill(!model.isConnected(input) ? Palette.mute : !running ? Palette.tertiary : lost ? Palette.meterMid : Palette.running)
            .frame(width: 7, height: 7)
            .help(help(status))
    }

    private func help(_ status: InputStatus?) -> String {
        guard model.isConnected(input) else {
            return "\(input.name) is not connected. It joins the mix by itself when it is back."
        }
        guard let status else { return "Not mixing" }
        var lines: [String] = []
        if let send = status.send { lines.append("To the call: " + describe(send)) }
        if let monitor = status.monitor { lines.append("To your ears: " + describe(monitor)) }
        return lines.joined(separator: "\n")
    }

    private func describe(_ s: am_input_stats) -> String {
        var parts: [String] = []
        if !s.running {
            parts.append("waiting")
        } else if s.resampled {
            parts.append(String(format: "own clock, %+.1f ppm", s.drift_ppm))
        } else {
            parts.append("same clock")
        }
        parts.append(String(format: "%.1f ms", s.latency_ms))
        if s.gaps > 0 || s.skips > 0 { parts.append("gaps \(s.gaps) · skips \(s.skips)") }
        return parts.joined(separator: " · ")
    }
}

/// A thin bar for each of an input's channels, for seeing at a glance which
/// channels carry sound.
struct ChannelLevels: View {
    @Environment(MixerModel.self) private var model
    let uid: String
    let channels: Int

    var body: some View {
        let levels = model.meters.inputs[uid] ?? []
        HStack(spacing: 2) {
            ForEach(0..<channels, id: \.self) { channel in
                LevelBar(db: channel < levels.count ? levels[channel] : Meters.floor)
                    .frame(width: 3)
            }
        }
        .frame(height: 14)
        .help("Channels 1–\(channels)")
        .accessibilityHidden(true)
    }
}

// MARK: A strip

struct StripView: View {
    @Environment(MixerModel.self) private var model
    @Binding var strip: StripSettings
    let input: InputSettings
    let tag: Color
    let onRemove: () -> Void

    @State private var renaming = false
    @FocusState private var nameFocused: Bool

    static let width: CGFloat = 140

    var body: some View {
        VStack(spacing: 0) {
            tag.frame(height: 4)
            heading
            Knob(value: $strip.pan, kind: .pan, size: 44, label: strip.stereo ? "Balance" : "Pan")
                .padding(.top, 2)
            Text("\(strip.stereo ? "Bal" : "Pan") \(panText(strip.pan))")
                .font(.system(size: 12).monospacedDigit())
                .foregroundStyle(Palette.secondary)
            if model.earsOn {
                busLevels
            }
            ChipToggle(title: strip.mute ? "Muted" : "Mute", isOn: $strip.mute, color: Palette.mute, height: 30,
                       help: "Silence this strip in every mix")
                .frame(width: 116)
                .padding(.top, 8)
            Fader(db: $strip.gainDb, label: "\(strip.title) level") {
                StripMeter(strip: strip, uid: input.uid).frame(width: 16)
            }
            .frame(width: 116)
            .padding(.top, 10)
            .padding(.bottom, 4)
            Divider().overlay(Palette.line)
            Text("\(dbText(strip.gainDb)) dB")
                .font(.console(16).monospacedDigit())
                .padding(.vertical, 7)
                .onTapGesture(count: 2) { strip.gainDb = 0 }
        }
        .frame(width: Self.width)
        .background(Palette.panel)
        .clipShape(RoundedRectangle(cornerRadius: 10, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 10, style: .continuous).strokeBorder(Palette.line))
    }

    private var heading: some View {
        VStack(alignment: .leading, spacing: 1) {
            if renaming {
                TextField("Name", text: $strip.name, prompt: Text(strip.title))
                    .textFieldStyle(.plain)
                    .font(.console(17))
                    .focused($nameFocused)
                    .onSubmit { renaming = false }
                    .onChange(of: nameFocused) { _, focused in if !focused { renaming = false } }
                    .onAppear { nameFocused = true }
            } else {
                Text(strip.title)
                    .font(.console(17))
                    .foregroundStyle(strip.name.isEmpty ? Palette.secondary : Palette.text)
                    .lineLimit(1)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .contentShape(Rectangle())
                    .onTapGesture(count: 2) { renaming = true }
                    .help("Double-click to rename")
                    .accessibilityAddTraits(.isButton)
                    .accessibilityAction(named: "Rename") { renaming = true }
            }
            SourceMenu(strip: $strip, channels: input.channels, onRemove: onRemove)
        }
        .padding(.horizontal, 10)
        .padding(.top, 8)
        .padding(.bottom, 4)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    /// How much of the strip goes into each mix, and whether it goes at all.
    private var busLevels: some View {
        VStack(spacing: 8) {
            HStack(spacing: 8) {
                level("Call", value: $strip.sendDb, on: strip.send, color: Palette.call)
                level("Ears", value: $strip.monitorDb, on: strip.monitor, color: Palette.ears)
            }
            HStack(spacing: 4) {
                ChipToggle(title: "Call", isOn: $strip.send, color: Palette.call,
                           help: "Put this strip into the mix that goes to the call")
                ChipToggle(title: "Ears", isOn: $strip.monitor, color: Palette.ears,
                           help: "Put this strip into your headphone mix")
            }
            .padding(.horizontal, 8)
        }
        .padding(.top, 6)
    }

    private func level(_ title: String, value: Binding<Float>, on: Bool, color: Color) -> some View {
        VStack(spacing: 1) {
            Knob(value: value, color: color, size: 40, label: "\(title) level")
            Text(on ? dbText(value.wrappedValue) : "off")
                .font(.system(size: 12).monospacedDigit())
                .foregroundStyle(color)
        }
        .opacity(on ? 1 : 0.4)
    }
}

/// The strip's channels, as a menu that changes them.
struct SourceMenu: View {
    @Binding var strip: StripSettings
    let channels: Int
    let onRemove: () -> Void

    var body: some View {
        Menu {
            Section("Mono") {
                ForEach(0..<channels, id: \.self) { channel in
                    Button("Channel \(channel + 1)") {
                        strip.stereo = false
                        strip.left = channel
                        strip.right = channel
                    }
                }
            }
            if channels >= 2 {
                Section("Stereo") {
                    ForEach(0..<(channels - 1), id: \.self) { channel in
                        Button("Channels \(channel + 1)–\(channel + 2)") {
                            strip.stereo = true
                            strip.left = channel
                            strip.right = channel + 1
                        }
                    }
                }
            }
            Divider()
            Button("Remove Strip", role: .destructive, action: onRemove)
        } label: {
            Text("\(strip.stereo ? "Stereo" : "Mono") · \(strip.channelText)")
                .font(.system(size: 12))
        }
        .menuStyle(.borderlessButton)
        .menuIndicator(.visible)
        .fixedSize()
        .foregroundStyle(Palette.tertiary)
        .help("The input channels this strip takes")
    }
}

/// The strip's level: its channels' input level plus its gain. Pan and the
/// mixes' own levels are left out, so it shows what the fader does to the
/// signal, not what each mix gets.
struct StripMeter: View {
    @Environment(MixerModel.self) private var model
    let strip: StripSettings
    let uid: String

    var body: some View {
        let levels = model.meters.inputs[uid] ?? []
        let channels = strip.stereo ? [strip.left, strip.right] : [strip.left]
        LevelBars(levels: channels.map { channel in
            let input = channel < levels.count ? levels[channel] : Meters.floor
            return strip.mute || input <= Meters.floor ? Meters.floor : input + strip.gainDb
        })
    }
}

#if DEBUG
#Preview("Strips") {
    @Previewable @State var input = InputSettings.previewInterface
    InputGroup(input: $input, firstTag: 0)
        .environment(MixerModel.preview())
        .padding(16)
        .frame(height: 640)
        .background(Palette.window)
        .foregroundStyle(Palette.text)
}
#endif
