// probe.c — end-to-end check of the installed driver through the real HAL.
//
// Usage: probe [seconds]                loop test (default 5 s)
//        probe --listen [seconds]       only record; report anything non-silent
//        probe --decode L,R [seconds]   only record; check which test channels arrive
//        probe --tone L,R [seconds]     only record; measure a tone on each side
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
// --decode checks a mix made from the coded test signal (`mixer run
// --test-input`, see Shared/TestSignal.h). L and R name the source channel
// expected in the left and right of "Audio Mixer Out", counted from 1, or 0
// for silence, or x for a side that is not checked. It passes if each side
// carries exactly that channel with every frame in order.
//
// --tone checks a mix that went through the resampler (`mixer run
// --test-tone`), where coded samples do not survive. L and R are the pitch in
// Hz expected on each side, 0 for silence, or x. For each tone it fits a sine
// to stretches of the recording and reports the level, the pitch and the
// residual: everything that is not the tone. It passes if the pitch is right
// and the residual is below -80 dB.
//
// Capturing from an input needs microphone permission for the app that runs
// this tool (Terminal, an IDE, ...). Without it macOS delivers silence.

#include <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "Identity.h"
#include "TestSignal.h"

enum { kMaxSeconds = 24 * 3600, kMaxToneSeconds = 600, kToneWindow = 4096 };
enum { kUnchecked = -1 };     // a side given as "x"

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

    // --decode, per side of the recorded stereo
    Boolean         decode;
    struct Side {
        UInt64      coded;                          // coded samples
        UInt64      perChannel[AM_TEST_MAX_CHANNELS];
        UInt64      silent, other;                  // zero / neither zero nor coded
        UInt64      jumps;                          // coded frame index did not follow on
        UInt64      silentInside;                   // zeros after the first coded sample
        Boolean     haveLast;
        UInt32      last;
    } side[2];
    UInt64          misaligned;                     // both sides coded, different frames

    // --tone: the recording itself, interleaved stereo
    Float32*        tape;
    UInt64          tapeFrames, tapeCapacity;
} Probe;

static void DecodeFrame(Probe* p, Float32 l, Float32 r)
{
    const Float32 v[2] = { l, r };
    UInt32 frame[2] = { 0, 0 };
    Boolean coded[2] = { false, false };
    for (int s = 0; s < 2; ++s) {
        struct Side* side = &p->side[s];
        UInt32 channel = 0;
        if (v[s] == 0.0f) {
            side->silent++;
            side->silentInside += side->haveLast;
        } else if (AMTestDecode(v[s], &frame[s], &channel)) {
            coded[s] = true;
            side->coded++;
            side->perChannel[channel]++;
            if (side->haveLast && frame[s] != ((side->last + 1) & (AM_TEST_FRAME_PERIOD - 1))) { side->jumps++; }
            side->last = frame[s];
            side->haveLast = true;
        } else {
            side->other++;
        }
    }
    if (coded[0] && coded[1] && frame[0] != frame[1]) { p->misaligned++; }
}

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
        if (p->tape != NULL) {
            if (p->tapeFrames < p->tapeCapacity) { p->tape[2 * p->tapeFrames] = l; p->tape[2 * p->tapeFrames + 1] = r; p->tapeFrames++; }
            continue;
        }
        if (p->decode) { DecodeFrame(p, l, r); continue; }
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

// Least-squares fit of a·sin(wn) + b·cos(wn) + c to every second sample of
// `y`. Returns the mean square of what is left over.
static double FitTone(const Float32* y, int n, double w, double* outAmplitude)
{
    double m[3][4] = { { 0 } };
    for (int i = 0; i < n; ++i) {
        const double basis[3] = { sin(w * i), cos(w * i), 1.0 };
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) { m[r][c] += basis[r] * basis[c]; }
            m[r][3] += basis[r] * y[2 * i];
        }
    }
    for (int i = 0; i < 3; ++i) {
        int pivot = i;
        for (int r = i + 1; r < 3; ++r) { if (fabs(m[r][i]) > fabs(m[pivot][i])) { pivot = r; } }
        for (int c = 0; c < 4; ++c) { const double t = m[i][c]; m[i][c] = m[pivot][c]; m[pivot][c] = t; }
        for (int r = 0; r < 3; ++r) {
            if (r == i) { continue; }
            const double f = m[r][i] / m[i][i];
            for (int c = 0; c < 4; ++c) { m[r][c] -= f * m[i][c]; }
        }
    }
    const double a = m[0][3] / m[0][0], b = m[1][3] / m[1][1], dc = m[2][3] / m[2][2];
    double residual = 0.0;
    for (int i = 0; i < n; ++i) {
        const double e = y[2 * i] - (a * sin(w * i) + b * cos(w * i) + dc);
        residual += e * e;
    }
    *outAmplitude = sqrt(a * a + b * b);
    return residual / n;
}

