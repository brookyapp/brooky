// harness.c — loads the driver bundle the way coreaudiod does and checks it.
//
// Runs without sudo and without installing anything, so it works in CI.
// Usage: hal-harness path/to/AudioMixer.driver

#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "Identity.h"

static int gFailures = 0;
static int gChecks = 0;

#define CHECK(cond, ...) do {                                   \
    gChecks++;                                                  \
    if (!(cond)) {                                              \
        gFailures++;                                            \
        fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);    \
        fprintf(stderr, __VA_ARGS__);                           \
        fprintf(stderr, "\n");                                  \
    }                                                           \
} while (0)

#pragma mark - Fake host

static int gPropertiesChangedCalls = 0;

static OSStatus Host_PropertiesChanged(AudioServerPlugInHostRef h, AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress* a)
{
    (void)h; (void)o; (void)n; (void)a;
    gPropertiesChangedCalls++;
    return 0;
}
static OSStatus Host_CopyFromStorage(AudioServerPlugInHostRef h, CFStringRef k, CFPropertyListRef* d)
{
    (void)h; (void)k;
    *d = NULL;
    return 0;
}
static OSStatus Host_WriteToStorage(AudioServerPlugInHostRef h, CFStringRef k, CFPropertyListRef d) { (void)h; (void)k; (void)d; return 0; }
static OSStatus Host_DeleteFromStorage(AudioServerPlugInHostRef h, CFStringRef k) { (void)h; (void)k; return 0; }
static OSStatus Host_RequestConfigChange(AudioServerPlugInHostRef h, AudioObjectID o, UInt64 a, void* i) { (void)h; (void)o; (void)a; (void)i; return 0; }

static const AudioServerPlugInHostInterface gHost = {
    Host_PropertiesChanged,
    Host_CopyFromStorage,
    Host_WriteToStorage,
    Host_DeleteFromStorage,
    Host_RequestConfigChange,
};

#pragma mark - Helpers

static AudioServerPlugInDriverRef gDriver;
#define D (*gDriver)

static AudioObjectPropertyAddress Addr(AudioObjectPropertySelector s, AudioObjectPropertyScope scope)
{
    AudioObjectPropertyAddress a = { s, scope, kAudioObjectPropertyElementMain };
    return a;
}

static char* FourCC(UInt32 v, char out[5])
{
    out[0] = (char)(v >> 24); out[1] = (char)(v >> 16); out[2] = (char)(v >> 8); out[3] = (char)v; out[4] = 0;
    return out;
}

// Reads a fixed-size property and checks that size query and data agree.
static OSStatus Get(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope,
                    UInt32 qualSize, const void* qual, void* out, UInt32 outSize, UInt32* gotSize)
{
    char cc[5];
    AudioObjectPropertyAddress a = Addr(sel, scope);
    CHECK(D->HasProperty(gDriver, obj, 0, &a), "object %u has no '%s'", obj, FourCC(sel, cc));

    UInt32 size = 0;
    OSStatus st = D->GetPropertyDataSize(gDriver, obj, 0, &a, qualSize, qual, &size);
    CHECK(st == 0, "GetPropertyDataSize(%u, '%s') = %d", obj, FourCC(sel, cc), (int)st);

    UInt32 got = 0;
    st = D->GetPropertyData(gDriver, obj, 0, &a, qualSize, qual, outSize, &got, out);
    CHECK(st == 0, "GetPropertyData(%u, '%s') = %d", obj, FourCC(sel, cc), (int)st);
    CHECK(got <= outSize, "'%s' wrote %u bytes into %u", FourCC(sel, cc), got, outSize);
    if (got < size) {
        CHECK(outSize < size, "'%s' returned %u of %u bytes with room for more", FourCC(sel, cc), got, size);
    }
    if (gotSize) { *gotSize = got; }
    return st;
}

static UInt32 GetU32(AudioObjectID obj, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope)
{
    UInt32 v = 0xFFFFFFFF;
    UInt32 got = 0;
    Get(obj, sel, scope, 0, NULL, &v, sizeof(v), &got);
    char cc[5];
    CHECK(got == sizeof(v), "'%s' size %u", FourCC(sel, cc), got);
    return v;
}

static Boolean StringEquals(CFStringRef s, const char* expected)
{
    if (s == NULL) { return false; }
    CFStringRef e = CFStringCreateWithCString(NULL, expected, kCFStringEncodingUTF8);
    Boolean eq = CFStringCompare(s, e, 0) == kCFCompareEqualTo;
    CFRelease(e);
    return eq;
}

