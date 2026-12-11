// InputPicker.swift — choosing what to add to the mix: an input device, an
// app's sound, or the whole Mac's. Opens as a popover from every Add button.

import AppKit
import SwiftUI

/// A button that opens the input picker. Its label is the caller's.
struct AddInputMenu<Label: View>: View {
    @ViewBuilder var label: Label
    @State private var open = false

    var body: some View {
        Button { open.toggle() } label: { label }
            .popover(isPresented: $open, arrowEdge: .bottom) {
                InputPicker { open = false }
            }
    }
}

struct InputPicker: View {
    @Environment(MixerModel.self) private var model
    var done: () -> Void
    @State private var search = ""
    @State private var apps: [AudioApp] = []

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            TextField("Search devices and apps", text: $search)
                .textFieldStyle(.roundedBorder)
                .padding(12)
            Divider()
            ScrollView {
                VStack(alignment: .leading, spacing: 2) {
                    section("Devices")
                    let devices = model.inputDevices.filter(matches)
                    ForEach(devices) { device in
                        PickerRow(icon: .symbol(symbol(for: device)), title: device.name,
                                  detail: detail(of: device), added: added(device.uid)) {
                            model.add(device)
                            done()
                        }
                    }
                    if devices.isEmpty { empty(model.inputDevices.isEmpty ? "No input devices" : "No device matches") }

                    section("Apps")
                    if model.canCaptureApps {
                        if matches("Whole Mac") {
                            PickerRow(icon: .symbol("macbook"), title: "Whole Mac",
                                      detail: "Everything you hear, except Brooky and call apps",
                                      added: added(CaptureSource.system.inputUID)) {
                                model.add(capture: .system, name: "Whole Mac")
                                done()
                            }
                        }
                        ForEach(apps.filter { matches($0.name) }) { app in
                            PickerRow(icon: .image(app.icon), title: app.name,
                                      detail: app.playing ? "Sound on" : nil, live: app.playing,
                                      added: added(CaptureSource.app(bundleID: app.bundleID).inputUID)) {
                                model.add(capture: .app(bundleID: app.bundleID), name: app.name)
                                done()
                            }
                        }
                    } else {
                        empty("An app's sound can be added on macOS 14.2 and later.")
                    }
                }
                .padding(.horizontal, 6)
                .padding(.bottom, 8)
            }
            .frame(maxHeight: 440)
            if model.canCaptureApps {
                Divider()
                Text("The first time an app is mixed, macOS asks to allow System Audio Recording.")
                    .font(.system(size: 11))
                    .foregroundStyle(Palette.tertiary)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(12)
            }
        }
        .frame(width: 340)
        .background(Palette.window)
        .foregroundStyle(Palette.text)
        .task {
            // Apps come and go, and start and stop playing, while the picker
            // is open.
            while !Task.isCancelled {
                if #available(macOS 14.2, *) { apps = AppAudio.apps() }
                try? await Task.sleep(for: .seconds(2))
            }
        }
    }

    private func matches(_ device: AudioDevice) -> Bool { matches(device.name) }

    private func matches(_ name: String) -> Bool {
        search.isEmpty || name.localizedCaseInsensitiveContains(search)
    }

    private func added(_ uid: String) -> Bool { model.inputs.contains { $0.uid == uid } }

    private func section(_ title: String) -> some View {
        Text(title.uppercased())
            .font(.system(size: 10, weight: .semibold))
            .tracking(0.6)
            .foregroundStyle(Palette.tertiary)
            .padding(.horizontal, 8)
            .padding(.top, 12)
            .padding(.bottom, 4)
    }

    private func empty(_ text: String) -> some View {
        Text(text)
            .font(.system(size: 12))
            .foregroundStyle(Palette.tertiary)
            .padding(.horizontal, 8)
            .padding(.vertical, 6)
    }

    private func detail(of device: AudioDevice) -> String {
        var parts: [String] = []
        switch device.transport {
        case "built-in": parts.append("Built-in")
        case "test": parts.append("Test")
        case "virtual", "aggregate", "other": parts.append(device.transport.capitalized)
        default: parts.append(device.transport)
        }
        parts.append("\(device.inputChannels) in")
        if device.sampleRate > 0 { parts.append(String(format: "%g kHz", device.sampleRate / 1000)) }
        return parts.joined(separator: " · ")
    }

    private func symbol(for device: AudioDevice) -> String {
        switch device.transport {
        case "built-in": "mic"
        case "USB": "cable.connector"
        case "Bluetooth": "dot.radiowaves.left.and.right"
        case "Thunderbolt": "bolt.horizontal"
        case "Continuity": "iphone"
        case "aggregate": "square.stack.3d.down.right"
        case "virtual": "waveform.circle"
        case "test": "tuningfork"
        default: "waveform"
        }
    }
}

/// One choice in the picker.
private struct PickerRow: View {
    enum Icon {
        case symbol(String)
        case image(NSImage?)
    }

    let icon: Icon
    let title: String
    var detail: String?
    var live = false
    let added: Bool
    let action: () -> Void
    @State private var hovering = false

    var body: some View {
        Button(action: action) {
            HStack(spacing: 10) {
                iconView.frame(width: 28, height: 28)
                VStack(alignment: .leading, spacing: 1) {
                    Text(title).font(.system(size: 13)).lineLimit(1)
                    if let detail {
                        HStack(spacing: 4) {
                            if live { Circle().fill(Palette.running).frame(width: 6, height: 6) }
                            Text(detail).lineLimit(1)
                        }
                        .font(.system(size: 11))
                        .foregroundStyle(live ? Palette.running : Palette.tertiary)
                    }
                }
                Spacer(minLength: 6)
                if added {
                    Label("In the mix", systemImage: "checkmark")
                        .labelStyle(.titleAndIcon)
                        .font(.system(size: 11))
                        .foregroundStyle(Palette.tertiary)
                }
            }
            .padding(.horizontal, 8)
            .padding(.vertical, 5)
            .background(hovering && !added ? Palette.raised : .clear,
                        in: RoundedRectangle(cornerRadius: 6, style: .continuous))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .disabled(added)
        .help(live ? "\(title) has its sound output open. It may still be silent: macOS does not say how loud." : "")
        .opacity(added ? 0.6 : 1)
        .onHover { hovering = $0 }
    }

    @ViewBuilder private var iconView: some View {
        switch icon {
        case .symbol(let name):
            Image(systemName: name)
                .font(.system(size: 14))
                .foregroundStyle(Palette.secondary)
                .frame(width: 28, height: 28)
                .background(Palette.raised, in: RoundedRectangle(cornerRadius: 6, style: .continuous))
        case .image(let image):
            if let image {
                Image(nsImage: image).resizable().interpolation(.high)
            } else {
                Image(systemName: "app").font(.system(size: 18)).foregroundStyle(Palette.tertiary)
            }
        }
    }
}
