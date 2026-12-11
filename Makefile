# Audio Mixer build. See docs/roadmap.md.
#
#   make                   build everything
#   make test              test-driver and test-engine: needs no hardware and no sudo
#   make driver            build build/AudioMixer.driver (universal)
#   make test-driver       run the driver against a fake Core Audio host
#   make test-engine       run the engine tests (SANITIZE=thread or address,undefined)
#   make test-engine-long  the same plus two simulated hours of drifting clocks (minutes)
#   make mixer             build build/mixer: the engine as a command-line tool
#   make probe             build build/probe: end-to-end check of the installed driver
#   make test-e2e          route test audio through the installed driver and check it
#   make sign              sign the driver (SIGN_IDENTITY, default ad-hoc "-")
#   make install-driver    sign, then install into /Library/Audio/Plug-Ins/HAL (sudo)
#   make uninstall-driver  remove it again (sudo)

ARCHS          ?= arm64 x86_64
SIGN_IDENTITY  ?= -
MIN_MACOS      := 14.0

IDENTITY := Shared/Identity.h
id = $(shell sed -n 's/^\#define $(1)  *"\(.*\)".*/\1/p' $(IDENTITY))

DRIVER_NAME         := $(call id,AM_DRIVER_NAME)
DRIVER_BUNDLE_ID    := $(call id,AM_DRIVER_BUNDLE_ID)
DRIVER_VERSION      := $(call id,AM_DRIVER_VERSION)
DRIVER_FACTORY_UUID := $(call id,AM_DRIVER_FACTORY_UUID)
DRIVER_FACTORY_FUNC := $(call id,AM_DRIVER_FACTORY_FUNC)

BUILD   := build
DRIVER  := $(BUILD)/$(DRIVER_NAME).driver
DRIVER_BIN   := $(DRIVER)/Contents/MacOS/$(DRIVER_NAME)
DRIVER_PLIST := $(DRIVER)/Contents/Info.plist
HARNESS := $(BUILD)/hal-harness
PROBE   := $(BUILD)/probe
MIXER   := $(BUILD)/mixer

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

# make test-engine SANITIZE=thread builds a separate, single-architecture binary.
SANITIZE ?=
ifeq ($(SANITIZE),)
ENGINE_TESTS := $(BUILD)/engine-tests
ENGINE_TEST_FLAGS := $(CXXFLAGS)
else
ENGINE_TESTS := $(BUILD)/engine-tests-sanitized
ENGINE_TEST_FLAGS := $(filter-out $(ARCH_FLAGS),$(CXXFLAGS)) -fsanitize=$(SANITIZE) -fno-sanitize-recover=all
endif

.PHONY: all test driver test-driver test-engine test-engine-long mixer probe test-e2e sign install-driver uninstall-driver clean FORCE

all: driver $(HARNESS) $(PROBE) $(MIXER)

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

test-e2e: $(MIXER) $(PROBE)
	scripts/test-e2e.sh $(MIXER) $(PROBE)

$(BUILD):
	mkdir -p $@

test-driver: driver $(HARNESS)
	$(HARNESS) $(DRIVER)

sign: driver
	codesign --force --sign "$(SIGN_IDENTITY)" --options runtime --timestamp=none $(DRIVER)
	codesign --verify --strict --verbose=2 $(DRIVER)

install-driver: sign
	sudo scripts/install-driver-dev.sh $(DRIVER)

uninstall-driver:
	sudo scripts/uninstall-driver-dev.sh $(DRIVER_NAME).driver

clean:
	rm -rf $(BUILD)
