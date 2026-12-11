// plugin.c — Audio Mixer AudioServerPlugIn.
//
// Publishes two 2-channel, 48 kHz devices:
//
//   "Audio Mixer Out"   visible input   what Zoom, OBS and DAWs select
//   "Audio Mixer Sink"  hidden output   what the Audio Mixer app renders into
//
// The sink is hidden so that nobody can pick it as their speakers. Hidden
// devices are not listed by the HAL and cannot become a default device; the
// app finds the sink by its UID.
//
// Whatever is played into the sink comes out of the input: both devices share
// one ring buffer and one timeline (see "Ring buffer" below).
//
// This code runs inside the Core Audio server. A crash here takes audio down
// for the whole machine, so the driver stays small: no DSP, no dependencies,
// no Objective-C or Swift.
//
// Everything reachable from GetZeroTimeStamp and the IO operations is
// realtime: no allocation, no locks, no logging, no CoreFoundation calls.

#include <CoreAudio/AudioServerPlugIn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "Identity.h"

#pragma mark - Configuration

#define kSampleRate         48000.0
#define kChannelCount       2u
#define kBytesPerFrame      (kChannelCount * (UInt32)sizeof(Float32))

// Frames between successive zero time stamps. The header requires at least
// 10923; a power of two also lets the ring use it as its length.
#define kZeroTimeStampPeriod 16384u

enum {
    kObjectID_PlugIn    = kAudioObjectPlugInObject,
    kObjectID_Out       = 2,
    kObjectID_OutStream = 3,
    kObjectID_Sink       = 4,
    kObjectID_SinkStream = 5,
};

#pragma mark - Object descriptions

typedef struct {
    AudioObjectID   device;
    AudioObjectID   stream;
    CFStringRef     name;
    CFStringRef     uid;
    CFStringRef     modelUID;
    Boolean         isInput;
    Boolean         isHidden;
    Boolean         canBeDefault;
} AMDevice;

static const AMDevice kDevices[] = {
    {
        .device = kObjectID_Out,
        .stream = kObjectID_OutStream,
        .name = CFSTR(AM_OUT_NAME),
        .uid = CFSTR(AM_OUT_UID),
        .modelUID = CFSTR(AM_OUT_MODEL_UID),
        .isInput = true,
        .isHidden = false,
        .canBeDefault = true,
    },
    {
        .device = kObjectID_Sink,
        .stream = kObjectID_SinkStream,
        .name = CFSTR(AM_SINK_NAME),
        .uid = CFSTR(AM_SINK_UID),
        .modelUID = CFSTR(AM_SINK_MODEL_UID),
        .isInput = false,
        .isHidden = true,
        .canBeDefault = false,
    },
};

#define kDeviceCount ((UInt32)(sizeof(kDevices) / sizeof(kDevices[0])))

static const AMDevice* AM_DeviceForID(AudioObjectID inID)
{
    for (UInt32 i = 0; i < kDeviceCount; ++i) {
        if (kDevices[i].device == inID) { return &kDevices[i]; }
    }
    return NULL;
}

static const AMDevice* AM_DeviceForStream(AudioObjectID inID)
{
    for (UInt32 i = 0; i < kDeviceCount; ++i) {
        if (kDevices[i].stream == inID) { return &kDevices[i]; }
    }
    return NULL;
}

#pragma mark - State

// Guards non-realtime state. Never taken on the IO path.
static pthread_mutex_t          gStateMutex = PTHREAD_MUTEX_INITIALIZER;

static AudioServerPlugInHostRef gHost = NULL;
static _Atomic(ULONG)           gRefCount = 0;

static UInt32                   gRunCount[kDeviceCount];
static Boolean                  gStreamActive[kDeviceCount];   // set in AM_Initialize

// One time origin for every device, set by the first StartIO and never reset,
// so that devices started later count sample time from the same instant.
// Never resetting it also means a sample time is never reused, so a frame left
// in the ring can never be mistaken for a later one. Read on the IO threads.
static _Atomic(UInt64)          gAnchorHostTime = 0;
static Float64                  gHostTicksPerFrame = 0.0;   // set once in Initialize