static void CheckString(AudioObjectID obj, AudioObjectPropertySelector sel, const char* expected)
{
    CFStringRef s = NULL;
    Get(obj, sel, kAudioObjectPropertyScopeGlobal, 0, NULL, &s, sizeof(s), NULL);
    char cc[5];
    CHECK(StringEquals(s, expected), "'%s' is not \"%s\"", FourCC(sel, cc), expected);
    if (s) { CFRelease(s); }
}

#pragma mark - Loading

static void* LoadFactory(const char* path)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*)path, (CFIndex)strlen(path), true);
    CFBundleRef bundle = url ? CFBundleCreate(NULL, url) : NULL;
    if (url) { CFRelease(url); }
    if (bundle == NULL) { fprintf(stderr, "cannot open bundle %s\n", path); return NULL; }

    CFStringRef bundleID = CFBundleGetIdentifier(bundle);
    CHECK(StringEquals(bundleID, AM_DRIVER_BUNDLE_ID), "bundle identifier mismatch");

    // CFPlugInTypes must map the Audio Server plug-in type to our factory.
    CFDictionaryRef types = CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("CFPlugInTypes"));
    CFArrayRef factoriesForType = types ? CFDictionaryGetValue(types, CFSTR("443ABAB8-E7B3-491A-B985-BEB9187030DB")) : NULL;
    CFStringRef factoryUUID = CFStringCreateWithCString(NULL, AM_DRIVER_FACTORY_UUID, kCFStringEncodingUTF8);
    CHECK(factoriesForType && CFArrayContainsValue(factoriesForType, CFRangeMake(0, CFArrayGetCount(factoriesForType)), factoryUUID),
          "CFPlugInTypes does not list the factory for kAudioServerPlugInTypeUUID");

    CFDictionaryRef factories = CFBundleGetValueForInfoDictionaryKey(bundle, CFSTR("CFPlugInFactories"));
    CFStringRef funcName = factories ? CFDictionaryGetValue(factories, factoryUUID) : NULL;
    CFRelease(factoryUUID);
    CHECK(funcName && StringEquals(funcName, AM_DRIVER_FACTORY_FUNC), "CFPlugInFactories does not name %s", AM_DRIVER_FACTORY_FUNC);
    if (funcName == NULL) { return NULL; }

    CFErrorRef error = NULL;
    if (!CFBundleLoadExecutableAndReturnError(bundle, &error)) {
        fprintf(stderr, "cannot load executable\n");
        if (error) { CFShow(error); CFRelease(error); }
        return NULL;
    }
    return CFBundleGetFunctionPointerForName(bundle, funcName);
}

#pragma mark - Tests

// What each published device must look like.
typedef struct {
    const char* name;
    const char* uid;
    const char* modelUID;
    Boolean     isInput;
    Boolean     isHidden;
} DeviceSpec;

static const DeviceSpec kSpecs[] = {
    { AM_OUT_NAME,  AM_OUT_UID,  AM_OUT_MODEL_UID,  true,  false },
    { AM_SINK_NAME, AM_SINK_UID, AM_SINK_MODEL_UID, false, true  },
};
#define kSpecCount ((UInt32)(sizeof(kSpecs) / sizeof(kSpecs[0])))

static AudioObjectID DeviceForUID(const char* uidString)
{
    CFStringRef uid = CFStringCreateWithCString(NULL, uidString, kCFStringEncodingUTF8);
    AudioObjectID found = kAudioObjectUnknown;
    Get(kAudioObjectPlugInObject, kAudioPlugInPropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal,
        sizeof(uid), &uid, &found, sizeof(found), NULL);
    CFRelease(uid);
    return found;
}

