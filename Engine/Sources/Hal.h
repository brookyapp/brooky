// Hal.h — the few Core Audio HAL queries the engine needs, as plain C++.

#pragma once

#include <CoreAudio/CoreAudio.h>

#include <optional>
#include <string>
#include <vector>

namespace am {

struct DeviceInfo {
    AudioObjectID   id = kAudioObjectUnknown;
    std::string     uid;
    std::string     name;
    uint32_t        inputChannels = 0;
    uint32_t        outputChannels = 0;
    double          sampleRate = 0.0;
    uint32_t        transport = 0;      // kAudioDeviceTransportType…
};

// Devices the system lists. Hidden devices, such as our sink, are not included.
std::vector<DeviceInfo> listDevices();

// Works for hidden devices too.
std::optional<DeviceInfo> deviceForUID(const std::string& uid);

// An input device by exact UID, or else by a case-insensitive part of its
// name. Throws std::runtime_error if nothing or more than one device matches.
DeviceInfo findInputDevice(const std::string& query);

// Empty if the device does not report one.
std::string firmwareVersion(AudioObjectID device);

bool isAlive(AudioObjectID device);

// 0 if it cannot be read.
double nominalSampleRate(AudioObjectID device);

uint32_t bufferFrameSize(AudioObjectID device);
// Asks for `frames` and returns what the device actually uses afterwards.
uint32_t setBufferFrameSize(AudioObjectID device, uint32_t frames);

// True if every stream of the device in `scope` delivers packed native Float32.
bool streamsAreFloat32(AudioObjectID device, AudioObjectPropertyScope scope);

const char* transportName(uint32_t transport);

}   // namespace am
