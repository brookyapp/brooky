// Controls.swift — the console's controls: a rotary knob, a fader with its
// scale, vertical meters and the small on/off buttons on a strip.
//
// Knobs and faders are dragged up and down, from wherever they are, the way a
// mouse works a desk: a click does not make them jump. A double-click puts
// them back (0 dB, or centre). With keyboard focus the arrow keys move them,
// and VoiceOver can adjust them.

import SwiftUI

// MARK: Knob

struct Knob: View {
    enum Kind {
        /// A level on the fader's scale; the ring fills from the left.
        case level
        /// -1 … 1; the ring fills from the centre.
        case pan
    }

    @Binding var value: Float
    var kind: Kind = .level
    var color: Color = Palette.text
    var size: CGFloat = 40
    let label: String
    var reset: Float = 0

    @State private var dragFrom: CGFloat?

    private var fraction: CGFloat {
        switch kind {
        case .level: return LevelScale.position(value)
        case .pan: return CGFloat((value + 1) / 2)
        }
    }

    private func set(_ fraction: CGFloat) {
        let f = min(max(fraction, 0), 1)
        switch kind {
        case .level: value = (LevelScale.level(f) * 10).rounded() / 10
        case .pan: value = (Float(f * 2 - 1) * 100).rounded() / 100
        }
    }

    private func step(_ steps: Int) {
        switch kind {
        case .level: value = min(max(value + Float(steps) * 0.5, LevelScale.range.lowerBound), LevelScale.range.upperBound)
        case .pan: value = min(max(value + Float(steps) * 0.05, -1), 1)
        }
    }

    var body: some View {
        let ring = size * 0.1
        let from = kind == .pan ? min(fraction, 0.5) : 0
        let to = kind == .pan ? max(fraction, 0.5) : fraction
        ZStack {
            Circle()
                .trim(from: 0, to: 0.75)
                .stroke(Palette.knobTrack, style: StrokeStyle(lineWidth: ring, lineCap: .round))
                .rotationEffect(.degrees(135))
            Circle()
                .trim(from: from * 0.75, to: to * 0.75)
                .stroke(color, style: StrokeStyle(lineWidth: ring, lineCap: .round))
                .rotationEffect(.degrees(135))
            Circle()
                .fill(Palette.knobBody)
                .overlay(Circle().strokeBorder(Palette.knobEdge))
                .padding(size * 0.2)
            Capsule()
                .fill(Palette.text)
                .frame(width: 2.5, height: size * 0.22)
                .offset(y: -size * 0.17)
                .rotationEffect(.degrees(Double(fraction - 0.5) * 270))
        }
        .padding(ring / 2)
        .frame(width: size, height: size)
        .contentShape(Circle())
        .gesture(
            DragGesture(minimumDistance: 1)
                .onChanged { drag in
                    let start = dragFrom ?? fraction
                    dragFrom = start
                    set(start - drag.translation.height / 160)
                }
                .onEnded { _ in dragFrom = nil }
        )
        .onTapGesture(count: 2) { value = reset }
        .focusable()
        .focusEffectDisabled()
        .onKeyPress(.upArrow) { step(1); return .handled }
        .onKeyPress(.rightArrow) { step(1); return .handled }
        .onKeyPress(.downArrow) { step(-1); return .handled }
        .onKeyPress(.leftArrow) { step(-1); return .handled }
        .accessibilityElement()
        .accessibilityLabel(label)
        .accessibilityValue(kind == .pan ? panText(value) : "\(dbText(value)) dB")
        .accessibilityAdjustableAction { direction in
            switch direction {
            case .increment: step(1)
            case .decrement: step(-1)
            @unknown default: break
            }
        }
        .help("\(label): drag up or down, double-click to reset")
    }
}

// MARK: Fader

/// A vertical fader on LevelScale, with its scale on the left and a meter on
/// the right.
struct Fader<Meter: View>: View {
    @Binding var db: Float
    let label: String
    /// The line across the cap.
    var mark: Color = Palette.text
    var capHeight: CGFloat = 44
    @ViewBuilder var meter: Meter

    @State private var dragFrom: CGFloat?

    /// Room above +12 and below -60 for half the cap, so it stays inside.
    private var inset: CGFloat { capHeight / 2 }

    private func step(_ steps: Int) {
        db = min(max(db + Float(steps) * 0.5, LevelScale.range.lowerBound), LevelScale.range.upperBound)
    }

