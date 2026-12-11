// AppAudio.swift — an app's sound, or the whole Mac's, as an input.
//
// macOS 14.2 and later can "tap" the sound that chosen processes play
// (Core Audio process taps). A tap is placed in a private aggregate device,
// which only Brooky can see; the engine then reads that device like any
// other input, on its own clock, resampled and followed for drift.
//
// The tap is made when the input is added and lasts while it is in the mix.
// An app may play from more than one process (browsers play from helpers,
// started when the first sound plays), so the processes are looked up again
// every time the device list is refreshed; when they change, a new tap
// replaces the old one inside the same device, and mixing goes on.
//
// The first time sound is read from a tap, macOS asks the user to allow
// "System Audio Recording" (NSAudioCaptureUsageDescription in Info.plist).

import AppKit
import CoreAudio
import Darwin

/// What a captured input listens to.
enum CaptureSource: Codable, Hashable, Sendable {
    /// One app, by bundle ID, with the processes that play for it.
    case app(bundleID: String)
    /// Everything played on the Mac, except Brooky and the call apps.
    case system

    var inputUID: String {
        switch self {
        case .app(let id): "app:\(id)"
        case .system: "system"
        }
    }
}

extension CaptureSource {
    /// The app's icon, or one for the whole Mac; looked up once.
    @MainActor var icon: NSImage? {
        if let known = Self.icons[self] { return known }
        let image: NSImage? = switch self {
        case .app(let id):
            NSWorkspace.shared.urlForApplication(withBundleIdentifier: id).map { NSWorkspace.shared.icon(forFile: $0.path) }
        case .system:
            NSImage(systemSymbolName: "macbook", accessibilityDescription: "Whole Mac")
        }
        Self.icons[self] = image
        return image
    }

    @MainActor private static var icons: [CaptureSource: NSImage?] = [:]
}

/// A running app as the input picker shows it.
struct AudioApp: Identifiable, Hashable {
    var id: String { bundleID }
    let bundleID: String
    let name: String
    let icon: NSImage?
    /// Has its sound output running: macOS says whether an app keeps its
    /// output open, not whether anything is heard. Browsers and apps built
    /// on them often keep it open while silent.
    let playing: Bool
}

@available(macOS 14.2, *)
enum AppAudio {
    /// Apps that carry a call: left out of the whole Mac's sound, or the
    /// other side of the call would hear itself.
    static let callApps: Set<String> = [
        "us.zoom.xos", "com.microsoft.teams2", "com.microsoft.teams", "com.apple.FaceTime",
        "com.hnc.Discord", "com.tinyspeck.slackmacgap", "Cisco-Systems.Spark", "com.cisco.webexmeetingsapp",
        "com.skype.skype", "net.whatsapp.WhatsApp", "ru.keepcoder.Telegram", "com.tdesktop.Telegram",
        "com.apple.avconferenced",
    ]

    /// One process that plays (or may play) sound, and the app it plays for.
    struct Process {
        let object: AudioObjectID
        let appBundleID: String
        let playing: Bool
    }

    /// Every process Core Audio knows, each attributed to its app.
    static func processes() -> [Process] {
        let apps = NSWorkspace.shared.runningApplications
        return CoreAudioObject.system.ids(kAudioHardwarePropertyProcessObjectList).compactMap { object in
            let pid = CoreAudioObject(object).value(kAudioProcessPropertyPID, as: pid_t.self) ?? -1
            let own = CoreAudioObject(object).string(kAudioProcessPropertyBundleID) ?? ""
            guard let app = owningApp(pid: pid, bundleID: own, among: apps) else { return nil }
            let playing = (CoreAudioObject(object).value(kAudioProcessPropertyIsRunningOutput, as: UInt32.self) ?? 0) != 0
            return Process(object: object, appBundleID: app, playing: playing)
        }
    }

    /// The app a process plays for: itself, the app whose bundle holds it
    /// (Chrome's and Electron apps' helpers), or, for WebKit's shared media
    /// process, the app it names ("Safari Graphics and Media").
    private static func owningApp(pid: pid_t, bundleID: String, among apps: [NSRunningApplication]) -> String? {
        let running = NSRunningApplication(processIdentifier: pid)
        if let url = running?.bundleURL ?? executable(of: pid), let outer = outermostApp(url),
           let id = Bundle(url: outer)?.bundleIdentifier {
            return id
        }
        guard let running else { return bundleID.isEmpty ? nil : bundleID }
        if let name = running.localizedName, name.hasSuffix(" Graphics and Media") {
            let appName = String(name.dropLast(" Graphics and Media".count))
            if let app = apps.first(where: { $0.localizedName == appName }), let id = app.bundleIdentifier { return id }
        }
        return running.bundleIdentifier ?? (bundleID.isEmpty ? nil : bundleID)
    }