#pragma mark - Ring buffer
//
// The sink writes its mix here and the input reads it back. Both devices count
// sample time on one shared timeline, so the frame written for sample time T
// is exactly the frame the input asks for at T. No pointers are exchanged.
//
// Every slot is tagged with the sample time it holds. The reader returns a
// frame only if its tag equals the requested sample time. Anything else —
// never written, already overwritten, or left over after the app stopped
// writing or crashed — reads as silence. A stopped writer therefore needs no
// timer: as soon as the input's time moves past the last written frame, the
// tags stop matching.
//
// The writer (sink IO thread) and the reader (input IO thread) run
// concurrently and never block each other.
//
// A stereo Float32 frame is 8 bytes, so each frame is stored as one atomic
// 64-bit word: a reader can never see a frame with L and R from different
// moments. What it could see is a word that belongs to another sample time, so
// each slot also acts as a small sequence lock: the writer invalidates the
// tag, stores the frame and publishes the new tag; the reader checks the tag
// before and after loading the frame and drops the frame if the tag changed.
// The orderings follow Boehm, "Can seqlocks get along with programming
// language memory models?" (2012).
//
// Length. A frame for time T is written about one writer buffer before T and
// read about one reader buffer after T, and it is overwritten when the writer
// reaches T + kRingFrames. The HAL limits IO buffers to 4096 frames, so even
// the largest buffers on both sides leave thousands of frames of margin.

#define kRingFrames         kZeroTimeStampPeriod
#define kRingMask           (kRingFrames - 1u)

// Never a valid sample time. Sample times can be slightly negative right after
// the first StartIO, so -1 would not do.
#define kEmptySlot          INT64_MIN

_Static_assert((kRingFrames & kRingMask) == 0, "ring length must be a power of two");
_Static_assert(kBytesPerFrame == sizeof(UInt64), "a frame must fit one atomic word");

static _Atomic(UInt64)      gRingFrameWords[kRingFrames];
static _Atomic(SInt64)      gRingTags[kRingFrames];

// Not realtime: called from Initialize.
static void AM_RingReset(void)
{
    for (UInt32 i = 0; i < kRingFrames; ++i) {
        atomic_store_explicit(&gRingTags[i], kEmptySlot, memory_order_relaxed);
        atomic_store_explicit(&gRingFrameWords[i], 0, memory_order_relaxed);
    }
    atomic_thread_fence(memory_order_seq_cst);
}

static inline UInt32 AM_RingSlot(SInt64 inSampleTime)
{
    return (UInt32)((UInt64)inSampleTime & kRingMask);
}

// Realtime.
static void AM_RingWrite(SInt64 inSampleTime, const Float32* inFrames, UInt32 inCount)
{
    for (UInt32 i = 0; i < inCount; ++i) {
        const SInt64 time = inSampleTime + (SInt64)i;
        const UInt32 slot = AM_RingSlot(time);
        UInt64 word;
        memcpy(&word, &inFrames[i * kChannelCount], sizeof(word));

        atomic_store_explicit(&gRingTags[slot], kEmptySlot, memory_order_relaxed);
        atomic_thread_fence(memory_order_release);
        atomic_store_explicit(&gRingFrameWords[slot], word, memory_order_relaxed);
        atomic_store_explicit(&gRingTags[slot], time, memory_order_release);
    }
}

// Realtime.
static void AM_RingRead(SInt64 inSampleTime, Float32* outFrames, UInt32 inCount)
{
    for (UInt32 i = 0; i < inCount; ++i) {
        const SInt64 time = inSampleTime + (SInt64)i;
        const UInt32 slot = AM_RingSlot(time);
        UInt64 word = 0;   // silence

        if (atomic_load_explicit(&gRingTags[slot], memory_order_acquire) == time) {
            const UInt64 candidate = atomic_load_explicit(&gRingFrameWords[slot], memory_order_relaxed);
            atomic_thread_fence(memory_order_acquire);
            if (atomic_load_explicit(&gRingTags[slot], memory_order_relaxed) == time) {
                word = candidate;
            }
        }
        memcpy(&outFrames[i * kChannelCount], &word, sizeof(word));
    }
}