static void TestPlugIn(AudioObjectID outDevices[kSpecCount])
{
    const AudioObjectID plugIn = kAudioObjectPlugInObject;
    CHECK(GetU32(plugIn, kAudioObjectPropertyClass, kAudioObjectPropertyScopeGlobal) == kAudioPlugInClassID, "plug-in class");
    CheckString(plugIn, kAudioObjectPropertyManufacturer, AM_MANUFACTURER);

    // The plug-in lists every device, hidden ones included: hiding them from
    // the system-wide list is the HAL's job, driven by kAudioDevicePropertyIsHidden.
    AudioObjectID devices[8] = { 0 };
    UInt32 got = 0;
    Get(plugIn, kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, 0, NULL, devices, sizeof(devices), &got);
    UInt32 count = got / sizeof(AudioObjectID);
    CHECK(count == kSpecCount, "expected %u devices, got %u", kSpecCount, count);

    // A buffer too small for the list must not overflow.
    AudioObjectID one = 0;
    Get(plugIn, kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, 0, NULL, &one, sizeof(one), &got);
    CHECK(got == sizeof(one), "truncated device list returned %u bytes", got);

    for (UInt32 i = 0; i < kSpecCount; ++i) {
        outDevices[i] = DeviceForUID(kSpecs[i].uid);
        CHECK(outDevices[i] != kAudioObjectUnknown, "UID %s not found", kSpecs[i].uid);
        Boolean listed = false;
        for (UInt32 j = 0; j < count; ++j) { listed |= devices[j] == outDevices[i]; }
        CHECK(listed, "device %s missing from the device list", kSpecs[i].name);
        for (UInt32 j = 0; j < i; ++j) {
            CHECK(outDevices[i] != outDevices[j], "two UIDs map to device %u", outDevices[i]);
        }
    }

    CHECK(DeviceForUID("no-such-device") == kAudioObjectUnknown, "unknown UID resolved to a device");

    AudioObjectPropertyAddress unknown = Addr('zzzz', kAudioObjectPropertyScopeGlobal);
    CHECK(!D->HasProperty(gDriver, plugIn, 0, &unknown), "unknown property reported as present");
    CHECK(!D->HasProperty(gDriver, 999, 0, &unknown), "unknown object reported a property");
}

static AudioObjectID TestDevice(const DeviceSpec* spec, AudioObjectID dev)
{
    const AudioObjectPropertyScope G = kAudioObjectPropertyScopeGlobal;
    const AudioObjectPropertyScope mine = spec->isInput ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput;
    const AudioObjectPropertyScope other = spec->isInput ? kAudioObjectPropertyScopeOutput : kAudioObjectPropertyScopeInput;

    CHECK(GetU32(dev, kAudioObjectPropertyClass, G) == kAudioDeviceClassID, "%s: device class", spec->name);
    CHECK(GetU32(dev, kAudioObjectPropertyOwner, G) == kAudioObjectPlugInObject, "%s: owner", spec->name);
    CheckString(dev, kAudioObjectPropertyName, spec->name);
    CheckString(dev, kAudioDevicePropertyDeviceUID, spec->uid);
    CheckString(dev, kAudioDevicePropertyModelUID, spec->modelUID);
    CheckString(dev, AM_PROPERTY_DRIVER_VERSION, AM_DRIVER_VERSION);
    {
        // The HAL passes the version on only if it is listed here, as a CFString.
        AudioServerPlugInCustomPropertyInfo info[4];
        UInt32 got = 0;
        Get(dev, kAudioObjectPropertyCustomPropertyInfoList, G, 0, NULL, info, sizeof(info), &got);
        CHECK(got == sizeof(info[0]), "%s: one custom property", spec->name);
        CHECK(info[0].mSelector == AM_PROPERTY_DRIVER_VERSION
              && info[0].mPropertyDataType == kAudioServerPlugInCustomPropertyDataTypeCFString
              && info[0].mQualifierDataType == kAudioServerPlugInCustomPropertyDataTypeNone,
              "%s: the driver version is listed as a custom CFString property", spec->name);
    }
    CHECK(GetU32(dev, kAudioDevicePropertyTransportType, G) == kAudioDeviceTransportTypeVirtual, "%s: transport", spec->name);
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceIsAlive, G) == 1, "%s: alive", spec->name);
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceIsRunning, G) == 0, "%s: running before StartIO", spec->name);
    CHECK(GetU32(dev, kAudioDevicePropertyIsHidden, G) == (spec->isHidden ? 1u : 0u), "%s: hidden flag", spec->name);

    UInt32 canBeDefault = spec->isHidden ? 0 : 1;
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceCanBeDefaultDevice, mine) == canBeDefault, "%s: can be default", spec->name);
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceCanBeDefaultDevice, other) == 0, "%s: default in the wrong direction", spec->name);
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceCanBeDefaultSystemDevice, G) == 0, "%s: system device", spec->name);
    CHECK(GetU32(dev, kAudioDevicePropertyZeroTimeStampPeriod, G) >= 10923, "%s: zero time stamp period", spec->name);
    GetU32(dev, kAudioDevicePropertyLatency, G);
    GetU32(dev, kAudioDevicePropertySafetyOffset, G);
    GetU32(dev, kAudioDevicePropertyClockDomain, G);

    Float64 rate = 0;
    Get(dev, kAudioDevicePropertyNominalSampleRate, G, 0, NULL, &rate, sizeof(rate), NULL);
    CHECK(rate == 48000.0, "%s: rate %f", spec->name, rate);

    AudioValueRange ranges[4];
    UInt32 got = 0;
    Get(dev, kAudioDevicePropertyAvailableNominalSampleRates, G, 0, NULL, ranges, sizeof(ranges), &got);
    CHECK(got == sizeof(AudioValueRange) && ranges[0].mMinimum == 48000.0, "%s: available rates", spec->name);

    UInt32 stereo[2] = { 0, 0 };
    Get(dev, kAudioDevicePropertyPreferredChannelsForStereo, G, 0, NULL, stereo, sizeof(stereo), NULL);
    CHECK(stereo[0] == 1 && stereo[1] == 2, "%s: stereo channels %u/%u", spec->name, stereo[0], stereo[1]);

    AudioObjectID streams[4] = { 0 };
    Get(dev, kAudioDevicePropertyStreams, mine, 0, NULL, streams, sizeof(streams), &got);
    CHECK(got == sizeof(AudioObjectID), "%s: one stream expected, got %u bytes", spec->name, got);
    AudioObjectID wrong[4] = { 0 };
    Get(dev, kAudioDevicePropertyStreams, other, 0, NULL, wrong, sizeof(wrong), &got);
    CHECK(got == 0, "%s: no streams expected in the other direction, got %u bytes", spec->name, got);
    Get(dev, kAudioDevicePropertyStreams, G, 0, NULL, wrong, sizeof(wrong), &got);
    CHECK(got == sizeof(AudioObjectID) && wrong[0] == streams[0], "%s: global stream list", spec->name);

    Get(dev, kAudioObjectPropertyControlList, G, 0, NULL, ranges, sizeof(ranges), &got);
    CHECK(got == 0, "%s: no controls expected", spec->name);
    return streams[0];
}