// Measures one side of a --tone recording against the expected pitch
// (Hz, 0 = silence) and prints what it found.
static Boolean ReportTone(const char* name, const Probe* p, int side, double expectedHz)
{
    // Leave out the first second: the mixer may still have been starting.
    const UInt64 skip = (UInt64)kRate;
    if (p->tapeFrames < skip + 4 * kToneWindow) { printf("%s: too little recorded\n", name); return false; }
    const Float32* y = p->tape + 2 * skip + side;
    const UInt64 frames = p->tapeFrames - skip;

    if (expectedHz == 0.0) {
        UInt64 nonZero = 0;
        for (UInt64 i = 0; i < frames; ++i) { nonZero += y[2 * i] != 0.0f; }
        printf("%s: %llu non-zero samples, expected silence\n", name, (unsigned long long)nonZero);
        return nonZero == 0;
    }

    // The worst of up to 24 stretches spread over the recording. In each the
    // pitch is free to sit up to 300 ppm off: a search for the best fit.
    const int windows = frames / kToneWindow < 24 ? (int)(frames / kToneWindow) : 24;
    const UInt64 step = windows > 1 ? (frames - kToneWindow) / (UInt64)(windows - 1) : 0;
    const double w0 = 2.0 * M_PI * expectedHz / kRate, golden = 0.6180339887498949;
    double worstResidual = -300.0, worstOffset = 0.0, low = 1e9, high = 0.0;
    for (int k = 0; k < windows; ++k) {
        const Float32* at = y + 2 * (UInt64)k * step;
        double a = w0 * (1.0 - 300e-6), b = w0 * (1.0 + 300e-6), amplitude = 0.0;
        double x1 = b - golden * (b - a), x2 = a + golden * (b - a);
        double f1 = FitTone(at, kToneWindow, x1, &amplitude), f2 = FitTone(at, kToneWindow, x2, &amplitude);
        for (int i = 0; i < 28; ++i) {
            if (f1 < f2) { b = x2; x2 = x1; f2 = f1; x1 = b - golden * (b - a); f1 = FitTone(at, kToneWindow, x1, &amplitude); }
            else         { a = x1; x1 = x2; f1 = f2; x2 = a + golden * (b - a); f2 = FitTone(at, kToneWindow, x2, &amplitude); }
        }
        const double w = 0.5 * (a + b);
        const double residual = FitTone(at, kToneWindow, w, &amplitude);
        const double residualDb = 10.0 * log10(residual / (amplitude * amplitude / 2.0 + 1e-300) + 1e-30);
        const double offset = (w / w0 - 1.0) * 1e6;
        if (residualDb > worstResidual) { worstResidual = residualDb; }
        if (fabs(offset) > fabs(worstOffset)) { worstOffset = offset; }
        if (amplitude < low) { low = amplitude; }
        if (amplitude > high) { high = amplitude; }
    }
    printf("%s: tone at %.4f Hz (%+.2f ppm from %.0f), level %.2f dBFS (steady within %.4f dB), residual %.1f dB\n", name,
           expectedHz * (1.0 + worstOffset * 1e-6), worstOffset, expectedHz, 20.0 * log10(high + 1e-30),
           20.0 * log10((high + 1e-30) / (low + 1e-30)), worstResidual);
    return high > 1e-3 && fabs(worstOffset) < 20.0 && worstResidual < -80.0 && high / (low + 1e-30) < 1.001;
}

// Reads "A,B" where each part is a number or x (not checked). Returns false
// if either part is neither.
static Boolean ParsePair(const char* text, double out[2])
{
    char first[32] = "", second[32] = "";
    if (sscanf(text, "%31[^,],%31s", first, second) != 2) { return false; }
    const char* parts[2] = { first, second };
    for (int i = 0; i < 2; ++i) {
        char* end = NULL;
        if (strcmp(parts[i], "x") == 0) { out[i] = kUnchecked; continue; }
        out[i] = strtod(parts[i], &end);
        if (end == parts[i] || *end != '\0' || !(out[i] >= 0.0)) { return false; }
    }
    return true;
}

