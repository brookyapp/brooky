// MixerModel.swift — the app's state, and the one place that talks to the
// engine. Views change `inputs` and `monitorUID`; reconcile() turns every
// change into the smallest change of the running session: a strip's settings
// go to the engine live, and only a different set of devices restarts it.

import AVFoundation
import AppKit
import BrookyEngine
import CoreAudio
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
    var inputs: [InputSettings] = [] { didSet { syncCaptures(); reconcile(); scheduleSave() } }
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
    /// Another app (Zoom, OBS, …) is recording from "Brooky Out".
    private(set) var listened = false
    /// Mixing was started because an app began listening, not by Start; it
    /// stops again a few seconds after the last app stops.
    private(set) var startedByListener = false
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
    /// Inputs whose device came back and that wait, muted, for their sound
    /// to flow again; then they fade in.
    @ObservationIgnored private var rejoining: Set<String> = []
    /// Failed tries to attach again to a device that is back, by input UID;
    /// "monitor" for the monitor device.
    @ObservationIgnored private var reopenTries: [String: Int] = [:]
    /// When the session was last built anew because a device went away.
    @ObservationIgnored private var lastRebuild: ContinuousClock.Instant?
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
    /// The taps behind app and whole-Mac inputs (AppCapture, macOS 14.2+),
    /// by input UID.
    @ObservationIgnored private var captures: [String: AnyObject] = [:]
    /// Watching "Brooky Out" for apps that record from it.
    @ObservationIgnored private var listenerWatch: (device: AudioObjectID, block: AudioObjectPropertyListenerBlock)?
    /// The user pressed Stop while an app was listening: leave it stopped
    /// until that app stops listening.
    @ObservationIgnored private var stoppedWhileListened = false
    @ObservationIgnored private var autoStopTask: Task<Void, Never>?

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
           microphone == .granted || !inputs.contains(where: \.needsMicrophone) {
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
        if input.capture != nil { return captures[input.uid] != nil }
        return input.testToneRate != nil || devices.contains { $0.uid == input.uid }
    }

    // MARK: Starting by itself

    /// Start, as the user asks for it: mixing then stays on until Stop.
    func startByUser() async {
        startedByListener = false
        autoStopTask?.cancel()
        await start()
    }

    /// Follows whether an app records from "Brooky Out", and starts or
    /// stops mixing with it. Called with every device refresh, since the
    /// device changes when the driver is installed again.
    private func watchListeners() {
        let device = CoreAudioObject.device(uid: Engine.virtualInputUID)
        if listenerWatch?.device != device {
            if let old = listenerWatch {
                var address = Self.runningSomewhere
                AudioObjectRemovePropertyListenerBlock(old.device, &address, DispatchQueue.main, old.block)
                listenerWatch = nil
            }
            if let device {
                let block: AudioObjectPropertyListenerBlock = { [weak self] _, _ in
                    MainActor.assumeIsolated { self?.updateListened() }
                }
                var address = Self.runningSomewhere
                if AudioObjectAddPropertyListenerBlock(device, &address, DispatchQueue.main, block) == noErr {
                    listenerWatch = (device, block)
                }
            }
        }
        updateListened()
    }

    /// What the status says while not mixing.
    var idleStatus: String {
        if canStart, !(listened && stoppedWhileListened) { return "Ready · starts when an app listens" }
        return "Stopped"
    }

    var idleHelp: String {
        guard canStart else { return "Add an input and install the audio device to mix into “\(Engine.virtualInputName)”." }
        if listened && stoppedWhileListened {
            return "Stopped while an app is listening. It starts by itself again the next time an app listens."
        }
        return "Mixing starts by itself when an app such as Zoom or OBS uses “\(Engine.virtualInputName)”, "
            + "and stops a few seconds after it stops. Start mixes now, for setting levels."
    }

    private static var runningSomewhere: AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(mSelector: kAudioDevicePropertyDeviceIsRunningSomewhere,
                                   mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    }

    private func updateListened() {
        let now = listenerWatch.map { (CoreAudioObject($0.device).value(kAudioDevicePropertyDeviceIsRunningSomewhere,
                                                                         as: UInt32.self) ?? 0) != 0 } ?? false
        guard now != listened else { return }
        listened = now
        #if DEBUG
        if isPreview { return }
        #endif
        if now {
            autoStopTask?.cancel()
            guard !running, !starting, !stoppedWhileListened, canStart else { return }
            startedByListener = true
            Task { await start() }
        } else {
            stoppedWhileListened = false
            guard startedByListener else { return }
            // A call app may close and reopen the device when it changes
            // settings; wait a little before stopping.
            autoStopTask?.cancel()
            autoStopTask = Task { [weak self] in
                try? await Task.sleep(for: .seconds(5))
                guard let self, !Task.isCancelled, !self.listened, self.startedByListener else { return }
                self.stop(byUser: false)
                self.startedByListener = false
            }
        }
    }

    func refreshDevices() {
        // The private devices behind app inputs are Brooky's own business.
        let now = Engine.devices().filter { !$0.uid.hasPrefix(Self.capturePrefix) }
        let changed = now != devices
        if changed { devices = now }
        if #available(macOS 14.2, *) {
            for capture in captures.values { (capture as? AppCapture)?.update() }
        }
        let state = Engine.driverState()
        if state != driver { driver = state }
        let access = MicrophoneAccess.current
        if access != microphone { microphone = access }
        watchListeners()
        // A device that was missing when mixing started may be here now.
        if changed { reconcile() }
    }

    func add(_ device: AudioDevice) {
        guard !inputs.contains(where: { $0.uid == device.uid }) else { return }
        var input = InputSettings.new(for: device)
        if device.uid == Self.testToneUID { input.testToneRate = device.sampleRate }
        inputs.append(input)
    }

    func remove(inputUID: String) { inputs.removeAll { $0.uid == inputUID } }

    // MARK: Apps and the whole Mac

    static let capturePrefix = "io.github.joeyave.brooky.capture."

    /// Whether this Mac can capture an app's sound (macOS 14.2 and later).
    var canCaptureApps: Bool {
        if #available(macOS 14.2, *) { return true }
        return false
    }

    func add(capture source: CaptureSource, name: String) {
        guard !inputs.contains(where: { $0.uid == source.inputUID }) else { return }
        inputs.append(.new(capture: source, name: name))
    }

    /// Makes a tap for every captured input that has none, and ends those
    /// no input uses any more.
    private func syncCaptures() {
        #if DEBUG
        if isPreview { return }
        #endif
        guard #available(macOS 14.2, *) else { return }
        let wanted = Dictionary(inputs.compactMap { input in input.capture.map { (input.uid, $0) } },
                                uniquingKeysWith: { first, _ in first })
        for (uid, capture) in captures where wanted[uid] == nil {
            (capture as? AppCapture)?.close()
            captures[uid] = nil
        }
        for (uid, source) in wanted where captures[uid] == nil {
            do {
                captures[uid] = try AppCapture(source: source)
            } catch {
                self.error = error.localizedDescription
            }
        }
    }

    /// What the engine opens for an input.
    private func engineInput(_ input: InputSettings) throws -> EngineSession.Input {
        if let rate = input.testToneRate { return .testTone(rate: rate) }
        if input.capture != nil {
            guard #available(macOS 14.2, *), let capture = captures[input.uid] as? AppCapture else {
                throw EngineError(message: "“\(input.name)” cannot be listened to on this Mac.")
            }
            return .device(uid: capture.deviceUID)
        }
        return .device(uid: input.uid)
    }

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
        if inputs.contains(where: \.needsMicrophone) {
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

        // A capture device made a moment ago may not be listed yet.
        if #available(macOS 14.2, *) {
            for _ in 0..<30 where !captures.values.allSatisfy({ ($0 as? AppCapture)?.isReady ?? true }) {
                try? await Task.sleep(for: .milliseconds(100))
            }
        }

        // Mix what is there; a device that is missing joins when it turns up.
        let present = inputs.filter(isConnected)
        guard !present.isEmpty else {
            error = inputs.count == 1 ? "“\(inputs[0].name)” is not connected."
                : "None of the inputs is connected."
            return
        }
        let monitor = monitorUID.flatMap { uid in outputDevices.contains { $0.uid == uid } ? uid : nil }

        do {
            var strips: [am_strip] = []
            var ids: [UUID: (engineID: UInt32, input: Int, strip: StripSettings)] = [:]
            for (index, input) in present.enumerated() {
                for strip in input.strips {
                    ids[strip.id] = (UInt32(strips.count), index, strip)
                    strips.append(strip.engineStrip(input: index, sendLevelDb: sendLevelDb,
                                                    monitorLevelDb: monitorLevelDb))
                }
            }
            let made = try EngineSession(inputs: present.map(engineInput), strips: strips, monitorUID: monitor)
            try made.start()
            session = made
            sessionInputs = present.map(\.uid)
            sessionMonitor = monitor
            rejoining = []
            reopenTries = [:]
            applied = ids
            appliedLevels = (sendLevelDb, monitorLevelDb)
            sendBus = BusInfo(rate: made.rate(.send), bufferFrames: made.bufferFrames(.send))
            monitorBus = made.monitoring ? BusInfo(rate: made.rate(.monitor), bufferFrames: made.bufferFrames(.monitor)) : nil
            running = true
            // Only Start is remembered for the next launch; mixing for a
            // listening app follows that app.
            if !startedByListener { wantsMixing = true }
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
        if byUser {
            wantsMixing = false
            startedByListener = false
            autoStopTask?.cancel()
            if listened { stoppedWhileListened = true }
        }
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
        // An input or monitor device that went away stays in the session,
        // silent, until it is back; one that was missing at the start
        // joins by building the session anew.
        let wantedInputs = inputs.filter { isConnected($0) || sessionInputs.contains($0.uid) }.map(\.uid)
        let wantedMonitor = monitorUID.flatMap { uid in
            uid == sessionMonitor || outputDevices.contains { $0.uid == uid } ? uid : nil
        }
        if wantedInputs != sessionInputs || wantedMonitor != sessionMonitor {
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
            for input in inputs {
                guard let index = sessionInputs.firstIndex(of: input.uid) else { continue }
                for strip in input.strips {
                    present.insert(strip.id)
                    var engineStrip = strip.engineStrip(input: index, sendLevelDb: sendLevelDb,
                                                        monitorLevelDb: monitorLevelDb)
                    if rejoining.contains(input.uid) { engineStrip.mute = true }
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
            // This session cannot go on: the driver went away, or the device
            // that is both an input and the headphones did. Build it anew
            // without what is missing; if that keeps happening, say why and
            // leave starting again to the user.
            let recent = lastRebuild.map { $0.duration(to: .now) < .seconds(5) } ?? false
            stop(byUser: false)
            refreshDevices()
            if recent {
                self.problem = problem
            } else {
                lastRebuild = .now
                Task { await start() }
            }
            return
        }
        followLostDevices(session)
        var now: [String: InputStatus] = [:]
        for (index, uid) in sessionInputs.enumerated() {
            now[uid] = InputStatus(send: session.stats(index, bus: .send),
                                   monitor: session.monitoring ? session.stats(index, bus: .monitor) : nil)
        }
        if now != status { status = now }
    }

    /// An input or monitor device that went away is silent while the rest
    /// goes on. Once it is listed again, attach to it again; an input fades
    /// in when its sound flows. If it came back different (another sample
    /// rate), build the session anew, which takes a moment of silence.
    private func followLostDevices(_ session: EngineSession) {
        var rebuild = false
        for (index, uid) in sessionInputs.enumerated() {
            if rejoining.contains(uid), session.stats(index, bus: .send)?.running ?? true {
                rejoining.remove(uid)
                applyStrips(of: uid, index: index, session)
            }
            guard !session.inputPresent(index),
                  let input = inputs.first(where: { $0.uid == uid }), isConnected(input) else { continue }
            if session.reopenInput(index) {
                reopenTries[uid] = nil
                rejoining.insert(uid)
                applyStrips(of: uid, index: index, session)
            } else {
                reopenTries[uid, default: 0] += 1
                if reopenTries[uid, default: 0] >= 3 { rebuild = true }
            }
        }
        if let uid = sessionMonitor, !session.monitorPresent, outputDevices.contains(where: { $0.uid == uid }) {
            if session.reopenMonitor() {
                reopenTries["monitor"] = nil
            } else {
                reopenTries["monitor", default: 0] += 1
                if reopenTries["monitor", default: 0] >= 3 { rebuild = true }
            }
        }
        if rebuild {
            stop(byUser: false)
            Task { await start() }
        }
    }

    /// Gives the engine an input's strips again: muted while it rejoins.
    private func applyStrips(of uid: String, index: Int, _ session: EngineSession) {
        guard let input = inputs.first(where: { $0.uid == uid }) else { return }
        for strip in input.strips {
            guard let known = applied[strip.id] else { continue }
            var engineStrip = strip.engineStrip(input: index, sendLevelDb: sendLevelDb, monitorLevelDb: monitorLevelDb)
            if rejoining.contains(uid) { engineStrip.mute = true }
            try? session.setStrip(known.engineID, engineStrip)
        }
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
