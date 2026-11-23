// probe.c — end-to-end check of the installed driver through the real HAL.
//
// Usage: probe [seconds]            loop test (default 5 s)
//        probe --listen [seconds]   only record; report anything non-silent
//
// The loop test plays a pseudo-random stereo signal into the hidden
// "Audio Mixer Sink" and records "Audio Mixer Out" at the same time. Every
// recorded frame is checked as it arrives, so runs of any length use constant
// memory. It reports bit-exact, dropped and wrong frames, the loop latency and
// the actual frame rate.
//
// --listen shows what the input delivers when nobody is writing, e.g. after
// a writer was killed: it must be silence.
//
// Capturing from an input needs microphone permission for the app that runs
// this tool (Terminal, an IDE, ...). Without it macOS delivers silence.

#include <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "Identity.h"

enum { kMaxSeconds = 24 * 3600 };

static const Float64 kRate = 48000.0;

// Played signal: a hash of the frame index, so any frame can be regenerated
// and checked later. Values stay inside [-0.5, 0.5).
static Float32 Sample(UInt64 frame, UInt32 channel)
{
    UInt64 x = (frame + 1) * 6364136223846793005ull + 1442695040888963407ull + channel * 0x9E3779B97F4A7C15ull;
    x ^= x >> 33;
    return (Float32)((SInt32)(x & 0xFFFFFF) - 0x800000) / (Float32)0x1000000;
}

typedef struct {
    // Writer (sink). firstOutputSampleTime is published by `started`.
    _Atomic(int)    started;
    Float64         firstOutputSampleTime;
    Float64         outputLead;           // output time minus "now", in frames
    _Atomic(UInt64) played;

    // Reader (input)
    Float64         inputLag;             // "now" minus input time, in frames
    UInt64          recorded;
    UInt64          firstInputHost, lastInputHost;
    UInt64          exact, dropped, wrong, nonZero;
} Probe;

static OSStatus SinkProc(AudioObjectID dev, const AudioTimeStamp* now, const AudioBufferList* in,
                         const AudioTimeStamp* inTime, AudioBufferList* out, const AudioTimeStamp* outTime, void* ctx)
{
    (void)dev; (void)in; (void)inTime;
    Probe* p = ctx;
    const UInt64 played = atomic_load_explicit(&p->played, memory_order_relaxed);
    if (played == 0) {
        p->firstOutputSampleTime = outTime->mSampleTime;
        p->outputLead = outTime->mSampleTime - now->mSampleTime;
    }
    UInt32 frames = 0;
    for (UInt32 b = 0; b < out->mNumberBuffers; ++b) {
        AudioBuffer* buf = &out->mBuffers[b];
        Float32* s = buf->mData;
        const UInt32 ch = buf->mNumberChannels;
        frames = buf->mDataByteSize / (UInt32)sizeof(Float32) / ch;
        for (UInt32 i = 0; i < frames; ++i) {
            for (UInt32 c = 0; c < ch; ++c) {
                s[i * ch + c] = c < 2 ? Sample(played + i, c) : 0.0f;
            }
        }
    }
    atomic_store_explicit(&p->played, played + frames, memory_order_release);
    if (played == 0) { atomic_store_explicit(&p->started, 1, memory_order_release); }
    return 0;
}

static OSStatus InputProc(AudioObjectID dev, const AudioTimeStamp* now, const AudioBufferList* in,
                          const AudioTimeStamp* inTime, AudioBufferList* out, const AudioTimeStamp* outTime, void* ctx)
{
    (void)dev; (void)out; (void)outTime;
    Probe* p = ctx;
    if (in->mNumberBuffers == 0) { return 0; }
    const AudioBuffer* buf = &in->mBuffers[0];
    const UInt32 ch = buf->mNumberChannels;
    const UInt32 frames = buf->mDataByteSize / (UInt32)sizeof(Float32) / ch;
    const Float32* s = buf->mData;

    const UInt64 host = mach_absolute_time();
    if (p->recorded == 0) {
        p->inputLag = now->mSampleTime - inTime->mSampleTime;
        p->firstInputHost = host;
    }
    p->lastInputHost = host;
    p->recorded += frames;

    const Boolean started = atomic_load_explicit(&p->started, memory_order_acquire) != 0;
    const UInt64 played = atomic_load_explicit(&p->played, memory_order_acquire);
    for (UInt32 i = 0; i < frames; ++i) {
        const Float32 l = s[i * ch], r = ch > 1 ? s[i * ch + 1] : 0.0f;
        p->nonZero += (l != 0.0f) + (r != 0.0f);
        if (!started) { continue; }

        // The frame recorded at input sample time T is signal frame
        // T - firstOutputSampleTime. Only frames the writer has produced count.
        const Float64 k = inTime->mSampleTime + (Float64)i - p->firstOutputSampleTime;
        if (k < 0 || k >= (Float64)played) { continue; }
        const UInt64 frame = (UInt64)k;
        if (l == Sample(frame, 0) && r == Sample(frame, 1)) { p->exact++; }
        else if (l == 0.0f && r == 0.0f) { p->dropped++; }
        else { p->wrong++; }
    }
    return 0;
}

