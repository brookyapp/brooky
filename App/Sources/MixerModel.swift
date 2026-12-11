// MixerModel.swift — the app's state, and the one place that talks to the
// engine. Views change `inputs` and `monitorUID`; reconcile() turns every
// change into the smallest change of the running session: a strip's settings
// go to the engine live, and only a different set of devices restarts it.

import AVFoundation
import AppKit
import BrookyEngine
import Foundation
import Observation
import ServiceManagement

/// Meter levels, kept apart from the rest so that their 30 updates a second
/// redraw only the meters.
@MainActor @Observable
final class Meters {
    /// Per input UID, per channel, in dBFS.
    var inputs: [String: [Float]] = [:]
    var send: [Float] = [Meters.floor, Meters.floor]
    var monitor: [Float] = [Meters.floor, Meters.floor]

    static let floor: Float = -90

    func reset() {
        inputs = [:]
        send = [Meters.floor, Meters.floor]
        monitor = [Meters.floor, Meters.floor]
    }

    /// A peak shown at once, falling back at 24 dB a second.
    static func follow(_ shown: Float, peak: Float, seconds: Float) -> Float {
        let db = peak > 0 ? max(20 * log10(peak), floor) : floor
        return max(db, shown - 24 * seconds)
    }
}

enum MicrophoneAccess {
    case granted, denied, undetermined

    static var current: MicrophoneAccess {
        switch AVCaptureDevice.authorizationStatus(for: .audio) {
        case .authorized: return .granted
        case .notDetermined: return .undetermined
        default: return .denied
        }
    }

    static func openSettings() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone") {
            NSWorkspace.shared.open(url)
        }
    }
}

@MainActor @Observable
final class MixerModel {
    // What the user set up.
    var inputs: [InputSettings] = [] { didSet { reconcile(); scheduleSave() } }
    var monitorUID: String? { didSet { if monitorUID != oldValue { reconcile(); scheduleSave() } } }
    /// Each bus's own level, on top of every strip's.
    var sendLevelDb: Float = 0 { didSet { if sendLevelDb != oldValue { reconcile(); scheduleSave() } } }
    var monitorLevelDb: Float = 0 { didSet { if monitorLevelDb != oldValue { reconcile(); scheduleSave() } } }

    // What the app sees.
    private(set) var devices: [AudioDevice] = []
    private(set) var driver: DriverState = .current
    private(set) var microphone: MicrophoneAccess = MicrophoneAccess.current
    private(set) var running = false
    private(set) var starting = false
    /// Why a running session had to stop, for the user.
    private(set) var problem: String?
    /// Why the last action failed, for the user.
    var error: String?
    private(set) var status: [String: InputStatus] = [:]
    private(set) var sendBus: BusInfo?
    private(set) var monitorBus: BusInfo?
    let meters = Meters()

    /// Installing or removing the audio device, which waits for a password.
    private(set) var changingDriver = false
    /// The user put off updating the audio device until the next launch.
    var driverUpdateLater = false
    /// Whether macOS opens Brooky when the user logs in.
    private(set) var openAtLogin = false

    /// `defaults write io.github.joeyave.brooky ShowTestDevices -bool YES`,
    /// or `--args -ShowTestDevices YES` when opening the app: offers a test
    /// tone as an input and the driver's hidden sink as a silent monitor.
    let showTestDevices = UserDefaults.standard.bool(forKey: "ShowTestDevices")

