// MenuBarGlyph.swift — the menu bar icon: the app icon's knob, a level ring
// open at the bottom with a sound wave inside, drawn as a template image so
// macOS tints it for a light or dark menu bar.

import AppKit

@MainActor
enum MenuBarGlyph {
    static let image: NSImage = {
        let size = NSSize(width: 18, height: 18)
        let image = NSImage(size: size, flipped: false) { _ in
            let center = NSPoint(x: 9, y: 9)

            // The ring's track, faint, then its filled part up to about two
            // o'clock, as on the icon. Angles run counterclockwise from three
            // o'clock; the gap is at the bottom.
            func arc(to end: CGFloat, alpha: CGFloat) {
                let path = NSBezierPath()
                path.appendArc(withCenter: center, radius: 7.6, startAngle: 225, endAngle: end, clockwise: true)
                path.lineWidth = 1.8
                path.lineCapStyle = .round
                NSColor.black.withAlphaComponent(alpha).setStroke()
                path.stroke()
            }
            arc(to: -45, alpha: 0.35)
            arc(to: 30, alpha: 1)

            // Two periods of a wave across the middle.
            let wave = NSBezierPath()
            wave.lineWidth = 1.4
            wave.lineCapStyle = .round
            wave.lineJoinStyle = .round
            var x: CGFloat = 4.6
            wave.move(to: NSPoint(x: x, y: 9))
            for half in 0..<4 {
                let peak: CGFloat = half % 2 == 0 ? 2.0 : -2.0
                wave.curve(to: NSPoint(x: x + 2.2, y: 9),
                           controlPoint1: NSPoint(x: x + 0.55, y: 9 + peak),
                           controlPoint2: NSPoint(x: x + 1.65, y: 9 + peak))
                x += 2.2
            }
            NSColor.black.setStroke()
            wave.stroke()
            return true
        }
        image.isTemplate = true
        image.accessibilityDescription = "Brooky"
        return image
    }()
}
