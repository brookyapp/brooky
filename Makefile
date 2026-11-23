# Audio Mixer build. See docs/roadmap.md.
#
#   make driver            build build/AudioMixer.driver (universal)
#   make test-driver       run the driver against a fake Core Audio host
#   make probe             build build/probe: end-to-end check of the installed driver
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

ARCH_FLAGS := $(foreach a,$(ARCHS),-arch $(a))
CFLAGS := -std=c11 -Wall -Wextra -Werror -O2 -g \
          -mmacosx-version-min=$(MIN_MACOS) $(ARCH_FLAGS) -IShared
FRAMEWORKS := -framework CoreAudio -framework CoreFoundation

DRIVER_SOURCES := $(wildcard Driver/Sources/*.c)

.PHONY: all driver test-driver probe sign install-driver uninstall-driver clean

all: driver $(HARNESS) $(PROBE)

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

$(PROBE): Tools/probe/probe.c $(IDENTITY) | $(BUILD)
	clang $(CFLAGS) $(FRAMEWORKS) -o $@ $<

probe: $(PROBE)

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
