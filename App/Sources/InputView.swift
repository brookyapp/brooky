// InputView.swift — one input device in the mix: its channels' levels, how
// it keeps up with each bus, and its strips.

import AudioMixerEngine
import SwiftUI

struct InputView: View {
    @Environment(MixerModel.self) private var model
    @Binding var input: InputSettings

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            header
            ChannelMeters(uid: input.uid, channels: input.channels)
            ForEach($input.strips) { $strip in
                Divider()
                StripView(strip: $strip, channels: input.channels) {
                    input.strips.removeAll { $0.id == strip.id }
                }
            }
            Divider()
            Button {
                input.strips.append(input.nextStrip())
            } label: {
                Label("Add Strip", systemImage: "plus")
            }
            .buttonStyle(.borderless)
            .controlSize(.small)
        }
        .padding(14)
        .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 10, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 10, style: .continuous).strokeBorder(Color(nsColor: .separatorColor)))
    }

    private var header: some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Image(systemName: input.testToneRate != nil ? "waveform" : "mic")
                .foregroundStyle(.secondary)
            VStack(alignment: .leading, spacing: 2) {
                Text(input.name).font(.headline)
                Text(details).font(.caption).foregroundStyle(.secondary)
            }
            Spacer()
            if let status = model.status[input.uid] {
                VStack(alignment: .trailing, spacing: 2) {
                    if let send = status.send { Text("Send  " + describe(send)) }
                    if let monitor = status.monitor { Text("Monitor  " + describe(monitor)) }
                }
                .font(.caption.monospacedDigit())
                .foregroundStyle(.secondary)
            }
            Button {
                model.remove(inputUID: input.uid)
            } label: {
                Image(systemName: "xmark.circle.fill")
            }
            .buttonStyle(.borderless)
            .foregroundStyle(.secondary)
            .help("Take this input out of the mix")
            .accessibilityLabel("Remove input")
        }
    }

    private var details: String {
        var parts = ["\(input.channels) channel\(input.channels == 1 ? "" : "s")",
                     String(format: "%g kHz", input.sampleRate / 1000)]
        if !model.isConnected(input) { parts.append("not connected") }
        return parts.joined(separator: " · ")
    }

    private func describe(_ s: am_input_stats) -> String {
        var parts: [String] = []
        if !s.running {
            parts.append("waiting")
        } else if s.resampled {
            parts.append(String(format: "%+.1f ppm", s.drift_ppm))
        } else {
            parts.append("same clock")
        }
        parts.append(String(format: "%.1f ms", s.latency_ms))
        if s.gaps > 0 || s.skips > 0 { parts.append("gaps \(s.gaps) · skips \(s.skips)") }
        return parts.joined(separator: " · ")
    }
}

/// A small meter for every channel of an input, numbered as users count them.
struct ChannelMeters: View {
    @Environment(MixerModel.self) private var model
    let uid: String
    let channels: Int

    var body: some View {
        let levels = model.meters.inputs[uid] ?? []
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 150), spacing: 16)], alignment: .leading, spacing: 6) {
            ForEach(0..<channels, id: \.self) { channel in
                HStack(spacing: 6) {
                    Text("\(channel + 1)")
                        .font(.caption2.monospacedDigit())
                        .foregroundStyle(.secondary)
                        .frame(width: 14, alignment: .trailing)
                    LevelMeter(db: channel < levels.count ? levels[channel] : Meters.floor)
                }
            }
        }
    }
}

#if DEBUG
#Preview {
    @Previewable @State var input = InputSettings.previewInterface
    InputView(input: $input)
        .environment(MixerModel.preview())
        .padding()
        .frame(width: 760)
}
#endif