    @ObservationIgnored private var session: EngineSession?
    @ObservationIgnored private var sessionInputs: [String] = []      // input UIDs, in session order
    @ObservationIgnored private var sessionMonitor: String?
    /// Strip settings as the engine has them, by the strip's id in the app.
    @ObservationIgnored private var applied: [UUID: (engineID: UInt32, input: Int, strip: StripSettings)] = [:]
    /// The bus levels the engine's strips were given.
    @ObservationIgnored private var appliedLevels: (send: Float, monitor: Float) = (0, 0)
    /// The monitor device last used, for turning the headphone mix back on.
    @ObservationIgnored private var lastMonitorUID: String?
    @ObservationIgnored private var meterTask: Task<Void, Never>?
    @ObservationIgnored private var deviceTask: Task<Void, Never>?
    /// Whether the user wants to be mixing: set by Start, cleared by Stop,
    /// but not when a device going away stops the session. Saved, so that
    /// Brooky opened at login carries on where the user left it.
    @ObservationIgnored private var wantsMixing = false { didSet { if wantsMixing != oldValue { scheduleSave() } } }
    /// False until the saved setup is loaded, and always in previews.
    @ObservationIgnored private var persists = false
    @ObservationIgnored private var saveTask: Task<Void, Never>?

    static let testToneUID = "test-tone-44100"

