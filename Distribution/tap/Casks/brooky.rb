cask "brooky" do
  version "@VERSION@"
  sha256 "@DMG_SHA256@"

  url "https://github.com/brookyapp/homebrew-tap/releases/download/v#{version}/Brooky-#{version}.dmg"
  name "Brooky"
  desc "Mixer for calls: microphone, audio interfaces and apps into one input"
  homepage "https://brookyapp.github.io/"

  livecheck do
    url "https://brookyapp.github.io/appcast.xml"
    strategy :sparkle
  end

  auto_updates true
  depends_on macos: :sonoma

  app "Brooky.app"

  # Brooky is not notarized yet, so a quarantined copy would be stopped the
  # first time it opens. The download was checked against the sha256 above.
  postflight_steps do
    run "/usr/bin/xattr",
        args:           ["-dr", "com.apple.quarantine", "{{appdir}}/Brooky.app"],
        writable_paths: ["{{appdir}}/Brooky.app"]
  end

  # The audio device the app installed, and Core Audio restarted without it.
  uninstall_postflight_steps do
    remove "/Library/Audio/Plug-Ins/HAL/Brooky.driver", recursive: true, sudo: true
    run "/usr/bin/killall", args: ["coreaudiod"], sudo: true, must_succeed: false
  end

  uninstall quit: "@BUNDLE_ID@"

  zap trash: [
    "~/Library/Caches/@BUNDLE_ID@",
    "~/Library/HTTPStorages/@BUNDLE_ID@",
    "~/Library/Preferences/@BUNDLE_ID@.plist",
  ]
end