static void TestStream(const DeviceSpec* spec, AudioObjectID dev, AudioObjectID stream)
{
    const AudioObjectPropertyScope G = kAudioObjectPropertyScopeGlobal;
    CHECK(GetU32(stream, kAudioObjectPropertyClass, G) == kAudioStreamClassID, "%s: stream class", spec->name);
    CHECK(GetU32(stream, kAudioObjectPropertyOwner, G) == dev, "%s: stream owner", spec->name);
    CHECK(GetU32(stream, kAudioStreamPropertyDirection, G) == (spec->isInput ? 1u : 0u), "%s: stream direction", spec->name);
    UInt32 terminal = spec->isInput ? kAudioStreamTerminalTypeMicrophone : kAudioStreamTerminalTypeLine;
    CHECK(GetU32(stream, kAudioStreamPropertyTerminalType, G) == terminal, "%s: terminal type", spec->name);
    CHECK(GetU32(stream, kAudioStreamPropertyStartingChannel, G) == 1, "%s: starting channel", spec->name);
    CHECK(GetU32(stream, kAudioStreamPropertyIsActive, G) == 1, "%s: stream active", spec->name);

    AudioStreamBasicDescription f;
    Get(stream, kAudioStreamPropertyVirtualFormat, G, 0, NULL, &f, sizeof(f), NULL);
    CHECK(f.mSampleRate == 48000.0 && f.mChannelsPerFrame == 2 && f.mBitsPerChannel == 32 &&
          f.mFormatID == kAudioFormatLinearPCM && (f.mFormatFlags & kAudioFormatFlagIsFloat) &&
          f.mBytesPerFrame == 8, "%s: virtual format", spec->name);

    AudioStreamRangedDescription rd[2];
    UInt32 got = 0;
    Get(stream, kAudioStreamPropertyAvailablePhysicalFormats, G, 0, NULL, rd, sizeof(rd), &got);
    CHECK(got == sizeof(AudioStreamRangedDescription), "%s: one physical format expected", spec->name);

    // IsActive is the only settable property.
    AudioObjectPropertyAddress a = Addr(kAudioStreamPropertyIsActive, G);
    Boolean settable = false;
    D->IsPropertySettable(gDriver, stream, 0, &a, &settable);
    CHECK(settable, "%s: IsActive must be settable", spec->name);
    UInt32 off = 0, on = 1;
    int before = gPropertiesChangedCalls;
    CHECK(D->SetPropertyData(gDriver, stream, 0, &a, 0, NULL, sizeof(off), &off) == 0, "%s: deactivate stream", spec->name);
    CHECK(GetU32(stream, kAudioStreamPropertyIsActive, G) == 0, "%s: stream inactive", spec->name);
    CHECK(gPropertiesChangedCalls == before + 1, "%s: PropertiesChanged not sent", spec->name);
    D->SetPropertyData(gDriver, stream, 0, &a, 0, NULL, sizeof(on), &on);

    a = Addr(kAudioStreamPropertyVirtualFormat, G);
    D->IsPropertySettable(gDriver, stream, 0, &a, &settable);
    CHECK(!settable, "%s: format must not be settable", spec->name);
}