static UInt32 AM_DeviceIndex(const AMDevice* inDevice)
{
    return (UInt32)(inDevice - kDevices);
}

static void AM_InitTimebase(void)
{
    if (gHostTicksPerFrame != 0.0) { return; }
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    Float64 ticksPerSecond = 1.0e9 * (Float64)info.denom / (Float64)info.numer;
    gHostTicksPerFrame = ticksPerSecond / kSampleRate;
}

static void AM_FillFormat(AudioStreamBasicDescription* outFormat)
{
    memset(outFormat, 0, sizeof(*outFormat));
    outFormat->mSampleRate       = kSampleRate;
    outFormat->mFormatID         = kAudioFormatLinearPCM;
    outFormat->mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    outFormat->mBytesPerPacket   = kBytesPerFrame;
    outFormat->mFramesPerPacket  = 1;
    outFormat->mBytesPerFrame    = kBytesPerFrame;
    outFormat->mChannelsPerFrame = kChannelCount;
    outFormat->mBitsPerChannel   = 32;
}

#pragma mark - Property helpers
//
// One function per object answers a property query. With outData == NULL it
// only reports the size, which makes HasProperty, GetPropertyDataSize and
// GetPropertyData share a single definition of every property.

typedef struct {
    UInt32  capacity;   // bytes the caller can accept (0 for size queries)
    UInt32  size;       // bytes produced
    void*   data;       // NULL for size queries
} AMReply;

static OSStatus AM_ReplyBytes(AMReply* r, const void* inValue, UInt32 inSize)
{
    if (r->data != NULL) {
        if (r->capacity < inSize) { return kAudioHardwareBadPropertySizeError; }
        memcpy(r->data, inValue, inSize);
    }
    r->size = inSize;
    return kAudioHardwareNoError;
}

static OSStatus AM_ReplyUInt32(AMReply* r, UInt32 inValue)       { return AM_ReplyBytes(r, &inValue, sizeof(inValue)); }
static OSStatus AM_ReplyFloat64(AMReply* r, Float64 inValue)     { return AM_ReplyBytes(r, &inValue, sizeof(inValue)); }
static OSStatus AM_ReplyObjectID(AMReply* r, AudioObjectID inID) { return AM_ReplyBytes(r, &inID, sizeof(inID)); }

static OSStatus AM_ReplyString(AMReply* r, CFStringRef inValue)
{
    // Constant CFStrings are immortal, so handing one out without a retain
    // is safe even though the caller will release it.
    return AM_ReplyBytes(r, &inValue, sizeof(inValue));
}

// Variable-length arrays: report the full size, copy as many whole items as fit.
static OSStatus AM_ReplyArray(AMReply* r, const void* inItems, UInt32 inCount, UInt32 inItemSize)
{
    if (r->data == NULL) {
        r->size = inCount * inItemSize;
        return kAudioHardwareNoError;
    }
    UInt32 fit = r->capacity / inItemSize;
    if (fit > inCount) { fit = inCount; }
    if (fit > 0) { memcpy(r->data, inItems, fit * inItemSize); }
    r->size = fit * inItemSize;
    return kAudioHardwareNoError;
}

#pragma mark - Plug-in properties

