# Brooky build. See docs/roadmap.md.
#
#   make                   build everything
#   make test              test-driver and test-engine: needs no hardware and no sudo
#   make driver            build build/Brooky.driver (universal)
#   make test-driver       run the driver against a fake Core Audio host
#   make test-engine       run the engine tests (SANITIZE=thread or address,undefined)
#   make test-engine-long  the same plus two simulated hours of drifting clocks (minutes)
#   make mixer             build build/mixer: the engine as a command-line tool
#   make probe             build build/probe: end-to-end check of the installed driver
#   make test-e2e          route test audio through the installed driver and check it
#   make signing-cert      make the certificate builds are signed with (once per Mac)
#   make sign              sign the driver (SIGN_IDENTITY: that certificate, else ad-hoc "-")
#   make install-driver    sign, then install into /Library/Audio/Plug-Ins/HAL (sudo)
#   make uninstall-driver  remove it again (sudo)
#   make app               build build/Brooky.app: the SwiftUI app (universal)
#   make run-app           build it and open it
#   make dmg               build build/Brooky-VERSION.dmg: the app to drag into Applications
#   make xcode             build the app from App/Brooky.xcodeproj instead (Debug, needs Xcode)
#   make update-key        make the key that signs updates (once, kept in your keychain)
#   make release           build/release: the zip and dmg of this version, and the appcast
#   make site              build build/site: the site of this version, to look at (needs npm)
#   make site-shots        take the pictures of the app the site shows (needs Xcode)
#   make dist              build/dist: the site and the Homebrew tap of this version
#   make publish           publish them, and the release vVERSION (needs gh)

ARCHS          ?= arm64 x86_64
# What builds are signed with: the certificate from make signing-cert when this
# Mac has it, so that macOS keeps the app's permissions from one version to the
# next (docs/design.md, §9); otherwise ad-hoc. A Developer ID can be named here.
LOCAL_IDENTITY := Brooky Local Signing
SIGN_KEYCHAIN  := $(HOME)/Library/Keychains/brooky-signing.keychain-db
SIGN_IDENTITY  ?= $(if $(wildcard $(SIGN_KEYCHAIN)),$(LOCAL_IDENTITY),-)
MIN_MACOS      := 14.0

IDENTITY := Shared/Identity.h
id = $(shell sed -n 's/^\#define $(1)  *"\(.*\)".*/\1/p' $(IDENTITY))

DRIVER_NAME         := $(call id,AM_DRIVER_NAME)
DRIVER_BUNDLE_ID    := $(call id,AM_DRIVER_BUNDLE_ID)
DRIVER_VERSION      := $(call id,AM_DRIVER_VERSION)
DRIVER_FACTORY_UUID := $(call id,AM_DRIVER_FACTORY_UUID)
DRIVER_FACTORY_FUNC := $(call id,AM_DRIVER_FACTORY_FUNC)

# The app's identity is in App/Brooky.xcconfig, which Xcode reads too.
APP_CONFIG := App/Brooky.xcconfig
setting = $(shell sed -n 's/^$(1) *= *//p' $(APP_CONFIG))