static void TestIO(const DeviceSpec* spec, AudioObjectID dev, AudioObjectID stream)
{
    const UInt32 op = spec->isInput ? kAudioServerPlugInIOOperationReadInput : kAudioServerPlugInIOOperationWriteMix;
    const UInt32 wrongOp = spec->isInput ? kAudioServerPlugInIOOperationWriteMix : kAudioServerPlugInIOOperationReadInput;

    CHECK(D->StartIO(gDriver, dev, 1) == 0, "%s: StartIO", spec->name);
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal) == 1, "%s: running", spec->name);

    Boolean willDo = false, inPlace = false;
    D->WillDoIOOperation(gDriver, dev, 1, op, &willDo, &inPlace);
    CHECK(willDo && inPlace, "%s: must perform its IO operation in place", spec->name);
    D->WillDoIOOperation(gDriver, dev, 1, wrongOp, &willDo, &inPlace);
    CHECK(!willDo, "%s: must not perform the opposite operation", spec->name);

    Float64 sampleTime = -1;
    UInt64 hostTime = 0, seed = 0;
    CHECK(D->GetZeroTimeStamp(gDriver, dev, 1, &sampleTime, &hostTime, &seed) == 0, "%s: GetZeroTimeStamp", spec->name);
    CHECK(sampleTime >= 0 && seed != 0, "%s: first time stamp", spec->name);
    UInt32 period = GetU32(dev, kAudioDevicePropertyZeroTimeStampPeriod, kAudioObjectPropertyScopeGlobal);
    CHECK(((UInt64)sampleTime % period) == 0, "%s: sample time not on a period boundary", spec->name);

    // After 0.4 s (more than one 341 ms period) the time stamp must move on.
    usleep(400000);
    Float64 later = -1;
    UInt64 laterHost = 0;
    D->GetZeroTimeStamp(gDriver, dev, 1, &later, &laterHost, &seed);
    CHECK(later >= sampleTime + period && laterHost > hostTime, "%s: time stamp did not advance (%.0f -> %.0f)",
          spec->name, sampleTime, later);

    enum { kFrames = 512 };
    Float32 buffer[kFrames * 2];
    for (int i = 0; i < kFrames * 2; ++i) { buffer[i] = 0.25f; }
    AudioServerPlugInIOCycleInfo cycle;
    memset(&cycle, 0, sizeof(cycle));
    cycle.mNominalIOBufferFrameSize = kFrames;
    CHECK(D->BeginIOOperation(gDriver, dev, 1, op, kFrames, &cycle) == 0, "%s: BeginIO", spec->name);
    CHECK(D->DoIOOperation(gDriver, dev, stream, 1, op, kFrames, &cycle, buffer, NULL) == 0, "%s: DoIO", spec->name);
    CHECK(D->EndIOOperation(gDriver, dev, 1, op, kFrames, &cycle) == 0, "%s: EndIO", spec->name);
    if (spec->isInput) {
        int nonZero = 0;
        for (int i = 0; i < kFrames * 2; ++i) { nonZero += buffer[i] != 0.0f; }
        CHECK(nonZero == 0, "%s: input is not silent: %d non-zero samples", spec->name, nonZero);
    }

    CHECK(D->StopIO(gDriver, dev, 1) == 0, "%s: StopIO", spec->name);
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal) == 0, "%s: stopped", spec->name);
}