    var body: some View {
        GeometryReader { geometry in
            let span = max(geometry.size.height - inset * 2, 1)
            let y = { (db: Float) in inset + span * (1 - LevelScale.position(db)) }
            HStack(spacing: 4) {
                ZStack(alignment: .topLeading) {
                    ForEach(LevelScale.marks, id: \.self) { mark in
                        HStack(spacing: 3) {
                            Text(LevelScale.markText(mark))
                                .font(.system(size: 9).monospacedDigit())
                                .foregroundStyle(Palette.tertiary)
                                .frame(width: 20, alignment: .trailing)
                            Rectangle().fill(Palette.tick).frame(width: 6, height: 1)
                        }
                        .frame(height: 12)
                        .position(x: 14.5, y: y(mark))
                    }
                }
                .frame(width: 29)

                ZStack(alignment: .top) {
                    Capsule().fill(Palette.groove).frame(width: 4).padding(.vertical, inset)
                    cap.position(x: 15, y: y(db))
                }
                .frame(width: 30)
                .contentShape(Rectangle())
                .gesture(
                    DragGesture(minimumDistance: 1)
                        .onChanged { drag in
                            let start = dragFrom ?? LevelScale.position(db)
                            dragFrom = start
                            db = (LevelScale.level(start - drag.translation.height / span) * 10).rounded() / 10
                        }
                        .onEnded { _ in dragFrom = nil }
                )
                .onTapGesture(count: 2) { db = 0 }

                meter.padding(.vertical, inset)
            }
        }
        .focusable()
        .focusEffectDisabled()
        .onKeyPress(.upArrow) { step(1); return .handled }
        .onKeyPress(.downArrow) { step(-1); return .handled }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(label)
        .accessibilityValue("\(dbText(db)) dB")
        .accessibilityAdjustableAction { direction in
            switch direction {
            case .increment: step(1)
            case .decrement: step(-1)
            @unknown default: break
            }
        }
    }

    private var cap: some View {
        RoundedRectangle(cornerRadius: 5, style: .continuous)
            .fill(LinearGradient(colors: [Palette.capTop, Palette.capMiddle, Palette.capBottom],
                                 startPoint: .top, endPoint: .bottom))
            .overlay(Rectangle().fill(mark).frame(height: 2))
            .overlay(RoundedRectangle(cornerRadius: 5, style: .continuous).strokeBorder(Palette.capEdge))
            .frame(width: 28, height: capHeight)
            .shadow(color: .black.opacity(0.3), radius: 4, y: 2)
            .help("\(label): drag, double-click for 0 dB")
    }
}

// MARK: Meters

/// Vertical bars on LevelScale, one per channel: green, then yellow from
/// -12 dBFS, red from -3 dBFS.
struct LevelBars: View {
    var levels: [Float]
    var spacing: CGFloat = 2

    var body: some View {
        HStack(spacing: spacing) {
            ForEach(levels.indices, id: \.self) { index in
                LevelBar(db: levels[index])
            }
        }
        .accessibilityElement()
        .accessibilityLabel("Level")
        .accessibilityValue(levels.map { $0 <= -60 ? "silent" : "\(Int($0.rounded())) dB" }.joined(separator: ", "))
    }
}

struct LevelBar: View {
    var db: Float

    private static let yellow = LevelScale.position(-12)
    private static let red = LevelScale.position(-3)
    private static let colors = LinearGradient(stops: [
        .init(color: Palette.meterLow, location: 0), .init(color: Palette.meterLow, location: yellow),
        .init(color: Palette.meterMid, location: yellow), .init(color: Palette.meterMid, location: red),
        .init(color: Palette.meterHigh, location: red), .init(color: Palette.meterHigh, location: 1),
    ], startPoint: .bottom, endPoint: .top)

    var body: some View {
        GeometryReader { geometry in
            let height = db <= -60 ? 0 : geometry.size.height * LevelScale.position(db)
            ZStack(alignment: .bottom) {
                Palette.groove
                Self.colors.mask(alignment: .bottom) { Rectangle().frame(height: height) }
            }
        }
        .clipShape(RoundedRectangle(cornerRadius: 2))
    }
}

// MARK: Buttons

/// A small on/off button that fills with its colour when on.
struct ChipToggle: View {
    let title: String
    @Binding var isOn: Bool
    var color: Color
    var height: CGFloat = 26
    var help: String = ""

    var body: some View {
        Button {
            isOn.toggle()
        } label: {
            Text(title)
                .font(.system(size: 12, weight: .semibold))
                .frame(maxWidth: .infinity, minHeight: height)
                .foregroundStyle(isOn ? Palette.onColor : Palette.secondary)
                .background(isOn ? color : Palette.raised, in: RoundedRectangle(cornerRadius: 6, style: .continuous))
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help(help)
        .accessibilityAddTraits(isOn ? .isSelected : [])
    }
}

/// A switch in a bus's colour.
struct ColorSwitch: View {
    let title: String
    @Binding var isOn: Bool
    var color: Color

    var body: some View {
        Toggle(title, isOn: $isOn)
            .toggleStyle(.switch)
            .accessibilityLabel(title)
            .tint(color)
            .controlSize(.mini)
            .font(.system(size: 12, weight: .medium))
            .foregroundStyle(Palette.secondary)
    }
}

#if DEBUG
#Preview("Controls") {
    @Previewable @State var level: Float = -6
    @Previewable @State var pan: Float = -0.3
    @Previewable @State var on = true
    HStack(alignment: .top, spacing: 24) {
        VStack(spacing: 12) {
            Knob(value: $level, color: Palette.call, label: "Call")
            Knob(value: $pan, kind: .pan, label: "Pan")
            ChipToggle(title: "Call", isOn: $on, color: Palette.call).frame(width: 60)
        }
        Fader(db: $level, label: "Gain") { LevelBars(levels: [-14, -18]).frame(width: 16) }
            .frame(width: 100, height: 320)
    }
    .padding(24)
    .background(Palette.window)
}
#endif