static OSStatus AM_PlugInProperty(const AudioObjectPropertyAddress* inAddress,
                                  UInt32 inQualifierSize, const void* inQualifierData,
                                  AMReply* r)
{
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:     return AM_ReplyUInt32(r, kAudioObjectClassID);
        case kAudioObjectPropertyClass:         return AM_ReplyUInt32(r, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner:         return AM_ReplyObjectID(r, kAudioObjectUnknown);
        case kAudioObjectPropertyManufacturer:  return AM_ReplyString(r, CFSTR(AM_MANUFACTURER));
        case kAudioPlugInPropertyResourceBundle: return AM_ReplyString(r, CFSTR(""));

        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: {
            AudioObjectID ids[kDeviceCount];
            for (UInt32 i = 0; i < kDeviceCount; ++i) { ids[i] = kDevices[i].device; }
            return AM_ReplyArray(r, ids, kDeviceCount, sizeof(AudioObjectID));
        }

        case kAudioPlugInPropertyTranslateUIDToDevice: {
            AudioObjectID found = kAudioObjectUnknown;
            if (r->data != NULL) {
                if (inQualifierSize != sizeof(CFStringRef) || inQualifierData == NULL) {
                    return kAudioHardwareBadPropertySizeError;
                }
                CFStringRef uid = *(const CFStringRef*)inQualifierData;
                for (UInt32 i = 0; uid != NULL && i < kDeviceCount; ++i) {
                    if (CFStringCompare(uid, kDevices[i].uid, 0) == kCFCompareEqualTo) {
                        found = kDevices[i].device;
                    }
                }
            }
            return AM_ReplyObjectID(r, found);
        }

        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

#pragma mark - Device properties

static Boolean AM_ScopeMatches(AudioObjectPropertyScope inScope, Boolean inIsInput)
{
    if (inScope == kAudioObjectPropertyScopeGlobal) { return true; }
    return inIsInput ? (inScope == kAudioObjectPropertyScopeInput)
                     : (inScope == kAudioObjectPropertyScopeOutput);
}

static OSStatus AM_DeviceProperty(const AMDevice* d, const AudioObjectPropertyAddress* inAddress, AMReply* r)
{
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:     return AM_ReplyUInt32(r, kAudioObjectClassID);
        case kAudioObjectPropertyClass:         return AM_ReplyUInt32(r, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner:         return AM_ReplyObjectID(r, kObjectID_PlugIn);
        case kAudioObjectPropertyName:          return AM_ReplyString(r, d->name);
        case kAudioObjectPropertyManufacturer:  return AM_ReplyString(r, CFSTR(AM_MANUFACTURER));
        // The version of the driver that is actually loaded. The app compares
        // it with the driver it ships to decide whether to offer an update.
        // A custom property: the HAL drops kAudioObjectPropertyFirmwareVersion.
        case kAudioObjectPropertyCustomPropertyInfoList: {
            AudioServerPlugInCustomPropertyInfo info = {
                AM_PROPERTY_DRIVER_VERSION,
                kAudioServerPlugInCustomPropertyDataTypeCFString,
                kAudioServerPlugInCustomPropertyDataTypeNone,
            };
            return AM_ReplyArray(r, &info, 1, sizeof(info));
        }
        case AM_PROPERTY_DRIVER_VERSION:        return AM_ReplyString(r, CFSTR(AM_DRIVER_VERSION));
        case kAudioDevicePropertyDeviceUID:     return AM_ReplyString(r, d->uid);
        case kAudioDevicePropertyModelUID:      return AM_ReplyString(r, d->modelUID);
        case kAudioDevicePropertyTransportType: return AM_ReplyUInt32(r, kAudioDeviceTransportTypeVirtual);
        case kAudioDevicePropertyRelatedDevices: return AM_ReplyArray(r, &d->device, 1, sizeof(AudioObjectID));
        case kAudioDevicePropertyClockDomain:   return AM_ReplyUInt32(r, 0);
        case kAudioDevicePropertyDeviceIsAlive: return AM_ReplyUInt32(r, 1);
        case kAudioDevicePropertyDeviceIsRunning: {
            pthread_mutex_lock(&gStateMutex);
            UInt32 running = gRunCount[AM_DeviceIndex(d)] > 0 ? 1 : 0;
            pthread_mutex_unlock(&gStateMutex);
            return AM_ReplyUInt32(r, running);
        }
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
            return AM_ReplyUInt32(r, d->canBeDefault && AM_ScopeMatches(inAddress->mScope, d->isInput) ? 1 : 0);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: return AM_ReplyUInt32(r, 0);
        case kAudioDevicePropertyLatency:       return AM_ReplyUInt32(r, 0);
        case kAudioDevicePropertySafetyOffset:  return AM_ReplyUInt32(r, 0);
        case kAudioDevicePropertyNominalSampleRate: return AM_ReplyFloat64(r, kSampleRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: {
            AudioValueRange range = { kSampleRate, kSampleRate };
            return AM_ReplyArray(r, &range, 1, sizeof(range));
        }
        case kAudioDevicePropertyIsHidden:      return AM_ReplyUInt32(r, d->isHidden ? 1 : 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: return AM_ReplyUInt32(r, kZeroTimeStampPeriod);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            UInt32 channels[2] = { 1, 2 };
            return AM_ReplyBytes(r, channels, sizeof(channels));
        }
        case kAudioObjectPropertyControlList:
            return AM_ReplyArray(r, NULL, 0, sizeof(AudioObjectID));

        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams: {
            UInt32 count = AM_ScopeMatches(inAddress->mScope, d->isInput) ? 1 : 0;
            return AM_ReplyArray(r, &d->stream, count, sizeof(AudioObjectID));
        }

        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

#pragma mark - Stream properties

static OSStatus AM_StreamProperty(const AMDevice* d, const AudioObjectPropertyAddress* inAddress, AMReply* r)
{
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:     return AM_ReplyUInt32(r, kAudioObjectClassID);
        case kAudioObjectPropertyClass:         return AM_ReplyUInt32(r, kAudioStreamClassID);
        case kAudioObjectPropertyOwner:         return AM_ReplyObjectID(r, d->device);
        case kAudioObjectPropertyOwnedObjects:  return AM_ReplyArray(r, NULL, 0, sizeof(AudioObjectID));
        case kAudioStreamPropertyIsActive: {
            pthread_mutex_lock(&gStateMutex);
            UInt32 active = gStreamActive[AM_DeviceIndex(d)] ? 1 : 0;
            pthread_mutex_unlock(&gStateMutex);
            return AM_ReplyUInt32(r, active);
        }
        case kAudioStreamPropertyDirection:     return AM_ReplyUInt32(r, d->isInput ? 1 : 0);
        case kAudioStreamPropertyTerminalType:
            return AM_ReplyUInt32(r, d->isInput ? kAudioStreamTerminalTypeMicrophone : kAudioStreamTerminalTypeLine);
        case kAudioStreamPropertyStartingChannel: return AM_ReplyUInt32(r, 1);
        case kAudioStreamPropertyLatency:       return AM_ReplyUInt32(r, 0);

        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: {
            AudioStreamBasicDescription format;
            AM_FillFormat(&format);
            return AM_ReplyBytes(r, &format, sizeof(format));
        }

        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription ranged;
            AM_FillFormat(&ranged.mFormat);
            ranged.mSampleRateRange.mMinimum = kSampleRate;
            ranged.mSampleRateRange.mMaximum = kSampleRate;
            return AM_ReplyArray(r, &ranged, 1, sizeof(ranged));
        }

        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus AM_Property(AudioObjectID inObjectID, const AudioObjectPropertyAddress* inAddress,
                            UInt32 inQualifierSize, const void* inQualifierData, AMReply* r)
{
    if (inAddress == NULL) { return kAudioHardwareIllegalOperationError; }
    if (inObjectID == kObjectID_PlugIn) {
        return AM_PlugInProperty(inAddress, inQualifierSize, inQualifierData, r);
    }
    const AMDevice* d = AM_DeviceForID(inObjectID);
    if (d != NULL) { return AM_DeviceProperty(d, inAddress, r); }
    d = AM_DeviceForStream(inObjectID);
    if (d != NULL) { return AM_StreamProperty(d, inAddress, r); }
    return kAudioHardwareBadObjectError;
}

#pragma mark - Driver interface

static HRESULT AM_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface);
static ULONG AM_AddRef(void* inDriver);
static ULONG AM_Release(void* inDriver);
static OSStatus AM_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
static OSStatus AM_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID);
static OSStatus AM_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID);
static OSStatus AM_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus AM_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus AM_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static OSStatus AM_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static Boolean AM_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus AM_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus AM_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus AM_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus AM_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData);
static OSStatus AM_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus AM_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus AM_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed);
static OSStatus AM_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace);
static OSStatus AM_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);
static OSStatus AM_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer);
static OSStatus AM_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);