// Both devices must share one timeline: that is what lets the stage 1.3 ring
// line up a writer on the sink with a reader on the input.
static void TestSharedTimeline(AudioObjectID a, AudioObjectID b)
{
    D->StartIO(gDriver, a, 1);
    D->StartIO(gDriver, b, 2);
    Float64 ta = -1, tb = -1;
    UInt64 ha = 0, hb = 0, seed = 0;
    D->GetZeroTimeStamp(gDriver, a, 1, &ta, &ha, &seed);
    D->GetZeroTimeStamp(gDriver, b, 2, &tb, &hb, &seed);
    // Allow for a period boundary falling between the two calls.
    UInt32 period = GetU32(a, kAudioDevicePropertyZeroTimeStampPeriod, kAudioObjectPropertyScopeGlobal);
    CHECK(ta == tb || ta + period == tb, "devices disagree on sample time: %.0f vs %.0f", ta, tb);
    D->StopIO(gDriver, a, 1);
    D->StopIO(gDriver, b, 2);
}

#pragma mark - Loopback

typedef struct {
    AudioObjectID out, outStream, sink, sinkStream;
    UInt32 ringFrames;
} Loop;

// One IO cycle on a device at a given sample time, the way the host does it.
static OSStatus Cycle(AudioObjectID dev, AudioObjectID stream, UInt32 op, SInt64 time, Float32* frames, UInt32 count)
{
    AudioServerPlugInIOCycleInfo cycle;
    memset(&cycle, 0, sizeof(cycle));
    cycle.mNominalIOBufferFrameSize = count;
    cycle.mInputTime.mSampleTime = (Float64)time;
    cycle.mOutputTime.mSampleTime = (Float64)time;
    cycle.mInputTime.mFlags = cycle.mOutputTime.mFlags = kAudioTimeStampSampleTimeValid;
    D->BeginIOOperation(gDriver, dev, 1, op, count, &cycle);
    OSStatus st = D->DoIOOperation(gDriver, dev, stream, 1, op, count, &cycle, frames, NULL);
    D->EndIOOperation(gDriver, dev, 1, op, count, &cycle);
    return st;
}

static void Write(const Loop* l, SInt64 time, Float32* frames, UInt32 count)
{
    CHECK(Cycle(l->sink, l->sinkStream, kAudioServerPlugInIOOperationWriteMix, time, frames, count) == 0, "WriteMix");
}

static void Read(const Loop* l, SInt64 time, Float32* frames, UInt32 count)
{
    for (UInt32 i = 0; i < count * 2; ++i) { frames[i] = -99.0f; }   // must be overwritten
    CHECK(Cycle(l->out, l->outStream, kAudioServerPlugInIOOperationReadInput, time, frames, count) == 0, "ReadInput");
}

// A distinct, reproducible value for every (sample time, channel): a reader
// can tell which frame it got and whether L and R came from the same frame.
static Float32 Signal(SInt64 time, UInt32 channel)
{
    return (Float32)(time % 1000003) * 0.001f + (channel ? 0.5f : 0.0f) + 1.0f;
}

static void Fill(Float32* frames, SInt64 time, UInt32 count)
{
    for (UInt32 i = 0; i < count; ++i) {
        frames[2 * i] = Signal(time + i, 0);
        frames[2 * i + 1] = Signal(time + i, 1);
    }
}

// Counts frames equal to Signal(time) and frames that are silent.
static void Classify(const Float32* frames, SInt64 time, UInt32 count, UInt32* exact, UInt32* silent)
{
    *exact = 0; *silent = 0;
    for (UInt32 i = 0; i < count; ++i) {
        const Float32 l = frames[2 * i], r = frames[2 * i + 1];
        if (l == Signal(time + i, 0) && r == Signal(time + i, 1)) { (*exact)++; }
        else if (l == 0.0f && r == 0.0f) { (*silent)++; }
    }
}

enum { kBlock = 512 };