static AudioObjectID DeviceForUID(const char* uidString)
{
    CFStringRef uid = CFStringCreateWithCString(NULL, uidString, kCFStringEncodingUTF8);
    AudioObjectID dev = kAudioObjectUnknown;
    UInt32 size = sizeof(dev);
    AudioObjectPropertyAddress a = { kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(uid), &uid, &size, &dev);
    CFRelease(uid);
    return dev;
}

int main(int argc, char** argv)
{
    const Boolean listen = argc > 1 && strcmp(argv[1], "--listen") == 0;
    if (listen) { argc--; argv++; }
    const int seconds = argc > 1 ? atoi(argv[1]) : 5;
    if (seconds < 1 || seconds > kMaxSeconds) { fprintf(stderr, "seconds must be 1..%d\n", kMaxSeconds); return 2; }

    const AudioObjectID sink = DeviceForUID(AM_SINK_UID), input = DeviceForUID(AM_OUT_UID);
    if (sink == kAudioObjectUnknown || input == kAudioObjectUnknown) {
        fprintf(stderr, "driver not installed: %s=%u %s=%u\n", AM_SINK_NAME, sink, AM_OUT_NAME, input);
        return 1;
    }

    static Probe p;
    AudioDeviceIOProcID sinkProc = NULL, inputProc = NULL;
    if (AudioDeviceCreateIOProcID(input, InputProc, &p, &inputProc) ||
        (!listen && AudioDeviceCreateIOProcID(sink, SinkProc, &p, &sinkProc))) {
        fprintf(stderr, "cannot create IO procs\n");
        return 1;
    }

    AudioDeviceStart(input, inputProc);
    if (listen) {
        printf("listening to \"%s\" for %d s ...\n", AM_OUT_NAME, seconds);
    } else {
        AudioDeviceStart(sink, sinkProc);
        printf("playing into \"%s\", recording \"%s\" for %d s ...\n", AM_SINK_NAME, AM_OUT_NAME, seconds);
    }
    fflush(stdout);
    sleep((unsigned)seconds);
    if (!listen) {
        AudioDeviceStop(sink, sinkProc);
        usleep(200000);   // let the tail of the signal arrive
    }
    AudioDeviceStop(input, inputProc);
    AudioDeviceDestroyIOProcID(input, inputProc);
    if (!listen) { AudioDeviceDestroyIOProcID(sink, sinkProc); }

    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    const double elapsed = (double)(p.lastInputHost - p.firstInputHost) * tb.numer / tb.denom / 1e9;
    const double rate = elapsed > 0 ? (double)p.recorded / elapsed : 0.0;

    if (listen) {
        const Boolean ok = p.recorded > 0 && p.nonZero == 0;
        printf("recorded %llu frames (%.1f frames/s), %llu non-zero samples\n%s\n",
               (unsigned long long)p.recorded, rate, (unsigned long long)p.nonZero, ok ? "PASS (silent)" : "FAIL");
        return ok ? 0 : 1;
    }

    const UInt64 played = atomic_load(&p.played);
    const UInt64 compared = p.exact + p.dropped + p.wrong;
    printf("played %llu frames, recorded %llu frames\n", (unsigned long long)played, (unsigned long long)p.recorded);
    printf("input rate: %.1f frames/s\n", rate);
    printf("loop latency: %.0f frames (%.2f ms) = output lead %.0f + input lag %.0f\n",
           p.outputLead + p.inputLag, (p.outputLead + p.inputLag) / kRate * 1000.0, p.outputLead, p.inputLag);
    printf("compared %llu frames: %llu bit-exact, %llu dropped (silent), %llu wrong\n",
           (unsigned long long)compared, (unsigned long long)p.exact,
           (unsigned long long)p.dropped, (unsigned long long)p.wrong);

    if (compared > 0 && p.exact == 0 && p.wrong == 0) {
        printf("everything was silent: either the installed driver is older than stage 1.3,\n"
               "or the app running this tool has no microphone access\n");
    }
    const Boolean ok = compared > 0 && p.exact == compared;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
