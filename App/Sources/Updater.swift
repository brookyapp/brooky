// Updater.swift — finding a newer Brooky and installing it, with Sparkle.
// Updates are zips on the project's GitHub releases, listed in an appcast
// there and signed with a key only the maintainer has (docs/design.md, §9).
// Sparkle asks on the second launch whether to look for updates by itself.

import Foundation
import Observation
#if canImport(Sparkle)
import Sparkle
#endif

@MainActor @Observable
final class Updater {
    static let shared = Updater()

    /// Whether this build can update itself: `make app` builds Sparkle in,
    /// and the app carries the public half of the signing key. The Xcode
    /// build has no updater.
    let isAvailable: Bool
    /// False while Sparkle is already busy with a check or an update.
    private(set) var canCheck = false

    #if canImport(Sparkle)
    @ObservationIgnored private var controller: SPUStandardUpdaterController?
    @ObservationIgnored private var watch: NSKeyValueObservation?
    #endif

    private init() {
        let key = Bundle.main.object(forInfoDictionaryKey: "SUPublicEDKey") as? String ?? ""
        #if canImport(Sparkle)
        guard !key.isEmpty else {
            isAvailable = false
            return
        }
        let controller = SPUStandardUpdaterController(startingUpdater: true, updaterDelegate: nil,
                                                      userDriverDelegate: nil)
        isAvailable = true
        canCheck = controller.updater.canCheckForUpdates
        self.controller = controller
        watch = controller.updater.observe(\.canCheckForUpdates, options: [.new]) { [weak self] _, change in
            let can = change.newValue ?? false
            Task { @MainActor in self?.canCheck = can }
        }
        #else
        isAvailable = false
        #endif
    }

    /// Looks now and shows what it finds, even "You're up to date".
    func check() {
        #if canImport(Sparkle)
        controller?.checkForUpdates(nil)
        #endif
    }
}