static void TestLoopbackBasics(const Loop* l)
{
    Float32 w[kBlock * 2], r[kBlock * 2];
    UInt32 exact, silent;

    // Written frames come back bit-exact at the same sample time.
    const SInt64 t = 100000;
    Fill(w, t, kBlock);
    Write(l, t, w, kBlock);
    Read(l, t, r, kBlock);
    CHECK(memcmp(w, r, sizeof(w)) == 0, "loopback is not bit-exact");

    // Reading half a block early: the unwritten half is silent.
    Read(l, t - kBlock / 2, r, kBlock);
    Classify(r, t - kBlock / 2, kBlock, &exact, &silent);
    CHECK(silent == kBlock / 2 && exact == kBlock / 2, "offset read: %u exact, %u silent", exact, silent);
    CHECK(memcmp(r + kBlock, w, sizeof(w) / 2) == 0, "offset read returned wrong samples");

    // Frames nobody wrote are silent, including the block right after the last
    // write: that is what a stopped or crashed app looks like to the input.
    Read(l, t + kBlock, r, kBlock);
    Classify(r, t + kBlock, kBlock, &exact, &silent);
    CHECK(silent == kBlock, "frames after the last write: %u silent", silent);

    // Overwritten one ring length later: the old time now reads as silence,
    // the new time reads back exactly.
    const SInt64 t2 = t + l->ringFrames;
    Fill(w, t2, kBlock);
    Write(l, t2, w, kBlock);
    Read(l, t, r, kBlock);
    Classify(r, t, kBlock, &exact, &silent);
    CHECK(silent == kBlock, "overwritten frames: %u silent", silent);
    Read(l, t2, r, kBlock);
    CHECK(memcmp(w, r, sizeof(w)) == 0, "rewritten block is not bit-exact");

    // Across the end of the ring.
    const SInt64 t3 = (SInt64)l->ringFrames * 7 - kBlock / 3;
    Fill(w, t3, kBlock);
    Write(l, t3, w, kBlock);
    Read(l, t3, r, kBlock);
    CHECK(memcmp(w, r, sizeof(w)) == 0, "wraparound is not bit-exact");

    // Sample times just below zero occur right after the first StartIO. Run
    // this last: it reuses slots the tests above have written.
    const SInt64 t4 = -300;
    Read(l, t4, r, kBlock);
    Classify(r, t4, kBlock, &exact, &silent);
    CHECK(silent == kBlock, "unwritten frames around time zero: %u silent", silent);
    for (UInt32 i = 0; i < kBlock * 2; ++i) { w[i] = 0.125f + (Float32)i; }
    Write(l, t4, w, kBlock);
    Read(l, t4, r, kBlock);
    CHECK(memcmp(w, r, sizeof(w)) == 0, "loopback across time zero is not bit-exact");

    // Bit patterns must survive untouched, including negative zero and NaN.
    const UInt32 patterns[4] = { 0x80000000u, 0x7FC00001u, 0x00000001u, 0xFF800000u };
    for (UInt32 i = 0; i < kBlock * 2; ++i) { memcpy(&w[i], &patterns[i % 4], sizeof(Float32)); }
    const SInt64 t5 = 300000;
    Write(l, t5, w, kBlock);
    Read(l, t5, r, kBlock);
    CHECK(memcmp(w, r, sizeof(w)) == 0, "special bit patterns were altered");
}

// Writer and reader use different block sizes, as different clients will.
static void TestLoopbackStream(const Loop* l)
{
    enum { kWriteBlock = 512, kReadBlock = 333, kTotal = 30 * kWriteBlock };   // fits in the ring
    static Float32 w[kWriteBlock * 2], r[kReadBlock * 2];
    const SInt64 start = 5000000;
    for (SInt64 t = start; t < start + kTotal; t += kWriteBlock) {
        Fill(w, t, kWriteBlock);
        Write(l, t, w, kWriteBlock);
    }
    UInt32 bad = 0;
    for (SInt64 t = start; t + kReadBlock <= start + kTotal; t += kReadBlock) {
        UInt32 exact, silent;
        Read(l, t, r, kReadBlock);
        Classify(r, t, kReadBlock, &exact, &silent);
        bad += kReadBlock - exact;
    }
    CHECK(bad == 0, "stream with mixed block sizes: %u frames wrong", bad);
}

// Writer and reader on separate threads, like the sink and input IO threads.
// Near the ring's edge frames get overwritten while they are being read; every
// frame must then be either the exact frame or silence, never a torn mix.
typedef struct {
    const Loop* loop;
    _Atomic(SInt64) written;   // end of the last completed write
    _Atomic(int) stop;
} Race;

static void* RaceWriter(void* arg)
{
    Race* race = arg;
    Float32 w[kBlock * 2];
    SInt64 t = 10000000;
    while (!atomic_load(&race->stop)) {
        Fill(w, t, kBlock);
        Cycle(race->loop->sink, race->loop->sinkStream, kAudioServerPlugInIOOperationWriteMix, t, w, kBlock);
        t += kBlock;
        atomic_store(&race->written, t);
    }
    return NULL;
}

