// Meters.swift — level meters.

import SwiftUI

/// A horizontal peak meter from -60 dBFS to 0. Green to -12, yellow to -3,
/// red above; a red tip when the signal reaches full scale.
struct LevelMeter: View {
    var db: Float
    var height: CGFloat = 6

    static let range: ClosedRange<Float> = -60 ... 0

    private var fraction: CGFloat {
        CGFloat((min(max(db, Self.range.lowerBound), Self.range.upperBound) - Self.range.lowerBound) /
                (Self.range.upperBound - Self.range.lowerBound))
    }

    var body: some View {
        GeometryReader { geometry in
            ZStack(alignment: .leading) {
                Capsule().fill(.quaternary)
                LinearGradient(stops: [
                    .init(color: .green, location: 0),
                    .init(color: .green, location: 0.78),
                    .init(color: .yellow, location: 0.86),
                    .init(color: .orange, location: 0.95),
                    .init(color: .red, location: 1),
                ], startPoint: .leading, endPoint: .trailing)
                .mask(alignment: .leading) {
                    Capsule().frame(width: max(geometry.size.width * fraction, fraction > 0 ? height : 0))
                }
            }
        }
        .frame(height: height)
        .accessibilityElement()
        .accessibilityLabel("Level")
        .accessibilityValue(db <= Meters.floor ? "silent" : "\(Int(db.rounded())) dB")
    }
}

/// A stereo pair of meters with L and R marks.
struct StereoMeter: View {
    var levels: [Float]

    var body: some View {
        Grid(horizontalSpacing: 6, verticalSpacing: 4) {
            ForEach(0..<2, id: \.self) { side in
                GridRow {
                    Text(side == 0 ? "L" : "R")
                        .font(.caption2.weight(.medium))
                        .foregroundStyle(.secondary)
                    LevelMeter(db: side < levels.count ? levels[side] : Meters.floor)
                }
            }
        }
    }
}

/// Text for a level in dBFS, as meters and faders show it.
func dbText(_ db: Float) -> String {
    if db <= -60 { return "−∞" }
    let rounded = (db * 10).rounded() / 10
    let value = String(format: "%.1f", abs(rounded))
    return rounded > 0 ? "+\(value)" : rounded < 0 ? "−\(value)" : "0.0"
}

#if DEBUG
#Preview {
    VStack(alignment: .leading, spacing: 12) {
        ForEach([-90, -40, -18, -6, -1] as [Float], id: \.self) { db in
            HStack {
                Text(dbText(db)).font(.caption.monospacedDigit()).frame(width: 40, alignment: .trailing)
                LevelMeter(db: db)
            }
        }
        StereoMeter(levels: [-12, -20])
    }
    .padding()
    .frame(width: 320)
}
#endif