    init() {
        refreshDevices()
        load()
        persists = true
        openAtLogin = SMAppService.mainApp.status == .enabled
        deviceTask = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(for: .seconds(2))
                self?.refreshDevices()
            }
        }
        // Carry on mixing, unless that would ask for a permission or the
        // audio device is missing: an app opened at login should not
        // greet the user with a dialog.
        if wantsMixing, driver != .missing,
           microphone == .granted || !inputs.contains(where: { $0.testToneRate == nil }) {
            Task { await start() }
        }
    }

    #if DEBUG
    /// Set by preview(...): no Core Audio, no engine, made-up figures.
    @ObservationIgnored private var isPreview = false

    private init(previewDevices: [AudioDevice]) {
        isPreview = true
        devices = previewDevices
        microphone = .granted
    }
    #endif

    // MARK: Devices

    var inputDevices: [AudioDevice] {
        var list = devices.filter { $0.inputChannels > 0 && !$0.isMixerOutput }
        if showTestDevices {
            list.append(AudioDevice(uid: Self.testToneUID, name: "Test tone", inputChannels: 2, outputChannels: 0,
                                    sampleRate: 44_100, transport: "test", isBuiltIn: false, isMixerOutput: false))
        }
        return list
    }

    var outputDevices: [AudioDevice] {
        var list = devices.filter { $0.outputChannels > 0 }
        if showTestDevices {
            list.append(AudioDevice(uid: Engine.sinkUID, name: "Brooky Sink (silent, for tests)", inputChannels: 0,
                                    outputChannels: 2, sampleRate: 48_000, transport: "virtual", isBuiltIn: false,
                                    isMixerOutput: false))
        }
        return list
    }

    // MARK: The headphone mix

    /// Whether there is a headphone mix (the monitor bus) at all. Without it
    /// the app makes only the mix that goes to the call.
    var earsOn: Bool { monitorUID != nil }

    func setEars(_ on: Bool) {
        if on {
            guard monitorUID == nil else { return }
            monitorUID = lastMonitorUID.flatMap { uid in outputDevices.contains { $0.uid == uid } ? uid : nil }
                ?? defaultMonitorUID
        } else if let uid = monitorUID {
            lastMonitorUID = uid
            monitorUID = nil
        }
    }

    /// Headphones are more likely on an audio interface than on the Mac,
    /// whose speakers sit next to its microphone: prefer an outside device.
    private var defaultMonitorUID: String? {
        let real = outputDevices.filter { !$0.isMixerOutput && $0.uid != Engine.sinkUID }
        return (real.first { !$0.isBuiltIn && $0.transport != "virtual" } ?? real.first)?.uid
    }

    func isConnected(_ input: InputSettings) -> Bool {
        input.testToneRate != nil || devices.contains { $0.uid == input.uid }
    }

    func refreshDevices() {
        let now = Engine.devices()
        if now != devices { devices = now }
        let state = Engine.driverState()
        if state != driver { driver = state }
        let access = MicrophoneAccess.current
        if access != microphone { microphone = access }
    }

    func add(_ device: AudioDevice) {
        guard !inputs.contains(where: { $0.uid == device.uid }) else { return }
        var input = InputSettings.new(for: device)
        if device.uid == Self.testToneUID { input.testToneRate = device.sampleRate }
        inputs.append(input)
    }

    func remove(inputUID: String) { inputs.removeAll { $0.uid == inputUID } }

    // MARK: Session

    var canStart: Bool { driver != .missing && !inputs.isEmpty && !starting }

    func start() async {
        guard !running, !starting else { return }
        error = nil
        problem = nil
        #if DEBUG
        if isPreview {
            running = true
            return
        }
        #endif
        starting = true
        defer { starting = false }

        // Recording needs the user's permission; without it macOS hands the
        // app silence. Ask before the first start, not at launch.
        if inputs.contains(where: { $0.testToneRate == nil }) {
            if MicrophoneAccess.current == .undetermined {
                _ = await AVCaptureDevice.requestAccess(for: .audio)
            }
            microphone = MicrophoneAccess.current
            if microphone != .granted {
                error = "Brooky may not use the microphone, so it would only record silence. "
                    + "Allow it in System Settings › Privacy & Security › Microphone."
                return
            }
        }

        do {
            var strips: [am_strip] = []
            var ids: [UUID: (engineID: UInt32, input: Int, strip: StripSettings)] = [:]
            for (index, input) in inputs.enumerated() {
                for strip in input.strips {
                    ids[strip.id] = (UInt32(strips.count), index, strip)
                    strips.append(strip.engineStrip(input: index, sendLevelDb: sendLevelDb,
                                                    monitorLevelDb: monitorLevelDb))
                }
            }
            let made = try EngineSession(inputs: inputs.map(\.engineInput), strips: strips, monitorUID: monitorUID)
            try made.start()
            session = made
            sessionInputs = inputs.map(\.uid)
            sessionMonitor = monitorUID
            applied = ids
            appliedLevels = (sendLevelDb, monitorLevelDb)
            sendBus = BusInfo(rate: made.rate(.send), bufferFrames: made.bufferFrames(.send))
            monitorBus = made.monitoring ? BusInfo(rate: made.rate(.monitor), bufferFrames: made.bufferFrames(.monitor)) : nil
            running = true
            wantsMixing = true
            startMeters()
            // Anything changed while the session was being built.
            reconcile()
        } catch {
            self.error = error.localizedDescription
        }
    }

    /// Stops mixing. `byUser` is false when the app stops on its own (a
    /// device went away, the set of devices changed, the audio device is
    /// being installed), so that the user's wish to be mixing is kept.
    func stop(byUser: Bool = true) {
        if byUser { wantsMixing = false }
        meterTask?.cancel()
        meterTask = nil
        session?.stop()
        session = nil
        applied = [:]
        running = false
        status = [:]
        sendBus = nil
        monitorBus = nil
        meters.reset()
    }

    /// Brings the running session in line with `inputs` and `monitorUID`.
    private func reconcile() {
        guard running, let session else { return }
        if inputs.isEmpty {
            stop()
            return
        }
        if inputs.map(\.uid) != sessionInputs || monitorUID != sessionMonitor {
            // Another set of devices: the engine cannot change those while it
            // runs, so build the session anew. A moment of silence.
            stop(byUser: false)
            Task { await start() }
            return
        }
        var present = Set<UUID>()
        let levelsChanged = appliedLevels != (sendLevelDb, monitorLevelDb)
        appliedLevels = (sendLevelDb, monitorLevelDb)
        do {
            for (index, input) in inputs.enumerated() {
                for strip in input.strips {
                    present.insert(strip.id)
                    let engineStrip = strip.engineStrip(input: index, sendLevelDb: sendLevelDb,
                                                        monitorLevelDb: monitorLevelDb)
                    if let known = applied[strip.id] {
                        guard known.strip != strip || levelsChanged else { continue }
                        try session.setStrip(known.engineID, engineStrip)
                        applied[strip.id] = (known.engineID, index, strip)
                    } else {
                        let id = try session.addStrip(engineStrip)
                        applied[strip.id] = (id, index, strip)
                    }
                }
            }
        } catch {
            self.error = error.localizedDescription
        }
        for (key, known) in applied where !present.contains(key) {
            session.removeStrip(known.engineID)
            applied[key] = nil
        }
    }

    // MARK: Saved setup

    /// What is kept between launches, by device UID (docs/design.md, §6).
    private struct Setup: Codable {
        var inputs: [InputSettings]
        var monitorUID: String?
        var lastMonitorUID: String?
        var sendLevelDb: Float
        var monitorLevelDb: Float
        var mixing: Bool
    }

    private static let setupKey = "Setup"

    private func load() {
        guard let data = UserDefaults.standard.data(forKey: Self.setupKey),
              let setup = try? JSONDecoder().decode(Setup.self, from: data) else { return }
        // The test tone is offered only with ShowTestDevices; without it, an
        // input that cannot be added again would be confusing.
        inputs = setup.inputs.filter { $0.testToneRate == nil || showTestDevices }
        monitorUID = setup.monitorUID
        lastMonitorUID = setup.lastMonitorUID
        sendLevelDb = setup.sendLevelDb
        monitorLevelDb = setup.monitorLevelDb
        wantsMixing = setup.mixing
    }

    /// Saves half a second after the last change, so that a fader being
    /// dragged is written once it stops.
    private func scheduleSave() {
        guard persists else { return }
        saveTask?.cancel()
        saveTask = Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(500))
            guard !Task.isCancelled else { return }
            self?.save()
        }
    }

    private func save() {
        let setup = Setup(inputs: inputs, monitorUID: monitorUID, lastMonitorUID: lastMonitorUID,
                          sendLevelDb: sendLevelDb, monitorLevelDb: monitorLevelDb, mixing: wantsMixing)
        if let data = try? JSONEncoder().encode(setup) {
            UserDefaults.standard.set(data, forKey: Self.setupKey)
        }
    }

    // MARK: The audio device

    /// Installs or updates the audio device from inside the app: one
    /// password, and all sound on the Mac stops for about a second.
    func installDriver() async {
        await changeDriver { try await DriverInstaller.install() }
    }

    func removeDriver() async {
        await changeDriver { try await DriverInstaller.remove() }
    }

    private func changeDriver(_ change: () async throws -> Bool) async {
        guard !changingDriver else { return }
        changingDriver = true
        defer { changingDriver = false }
        error = nil
        let wasMixing = wantsMixing
        // Core Audio restarts, which would end the session anyway.
        if running { stop(byUser: false) }
        do {
            guard try await change() else { return }   // cancelled
            // Core Audio takes a moment to come back with the new device.
            for _ in 0..<20 {
                try? await Task.sleep(for: .milliseconds(500))
                refreshDevices()
                if driver == .current { break }
            }
            driverUpdateLater = false
            if wasMixing, driver != .missing { await start() }
        } catch {
            self.error = error.localizedDescription
        }
    }

    // MARK: Open at login

    func setOpenAtLogin(_ on: Bool) {
        do {
            if on { try SMAppService.mainApp.register() } else { try SMAppService.mainApp.unregister() }
        } catch {
            self.error = "Could not change whether Brooky opens at login: \(error.localizedDescription)"
        }
        let status = SMAppService.mainApp.status
        openAtLogin = status == .enabled
        if on, status == .requiresApproval {
            error = "macOS wants you to allow Brooky in System Settings › General › Login Items."
            SMAppService.openSystemSettingsLoginItems()
        }
    }

    // MARK: Meters and status

    private func startMeters() {
        meterTask?.cancel()
        meterTask = Task { [weak self] in
            var tick = 0
            var last = ContinuousClock.now
            while !Task.isCancelled {
                try? await Task.sleep(for: .milliseconds(33))
                let now = ContinuousClock.now
                let elapsed = Float((now - last) / .seconds(1))
                last = now
                guard let self, self.running else { return }
                self.readMeters(seconds: elapsed)
                if tick % 15 == 0 { self.readStatus() }
                tick += 1
            }
        }
    }

    private func readMeters(seconds: Float) {
        guard let session else { return }
        var levels: [String: [Float]] = [:]
        for (index, uid) in sessionInputs.enumerated() {
            let shown = meters.inputs[uid] ?? []
            levels[uid] = (0..<session.inputChannels(index)).map { channel in
                Meters.follow(channel < shown.count ? shown[channel] : Meters.floor,
                              peak: session.takeInputPeak(index, channel: channel), seconds: seconds)
            }
        }
        meters.inputs = levels
        meters.send = (0..<2).map { Meters.follow(meters.send[$0], peak: session.takeMixPeak(.send, side: $0), seconds: seconds) }
        meters.monitor = (0..<2).map {
            Meters.follow(meters.monitor[$0], peak: session.takeMixPeak(.monitor, side: $0), seconds: seconds)
        }
    }

    private func readStatus() {
        guard let session else { return }
        if let problem = session.problem {
            // A device went away or changed its rate: this session cannot go
            // on. Say why, and leave starting again to the user.
            stop(byUser: false)
            self.problem = problem
            refreshDevices()
            return
        }
        var now: [String: InputStatus] = [:]
        for (index, uid) in sessionInputs.enumerated() {
            now[uid] = InputStatus(send: session.stats(index, bus: .send),
                                   monitor: session.monitoring ? session.stats(index, bus: .monitor) : nil)
        }
        if now != status { status = now }
    }

    func dismissProblem() { problem = nil }

    /// Gaps and skips of all inputs together: zero while all is well.
    var dropouts: Int {
        status.values.reduce(0) { sum, s in
            sum + [s.send, s.monitor].compactMap { $0 }.reduce(0) { $0 + Int($1.gaps) + Int($1.skips) }
        }
    }

    /// The longest way from an input into a bus, in milliseconds.
    func latency(_ bus: Bus) -> Double? {
        let all = status.values.compactMap { bus == .send ? $0.send : $0.monitor }.filter(\.running)
        return all.map(\.latency_ms).max()
    }
}

