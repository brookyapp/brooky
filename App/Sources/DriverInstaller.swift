// DriverInstaller.swift — installs, updates and removes the audio device
// (docs/design.md, §5). The driver ships inside the app, in
// Contents/Library/Audio; installing it takes one administrator password.
//
// The steps that run as root are written out here, not read from a file:
// nothing a user could change on disk gets run with the password. The only
// input is the driver bundle, and that is copied into a folder only root can
// write to and its signature checked there, before it replaces anything.
// `make install-driver` (scripts/install-driver-dev.sh) does the same for
// development.

import Foundation

enum DriverInstaller {
    static let halFolder = "/Library/Audio/Plug-Ins/HAL"
    /// Names the driver had before the project was called Brooky. Left in
    /// place, an old one would publish a second pair of devices.
    static let formerNames = ["AudioMixer.driver"]

    /// The driver inside this app, or nil in a build without one (Xcode's).
    static var bundledDriver: URL? {
        let folder = Bundle.main.bundleURL.appending(path: "Contents/Library/Audio", directoryHint: .isDirectory)
        let found = (try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)) ?? []
        return found.first {
            $0.pathExtension == "driver"
                && FileManager.default.fileExists(atPath: $0.appending(path: "Contents/Info.plist").path)
        }
    }

    static var canInstall: Bool { bundledDriver != nil }

    enum Failure: LocalizedError {
        case noDriverInside
        case failed(String)

        var errorDescription: String? {
            switch self {
            case .noDriverInside:
                "This build of Brooky has no audio device inside. Run `make install-driver` in the project folder."
            case .failed(let message): message
            }
        }
    }

    /// Copies the driver into place, replacing any older one, and restarts
    /// Core Audio: every app's sound stops for about a second. Returns false
    /// when the user cancelled the password prompt.
    static func install() async throws -> Bool {
        guard let driver = bundledDriver else { throw Failure.noDriverInside }
        // The signature is checked against the ID this app was built with,
        // not one read from the bundle, which is only as trusted as the disk.
        return try await runAsAdministrator(installScript(driver: driver, id: Engine.driverBundleID),
                                            prompt: "Brooky wants to install its audio device, “Brooky Out”.")
    }

    /// The root steps of install(): stage, check the signature, swap,
    /// restart Core Audio. `hal` is a parameter so that the steps can be
    /// tried out on a scratch folder.
    static func installScript(driver: URL, id: String, hal: String = halFolder) -> String {
        let name = driver.lastPathComponent
        return """
            set -e
            HAL=\(quoted(hal))
            NAME=\(quoted(name))
            STAGE="${HAL:?}/.${NAME:?}.new"
            OLD="${HAL:?}/.${NAME:?}.old"
            /bin/mkdir -p "$HAL"
            /bin/rm -rf "$STAGE" "$OLD"
            /usr/bin/ditto \(quoted(driver.path)) "$STAGE"
            /usr/sbin/chown -R root:wheel "$STAGE"
            /bin/chmod -R go-w "$STAGE"
            if ! /usr/bin/codesign --verify --strict -R=\(quoted("identifier \"\(id)\"")) "$STAGE"; then
                /bin/rm -rf "$STAGE"
                echo "The audio device inside Brooky is not signed as expected; nothing was installed." >&2
                exit 1
            fi
            if [ -e "$HAL/$NAME" ]; then /bin/mv "$HAL/$NAME" "$OLD"; fi
            /bin/mv "$STAGE" "$HAL/$NAME"
            /bin/rm -rf "$OLD"
            \(formerNames.map { "/bin/rm -rf \"${HAL:?}\"/\(quoted($0))" }.joined(separator: "\n"))
            /usr/bin/killall coreaudiod || true
            """
    }

    /// Removes the driver and restarts Core Audio. Returns false when the
    /// user cancelled.
    static func remove() async throws -> Bool {
        let names = [bundledDriver?.lastPathComponent ?? "Brooky.driver"] + formerNames
        let script = """
            HAL=\(quoted(halFolder))
            \(names.map { "/bin/rm -rf \"${HAL:?}\"/\(quoted($0))" }.joined(separator: "\n"))
            /usr/bin/killall coreaudiod || true
            """
        return try await runAsAdministrator(script, prompt: "Brooky wants to remove its audio device, “Brooky Out”.")
    }

    /// A string as one word for /bin/sh.
    static func quoted(_ text: String) -> String {
        "'" + text.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }

    /// Runs `script` with /bin/sh as root, after macOS asks for an
    /// administrator's password in its own dialog.
    private static func runAsAdministrator(_ script: String, prompt: String) async throws -> Bool {
        func appleScriptString(_ text: String) -> String {
            "\"" + text.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"") + "\""
        }
        let source = "do shell script \(appleScriptString(script)) with prompt \(appleScriptString(prompt)) "
            + "with administrator privileges"
        return try await Task.detached {
            let process = Process()
            process.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
            process.arguments = ["-e", source]
            let errors = Pipe()
            process.standardError = errors
            process.standardOutput = FileHandle.nullDevice
            try process.run()
            let output = errors.fileHandleForReading.readDataToEndOfFile()
            process.waitUntilExit()
            if process.terminationStatus == 0 { return true }
            let message = String(decoding: output, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            // -128: the user pressed Cancel in the password dialog.
            if message.contains("(-128)") { return false }
            throw Failure.failed(cleaned(message))
        }.value
    }

    /// osascript's "0:12: execution error: <text> (1)" as just the text.
    private static func cleaned(_ message: String) -> String {
        var text = message
        if let range = text.range(of: "execution error: ") { text = String(text[range.upperBound...]) }
        if let paren = text.range(of: " (", options: .backwards), text.hasSuffix(")") {
            text = String(text[..<paren.lowerBound])
        }
        return text.isEmpty ? "The audio device could not be installed." : text
    }
}
