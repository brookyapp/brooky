// BrookyApp.swift — the app: the mixer window, and a small mixer in the
// menu bar. Closing the window leaves mixing running; the menu bar mixer
// brings the window back, or quits.

import AppKit
import SwiftUI

@main
struct BrookyApp: App {
    @NSApplicationDelegateAdaptor private var delegate: AppDelegate
    @State private var model = Self.makeModel()
    @AppStorage(Appearance.key) private var appearance = Appearance.system

    private static func makeModel() -> MixerModel {
        #if DEBUG
        // For development: `-PreviewData YES` (a disabled argument in the
        // Xcode scheme) opens the window on the previews' made-up mix.
        // `-PreviewEars NO` shows it without the headphone mix.
        let defaults = UserDefaults.standard
        if defaults.bool(forKey: "PreviewData") {
            return .preview(ears: defaults.object(forKey: "PreviewEars") == nil || defaults.bool(forKey: "PreviewEars"))
        }
        #endif
        return MixerModel()
    }

    var body: some Scene {
        Window("Brooky", id: "main") {
            Group {
                #if DEBUG
                // For development: `-PreviewMenuBar YES` shows the menu bar
                // mixer in the window, where it can be looked at and snapshotted.
                if UserDefaults.standard.bool(forKey: "PreviewMenuBar") {
                    MenuBarMixer()
                } else {
                    ContentView().frame(minWidth: 900, minHeight: 600)
                }
                #else
                ContentView().frame(minWidth: 900, minHeight: 600)
                #endif
            }
            .environment(model)
            .preferredColorScheme(appearance.scheme)
        }
        .defaultSize(width: 1280, height: 800)
        .windowToolbarStyle(.unified)
        .commands {
            CommandGroup(after: .toolbar) {
                Picker("Appearance", selection: $appearance) {
                    ForEach(Appearance.allCases) { Text($0.title).tag($0) }
                }
            }
        }

        MenuBarExtra {
            MenuBarMixer()
                .environment(model)
                .preferredColorScheme(appearance.scheme)
        } label: {
            Image(nsImage: MenuBarGlyph.image)
                .accessibilityLabel(model.running ? "Brooky, mixing" : "Brooky, stopped")
        }
        .menuBarExtraStyle(.window)
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    // Mixing goes on in the menu bar once the window is closed.
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationDidFinishLaunching(_ notification: Notification) {
        // For development: `open build/Brooky.app --args -SnapshotPath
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
        guard let window = NSApp.windows.first(where: {
                  $0.isVisible && $0.styleMask.contains(.titled) && $0.contentView != nil
              }),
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
