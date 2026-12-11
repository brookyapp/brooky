#include "Hal.h"

#include "Identity.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace am {

namespace {

AudioObjectPropertyAddress address(AudioObjectPropertySelector selector,
                                   AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    return { selector, scope, kAudioObjectPropertyElementMain };
}

template <typename T>
bool get(AudioObjectID object, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope, T& out)
{
    const AudioObjectPropertyAddress a = address(selector, scope);
    UInt32 size = sizeof(T);
    return AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, &out) == noErr && size == sizeof(T);
}

std::string toString(CFStringRef string)
{
    if (string == nullptr) { return {}; }
    const CFIndex length = CFStringGetMaximumSizeForEncoding(CFStringGetLength(string), kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<size_t>(length), '\0');
    if (!CFStringGetCString(string, out.data(), length, kCFStringEncodingUTF8)) { return {}; }
    out.resize(std::char_traits<char>::length(out.c_str()));
    return out;
}

std::string getString(AudioObjectID object, AudioObjectPropertySelector selector)
{
    CFStringRef string = nullptr;
    if (!get(object, selector, kAudioObjectPropertyScopeGlobal, string) || string == nullptr) { return {}; }
    std::string out = toString(string);
    CFRelease(string);
    return out;
}

template <typename T>
std::vector<T> getArray(AudioObjectID object, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope)
{
    const AudioObjectPropertyAddress a = address(selector, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(object, &a, 0, nullptr, &size) != noErr || size < sizeof(T)) { return {}; }
    std::vector<T> items(size / sizeof(T));
    if (AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, items.data()) != noErr) { return {}; }
    items.resize(size / sizeof(T));
    return items;
}

uint32_t channelCount(AudioObjectID device, AudioObjectPropertyScope scope)
{
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &a, 0, nullptr, &size) != noErr || size < sizeof(UInt32)) { return 0; }
    std::vector<UInt8> storage(size);
    auto* list = reinterpret_cast<AudioBufferList*>(storage.data());
    if (AudioObjectGetPropertyData(device, &a, 0, nullptr, &size, list) != noErr) { return 0; }
    uint32_t channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) { channels += list->mBuffers[i].mNumberChannels; }
    return channels;
}

DeviceInfo describe(AudioObjectID id)
{
    DeviceInfo info;
    info.id = id;
    info.uid = getString(id, kAudioDevicePropertyDeviceUID);
    info.name = getString(id, kAudioObjectPropertyName);
    info.inputChannels = channelCount(id, kAudioObjectPropertyScopeInput);
    info.outputChannels = channelCount(id, kAudioObjectPropertyScopeOutput);
    Float64 rate = 0.0;
    if (get(id, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rate)) { info.sampleRate = rate; }
    UInt32 transport = 0;
    if (get(id, kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal, transport)) { info.transport = transport; }
    return info;
}

std::string lowercase(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

}   // namespace

std::vector<DeviceInfo> listDevices()
{
    std::vector<DeviceInfo> devices;
    for (AudioObjectID id : getArray<AudioObjectID>(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
                                                    kAudioObjectPropertyScopeGlobal)) {
        devices.push_back(describe(id));
    }
    return devices;
}

std::optional<DeviceInfo> deviceForUID(const std::string& uid)
{
    CFStringRef string = CFStringCreateWithCString(nullptr, uid.c_str(), kCFStringEncodingUTF8);
    if (string == nullptr) { return std::nullopt; }
    const AudioObjectPropertyAddress a = address(kAudioHardwarePropertyTranslateUIDToDevice);
    AudioObjectID id = kAudioObjectUnknown;
    UInt32 size = sizeof(id);
    const OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(string), &string, &size, &id);
    CFRelease(string);
    if (status != noErr || id == kAudioObjectUnknown) { return std::nullopt; }
    return describe(id);
}

namespace {

DeviceInfo findDevice(const std::string& query, bool output)
{
    const std::string kind = output ? "output" : "input";
    std::vector<DeviceInfo> candidates;
    for (DeviceInfo& device : listDevices()) {
        if ((output ? device.outputChannels : device.inputChannels) > 0) { candidates.push_back(std::move(device)); }
    }
    for (const DeviceInfo& device : candidates) {
        if (device.uid == query) { return device; }
    }
    std::vector<DeviceInfo> matches;
    const std::string needle = lowercase(query);
    for (const DeviceInfo& device : candidates) {
        if (!needle.empty() && lowercase(device.name).find(needle) != std::string::npos) { matches.push_back(device); }
    }
    if (matches.size() == 1) { return matches.front(); }
    if (matches.empty()) {
        throw std::runtime_error("no " + kind + " device matches \"" + query + "\"; see `mixer devices`");
    }
    std::string names;
    for (const DeviceInfo& device : matches) { names += "\n  " + device.name + "  (" + device.uid + ")"; }
    throw std::runtime_error("\"" + query + "\" matches several " + kind + " devices; use a UID:" + names);
}

}   // namespace

