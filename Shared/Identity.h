// Identity.h — every user-visible name and identifier of the project.
//
// This is the single source of truth. The Makefile reads the AM_DRIVER_*
// values from this file to fill in the driver's Info.plist, so keep each
// definition on one line in the form:  #define NAME "value"
//
// Zoom and other apps remember devices by UID. Once a release ships, the
// device UIDs below must never change.

#ifndef AM_IDENTITY_H
#define AM_IDENTITY_H

// Driver bundle
#define AM_DRIVER_NAME          "AudioMixer"
#define AM_DRIVER_BUNDLE_ID     "io.github.joeyave.audiomixer.driver"
#define AM_DRIVER_VERSION       "0.1.0"
#define AM_DRIVER_FACTORY_UUID  "077DA25F-0528-4876-8A0D-0B27B278DE37"
#define AM_DRIVER_FACTORY_FUNC  "AudioMixer_Create"

#define AM_MANUFACTURER         "Audio Mixer"

// The app's own name, bundle ID and version are in App/AudioMixer.xcconfig,
// which both Xcode and the Makefile read.

// Visible virtual input: what Zoom, OBS and DAWs select.
#define AM_OUT_NAME             "Audio Mixer Out"
#define AM_OUT_UID              "AudioMixerOut_UID"
#define AM_OUT_MODEL_UID        "AudioMixerOut_ModelUID"

// Hidden output the app renders into. Found by UID only.
#define AM_SINK_NAME            "Audio Mixer Sink"
#define AM_SINK_UID             "AudioMixerSink_UID"
#define AM_SINK_MODEL_UID       "AudioMixerSink_ModelUID"

// A custom property of both devices: the version of the driver that is
// actually loaded, as a CFString. The HAL does not pass the standard
// kAudioObjectPropertyFirmwareVersion on from a plug-in, but it does pass a
// property the device lists in kAudioObjectPropertyCustomPropertyInfoList.
#define AM_PROPERTY_DRIVER_VERSION 0x616D7672u /* 'amvr' */

#endif