static AudioServerPlugInDriverInterface gInterface = {
    NULL,
    AM_QueryInterface,
    AM_AddRef,
    AM_Release,
    AM_Initialize,
    AM_CreateDevice,
    AM_DestroyDevice,
    AM_AddDeviceClient,
    AM_RemoveDeviceClient,
    AM_PerformDeviceConfigurationChange,
    AM_AbortDeviceConfigurationChange,
    AM_HasProperty,
    AM_IsPropertySettable,
    AM_GetPropertyDataSize,
    AM_GetPropertyData,
    AM_SetPropertyData,
    AM_StartIO,
    AM_StopIO,
    AM_GetZeroTimeStamp,
    AM_WillDoIOOperation,
    AM_BeginIOOperation,
    AM_DoIOOperation,
    AM_EndIOOperation,
};

static AudioServerPlugInDriverInterface* gInterfacePtr = &gInterface;
static AudioServerPlugInDriverRef gDriverRef = &gInterfacePtr;

#define AM_CHECK_DRIVER(d) do { if ((d) != gDriverRef) { return kAudioHardwareBadObjectError; } } while (0)

#pragma mark - Factory

__attribute__((visibility("default")))
void* AudioMixer_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID);

void* AudioMixer_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID)
{
    (void)inAllocator;
    if (inRequestedTypeUUID == NULL || !CFEqual(inRequestedTypeUUID, kAudioServerPlugInTypeUUID)) {
        return NULL;
    }
    return gDriverRef;
}