static void TestLoopbackRace(const Loop* l)
{
    Race race = { l, 0, 0 };
    pthread_t writer;
    pthread_create(&writer, NULL, RaceWriter, &race);

    Float32 r[kBlock * 2];
    UInt64 reads = 0, exactFrames = 0, silentFrames = 0, tornFrames = 0, safeMisses = 0;
    for (int i = 0; i < 20000; ++i) {
        const SInt64 written = atomic_load(&race.written);
        if (written < 10000000 + 2 * (SInt64)l->ringFrames) { i--; continue; }

        // Alternate between a safe distance and the very edge of the ring.
        const Boolean edge = (i & 1) != 0;
        const SInt64 lag = edge ? (SInt64)l->ringFrames : 4 * kBlock;
        const SInt64 t = written - lag;
        for (UInt32 k = 0; k < kBlock * 2; ++k) { r[k] = -99.0f; }
        Cycle(l->out, l->outStream, kAudioServerPlugInIOOperationReadInput, t, r, kBlock);
        UInt32 exact, silent;
        Classify(r, t, kBlock, &exact, &silent);
        exactFrames += exact; silentFrames += silent;
        tornFrames += kBlock - exact - silent;
        if (!edge) { safeMisses += kBlock - exact; }
        reads++;
    }
    atomic_store(&race.stop, 1);
    pthread_join(writer, NULL);

    CHECK(tornFrames == 0, "race: %llu torn frames", (unsigned long long)tornFrames);
    // Reads 2048 frames behind the writer should essentially always succeed;
    // allow a little for a writer that laps the ring while we are descheduled.
    CHECK(safeMisses < (UInt64)reads * kBlock / 200, "race: %llu frames lost at a safe distance", (unsigned long long)safeMisses);
    printf("race: %llu reads, %llu exact, %llu silent, %llu torn frames\n",
           (unsigned long long)reads, (unsigned long long)exactFrames,
           (unsigned long long)silentFrames, (unsigned long long)tornFrames);
}

int main(int argc, char** argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s path/to/%s.driver\n", argv[0], AM_DRIVER_NAME);
        return 2;
    }

    typedef void* (*Factory)(CFAllocatorRef, CFUUIDRef);
    Factory factory = (Factory)LoadFactory(argv[1]);
    if (factory == NULL) { fprintf(stderr, "no factory\n"); return 1; }

    CHECK(factory(NULL, kAudioServerPlugInDriverInterfaceUUID) == NULL, "factory must reject other types");
    void* raw = factory(NULL, kAudioServerPlugInTypeUUID);
    if (raw == NULL) { fprintf(stderr, "factory returned NULL\n"); return 1; }

    AudioServerPlugInDriverRef probe = raw;
    void* iface = NULL;
    HRESULT hr = (*probe)->QueryInterface(probe, CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID), &iface);
    CHECK(hr == S_OK && iface != NULL, "QueryInterface(driver interface)");
    gDriver = iface;
    void* none = NULL;
    hr = D->QueryInterface(gDriver, CFUUIDGetUUIDBytes(kAudioServerPlugInTypeUUID), &none);
    CHECK(hr == E_NOINTERFACE && none == NULL, "QueryInterface must refuse unknown interfaces");

    CHECK(D->Initialize(gDriver, &gHost) == 0, "Initialize");

    AudioObjectID devices[kSpecCount];
    TestPlugIn(devices);
    for (UInt32 i = 0; i < kSpecCount; ++i) {
        if (devices[i] == kAudioObjectUnknown) { continue; }
        AudioObjectID stream = TestDevice(&kSpecs[i], devices[i]);
        TestStream(&kSpecs[i], devices[i], stream);
        TestIO(&kSpecs[i], devices[i], stream);
    }
    if (devices[0] != kAudioObjectUnknown && devices[1] != kAudioObjectUnknown) {
        TestSharedTimeline(devices[0], devices[1]);

        Loop loop = { devices[0], kAudioObjectUnknown, devices[1], kAudioObjectUnknown, 0 };
        UInt32 got = 0;
        Get(loop.out, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, 0, NULL, &loop.outStream, sizeof(AudioObjectID), &got);
        Get(loop.sink, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, 0, NULL, &loop.sinkStream, sizeof(AudioObjectID), &got);
        loop.ringFrames = GetU32(loop.out, kAudioDevicePropertyZeroTimeStampPeriod, kAudioObjectPropertyScopeGlobal);
        TestLoopbackBasics(&loop);
        TestLoopbackStream(&loop);
        TestLoopbackRace(&loop);
    }
    D->Release(gDriver);

    printf("%d checks, %d failed\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
