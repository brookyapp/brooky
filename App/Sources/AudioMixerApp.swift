// AudioMixerApp.swift — the app: one window. Closing it quits, which stops
// mixing; running in the menu bar comes later.

import AppKit
import SwiftUI

@main
struct AudioMixerApp: App {
    @NSApplicationDelegateAdaptor private var delegate: AppDelegate
    @State private var model = Self.makeModel()

    private static func makeModel() -> MixerModel {
        #if DEBUG
        // For development: `-PreviewData YES` (a disabled argument in the
        // Xcode scheme) opens the window on the previews' made-up mix.
        if UserDefaults.standard.bool(forKey: "PreviewData") { return .preview() }
        #endif
        return MixerModel()
    }

    var body: some Scene {
        Window("Audio Mixer", id: "main") {
            ContentView()
                .environment(model)
                .frame(minWidth: 860, minHeight: 560)
        }
        .defaultSize(width: 1080, height: 760)
        .windowToolbarStyle(.unified)
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func applicationDidFinishLaunching(_ notification: Notification) {
        // For development: `open build/AudioMixer.app --args -SnapshotPath
        // /some/file.png` keeps a picture of the window there, renewed every
        // second, for checking the layout from a script. The app draws its
        // own window, which needs no screen-recording permission; system
        // materials (the sidebar's, the bottom bar's) come out flat.
        if let path = UserDefaults.standard.string(forKey: "SnapshotPath") {
            Task { @MainActor in
                while true {
                    try? await Task.sleep(for: .seconds(1))
                    Self.snapshot(to: URL(fileURLWithPath: path))
                }
            }
        }
    }

    @MainActor private static func snapshot(to url: URL) {
        guard let window = NSApp.windows.first(where: { $0.isVisible && $0.contentView != nil }),
              let view = window.contentView?.superview ?? window.contentView,
              let layer = view.layer else { return }
        let scale = window.backingScaleFactor
        let size = view.bounds.size
        guard let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(size.width * scale),
                                         pixelsHigh: Int(size.height * scale), bitsPerSample: 8, samplesPerPixel: 4,
                                         hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
                                         bytesPerRow: 0, bitsPerPixel: 0),
              let context = NSGraphicsContext(bitmapImageRep: rep) else { return }
        let cg = context.cgContext
        cg.setFillColor(NSColor.windowBackgroundColor.cgColor)
        cg.fill(CGRect(x: 0, y: 0, width: size.width * scale, height: size.height * scale))
        cg.scaleBy(x: scale, y: scale)
        layer.render(in: cg)
        try? rep.representation(using: .png, properties: [:])?.write(to: url, options: .atomic)
    }
}
