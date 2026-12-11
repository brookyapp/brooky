// Engine.swift — Swift over the engine's C interface (Engine/Bridge).
//
// Everything here is called from the main actor. The engine does its audio
// work on the devices' own threads and never waits for this side.

import BrookyEngine
import CoreAudio
import Foundation

struct AudioDevice: Identifiable, Hashable, Sendable {
    var id: String { uid }
    let uid: String
    let name: String
    let inputChannels: Int
    let outputChannels: Int
    let sampleRate: Double
    let transport: String
    let isBuiltIn: Bool
    /// "Brooky Out": the mix itself, never an input to it.
    let isMixerOutput: Bool
}

enum DriverState: Equatable, Sendable {
    case missing
    case current
    /// Installed, but not the build this app ships. `installed` is empty for
    /// drivers older than the version property.
    case different(installed: String)
}

struct EngineError: LocalizedError {
    let message: String
    var errorDescription: String? { message }
}

enum Engine {
    static let buildDriverVersion = String(cString: am_build_driver_version())
    static let driverBundleID = String(cString: am_driver_bundle_id())
    static let virtualInputName = String(cString: am_virtual_input_name())
    static let virtualInputUID = String(cString: am_virtual_input_uid())
    static let sinkUID = String(cString: am_sink_uid())

    static func devices() -> [AudioDevice] {
        let count = Int(am_list_devices(nil, 0))
        guard count > 0 else { return [] }
        var raw = [am_device](repeating: am_device(), count: count)
        let filled = Int(am_list_devices(&raw, UInt32(count)))
        return raw.prefix(min(filled, count)).map { device in
            AudioDevice(uid: text(device.uid), name: text(device.name),
                        inputChannels: Int(device.input_channels), outputChannels: Int(device.output_channels),
                        sampleRate: device.sample_rate, transport: String(cString: am_transport_name(device.transport)),
                        isBuiltIn: device.transport == kAudioDeviceTransportTypeBuiltIn,
                        isMixerOutput: device.is_mixer_output)
        }
    }

    static func driverState() -> DriverState {
        var version = [CChar](repeating: 0, count: Int(AM_TEXT_SIZE))
        let state = am_driver_status(&version, version.count)
        switch state {
        case AM_DRIVER_CURRENT: return .current
        case AM_DRIVER_DIFFERENT: return .different(installed: text(version))
        default: return .missing
        }
    }
}

/// A fixed-size C character array (imported as a tuple), as a String.
func text<T>(_ tuple: T) -> String {
    withUnsafeBytes(of: tuple) { raw in
        String(decoding: raw.prefix { $0 != 0 }, as: UTF8.self)
    }
}

func text(_ chars: [CChar]) -> String {
    String(decoding: chars.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
}

/// Calls `body` with a buffer for an error message, and returns the result
/// with whatever message it left.
private func withError<R>(_ body: (UnsafeMutablePointer<CChar>, Int) -> R) -> (R, String) {
    var buffer = [CChar](repeating: 0, count: 1024)
    let result = buffer.withUnsafeMutableBufferPointer { body($0.baseAddress!, $0.count) }
    return (result, text(buffer))
}

enum Bus {
    case send, monitor
    var raw: am_bus { self == .send ? AM_BUS_SEND : AM_BUS_MONITOR }
}

/// One running (or ready) session of the engine.
final class EngineSession {
    enum Input {
        case device(uid: String)
        case testTone(rate: Double)
    }

    private let handle: OpaquePointer

    /// The strips get ids 0, 1, … in the order given.
    init(inputs: [Input], strips: [am_strip], monitorUID: String?) throws {
        // The C strings have to outlive the call.
        let uids = inputs.map { input -> UnsafeMutablePointer<CChar>? in
            if case .device(let uid) = input { return strdup(uid) }
            return nil
        }
        defer { uids.forEach { free($0) } }
        let cInputs = zip(inputs, uids).map { input, uid -> am_input in
            switch input {
            case .device: return am_input(kind: AM_INPUT_DEVICE, device_uid: uid, test_rate: 0)
            case .testTone(let rate): return am_input(kind: AM_INPUT_TEST_TONE, device_uid: nil, test_rate: rate)
            }
        }
        let monitor = monitorUID.map { strdup($0) } ?? nil
        defer { free(monitor) }

        let (made, message) = withError { error, size in
            cInputs.withUnsafeBufferPointer { inputsPointer in
                strips.withUnsafeBufferPointer { stripsPointer in
                    var desc = am_session_desc(inputs: inputsPointer.baseAddress, input_count: UInt32(cInputs.count),
                                               strips: stripsPointer.baseAddress, strip_count: UInt32(strips.count),
                                               monitor_uid: monitor, buffer_frames: 0)
                    return am_session_create(&desc, error, size)
                }
            }
        }
        guard let made else { throw EngineError(message: message) }
        handle = made
    }

    deinit { am_session_destroy(handle) }

    func start() throws {
        let (ok, message) = withError { am_session_start(handle, $0, $1) }
        if !ok { throw EngineError(message: message) }
    }

    func stop() { am_session_stop(handle) }

    func addStrip(_ strip: am_strip) throws -> UInt32 {
        var strip = strip
        let (id, message) = withError { am_session_add_strip(handle, &strip, $0, $1) }
        if id < 0 { throw EngineError(message: message) }
        return UInt32(id)
    }

    func setStrip(_ id: UInt32, _ strip: am_strip) throws {
        var strip = strip
        let (ok, message) = withError { am_session_set_strip(handle, id, &strip, $0, $1) }
        if !ok { throw EngineError(message: message) }
    }

    func removeStrip(_ id: UInt32) { am_session_remove_strip(handle, id) }

    var monitoring: Bool { am_session_monitoring(handle) }
    func rate(_ bus: Bus) -> Double { am_session_rate(handle, bus.raw) }
    func bufferFrames(_ bus: Bus) -> Int { Int(am_session_buffer_frames(handle, bus.raw)) }
    func inputChannels(_ input: Int) -> Int { Int(am_session_input_channels(handle, UInt32(input))) }

    /// Highest absolute sample since the last call.
    func takeInputPeak(_ input: Int, channel: Int) -> Float {
        am_session_take_input_peak(handle, UInt32(input), UInt32(channel))
    }

    func takeMixPeak(_ bus: Bus, side: Int) -> Float { am_session_take_mix_peak(handle, bus.raw, UInt32(side)) }

    func stats(_ input: Int, bus: Bus) -> am_input_stats? {
        var stats = am_input_stats()
        return am_session_input_stats(handle, UInt32(input), bus.raw, &stats) ? stats : nil
    }

    /// Whether an input's device, or the monitor device, is still there; a
    /// lost one is silent while the rest goes on.
    func inputPresent(_ input: Int) -> Bool { am_session_input_present(handle, UInt32(input)) }
    var monitorPresent: Bool { am_session_monitor_present(handle) }
    /// Attaches to a device that came back; false if the session has to be
    /// rebuilt for it.
    func reopenInput(_ input: Int) -> Bool { am_session_reopen_input(handle, UInt32(input)) }
    func reopenMonitor() -> Bool { am_session_reopen_monitor(handle) }

    /// Nil while the session can go on.
    var problem: String? {
        var buffer = [CChar](repeating: 0, count: 1024)
        let length = am_session_problem(handle, &buffer, buffer.count)
        return length == 0 ? nil : text(buffer)
    }
}