DeviceInfo findInputDevice(const std::string& query) { return findDevice(query, false); }

DeviceInfo findOutputDevice(const std::string& query)
{
    if (const std::optional<DeviceInfo> exact = deviceForUID(query); exact && exact->outputChannels > 0) { return *exact; }
    return findDevice(query, true);
}

std::pair<uint32_t, uint32_t> stereoChannels(const DeviceInfo& device)
{
    if (device.outputChannels < 2) { return { 0, 0 }; }
    // The device's own answer counts channels from 1.
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyPreferredChannelsForStereo, kAudioObjectPropertyScopeOutput);
    UInt32 pair[2] = { 0, 0 };
    UInt32 size = sizeof(pair);
    if (AudioObjectGetPropertyData(device.id, &a, 0, nullptr, &size, pair) == noErr && size == sizeof(pair) &&
        pair[0] >= 1 && pair[1] >= 1 && pair[0] <= device.outputChannels && pair[1] <= device.outputChannels &&
        pair[0] != pair[1]) {
        return { pair[0] - 1, pair[1] - 1 };
    }
    return { 0, 1 };
}

uint32_t reportedLatency(AudioObjectID device, AudioObjectPropertyScope scope)
{
    UInt32 latency = 0, safety = 0, stream = 0;
    get(device, kAudioDevicePropertyLatency, scope, latency);
    get(device, kAudioDevicePropertySafetyOffset, scope, safety);
    const std::vector<AudioObjectID> streams = getArray<AudioObjectID>(device, kAudioDevicePropertyStreams, scope);
    if (!streams.empty()) { get(streams.front(), kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, stream); }
    return latency + safety + stream;
}

std::string driverVersion(AudioObjectID device)
{
    return getString(device, AM_PROPERTY_DRIVER_VERSION);
}

bool isAlive(AudioObjectID device)
{
    UInt32 alive = 0;
    return get(device, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, alive) && alive != 0;
}

double nominalSampleRate(AudioObjectID device)
{
    Float64 rate = 0.0;
    get(device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rate);
    return rate;
}

uint32_t bufferFrameSize(AudioObjectID device)
{
    UInt32 frames = 0;
    get(device, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, frames);
    return frames;
}

uint32_t setBufferFrameSize(AudioObjectID device, uint32_t frames)
{
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyBufferFrameSize);
    const UInt32 value = frames;
    AudioObjectSetPropertyData(device, &a, 0, nullptr, sizeof(value), &value);
    return bufferFrameSize(device);
}

bool streamsAreFloat32(AudioObjectID device, AudioObjectPropertyScope scope)
{
    const std::vector<AudioObjectID> streams = getArray<AudioObjectID>(device, kAudioDevicePropertyStreams, scope);
    if (streams.empty()) { return false; }
    for (AudioObjectID stream : streams) {
        AudioStreamBasicDescription format{};
        if (!get(stream, kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, format)) { return false; }
        const AudioFormatFlags wanted = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        const AudioFormatFlags unwanted = kAudioFormatFlagIsBigEndian | kAudioFormatFlagIsNonInterleaved;
        if (format.mFormatID != kAudioFormatLinearPCM || format.mBitsPerChannel != 32 ||
            (format.mFormatFlags & wanted) != wanted || (format.mFormatFlags & unwanted) != 0) {
            return false;
        }
    }
    return true;
}

const char* transportName(uint32_t transport)
{
    switch (transport) {
        case kAudioDeviceTransportTypeBuiltIn:      return "built-in";
        case kAudioDeviceTransportTypeUSB:          return "USB";
        case kAudioDeviceTransportTypeBluetooth:
        case kAudioDeviceTransportTypeBluetoothLE:  return "Bluetooth";
        case kAudioDeviceTransportTypeVirtual:      return "virtual";
        case kAudioDeviceTransportTypeAggregate:    return "aggregate";
        case kAudioDeviceTransportTypeHDMI:         return "HDMI";
        case kAudioDeviceTransportTypeDisplayPort:  return "DisplayPort";
        case kAudioDeviceTransportTypeThunderbolt:  return "Thunderbolt";
        case kAudioDeviceTransportTypeAirPlay:      return "AirPlay";
        case kAudioDeviceTransportTypeContinuityCaptureWired:
        case kAudioDeviceTransportTypeContinuityCaptureWireless: return "Continuity";
        default:                                    return "other";
    }
}

}   // namespace am
