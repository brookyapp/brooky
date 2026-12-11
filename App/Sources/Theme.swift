// Theme.swift — the console's look: colours, type, and the scale that
// faders, knobs and meters share.

import AppKit
import SwiftUI

/// Every colour comes in a light and a dark shade; the app follows the
/// Mac's appearance unless View › Appearance says otherwise. The light
/// theme's greys lean warm, like paper, not blue.
enum Palette {
    static let window = Color(light: 0xF3F1ED, dark: 0x121418)
    static let panel = Color(light: 0xFFFFFF, dark: 0x1A1D22)
    static let side = Color(light: 0xEBE8E2, dark: 0x16191D)
    static let raised = Color(light: 0xE7E3DC, dark: 0x262A31)
    static let line = Color(light: 0xDFDAD2, dark: 0x262A31)
    /// The slot a fader runs in, and an empty meter.
    static let groove = Color(light: 0xD3CDC4, dark: 0x0B0C0F)
    static let tick = Color(light: 0xBEB7AD, dark: 0x343A43)

    static let text = Color(light: 0x1D1A16, dark: 0xE9ECF1)
    static let secondary = Color(light: 0x56504A, dark: 0xAAB2BF)
    static let tertiary = Color(light: 0x6E675F, dark: 0x8B93A0)
    /// Text on a button filled with a mix's colour or red.
    static let onColor = Color(light: 0xFFFFFF, dark: 0x121418)
    /// Text on a strip's tag colour, which is light in both themes.
    static let onTag = Color(hex: 0x121418)

    /// The mix that goes to the call, and the one in your headphones. Darker
    /// in the light theme, so that they still read as text on white.
    static let call = Color(light: 0xC2560A, dark: 0xFF8A3D)
    static let ears = Color(light: 0x0A7EA0, dark: 0x38C8E8)
    static let mute = Color(light: 0xD23A2F, dark: 0xFF5A4F)
    static let running = Color(light: 0x23A35E, dark: 0x3DDC84)

    static let meterLow = Color(light: 0x22B865, dark: 0x2FD27A)
    static let meterMid = Color(light: 0xE0B020, dark: 0xF2C94C)
    static let meterHigh = Color(light: 0xE5483D, dark: 0xFF5A4F)

    // Knobs and fader caps.
    static let knobTrack = Color(light: 0xE2DDD5, dark: 0x2A2F37)
    static let knobBody = Color(light: 0xFFFFFF, dark: 0x2A2F37)
    static let knobEdge = Color(light: 0xCBC4BA, dark: 0x3A404A)
    static let capTop = Color(light: 0xFFFFFF, dark: 0x4A515C)
    static let capMiddle = Color(light: 0xF5F3EF, dark: 0x2E333B)
    static let capBottom = Color(light: 0xE3DFD8, dark: 0x23272E)
    static let capEdge = Color(light: 0xC7C0B6, dark: 0x3A404A)

    /// Strips are told apart by a colour along their top edge.
    static let tags: [Color] = [0xF5C542, 0xEF6F8E, 0xC29BFF, 0x8FA8FF, 0x7BE0A4, 0x5AD1E0, 0xFFA77A]
        .map { Color(hex: $0) }
}

extension Color {
    init(hex: UInt32) {
        self.init(nsColor: NSColor(hex: hex))
    }

    /// A colour that follows the appearance it is drawn in.
    init(light: UInt32, dark: UInt32) {
        self.init(nsColor: NSColor(name: nil) { appearance in
            NSColor(hex: appearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua ? dark : light)
        })
    }
}

extension NSColor {
    convenience init(hex: UInt32) {
        self.init(srgbRed: CGFloat(hex >> 16 & 0xFF) / 255, green: CGFloat(hex >> 8 & 0xFF) / 255,
                  blue: CGFloat(hex & 0xFF) / 255, alpha: 1)
    }
}

/// The choice in View › Appearance.
enum Appearance: String, CaseIterable, Identifiable {
    case system, light, dark

    static let key = "Appearance"

    var id: Self { self }
    var title: String { self == .system ? "Same as the Mac" : rawValue.capitalized }
    var scheme: ColorScheme? {
        switch self {
        case .system: return nil
        case .light: return .light
        case .dark: return .dark
        }
    }
}

extension Font {
    /// Narrow type for names and values on the strips.
    static func console(_ size: CGFloat, weight: Font.Weight = .semibold) -> Font {
        .system(size: size, weight: weight).width(.condensed)
    }
}

/// Where a level sits on a fader or meter, 0 at the bottom to 1 at the top.
/// The scale runs from -60 dB to +12 dB and gives the range people use most,
/// -10 dB to +12 dB, the top 38 %, as on a mixing desk.
enum LevelScale {
    static let range: ClosedRange<Float> = -60 ... 12
    static let marks: [Float] = [12, 6, 0, -5, -10, -20, -30, -40, -60]

    static func position(_ db: Float) -> CGFloat {
        let db = min(max(db, range.lowerBound), range.upperBound)
        let f: Float
        if db >= -10 { f = 0.62 + (db + 10) / 22 * 0.38 }
        else if db >= -30 { f = 0.30 + (db + 30) / 20 * 0.32 }
        else { f = (db + 60) / 30 * 0.30 }
        return CGFloat(f)
    }

    static func level(_ position: CGFloat) -> Float {
        let p = Float(min(max(position, 0), 1))
        if p >= 0.62 { return -10 + (p - 0.62) / 0.38 * 22 }
        if p >= 0.30 { return -30 + (p - 0.30) / 0.32 * 20 }
        return -60 + p / 0.30 * 30
    }

    static func markText(_ db: Float) -> String {
        db > 0 ? "+\(Int(db))" : db == 0 ? "0" : "−\(Int(-db))"
    }
}

/// Text for a level in dB, as meters and faders show it.
func dbText(_ db: Float) -> String {
    if db <= -60 { return "−∞" }
    let rounded = (db * 10).rounded() / 10
    let value = String(format: "%.1f", abs(rounded))
    return rounded > 0 ? "+\(value)" : rounded < 0 ? "−\(value)" : "0.0"
}

/// Pan or balance as people read it: C, L40, R100.
func panText(_ pan: Float) -> String {
    let value = Int((pan * 100).rounded())
    if value == 0 { return "C" }
    return value < 0 ? "L\(-value)" : "R\(value)"
}