// Checks one side of a --decode run against the expected source channel
// (1-based, 0 = silence) and prints what it carried.
static Boolean ReportSide(const char* name, const struct Side* side, int expected)
{
    printf("%s: %llu coded samples", name, (unsigned long long)side->coded);
    for (UInt32 c = 0; c < AM_TEST_MAX_CHANNELS; ++c) {
        if (side->perChannel[c]) { printf(" [channel %u: %llu]", c + 1, (unsigned long long)side->perChannel[c]); }
    }
    printf(", %llu silent, %llu other, %llu jumps, %llu silent in between\n", (unsigned long long)side->silent,
           (unsigned long long)side->other, (unsigned long long)side->jumps, (unsigned long long)side->silentInside);
    if (expected == 0) { return side->coded == 0 && side->other == 0 && side->silent > 0; }
    return side->coded > 0 && side->perChannel[expected - 1] == side->coded && side->other == 0 &&
           side->jumps == 0 && side->silentInside == 0;
}

int main(int argc, char** argv)
{
    static Probe p;
    double expected[2] = { 0, 0 };
    const Boolean decode = argc > 2 && strcmp(argv[1], "--decode") == 0;
    const Boolean tone = argc > 2 && strcmp(argv[1], "--tone") == 0;
    if (decode) {
        if (!ParsePair(argv[2], expected) || expected[0] > AM_TEST_MAX_CHANNELS || expected[1] > AM_TEST_MAX_CHANNELS ||
            expected[0] != floor(expected[0]) || expected[1] != floor(expected[1])) {
            fprintf(stderr, "--decode needs L,R: source channels 1..%u, 0 for silence, or x to skip a side\n", AM_TEST_MAX_CHANNELS);
            return 2;
        }
        p.decode = true;
        argc -= 2; argv += 2;
    } else if (tone) {
        if (!ParsePair(argv[2], expected) || expected[0] >= kRate / 2 || expected[1] >= kRate / 2) {
            fprintf(stderr, "--tone needs L,R: the pitch in Hz on each side, 0 for silence, or x to skip a side\n");
            return 2;
        }
        argc -= 2; argv += 2;
    }
    const Boolean listen = decode || tone || (argc > 1 && strcmp(argv[1], "--listen") == 0);
    if (listen && !decode && !tone) { argc--; argv++; }
    const int seconds = argc > 1 ? atoi(argv[1]) : 5;
    if (seconds < 1 || seconds > kMaxSeconds) { fprintf(stderr, "seconds must be 1..%d\n", kMaxSeconds); return 2; }
    if (tone) {
        if (seconds < 2 || seconds > kMaxToneSeconds) { fprintf(stderr, "--tone records 2..%d seconds\n", kMaxToneSeconds); return 2; }
        p.tapeCapacity = (UInt64)(seconds + 1) * (UInt64)kRate;
        p.tape = calloc(p.tapeCapacity, 2 * sizeof(Float32));
        if (p.tape == NULL) { fprintf(stderr, "out of memory\n"); return 1; }
    }

    const AudioObjectID sink = DeviceForUID(AM_SINK_UID), input = DeviceForUID(AM_OUT_UID);
    if (sink == kAudioObjectUnknown || input == kAudioObjectUnknown) {
        fprintf(stderr, "driver not installed: %s=%u %s=%u\n", AM_SINK_NAME, sink, AM_OUT_NAME, input);
        return 1;
    }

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

    if (tone) {
        printf("recorded %llu frames (%.1f frames/s)\n", (unsigned long long)p.recorded, rate);
        const Boolean left = expected[0] == kUnchecked || ReportTone("left ", &p, 0, expected[0]);
        const Boolean right = expected[1] == kUnchecked || ReportTone("right", &p, 1, expected[1]);
        printf("%s\n", left && right ? "PASS" : "FAIL");
        return left && right ? 0 : 1;
    }
    if (decode) {
        printf("recorded %llu frames (%.1f frames/s)\n", (unsigned long long)p.recorded, rate);
        const Boolean left = expected[0] == kUnchecked || ReportSide("left ", &p.side[0], (int)expected[0]);
        const Boolean right = expected[1] == kUnchecked || ReportSide("right", &p.side[1], (int)expected[1]);
        // Left and right are only expected to line up when both are checked.
        const Boolean aligned = p.misaligned == 0 || expected[0] == kUnchecked || expected[1] == kUnchecked;
        if (!aligned) { printf("%llu frames with left and right from different source frames\n", (unsigned long long)p.misaligned); }
        const Boolean ok = left && right && aligned;
        printf("%s\n", ok ? "PASS" : "FAIL");
        return ok ? 0 : 1;
    }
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