    /// Where a process's program is on disk.
    private static func executable(of pid: pid_t) -> URL? {
        var buffer = [CChar](repeating: 0, count: 4 * Int(MAXPATHLEN))
        guard pid > 0, proc_pidpath(pid, &buffer, UInt32(buffer.count)) > 0 else { return nil }
        return URL(fileURLWithPath: String(decoding: buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self))
    }

    /// The outermost `.app` folder on a path, if any.
    private static func outermostApp(_ url: URL) -> URL? {
        let parts = url.standardizedFileURL.pathComponents
        guard let index = parts.firstIndex(where: { $0.hasSuffix(".app") }) else { return nil }
        return URL(fileURLWithPath: NSString.path(withComponents: Array(parts[...index])), isDirectory: true)
    }

    /// The apps to offer: every app in the Dock, and anything else that is
    /// playing sound right now, those playing first.
    static func apps() -> [AudioApp] {
        let own = Bundle.main.bundleIdentifier
        let byApp = Dictionary(grouping: processes(), by: \.appBundleID)
        var seen = Set<String>()
        var list: [AudioApp] = []
        for app in NSWorkspace.shared.runningApplications {
            guard let id = app.bundleIdentifier, id != own, !seen.contains(id) else { continue }
            let playing = byApp[id]?.contains(where: \.playing) ?? false
            guard app.activationPolicy == .regular || playing else { continue }
            seen.insert(id)
            list.append(AudioApp(bundleID: id, name: app.localizedName ?? id, icon: app.icon, playing: playing))
        }
        return list.sorted { a, b in
            a.playing != b.playing ? a.playing : a.name.localizedCaseInsensitiveCompare(b.name) == .orderedAscending
        }
    }

}

/// A tap and the private device around it. Made on the main actor; Core
/// Audio's calls here are quick property changes, not audio work.
@available(macOS 14.2, *)
@MainActor
final class AppCapture {

    let source: CaptureSource
    /// The private device's UID: what the engine opens.
    let deviceUID: String
    private var device = AudioObjectID(kAudioObjectUnknown)
    private var tap = AudioObjectID(kAudioObjectUnknown)
    private var tapped: [AudioObjectID] = []

    init(source: CaptureSource) throws {
        self.source = source
        deviceUID = MixerModel.capturePrefix + UUID().uuidString
        let (tap, uuid, objects) = try makeTap()
        let description: [String: Any] = [
            kAudioAggregateDeviceNameKey: "Brooky capture",
            kAudioAggregateDeviceUIDKey: deviceUID,
            kAudioAggregateDeviceIsPrivateKey: true,
            kAudioAggregateDeviceTapAutoStartKey: true,
            kAudioAggregateDeviceTapListKey: [[kAudioSubTapUIDKey: uuid, kAudioSubTapDriftCompensationKey: true]],
        ]
        let status = AudioHardwareCreateAggregateDevice(description as CFDictionary, &device)
        guard status == noErr else {
            AudioHardwareDestroyProcessTap(tap)
            throw EngineError(message: "Could not make a device for the app's sound (\(status)).")
        }
        self.tap = tap
        tapped = objects
    }

    /// Whether Core Audio already lists the device. A new private device
    /// shows up a moment after it is made, and the engine finds inputs by UID.
    var isReady: Bool {
        device != kAudioObjectUnknown && CoreAudioObject.device(uid: deviceUID) == device
    }

    /// Ends the tap and its device. Call before letting go of the capture.
    func close() {
        if device != kAudioObjectUnknown { AudioHardwareDestroyAggregateDevice(device) }
        if tap != kAudioObjectUnknown { AudioHardwareDestroyProcessTap(tap) }
        device = kAudioObjectUnknown
        tap = kAudioObjectUnknown
    }

