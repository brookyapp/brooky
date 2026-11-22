// harness.c — loads the driver bundle the way coreaudiod does and checks it.
//
// Runs without sudo and without installing anything, so it works in CI.
// Usage: hal-harness path/to/AudioMixer.driver

#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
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

static void TestPlugIn(AudioObjectID* outInputDevice)
{
    const AudioObjectID plugIn = kAudioObjectPlugInObject;
    CHECK(GetU32(plugIn, kAudioObjectPropertyClass, kAudioObjectPropertyScopeGlobal) == kAudioPlugInClassID, "plug-in class");
    CheckString(plugIn, kAudioObjectPropertyManufacturer, AM_MANUFACTURER);

    AudioObjectID devices[8] = { 0 };
    UInt32 got = 0;
    Get(plugIn, kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, 0, NULL, devices, sizeof(devices), &got);
    UInt32 count = got / sizeof(AudioObjectID);
    CHECK(count == 1, "expected 1 device, got %u", count);

    // A buffer too small for the list must not overflow.
    AudioObjectID one = 0;
    Get(plugIn, kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, 0, NULL, &one, sizeof(one), &got);
    CHECK(got == sizeof(one), "truncated device list returned %u bytes", got);

    CFStringRef uid = CFSTR(AM_OUT_UID);
    AudioObjectID byUID = kAudioObjectUnknown;
    Get(plugIn, kAudioPlugInPropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal,
        sizeof(uid), &uid, &byUID, sizeof(byUID), NULL);
    CHECK(byUID == devices[0], "UID lookup returned %u, expected %u", byUID, devices[0]);

    CFStringRef bogus = CFSTR("no-such-device");
    AudioObjectID none = 42;
    Get(plugIn, kAudioPlugInPropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal,
        sizeof(bogus), &bogus, &none, sizeof(none), NULL);
    CHECK(none == kAudioObjectUnknown, "unknown UID resolved to %u", none);

    AudioObjectPropertyAddress unknown = Addr('zzzz', kAudioObjectPropertyScopeGlobal);
    CHECK(!D->HasProperty(gDriver, plugIn, 0, &unknown), "unknown property reported as present");
    CHECK(!D->HasProperty(gDriver, 999, 0, &unknown), "unknown object reported a property");

    *outInputDevice = devices[0];
}

static AudioObjectID TestDevice(AudioObjectID dev)
{
    const AudioObjectPropertyScope G = kAudioObjectPropertyScopeGlobal;
    CHECK(GetU32(dev, kAudioObjectPropertyClass, G) == kAudioDeviceClassID, "device class");
    CHECK(GetU32(dev, kAudioObjectPropertyOwner, G) == kAudioObjectPlugInObject, "device owner");
    CheckString(dev, kAudioObjectPropertyName, AM_OUT_NAME);
    CheckString(dev, kAudioDevicePropertyDeviceUID, AM_OUT_UID);
    CheckString(dev, kAudioDevicePropertyModelUID, AM_OUT_MODEL_UID);
    CHECK(GetU32(dev, kAudioDevicePropertyTransportType, G) == kAudioDeviceTransportTypeVirtual, "transport type");
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceIsAlive, G) == 1, "alive");
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceIsRunning, G) == 0, "running before StartIO");
    CHECK(GetU32(dev, kAudioDevicePropertyIsHidden, G) == 0, "input must be visible");
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioObjectPropertyScopeInput) == 1, "default input");
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceCanBeDefaultDevice, kAudioObjectPropertyScopeOutput) == 0, "not a default output");
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceCanBeDefaultSystemDevice, G) == 0, "not a system device");
    CHECK(GetU32(dev, kAudioDevicePropertyZeroTimeStampPeriod, G) >= 10923, "zero time stamp period too small");
    GetU32(dev, kAudioDevicePropertyLatency, G);
    GetU32(dev, kAudioDevicePropertySafetyOffset, G);
    GetU32(dev, kAudioDevicePropertyClockDomain, G);

    Float64 rate = 0;
    Get(dev, kAudioDevicePropertyNominalSampleRate, G, 0, NULL, &rate, sizeof(rate), NULL);
    CHECK(rate == 48000.0, "rate %f", rate);

    AudioValueRange ranges[4];
    UInt32 got = 0;
    Get(dev, kAudioDevicePropertyAvailableNominalSampleRates, G, 0, NULL, ranges, sizeof(ranges), &got);
    CHECK(got == sizeof(AudioValueRange) && ranges[0].mMinimum == 48000.0, "available rates");

    UInt32 stereo[2] = { 0, 0 };
    Get(dev, kAudioDevicePropertyPreferredChannelsForStereo, G, 0, NULL, stereo, sizeof(stereo), NULL);
    CHECK(stereo[0] == 1 && stereo[1] == 2, "stereo channels %u/%u", stereo[0], stereo[1]);

    AudioObjectID streams[4] = { 0 };
    Get(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, 0, NULL, streams, sizeof(streams), &got);
    CHECK(got == sizeof(AudioObjectID), "one input stream expected, got %u bytes", got);
    Get(dev, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, 0, NULL, streams + 1, sizeof(streams) - sizeof(AudioObjectID), &got);
    CHECK(got == 0, "no output streams expected, got %u bytes", got);

    Get(dev, kAudioObjectPropertyControlList, G, 0, NULL, ranges, sizeof(ranges), &got);
    CHECK(got == 0, "no controls expected");
    return streams[0];
}