#pragma mark - IUnknown

static HRESULT AM_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface)
{
    if (inDriver != gDriverRef || outInterface == NULL) { return kAudioHardwareBadObjectError; }

    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    if (requested == NULL) { return kAudioHardwareIllegalOperationError; }

    HRESULT result = E_NOINTERFACE;
    if (CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID)) {
        atomic_fetch_add(&gRefCount, 1);
        *outInterface = gDriverRef;
        result = S_OK;
    }
    CFRelease(requested);
    return result;
}

static ULONG AM_AddRef(void* inDriver)
{
    if (inDriver != gDriverRef) { return 0; }
    return atomic_fetch_add(&gRefCount, 1) + 1;
}

static ULONG AM_Release(void* inDriver)
{
    if (inDriver != gDriverRef) { return 0; }
    // The driver object is static; the count only guards against underflow.
    ULONG current = atomic_load(&gRefCount);
    while (current > 0 && !atomic_compare_exchange_weak(&gRefCount, &current, current - 1)) { }
    return current > 0 ? current - 1 : 0;
}

#pragma mark - Basic operations

static OSStatus AM_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost)
{
    AM_CHECK_DRIVER(inDriver);
    gHost = inHost;
    AM_InitTimebase();
    AM_RingReset();
    pthread_mutex_lock(&gStateMutex);
    for (UInt32 i = 0; i < kDeviceCount; ++i) { gStreamActive[i] = true; }
    pthread_mutex_unlock(&gStateMutex);
    return kAudioHardwareNoError;
}

static OSStatus AM_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription,
                                const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID)
{
    (void)inDescription; (void)inClientInfo; (void)outDeviceObjectID;
    AM_CHECK_DRIVER(inDriver);
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus AM_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID)
{
    (void)inDeviceObjectID;
    AM_CHECK_DRIVER(inDriver);
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus AM_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                   const AudioServerPlugInClientInfo* inClientInfo)
{
    (void)inClientInfo;
    AM_CHECK_DRIVER(inDriver);
    return AM_DeviceForID(inDeviceObjectID) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus AM_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                      const AudioServerPlugInClientInfo* inClientInfo)
{
    (void)inClientInfo;
    AM_CHECK_DRIVER(inDriver);
    return AM_DeviceForID(inDeviceObjectID) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus AM_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                                    UInt64 inChangeAction, void* inChangeInfo)
{
    (void)inChangeAction; (void)inChangeInfo;
    AM_CHECK_DRIVER(inDriver);
    return AM_DeviceForID(inDeviceObjectID) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus AM_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                                  UInt64 inChangeAction, void* inChangeInfo)
{
    (void)inChangeAction; (void)inChangeInfo;
    AM_CHECK_DRIVER(inDriver);
    return AM_DeviceForID(inDeviceObjectID) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

#pragma mark - Property operations

static Boolean AM_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                              pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress)
{
    (void)inClientProcessID;
    if (inDriver != gDriverRef) { return false; }
    AMReply r = { 0, 0, NULL };
    return AM_Property(inObjectID, inAddress, 0, NULL, &r) == kAudioHardwareNoError;
}