    /// Follows the processes the source stands for: when they changed, a new
    /// tap takes the old one's place in the same device.
    func update() {
        guard device != kAudioObjectUnknown, wanted() != tapped else { return }
        guard let (newTap, uuid, objects) = try? makeTap() else { return }
        var list = Unmanaged.passRetained([uuid] as CFArray)
        defer { list.release() }
        var address = AudioObjectPropertyAddress(mSelector: kAudioAggregateDevicePropertyTapList,
                                                 mScope: kAudioObjectPropertyScopeGlobal,
                                                 mElement: kAudioObjectPropertyElementMain)
        let status = AudioObjectSetPropertyData(device, &address, 0, nil,
                                                UInt32(MemoryLayout<Unmanaged<CFArray>>.size), &list)
        guard status == noErr else {
            AudioHardwareDestroyProcessTap(newTap)
            return
        }
        AudioHardwareDestroyProcessTap(tap)
        tap = newTap
        tapped = objects
    }

    /// For one app, its processes; for the whole Mac, those to leave out.
    private func wanted() -> [AudioObjectID] {
        let all = AppAudio.processes()
        switch source {
        case .app(let id):
            return all.filter { $0.appBundleID == id }.map(\.object).sorted()
        case .system:
            let own = Bundle.main.bundleIdentifier
            return all.filter { $0.appBundleID == own || AppAudio.callApps.contains($0.appBundleID) }
                .map(\.object).sorted()
        }
    }

    private func makeTap() throws -> (AudioObjectID, String, [AudioObjectID]) {
        let objects = wanted()
        let description = switch source {
        case .app: CATapDescription(stereoMixdownOfProcesses: objects)
        case .system: CATapDescription(stereoGlobalTapButExcludeProcesses: objects)
        }
        description.name = "Brooky"
        description.isPrivate = true
        // The app is still heard as before; Brooky only listens.
        description.muteBehavior = .unmuted
        var tap = AudioObjectID(kAudioObjectUnknown)
        let status = AudioHardwareCreateProcessTap(description, &tap)
        guard status == noErr else {
            throw EngineError(message: "macOS would not let Brooky listen to the app (\(status)).")
        }
        return (tap, description.uuid.uuidString, objects)
    }
}

/// Small helpers for reading Core Audio object properties from Swift.
struct CoreAudioObject {
    static let system = CoreAudioObject(AudioObjectID(kAudioObjectSystemObject))
    let id: AudioObjectID

    init(_ id: AudioObjectID) { self.id = id }

    private func address(_ selector: AudioObjectPropertySelector) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal,
                                   mElement: kAudioObjectPropertyElementMain)
    }

    /// The device with this UID, if Core Audio lists it.
    static func device(uid: String) -> AudioObjectID? {
        var text = uid as CFString
        var found = AudioObjectID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout<AudioObjectID>.size)
        var a = system.address(kAudioHardwarePropertyTranslateUIDToDevice)
        let status = withUnsafeMutablePointer(to: &text) { pointer in
            AudioObjectGetPropertyData(system.id, &a, UInt32(MemoryLayout<CFString>.size), pointer, &size, &found)
        }
        return status == noErr && found != kAudioObjectUnknown ? found : nil
    }

    func ids(_ selector: AudioObjectPropertySelector) -> [AudioObjectID] {
        var a = address(selector)
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(id, &a, 0, nil, &size) == noErr, size > 0 else { return [] }
        var list = [AudioObjectID](repeating: 0, count: Int(size) / MemoryLayout<AudioObjectID>.size)
        guard AudioObjectGetPropertyData(id, &a, 0, nil, &size, &list) == noErr else { return [] }
        return Array(list.prefix(Int(size) / MemoryLayout<AudioObjectID>.size))
    }

    func string(_ selector: AudioObjectPropertySelector) -> String? {
        var a = address(selector)
        var value: Unmanaged<CFString>?
        var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(id, &a, 0, nil, &size, &value) == noErr, let value else { return nil }
        return value.takeRetainedValue() as String
    }

    func value<T>(_ selector: AudioObjectPropertySelector, as type: T.Type) -> T? {
        var a = address(selector)
        var size = UInt32(MemoryLayout<T>.size)
        let pointer = UnsafeMutablePointer<T>.allocate(capacity: 1)
        defer { pointer.deallocate() }
        guard AudioObjectGetPropertyData(id, &a, 0, nil, &size, pointer) == noErr else { return nil }
        return pointer.pointee
    }
}