static void TestStream(AudioObjectID dev, AudioObjectID stream)
{
    const AudioObjectPropertyScope G = kAudioObjectPropertyScopeGlobal;
    CHECK(GetU32(stream, kAudioObjectPropertyClass, G) == kAudioStreamClassID, "stream class");
    CHECK(GetU32(stream, kAudioObjectPropertyOwner, G) == dev, "stream owner");
    CHECK(GetU32(stream, kAudioStreamPropertyDirection, G) == 1, "stream must be input");
    CHECK(GetU32(stream, kAudioStreamPropertyTerminalType, G) == kAudioStreamTerminalTypeMicrophone, "terminal type");
    CHECK(GetU32(stream, kAudioStreamPropertyStartingChannel, G) == 1, "starting channel");
    CHECK(GetU32(stream, kAudioStreamPropertyIsActive, G) == 1, "stream active");

    AudioStreamBasicDescription f;
    Get(stream, kAudioStreamPropertyVirtualFormat, G, 0, NULL, &f, sizeof(f), NULL);
    CHECK(f.mSampleRate == 48000.0 && f.mChannelsPerFrame == 2 && f.mBitsPerChannel == 32 &&
          f.mFormatID == kAudioFormatLinearPCM && (f.mFormatFlags & kAudioFormatFlagIsFloat) &&
          f.mBytesPerFrame == 8, "virtual format");

    AudioStreamRangedDescription rd[2];
    UInt32 got = 0;
    Get(stream, kAudioStreamPropertyAvailablePhysicalFormats, G, 0, NULL, rd, sizeof(rd), &got);
    CHECK(got == sizeof(AudioStreamRangedDescription), "one physical format expected");

    // IsActive is the only settable property.
    AudioObjectPropertyAddress a = Addr(kAudioStreamPropertyIsActive, G);
    Boolean settable = false;
    D->IsPropertySettable(gDriver, stream, 0, &a, &settable);
    CHECK(settable, "IsActive must be settable");
    UInt32 off = 0, on = 1;
    int before = gPropertiesChangedCalls;
    CHECK(D->SetPropertyData(gDriver, stream, 0, &a, 0, NULL, sizeof(off), &off) == 0, "deactivate stream");
    CHECK(GetU32(stream, kAudioStreamPropertyIsActive, G) == 0, "stream inactive");
    CHECK(gPropertiesChangedCalls == before + 1, "PropertiesChanged not sent");
    D->SetPropertyData(gDriver, stream, 0, &a, 0, NULL, sizeof(on), &on);

    a = Addr(kAudioStreamPropertyVirtualFormat, G);
    D->IsPropertySettable(gDriver, stream, 0, &a, &settable);
    CHECK(!settable, "format must not be settable");
}

static void TestIO(AudioObjectID dev, AudioObjectID stream)
{
    CHECK(D->StartIO(gDriver, dev, 1) == 0, "StartIO");
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal) == 1, "running after StartIO");

    Boolean willDo = false, inPlace = false;
    D->WillDoIOOperation(gDriver, dev, 1, kAudioServerPlugInIOOperationReadInput, &willDo, &inPlace);
    CHECK(willDo && inPlace, "ReadInput must be performed in place");
    D->WillDoIOOperation(gDriver, dev, 1, kAudioServerPlugInIOOperationWriteMix, &willDo, &inPlace);
    CHECK(!willDo, "an input device must not do WriteMix");

    Float64 sampleTime = -1;
    UInt64 hostTime = 0, seed = 0;
    CHECK(D->GetZeroTimeStamp(gDriver, dev, 1, &sampleTime, &hostTime, &seed) == 0, "GetZeroTimeStamp");
    CHECK(sampleTime >= 0 && seed != 0, "first time stamp");
    UInt32 period = GetU32(dev, kAudioDevicePropertyZeroTimeStampPeriod, kAudioObjectPropertyScopeGlobal);
    CHECK(sampleTime == 0 || ((UInt64)sampleTime % period) == 0, "sample time not on a period boundary");

    // After 0.4 s (more than one 341 ms period) the time stamp must move on.
    usleep(400000);
    Float64 later = -1;
    UInt64 laterHost = 0;
    D->GetZeroTimeStamp(gDriver, dev, 1, &later, &laterHost, &seed);
    CHECK(later >= sampleTime + period && laterHost > hostTime, "time stamp did not advance (%.0f -> %.0f)", sampleTime, later);

    enum { kFrames = 512 };
    Float32 buffer[kFrames * 2];
    for (int i = 0; i < kFrames * 2; ++i) { buffer[i] = 1.0f; }
    AudioServerPlugInIOCycleInfo cycle;
    memset(&cycle, 0, sizeof(cycle));
    cycle.mNominalIOBufferFrameSize = kFrames;
    CHECK(D->BeginIOOperation(gDriver, dev, 1, kAudioServerPlugInIOOperationReadInput, kFrames, &cycle) == 0, "BeginIO");
    CHECK(D->DoIOOperation(gDriver, dev, stream, 1, kAudioServerPlugInIOOperationReadInput, kFrames, &cycle, buffer, NULL) == 0, "DoIO");
    CHECK(D->EndIOOperation(gDriver, dev, 1, kAudioServerPlugInIOOperationReadInput, kFrames, &cycle) == 0, "EndIO");
    int nonZero = 0;
    for (int i = 0; i < kFrames * 2; ++i) { nonZero += buffer[i] != 0.0f; }
    CHECK(nonZero == 0, "input is not silent: %d non-zero samples", nonZero);

    CHECK(D->StopIO(gDriver, dev, 1) == 0, "StopIO");
    CHECK(GetU32(dev, kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal) == 0, "stopped after StopIO");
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

    AudioObjectID dev = kAudioObjectUnknown;
    TestPlugIn(&dev);
    if (dev != kAudioObjectUnknown) {
        AudioObjectID stream = TestDevice(dev);
        TestStream(dev, stream);
        TestIO(dev, stream);
    }
    D->Release(gDriver);

    printf("%d checks, %d failed\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
