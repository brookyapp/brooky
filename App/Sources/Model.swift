// Model.swift — what the user has set up, after docs/design.md §6. Devices
// are referred to by UID only, never by name or AudioObjectID, so the setup
// still means the same device after it is unplugged and plugged back in.
// Channels count from 0 here and from 1 on screen.

import BrookyEngine
import Foundation

struct StripSettings: Identifiable, Codable, Equatable, Sendable {
    var id = UUID()
    /// What the user calls it ("Guitar"); empty shows the channels instead.
    var name = ""
    var stereo: Bool
    var left: Int
    var right: Int
    var gainDb: Float = 0
    /// -1 left … 1 right: pan for a mono strip, balance for a stereo one.
    var pan: Float = 0
    var mute = false
    var send = true
    var sendDb: Float = 0
    var monitor = true
    var monitorDb: Float = 0

    static func mono(_ channel: Int) -> StripSettings { StripSettings(stereo: false, left: channel, right: channel) }
    static func stereo(_ left: Int, _ right: Int) -> StripSettings { StripSettings(stereo: true, left: left, right: right) }

    /// The strip for the engine, taking its channels from session input
    /// `input`. A bus's own level is added to the strip's level for that bus:
    /// the engine has no master level, and every level change already moves
    /// smoothly.
    func engineStrip(input: Int, sendLevelDb: Float = 0, monitorLevelDb: Float = 0) -> am_strip {
        am_strip(input: UInt32(input), kind: stereo ? AM_STRIP_STEREO : AM_STRIP_MONO,
                 left: UInt32(left), right: UInt32(stereo ? right : left),
                 gain_db: gainDb, pan: pan, mute: mute,
                 send: send, send_db: sendDb + sendLevelDb, monitor: monitor, monitor_db: monitorDb + monitorLevelDb)
    }

    /// The channels, as users count them: "1–2" or "3".
    var channelText: String { stereo ? "\(left + 1)–\(right + 1)" : "\(left + 1)" }

    /// The name to show: the user's, or the channels.
    var title: String { name.isEmpty ? "Ch \(channelText)" : name }

    /// Keeps the channels within a device that has `channels` of them.
    mutating func fit(channels: Int) {
        let last = max(channels - 1, 0)
        left = min(left, last)
        right = min(right, last)
        if channels < 2 { stereo = false }
    }
}

/// An input in the mix, and its strips: a device, or the sound of an app or
/// of the whole Mac (AppAudio.swift).
struct InputSettings: Identifiable, Codable, Equatable, Sendable {
    var id: String { uid }
    let uid: String
    /// Remembered so the input can still be named while it is unplugged.
    var name: String
    var channels: Int
    var sampleRate: Double
    /// A pretend device for checking the app without a microphone; only
    /// offered with the ShowTestDevices default set.
    var testToneRate: Double?
    var strips: [StripSettings]
    /// Set for an app's or the whole Mac's sound; `uid` is then not a
    /// device's but the source's own ("app:com.spotify.client").
    var capture: CaptureSource?

    /// Whether recording it needs the microphone permission (a device does;
    /// a capture needs System Audio Recording instead, which macOS asks for
    /// by itself).
    var needsMicrophone: Bool { testToneRate == nil && capture == nil }

    /// One strip to start with: a stereo pair if there is one. The built-in
    /// microphone sits next to the built-in speakers, so it starts out of the
    /// monitor mix, where it would feed back.
    static func new(for device: AudioDevice) -> InputSettings {
        var strip = device.inputChannels >= 2 ? StripSettings.stereo(0, 1) : StripSettings.mono(0)
        if device.isBuiltIn { strip.monitor = false }
        return InputSettings(uid: device.uid, name: device.name, channels: device.inputChannels,
                             sampleRate: device.sampleRate, testToneRate: nil, strips: [strip])
    }

    /// An app's or the whole Mac's sound: one stereo strip. It is left out of
    /// the headphone mix to start with, as the app is heard directly anyway.
    static func new(capture: CaptureSource, name: String) -> InputSettings {
        var strip = StripSettings.stereo(0, 1)
        strip.monitor = false
        return InputSettings(uid: capture.inputUID, name: name, channels: 2, sampleRate: 48_000,
                             testToneRate: nil, strips: [strip], capture: capture)
    }

    /// The next strip a user is likely to want: the first channel after
    /// those already used, mono.
    func nextStrip() -> StripSettings {
        let used = strips.map { $0.stereo ? max($0.left, $0.right) : $0.left }.max() ?? -1
        return .mono(min(used + 1, max(channels - 1, 0)))
    }
}

/// What a running input shows: where it stands against each bus.
struct InputStatus: Equatable {
    var send: am_input_stats?
    var monitor: am_input_stats?

    static func == (a: InputStatus, b: InputStatus) -> Bool {
        same(a.send, b.send) && same(a.monitor, b.monitor)
    }

    private static func same(_ a: am_input_stats?, _ b: am_input_stats?) -> Bool {
        switch (a, b) {
        case (nil, nil): return true
        case let (x?, y?):
            return x.running == y.running && x.gaps == y.gaps && x.skips == y.skips &&
                x.drift_ppm == y.drift_ppm && x.hal_drift_ppm == y.hal_drift_ppm && x.latency_ms == y.latency_ms
        default: return false
        }
    }
}

/// The few figures shown for a bus.
struct BusInfo: Equatable {
    var rate: Double
    var bufferFrames: Int
}