#if DEBUG
extension MixerModel {
    /// A model for SwiftUI previews, made from PreviewSamples.swift. When
    /// `running`, the meters and the inputs' figures are filled in as if a
    /// session were going; nothing changes them, and Start or Stop only
    /// switch how the window looks.
    static func preview(inputs: [InputSettings] = InputSettings.previewMix, running: Bool = true,
                        ears: Bool = true, driver: DriverState = .current, problem: String? = nil,
                        error: String? = nil) -> MixerModel {
        let model = MixerModel(previewDevices: AudioDevice.previewDevices)
        model.inputs = inputs
        model.monitorUID = ears ? AudioDevice.previewHeadphones.uid : nil
        model.monitorLevelDb = -6
        model.driver = driver
        model.problem = problem
        model.error = error
        guard running else { return model }

        model.running = true
        model.sendBus = BusInfo(rate: 48_000, bufferFrames: 512)
        model.monitorBus = ears ? BusInfo(rate: 48_000, bufferFrames: 128) : nil
        for (index, input) in inputs.enumerated() {
            model.meters.inputs[input.uid] = (0..<input.channels).map { -9 - Float(7 * $0 + 11 * index) }
            var send = am_input_stats()
            send.running = true
            send.resampled = !AudioDevice.previewDevices.contains { $0.uid == input.uid && $0.isBuiltIn }
            send.drift_ppm = send.resampled ? -12.4 + 20 * Double(index) : 0
            send.latency_ms = 14.1
            var monitor = send
            monitor.latency_ms = 6.3
            model.status[input.uid] = InputStatus(send: send, monitor: ears ? monitor : nil)
        }
        model.meters.send = [-12.5, -14]
        model.meters.monitor = [-15, -16.5]
        return model
    }
}
#endif