static OSStatus AM_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                      pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress,
                                      Boolean* outIsSettable)
{
    (void)inClientProcessID;
    AM_CHECK_DRIVER(inDriver);
    if (outIsSettable == NULL) { return kAudioHardwareIllegalOperationError; }

    AMReply r = { 0, 0, NULL };
    OSStatus status = AM_Property(inObjectID, inAddress, 0, NULL, &r);
    if (status != kAudioHardwareNoError) { return status; }

    *outIsSettable = AM_DeviceForStream(inObjectID) != NULL
                  && inAddress->mSelector == kAudioStreamPropertyIsActive;
    return kAudioHardwareNoError;
}

static OSStatus AM_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                       pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress,
                                       UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize)
{
    (void)inClientProcessID;
    AM_CHECK_DRIVER(inDriver);
    if (outDataSize == NULL) { return kAudioHardwareIllegalOperationError; }

    AMReply r = { 0, 0, NULL };
    OSStatus status = AM_Property(inObjectID, inAddress, inQualifierDataSize, inQualifierData, &r);
    if (status == kAudioHardwareNoError) { *outDataSize = r.size; }
    return status;
}

static OSStatus AM_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                   pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress,
                                   UInt32 inQualifierDataSize, const void* inQualifierData,
                                   UInt32 inDataSize, UInt32* outDataSize, void* outData)
{
    (void)inClientProcessID;
    AM_CHECK_DRIVER(inDriver);
    if (outDataSize == NULL || outData == NULL) { return kAudioHardwareIllegalOperationError; }

    AMReply r = { inDataSize, 0, outData };
    OSStatus status = AM_Property(inObjectID, inAddress, inQualifierDataSize, inQualifierData, &r);
    if (status == kAudioHardwareNoError) { *outDataSize = r.size; }
    return status;
}

static OSStatus AM_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                   pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress,
                                   UInt32 inQualifierDataSize, const void* inQualifierData,
                                   UInt32 inDataSize, const void* inData)
{
    (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    AM_CHECK_DRIVER(inDriver);
    if (inAddress == NULL) { return kAudioHardwareIllegalOperationError; }

    const AMDevice* d = AM_DeviceForStream(inObjectID);
    if (d == NULL || inAddress->mSelector != kAudioStreamPropertyIsActive) {
        return kAudioHardwareUnsupportedOperationError;
    }
    if (inDataSize != sizeof(UInt32) || inData == NULL) { return kAudioHardwareBadPropertySizeError; }

    Boolean active = *(const UInt32*)inData != 0;
    Boolean changed = false;
    pthread_mutex_lock(&gStateMutex);
    UInt32 index = AM_DeviceIndex(d);
    if (gStreamActive[index] != active) {
        gStreamActive[index] = active;
        changed = true;
    }
    pthread_mutex_unlock(&gStateMutex);

    if (changed && gHost != NULL) {
        AudioObjectPropertyAddress changedAddress = {
            kAudioStreamPropertyIsActive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        gHost->PropertiesChanged(gHost, inObjectID, 1, &changedAddress);
    }
    return kAudioHardwareNoError;
}

#pragma mark - IO operations

static OSStatus AM_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    (void)inClientID;
    AM_CHECK_DRIVER(inDriver);
    const AMDevice* d = AM_DeviceForID(inDeviceObjectID);
    if (d == NULL) { return kAudioHardwareBadObjectError; }

    pthread_mutex_lock(&gStateMutex);
    if (atomic_load_explicit(&gAnchorHostTime, memory_order_relaxed) == 0) {
        atomic_store_explicit(&gAnchorHostTime, mach_absolute_time(), memory_order_release);
    }
    gRunCount[AM_DeviceIndex(d)] += 1;
    pthread_mutex_unlock(&gStateMutex);
    return kAudioHardwareNoError;
}

static OSStatus AM_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    (void)inClientID;
    AM_CHECK_DRIVER(inDriver);
    const AMDevice* d = AM_DeviceForID(inDeviceObjectID);
    if (d == NULL) { return kAudioHardwareBadObjectError; }

    pthread_mutex_lock(&gStateMutex);
    UInt32 index = AM_DeviceIndex(d);
    if (gRunCount[index] > 0) { gRunCount[index] -= 1; }
    pthread_mutex_unlock(&gStateMutex);
    return kAudioHardwareNoError;
}

