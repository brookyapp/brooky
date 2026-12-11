// PreviewSamples.swift — made-up devices and settings for the SwiftUI
// previews in Xcode (MixerModel.preview(...)). Debug builds only.

#if DEBUG
import Foundation

extension AudioDevice {
    static let previewInterface = AudioDevice(
        uid: "preview-interface", name: "USB Audio Interface", inputChannels: 4, outputChannels: 4,
        sampleRate: 48_000, transport: "USB", isBuiltIn: false, isMixerOutput: false)
    static let previewMicrophone = AudioDevice(
        uid: "preview-microphone", name: "MacBook Air Microphone", inputChannels: 1, outputChannels: 0,
        sampleRate: 48_000, transport: "built-in", isBuiltIn: true, isMixerOutput: false)
    static let previewHeadphones = AudioDevice(
        uid: "preview-headphones", name: "Headphones", inputChannels: 0, outputChannels: 2,
        sampleRate: 48_000, transport: "built-in", isBuiltIn: true, isMixerOutput: false)
    static let previewMixerOutput = AudioDevice(
        uid: "preview-mixer-out", name: "Brooky Out", inputChannels: 2, outputChannels: 0,
        sampleRate: 48_000, transport: "virtual", isBuiltIn: false, isMixerOutput: true)

    static let previewDevices = [previewInterface, previewMicrophone, previewHeadphones, previewMixerOutput]
}

extension StripSettings {
    /// A guitar on the interface's first pair, a little down and panned.
    static let previewGuitar: StripSettings = {
        var strip = StripSettings.stereo(0, 1)
        strip.name = "Guitar"
        strip.gainDb = -3
        strip.monitorDb = -4
        strip.pan = -0.2
        return strip
    }()

    /// A vocal microphone on input 3, kept out of the monitor mix.
    static let previewVocal: StripSettings = {
        var strip = StripSettings.mono(2)
        strip.name = "Vocal"
        strip.gainDb = 6
        strip.monitor = false
        return strip
    }()
}

extension InputSettings {
    static let previewInterface: InputSettings = {
        var input = InputSettings.new(for: .previewInterface)
        input.strips = [.previewGuitar, .previewVocal]
        return input
    }()

    static let previewMicrophone: InputSettings = {
        var input = InputSettings.new(for: .previewMicrophone)
        input.strips[0].name = "Room mic"
        input.strips[0].sendDb = -6
        return input
    }()

    static let previewMix = [previewInterface, previewMicrophone]
}
#endif