APP_NAME            := $(call setting,APP_DISPLAY_NAME)
APP_EXECUTABLE      := $(call setting,PRODUCT_NAME)
APP_BUNDLE_ID       := $(call setting,PRODUCT_BUNDLE_IDENTIFIER)
APP_VERSION         := $(call setting,MARKETING_VERSION)
APP_BUILD_NUMBER    := $(call setting,CURRENT_PROJECT_VERSION)
UPDATE_KEY          := $(call setting,SPARKLE_PUBLIC_KEY)
FEED_URL            := $(subst /$$()/,//,$(call setting,SPARKLE_FEED_URL))
ifneq ($(call setting,MACOSX_DEPLOYMENT_TARGET),$(MIN_MACOS))
$(error MACOSX_DEPLOYMENT_TARGET in $(APP_CONFIG) is not MIN_MACOS ($(MIN_MACOS)))
endif

BUILD   := build
DRIVER  := $(BUILD)/$(DRIVER_NAME).driver
DRIVER_BIN   := $(DRIVER)/Contents/MacOS/$(DRIVER_NAME)
DRIVER_PLIST := $(DRIVER)/Contents/Info.plist
DRIVER_SIGNED := $(DRIVER)/Contents/_CodeSignature/CodeResources
HARNESS := $(BUILD)/hal-harness
PROBE   := $(BUILD)/probe
MIXER   := $(BUILD)/mixer
APP     := $(BUILD)/$(APP_EXECUTABLE).app
APP_BIN      := $(APP)/Contents/MacOS/$(APP_EXECUTABLE)
APP_PLIST    := $(APP)/Contents/Info.plist
APP_SIGNED   := $(APP)/Contents/_CodeSignature/CodeResources
APP_ICON     := $(APP)/Contents/Resources/AppIcon.icns
# The driver ships inside the app, which installs it (docs/design.md, §5).
APP_DRIVER   := $(APP)/Contents/Library/Audio/$(DRIVER_NAME).driver
DMG          := $(BUILD)/$(APP_EXECUTABLE)-$(APP_VERSION).dmg
LSREGISTER   := /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister

# Sparkle, which updates the app, from its release on GitHub, checked against
# the digest GitHub publishes for it. Not kept in the repository.
SPARKLE_VERSION := 2.10.1
SPARKLE_SHA256  := 1a856d2a9edb8e628de88121d7be04cf0e2167f8641650b78fca00b14244cf27
SPARKLE_URL     := https://github.com/sparkle-project/Sparkle/releases/download/$(SPARKLE_VERSION)/Sparkle-$(SPARKLE_VERSION).tar.xz
SPARKLE         := $(BUILD)/sparkle-$(SPARKLE_VERSION)
SPARKLE_BIN     := $(SPARKLE)/Sparkle.framework/Versions/B/Sparkle
APP_SPARKLE     := $(APP)/Contents/Frameworks/Sparkle.framework

# Where releases are published (docs/design.md, §9). The code stays private;
# what users get is public, in the GitHub organization ORG:
#   ORG/ORG.github.io  the site: the page, install.sh, and appcast.xml, where
#                      the app looks for updates (SPARKLE_FEED_URL)
#   ORG/homebrew-tap   the Homebrew cask, and each version's zip and dmg as
#                      its releases
# Every version also goes to this repository's private releases, the archive.
ORG          := brookyapp
SITE_REPO    := $(ORG)/$(ORG).github.io
TAP_REPO     := $(ORG)/homebrew-tap
GITHUB_REPO  := joeyave/macos-audio-mixer
SITE_URL     := https://$(ORG).github.io
DOWNLOADS    := https://github.com/$(TAP_REPO)/releases/download/v$(APP_VERSION)
RELEASE      := $(BUILD)/release
RELEASE_ZIP  := $(RELEASE)/$(APP_EXECUTABLE)-$(APP_VERSION).zip
RELEASE_DMG  := $(RELEASE)/$(notdir $(DMG))
NOTES        := docs/releases/$(APP_VERSION).md
DIST         := $(BUILD)/dist

# Signing with something else signs everything again.
SIGN_STAMP := $(BUILD)/sign-identity
ifeq ($(SIGN_IDENTITY),$(LOCAL_IDENTITY))
UNLOCK := scripts/make-signing-cert.sh --unlock
else
UNLOCK := true
endif

ARCH_FLAGS := $(foreach a,$(ARCHS),-arch $(a))
CFLAGS := -std=c11 -Wall -Wextra -Werror -O2 -g \
          -mmacosx-version-min=$(MIN_MACOS) $(ARCH_FLAGS) -IShared
FRAMEWORKS := -framework CoreAudio -framework CoreFoundation

CXXFLAGS := -std=c++20 -Wall -Wextra -Werror -O2 -g \
            -mmacosx-version-min=$(MIN_MACOS) $(ARCH_FLAGS) -IShared -IEngine/Sources

DRIVER_SOURCES := $(wildcard Driver/Sources/*.c)

# The engine core has no Core Audio in it; Session.cpp and Hal.cpp do.
ENGINE_CORE    := Engine/Sources/Mixer.cpp Engine/Sources/Resampler.cpp Engine/Sources/EngineCore.cpp \
                  Engine/Sources/LoopProbe.cpp
ENGINE_SOURCES := $(wildcard Engine/Sources/*.cpp)
ENGINE_HEADERS := $(wildcard Engine/Sources/*.h) Shared/TestSignal.h $(IDENTITY)
ENGINE_TEST_SOURCES := $(wildcard Engine/Tests/*.cpp)

# The app: the whole engine plus its C interface (Engine/Bridge) in a static
# library, and the SwiftUI sources compiled once per architecture against it.
BRIDGE         := Engine/Bridge
ENGINE_LIB     := $(BUILD)/libengine.a
ENGINE_OBJECTS := $(patsubst %.cpp,$(BUILD)/obj/%.o,$(ENGINE_SOURCES) $(BRIDGE)/BrookyEngine.cpp)
APP_SOURCES    := $(wildcard App/Sources/*.swift)
SWIFTFLAGS     := -O -wmo -swift-version 6 -parse-as-library -I $(BRIDGE) -module-cache-path $(BUILD)/module-cache \
                  -F $(SPARKLE)
APP_FRAMEWORKS := $(FRAMEWORKS) -framework AVFoundation -framework AppKit -framework SwiftUI -lc++ \
                  -framework Sparkle -Xlinker -rpath -Xlinker @executable_path/../Frameworks

# make test-engine SANITIZE=thread builds a separate, single-architecture binary.
SANITIZE ?=
ifeq ($(SANITIZE),)
ENGINE_TESTS := $(BUILD)/engine-tests
ENGINE_TEST_FLAGS := $(CXXFLAGS)
else
ENGINE_TESTS := $(BUILD)/engine-tests-sanitized
ENGINE_TEST_FLAGS := $(filter-out $(ARCH_FLAGS),$(CXXFLAGS)) -fsanitize=$(SANITIZE) -fno-sanitize-recover=all
endif

.PHONY: all test driver test-driver test-engine test-engine-long mixer probe test-e2e signing-cert sign install-driver uninstall-driver app run-app dmg xcode site site-shots dist \
        update-key release publish clean FORCE

all: driver $(HARNESS) $(PROBE) $(MIXER) app

test: test-driver test-engine

driver: $(DRIVER_BIN) $(DRIVER_PLIST)

$(DRIVER_BIN): $(DRIVER_SOURCES) $(IDENTITY) | $(DRIVER)/Contents/MacOS
	clang $(CFLAGS) -fvisibility=hidden -bundle $(FRAMEWORKS) -o $@ $(DRIVER_SOURCES)

$(DRIVER_PLIST): Driver/Info.plist.in $(IDENTITY) | $(DRIVER)/Contents
	sed -e 's|@DRIVER_NAME@|$(DRIVER_NAME)|g' \
	    -e 's|@DRIVER_BUNDLE_ID@|$(DRIVER_BUNDLE_ID)|g' \
	    -e 's|@DRIVER_VERSION@|$(DRIVER_VERSION)|g' \
	    -e 's|@DRIVER_FACTORY_UUID@|$(DRIVER_FACTORY_UUID)|g' \
	    -e 's|@DRIVER_FACTORY_FUNC@|$(DRIVER_FACTORY_FUNC)|g' $< > $@
	plutil -lint -s $@

$(DRIVER)/Contents $(DRIVER)/Contents/MacOS:
	mkdir -p $@

$(HARNESS): Tools/hal-harness/harness.c $(IDENTITY) | $(BUILD)
	clang $(CFLAGS) $(FRAMEWORKS) -o $@ $<

$(PROBE): Tools/probe/probe.c $(IDENTITY) Shared/TestSignal.h | $(BUILD)
	clang $(CFLAGS) $(FRAMEWORKS) -o $@ $<

probe: $(PROBE)

$(BUILD)/engine-tests: $(ENGINE_TEST_SOURCES) Engine/Tests/Check.h $(ENGINE_CORE) $(ENGINE_HEADERS) | $(BUILD)
	clang++ $(ENGINE_TEST_FLAGS) -o $@ $(ENGINE_TEST_SOURCES) $(ENGINE_CORE)

$(BUILD)/engine-tests-sanitized: FORCE | $(BUILD)
	clang++ $(ENGINE_TEST_FLAGS) -o $@ $(ENGINE_TEST_SOURCES) $(ENGINE_CORE)

test-engine: $(ENGINE_TESTS)
	$(ENGINE_TESTS)

test-engine-long: $(ENGINE_TESTS)
	$(ENGINE_TESTS) --long

$(MIXER): Tools/mixer/main.cpp $(ENGINE_SOURCES) $(ENGINE_HEADERS) | $(BUILD)
	clang++ $(CXXFLAGS) $(FRAMEWORKS) -o $@ Tools/mixer/main.cpp $(ENGINE_SOURCES)

mixer: $(MIXER)

$(BUILD)/obj/%.o: %.cpp $(ENGINE_HEADERS) $(BRIDGE)/BrookyEngine.h
	@mkdir -p $(dir $@)
	clang++ $(CXXFLAGS) -I$(BRIDGE) -c -o $@ $<

$(ENGINE_LIB): $(ENGINE_OBJECTS)
	rm -f $@
	libtool -static -o $@ $^

$(SPARKLE_BIN): | $(BUILD)
	mkdir -p $(SPARKLE)
	curl --fail --location --silent --show-error --output $(SPARKLE)/sparkle.tar.xz $(SPARKLE_URL)
	echo "$(SPARKLE_SHA256)  $(SPARKLE)/sparkle.tar.xz" | shasum -a 256 -c -
	tar -xJf $(SPARKLE)/sparkle.tar.xz -C $(SPARKLE)
	rm $(SPARKLE)/sparkle.tar.xz
	touch $@

$(BUILD)/app-%/$(APP_EXECUTABLE): $(APP_SOURCES) $(ENGINE_LIB) $(BRIDGE)/BrookyEngine.h $(BRIDGE)/module.modulemap \
                                  $(SPARKLE_BIN)
	@mkdir -p $(dir $@)
	swiftc $(SWIFTFLAGS) -target $*-apple-macos$(MIN_MACOS) -o $@ $(APP_SOURCES) $(ENGINE_LIB) $(APP_FRAMEWORKS)

$(APP_BIN): $(foreach a,$(ARCHS),$(BUILD)/app-$(a)/$(APP_EXECUTABLE))
	@mkdir -p $(dir $@)
	lipo -create -output $@ $^

# App/Info.plist has Xcode's $(SETTING) placeholders; fill them in the same way.
$(APP_PLIST): App/Info.plist $(APP_CONFIG)
	@mkdir -p $(dir $@)
	sed -e 's|$$(EXECUTABLE_NAME)|$(APP_EXECUTABLE)|g' \
	    -e 's|$$(PRODUCT_BUNDLE_IDENTIFIER)|$(APP_BUNDLE_ID)|g' \
	    -e 's|$$(APP_DISPLAY_NAME)|$(APP_NAME)|g' \
	    -e 's|$$(MARKETING_VERSION)|$(APP_VERSION)|g' \
	    -e 's|$$(CURRENT_PROJECT_VERSION)|$(APP_BUILD_NUMBER)|g' \
	    -e 's|$$(MACOSX_DEPLOYMENT_TARGET)|$(MIN_MACOS)|g' \
	    -e 's|$$(SPARKLE_FEED_URL)|$(FEED_URL)|g' \
	    -e 's|$$(SPARKLE_PUBLIC_KEY)|$(UPDATE_KEY)|g' $< > $@.tmp
	@if grep -q '[$$](' $@.tmp; then echo "$@: a setting was left unfilled" >&2; exit 1; fi
	mv $@.tmp $@
	plutil -lint -s $@

# Ad-hoc signed with the hardened runtime, as a release will be, so the
# microphone entitlement is exercised during development too.
# App/Resources/AppIcon.icns is made from App/Icon/AppIcon-1024.png by
# scripts/make-app-icon.sh and kept in the repository, so a build needs no
# image tools. Xcode copies the same folder.
$(APP_ICON): App/Resources/AppIcon.icns
	@mkdir -p $(dir $@)
	cp $< $@

# The signed driver, copied whole; signed before the app, which seals it.
$(APP_DRIVER)/Contents/Info.plist: $(DRIVER_SIGNED)
	rm -rf $(APP_DRIVER)
	@mkdir -p $(dir $(APP_DRIVER))
	ditto $(DRIVER) $(APP_DRIVER)
	touch $@

# Sparkle without its XPC services, which only a sandboxed app uses, signed
# again the way the app is, innermost first.
$(APP_SPARKLE)/Versions/B/Sparkle: $(SPARKLE_BIN) $(SIGN_STAMP)
	@$(UNLOCK)
	rm -rf $(APP_SPARKLE)
	@mkdir -p $(dir $(APP_SPARKLE))
	ditto $(SPARKLE)/Sparkle.framework $(APP_SPARKLE)
	rm -rf $(APP_SPARKLE)/XPCServices $(APP_SPARKLE)/Versions/B/XPCServices
	codesign --force --sign "$(SIGN_IDENTITY)" --options runtime --timestamp=none $(APP_SPARKLE)/Versions/B/Autoupdate
	codesign --force --sign "$(SIGN_IDENTITY)" --options runtime --timestamp=none $(APP_SPARKLE)/Versions/B/Updater.app
	codesign --force --sign "$(SIGN_IDENTITY)" --options runtime --timestamp=none $(APP_SPARKLE)
	touch $@

# Under the hardened runtime a process loads only frameworks signed by its own
# team. Neither an ad-hoc signature nor our own certificate has a team, so
# such a build may not load Sparkle unless that check is off. A Developer ID
# build keeps it on.
APP_ENTITLEMENTS := $(BUILD)/$(APP_EXECUTABLE).entitlements

$(APP_ENTITLEMENTS): App/Brooky.entitlements FORCE | $(BUILD)
	cp App/Brooky.entitlements $@.tmp
	@case "$(SIGN_IDENTITY)" in "Developer ID"*) ;; *) \
	    /usr/libexec/PlistBuddy -c 'Add :com.apple.security.cs.disable-library-validation bool true' $@.tmp;; esac
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

$(APP_SIGNED): $(APP_BIN) $(APP_PLIST) $(APP_ICON) $(APP_DRIVER)/Contents/Info.plist $(APP_SPARKLE)/Versions/B/Sparkle \
               $(APP_ENTITLEMENTS) $(SIGN_STAMP)
	@$(UNLOCK)
	codesign --force --sign "$(SIGN_IDENTITY)" --options runtime --timestamp=none \
	    --entitlements $(APP_ENTITLEMENTS) $(APP)
	codesign --verify --strict $(APP)
	@# A new date on the bundle and a fresh registration make Finder and the
	@# Dock show its current icon instead of one they cached earlier.
	touch $(APP)
	$(LSREGISTER) -f $(APP)

app: $(APP_SIGNED)

run-app: app
	open $(APP)

# A disk image with the app and a link to Applications. Not signed or
# notarized yet: that needs a Developer ID (docs/design.md, §9).
dmg: $(DMG)

$(DMG): $(APP_SIGNED)
	rm -rf $(BUILD)/dmg $@
	mkdir -p $(BUILD)/dmg
	ditto $(APP) $(BUILD)/dmg/$(APP_EXECUTABLE).app
	ln -s /Applications $(BUILD)/dmg/Applications
	hdiutil create -quiet -volname "$(APP_NAME)" -srcfolder $(BUILD)/dmg -fs HFS+ -format UDZO -ov $@
	rm -rf $(BUILD)/dmg
	hdiutil verify -quiet $@

# Updates (docs/design.md, §9). The key that signs them is made once and
# stays in the login keychain; its public half goes into App/Brooky.xcconfig,
# and every build of the app carries it. Without it the app has no updater.
update-key: $(SPARKLE_BIN)
	$(SPARKLE)/bin/generate_keys
	key=$$($(SPARKLE)/bin/generate_keys -p) && \
	    sed -i '' "s|^SPARKLE_PUBLIC_KEY *=.*|SPARKLE_PUBLIC_KEY = $$key|" $(APP_CONFIG)
	@echo "The public key is in $(APP_CONFIG) now: commit it."

# The zip is what the app downloads to update itself, the dmg is for a first
# install. Raise MARKETING_VERSION and CURRENT_PROJECT_VERSION before each one,
# and write docs/releases/VERSION.md: the release notes, which the app also
# shows when it offers the update.
release: $(DMG)
	@test -n "$(UPDATE_KEY)" || { echo "There is no update key yet: run make update-key." >&2; exit 1; }
	@test "$(FEED_URL)" = "$(SITE_URL)/appcast.xml" || \
	    { echo "SPARKLE_FEED_URL in $(APP_CONFIG) is not $(SITE_URL)/appcast.xml." >&2; exit 1; }
	@test -f $(NOTES) || { echo "Write $(NOTES) first." >&2; exit 1; }
	rm -rf $(RELEASE)
	mkdir -p $(RELEASE)
	ditto -c -k --sequesterRsrc --keepParent $(APP) $(RELEASE_ZIP)
	cp $(NOTES) $(RELEASE_ZIP:.zip=.md)
	$(SPARKLE)/bin/generate_appcast --embed-release-notes \
	    --download-url-prefix $(DOWNLOADS)/ --link $(SITE_URL)/ $(RELEASE)
	rm $(RELEASE_ZIP:.zip=.md)
	cp $(DMG) $(RELEASE_DMG)
	ls -l $(RELEASE)

# build/dist: the site and the tap as they will be published, made from
# Distribution/ with this version's addresses and digests filled in.
FILL = sed -e 's|@VERSION@|$(APP_VERSION)|g' -e 's|@MIN_MACOS@|$(MIN_MACOS)|g' \
           -e 's|@BUNDLE_ID@|$(APP_BUNDLE_ID)|g' \
           -e 's|@ZIP_URL@|$(DOWNLOADS)/$(notdir $(RELEASE_ZIP))|g' \
           -e 's|@DMG_URL@|$(DOWNLOADS)/$(notdir $(RELEASE_DMG))|g' \
           -e "s|@ZIP_SHA256@|$$(shasum -a 256 $(RELEASE_ZIP) | cut -d' ' -f1)|g" \
           -e "s|@DMG_SHA256@|$$(shasum -a 256 $(RELEASE_DMG) | cut -d' ' -f1)|g"

# The site is an Astro project in Distribution/site (README there): it is
# built with this version's number and download address. npm ci installs the
# versions in its package-lock.json.
SITE_SRC  := Distribution/site
SITE_ENV  := BROOKY_VERSION=$(APP_VERSION) BROOKY_MIN_MACOS=$(MIN_MACOS) \
             BROOKY_DMG_URL=$(DOWNLOADS)/$(notdir $(RELEASE_DMG))
SITE_DEPS := $(SITE_SRC)/node_modules/.package-lock.json

$(SITE_DEPS): $(SITE_SRC)/package-lock.json
	cd $(SITE_SRC) && npm ci --no-audit --no-fund

site: $(SITE_DEPS)
	cd $(SITE_SRC) && $(SITE_ENV) npx astro build --silent --outDir $(abspath $(BUILD))/site
	@echo "Built $(BUILD)/site. To look at it: cd $(SITE_SRC) && npx astro preview --outDir $(abspath $(BUILD))/site"

# The pictures in Distribution/site/src/assets: the Debug app on the
# previews' made-up mix, in dark and light. Take them again when the app's
# look changes, and commit them.
site-shots: xcode $(SITE_DEPS)
	scripts/site-shots.sh $(BUILD)/xcode/Build/Products/Debug/Brooky.app $(BUILD)/shots
	cd $(SITE_SRC) && node scripts/crop-shots.mjs $(abspath $(BUILD))/shots

dist: $(SITE_DEPS)
	@test -f $(RELEASE)/appcast.xml || { echo "Run make release first." >&2; exit 1; }
	rm -rf $(DIST)
	cd $(SITE_SRC) && $(SITE_ENV) npx astro build --silent --outDir $(abspath $(DIST))/site
	mkdir -p $(DIST)/tap/Casks
	$(FILL) Distribution/site/install.sh > $(DIST)/site/install.sh
	cp $(RELEASE)/appcast.xml $(DIST)/site/
	@# Served as they are, without GitHub Pages' Jekyll.
	touch $(DIST)/site/.nojekyll
	$(FILL) Distribution/tap/Casks/brooky.rb > $(DIST)/tap/Casks/brooky.rb
	cp Distribution/tap/README.md $(DIST)/tap/
	@! grep -rnI '@[A-Z0-9_]*@' $(DIST) || { echo "Something in $(DIST) was not filled in." >&2; exit 1; }

# Needs gh, logged in with access to ORG. The tap first, then its release with
# the files, then the site, whose appcast tells installed copies to update.
publish: dist
	scripts/publish-repo.sh $(TAP_REPO) $(DIST)/tap "$(APP_NAME) $(APP_VERSION)"
	gh release create v$(APP_VERSION) --repo $(TAP_REPO) --target main --title "$(APP_NAME) $(APP_VERSION)" \
	    --notes-file $(NOTES) $(RELEASE_ZIP) $(RELEASE_DMG)
	scripts/publish-repo.sh $(SITE_REPO) $(DIST)/site "$(APP_NAME) $(APP_VERSION)"
	gh release create v$(APP_VERSION) --repo $(GITHUB_REPO) --target main --title "$(APP_NAME) $(APP_VERSION)" \
	    --notes-file $(NOTES) $(RELEASE_ZIP) $(RELEASE_DMG) $(RELEASE)/appcast.xml

# The same app from App/Brooky.xcodeproj, Debug, with the SwiftUI previews
# compiled in: checks that the Xcode project still builds.
xcode:
	xcodebuild -project App/Brooky.xcodeproj -scheme Brooky -configuration Debug \
	    -destination 'platform=macOS,arch=$(shell uname -m)' -derivedDataPath $(BUILD)/xcode -quiet build

test-e2e: $(MIXER) $(PROBE)
	scripts/test-e2e.sh $(MIXER) $(PROBE)

$(BUILD):
	mkdir -p $@

$(SIGN_STAMP): FORCE | $(BUILD)
	@echo '$(SIGN_IDENTITY)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm $@.tmp; else mv $@.tmp $@; fi

signing-cert:
	scripts/make-signing-cert.sh

test-driver: driver $(HARNESS)
	$(HARNESS) $(DRIVER)

sign: $(DRIVER_SIGNED)

$(DRIVER_SIGNED): $(DRIVER_BIN) $(DRIVER_PLIST) $(SIGN_STAMP)
	@$(UNLOCK)
	codesign --force --sign "$(SIGN_IDENTITY)" --options runtime --timestamp=none $(DRIVER)
	codesign --verify --strict --verbose=2 $(DRIVER)

install-driver: sign
	sudo scripts/install-driver-dev.sh $(DRIVER)

uninstall-driver:
	sudo scripts/uninstall-driver-dev.sh $(DRIVER_NAME).driver

clean:
	rm -rf $(BUILD)