// Realtime. Reports the start of the most recent zero-time-stamp period. Both
// time and sample time derive from the host clock, so every device of this
// driver runs at exactly the same rate.
static OSStatus AM_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                    UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed)
{
    (void)inDeviceObjectID; (void)inClientID;
    AM_CHECK_DRIVER(inDriver);

    const Float64 ticksPerPeriod = gHostTicksPerFrame * (Float64)kZeroTimeStampPeriod;
    const UInt64 anchor = atomic_load_explicit(&gAnchorHostTime, memory_order_acquire);
    const UInt64 now = mach_absolute_time();
    const UInt64 elapsed = now > anchor ? now - anchor : 0;
    const UInt64 periods = (UInt64)((Float64)elapsed / ticksPerPeriod);

    *outSampleTime = (Float64)periods * (Float64)kZeroTimeStampPeriod;
    *outHostTime = anchor + (UInt64)((Float64)periods * ticksPerPeriod);
    *outSeed = 1;
    return kAudioHardwareNoError;
}

static OSStatus AM_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                     UInt32 inClientID, UInt32 inOperationID,
                                     Boolean* outWillDo, Boolean* outWillDoInPlace)
{
    (void)inClientID;
    AM_CHECK_DRIVER(inDriver);
    const AMDevice* d = AM_DeviceForID(inDeviceObjectID);
    if (d == NULL) { return kAudioHardwareBadObjectError; }

    Boolean willDo = d->isInput ? (inOperationID == kAudioServerPlugInIOOperationReadInput)
                                : (inOperationID == kAudioServerPlugInIOOperationWriteMix);
    if (outWillDo != NULL) { *outWillDo = willDo; }
    if (outWillDoInPlace != NULL) { *outWillDoInPlace = true; }
    return kAudioHardwareNoError;
}

static OSStatus AM_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                    UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize,
                                    const AudioServerPlugInIOCycleInfo* inIOCycleInfo)
{
    (void)inDeviceObjectID; (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    AM_CHECK_DRIVER(inDriver);
    return kAudioHardwareNoError;
}

// Realtime. The sink stores its mix in the ring at the cycle's output time;
// the input reads the ring at the cycle's input time.
static OSStatus AM_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                 AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID,
                                 UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo,
                                 void* ioMainBuffer, void* ioSecondaryBuffer)
{
    (void)inDeviceObjectID; (void)inStreamObjectID; (void)inClientID; (void)ioSecondaryBuffer;
    AM_CHECK_DRIVER(inDriver);
    if (ioMainBuffer == NULL || inIOCycleInfo == NULL) { return kAudioHardwareIllegalOperationError; }

    if (inOperationID == kAudioServerPlugInIOOperationWriteMix) {
        AM_RingWrite((SInt64)inIOCycleInfo->mOutputTime.mSampleTime, (const Float32*)ioMainBuffer, inIOBufferFrameSize);
    } else if (inOperationID == kAudioServerPlugInIOOperationReadInput) {
        AM_RingRead((SInt64)inIOCycleInfo->mInputTime.mSampleTime, (Float32*)ioMainBuffer, inIOBufferFrameSize);
    }
    return kAudioHardwareNoError;
}

static OSStatus AM_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                  UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize,
                                  const AudioServerPlugInIOCycleInfo* inIOCycleInfo)
{
    (void)inDeviceObjectID; (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    AM_CHECK_DRIVER(inDriver);
    return kAudioHardwareNoError;
}
