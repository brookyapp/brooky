// tests.cpp — engine tests that need no audio hardware.
//
// Most of them push the coded test signal (Shared/TestSignal.h) through the
// engine and decode what comes out, so they check not just that audio flows
// but which source channel ended up where and that no frame was lost,
// repeated or mixed up with another.

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#include "EngineCore.h"
#include "FrameFifo.h"
#include "Mixer.h"
#include "TestSignal.h"

using namespace am;

static int gChecks = 0;
static int gFailures = 0;

#define CHECK(cond, ...) do {                                   \
    gChecks++;                                                  \
    if (!(cond)) {                                              \
        gFailures++;                                            \
        std::fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
        std::fprintf(stderr, __VA_ARGS__);                      \
        std::fprintf(stderr, "\n");                             \
    }                                                           \
} while (0)

static bool near(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

// `frames` frames of the coded signal for `channels` channels, starting at `first`.
static std::vector<float> coded(uint64_t first, uint32_t frames, uint32_t channels)
{
    std::vector<float> v(static_cast<size_t>(frames) * channels);
    for (uint32_t i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < channels; ++c) { v[static_cast<size_t>(i) * channels + c] = AMTestSample(first + i, c); }
    }
    return v;
}

static Strip stereo(uint32_t left, uint32_t right) { Strip s; s.kind = Strip::Kind::Stereo; s.left = left; s.right = right; return s; }
static Strip mono(uint32_t channel, float pan) { Strip s; s.kind = Strip::Kind::Mono; s.left = s.right = channel; s.pan = pan; return s; }

#pragma mark - Test signal

static void testSignal()
{
    uint32_t bad = 0;
    for (uint64_t frame : { 0ull, 1ull, 12345ull, 1048575ull, 1048576ull, 99999999ull }) {
        for (uint32_t c = 0; c < AM_TEST_MAX_CHANNELS; ++c) {
            uint32_t f = 0, ch = 99;
            const float v = AMTestSample(frame, c);
            bad += !(AMTestDecode(v, &f, &ch) && f == (frame & (AM_TEST_FRAME_PERIOD - 1)) && ch == c && v != 0.0f);
        }
    }
    CHECK(bad == 0, "coded samples do not decode: %u", bad);
    uint32_t f, ch;
    CHECK(!AMTestDecode(0.0f, &f, &ch), "silence decoded as a coded sample");
    CHECK(!AMTestDecode(0.2f, &f, &ch) && !AMTestDecode(0.75f, &f, &ch) && !AMTestDecode(-0.3f, &f, &ch),
          "a value outside the coded range decoded");
    // Between two neighbouring coded values there is no other float in the
    // upper half of the range, and exactly one in the lower half.
    CHECK(!AMTestDecode(std::nextafter(AMTestSample(5, 3), 1.0f), &f, &ch), "an off-grid value decoded");
}

#pragma mark - FIFO

static void testFifo()
{
    FrameFifo fifo(3, 10);
    CHECK(fifo.capacity() == 16, "capacity %u", fifo.capacity());
    CHECK(fifo.available() == 0, "new FIFO is not empty");

    // Many wraps with uneven block sizes: every frame comes out once, in order.
    uint64_t written = 0, read = 0;
    uint32_t wrong = 0;
    std::mt19937 rng(1);
    for (int step = 0; step < 20000; ++step) {
        const uint32_t n = rng() % 12;
        if (rng() & 1) {
            const auto block = coded(written, n, 3);
            written += fifo.write(block.data(), n);
        } else {
            float out[12 * 3];
            const uint32_t got = fifo.read(out, n);
            for (uint32_t i = 0; i < got; ++i) {
                for (uint32_t c = 0; c < 3; ++c) { wrong += out[i * 3 + c] != AMTestSample(read + i, c); }
            }
            read += got;
        }
        wrong += fifo.available() != written - read;
        wrong += fifo.available() > fifo.capacity();
    }
    CHECK(wrong == 0, "FIFO returned %u wrong samples or counts", wrong);
    CHECK(written > 10000, "FIFO test wrote only %llu frames", (unsigned long long)written);

    // A full FIFO refuses the rest instead of overwriting.
    FrameFifo small(1, 4);
    const float ramp[6] = { 1, 2, 3, 4, 5, 6 };
    CHECK(small.write(ramp, 6) == 4, "write into a 4-frame FIFO");
    CHECK(small.write(ramp, 1) == 0, "write into a full FIFO");
    CHECK(small.discard(3) == 3 && small.available() == 1, "discard");
    float one = 0;
    CHECK(small.read(&one, 5) == 1 && one == 4.0f, "read after discard returned %f", one);
    CHECK(small.discard(9) == 0, "discard from an empty FIFO");
}

static void testFifoThreads()
{
    enum : uint64_t { kTotal = 3000000 };
    FrameFifo fifo(2, 512);
    std::thread writer([&] {
        std::mt19937 rng(2);
        for (uint64_t sent = 0; sent < kTotal;) {
            const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(1 + rng() % 200, kTotal - sent));
            const auto block = coded(sent, n, 2);
            for (uint32_t done = 0; done < n;) { done += fifo.write(block.data() + done * 2, n - done); }
            sent += n;
        }
    });
    uint64_t received = 0, wrong = 0;
    std::mt19937 rng(3);
    std::vector<float> out(300 * 2);
    while (received < kTotal) {
        const uint32_t got = fifo.read(out.data(), 1 + rng() % 300);
        for (uint32_t i = 0; i < got; ++i) {
            wrong += out[2 * i] != AMTestSample(received + i, 0) || out[2 * i + 1] != AMTestSample(received + i, 1);
        }
        received += got;
    }
    writer.join();
    CHECK(wrong == 0, "threaded FIFO: %llu wrong frames of %llu", (unsigned long long)wrong, (unsigned long long)kTotal);
}

#pragma mark - Gains and strip parsing

static void testGains()
{
    CHECK(dbToLinear(0.0f) == 1.0f, "0 dB is not exactly 1");
    CHECK(near(dbToLinear(-6.0f), 0.501187, 1e-6), "-6 dB = %f", dbToLinear(-6.0f));
    CHECK(near(dbToLinear(20.0f), 10.0, 1e-5), "+20 dB = %f", dbToLinear(20.0f));
    CHECK(dbToLinear(-120.0f) == 0.0f && dbToLinear(-500.0f) == 0.0f, "-120 dB and below must be silent");

    StripGains g = stripGains(mono(0, 0.0f));
    CHECK(near(g.left, std::sqrt(0.5), 1e-7) && g.left == g.right, "mono centre: %f / %f", g.left, g.right);
    CHECK(near(20.0 * std::log10(g.left), -3.0103, 1e-3), "mono centre is not -3 dB");
    g = stripGains(mono(0, -1.0f));
    CHECK(g.left == 1.0f && g.right == 0.0f, "mono hard left: %f / %f", g.left, g.right);
    g = stripGains(mono(0, 1.0f));
    CHECK(g.left == 0.0f && g.right == 1.0f, "mono hard right: %f / %f", g.left, g.right);
    for (float pan = -1.0f; pan <= 1.0f; pan += 0.125f) {
        g = stripGains(mono(0, pan));
        CHECK(near(g.left * g.left + g.right * g.right, 1.0, 1e-6), "mono pan %f does not keep the power", pan);
    }

    g = stripGains(stereo(0, 1));
    CHECK(g.left == 1.0f && g.right == 1.0f, "stereo centre must be unity: %f / %f", g.left, g.right);
    Strip s = stereo(0, 1);
    s.pan = -0.5f;
    g = stripGains(s);
    CHECK(g.left == 1.0f && g.right == 0.5f, "stereo balance -0.5: %f / %f", g.left, g.right);
    s.pan = 1.0f;
    g = stripGains(s);
    CHECK(g.left == 0.0f && g.right == 1.0f, "stereo balance +1: %f / %f", g.left, g.right);
    s.pan = 0.0f;
    s.gainDb = -6.0f;
    g = stripGains(s);
    CHECK(near(g.left, 0.501187, 1e-6) && g.left == g.right, "stereo -6 dB: %f / %f", g.left, g.right);
}

static bool rejects(const char* spec)
{
    try { parseStrip(spec); } catch (const std::invalid_argument&) { return true; }
    return false;
}

static void testParse()
{
    Strip s = parseStrip("stereo:3/7");
    CHECK(s.kind == Strip::Kind::Stereo && s.left == 2 && s.right == 6 && s.gainDb == 0 && s.pan == 0 && !s.mute, "stereo:3/7");
    s = parseStrip("mono:5:gain=-4.5:pan=-1:mute");
    CHECK(s.kind == Strip::Kind::Mono && s.left == 4 && s.gainDb == -4.5f && s.pan == -1.0f && s.mute, "mono with options");
    s = parseStrip("stereo:2/1:pan=0.25");
    CHECK(s.left == 1 && s.right == 0 && s.pan == 0.25f, "swapped pair");

    for (const char* bad : { "", "mono", "mono:", "mono:0", "mono:x", "mono:1x", "stereo:1", "stereo:1/", "stereo:/2",
                             "stereo:0/1", "quad:1", "mono:1:pan=2", "mono:1:gain=", "mono:1:gain=abc", "mono:1:loud",
                             "mono:1:gain=nan", "mono:-1" }) {
        CHECK(rejects(bad), "\"%s\" must be rejected", bad);
    }
}

#pragma mark - Mixer

// What a channel of the mix carries over a whole block.
struct Carried {
    int channel = -1;       // source channel if every sample is coded and from one channel
    bool silent = true;     // every sample is exactly zero
    bool clean = true;      // every sample is coded, from one channel, frames in order
};

static Carried carried(const float* stereo, uint32_t frames, uint32_t side, uint64_t firstFrame)
{
    Carried r;
    for (uint32_t i = 0; i < frames; ++i) {
        const float v = stereo[2 * i + side];
        uint32_t f = 0, c = 0;
        if (v != 0.0f) { r.silent = false; }
        if (!AMTestDecode(v, &f, &c) || f != ((firstFrame + i) & (AM_TEST_FRAME_PERIOD - 1)) ||
            (r.channel >= 0 && r.channel != static_cast<int>(c))) {
            r.clean = false;
        } else {
            r.channel = static_cast<int>(c);
        }
    }
    return r;
}

static void testMixerRouting()
{
    enum { kFrames = 300, kChannels = 8 };
    const auto in = coded(777, kFrames, kChannels);
    std::vector<float> out(kFrames * 2);

    // Every channel in turn, hard left and hard right: it appears on that side
    // only, untouched, and the other side is exactly silent.
    for (uint32_t c = 0; c < kChannels; ++c) {
        Mixer(kChannels, { mono(c, -1.0f) }).process(in.data(), out.data(), kFrames);
        Carried l = carried(out.data(), kFrames, 0, 777), r = carried(out.data(), kFrames, 1, 777);
        CHECK(l.clean && l.channel == static_cast<int>(c) && r.silent, "channel %u hard left", c + 1);

        Mixer(kChannels, { mono(c, 1.0f) }).process(in.data(), out.data(), kFrames);
        l = carried(out.data(), kFrames, 0, 777);
        r = carried(out.data(), kFrames, 1, 777);
        CHECK(r.clean && r.channel == static_cast<int>(c) && l.silent, "channel %u hard right", c + 1);
    }

    // Every ordered pair as a stereo strip: left carries the first channel,
    // right the second, bit for bit. Not only 1/2, 3/4 …
    uint32_t badPairs = 0;
    for (uint32_t a = 0; a < kChannels; ++a) {
        for (uint32_t b = 0; b < kChannels; ++b) {
            Mixer(kChannels, { stereo(a, b) }).process(in.data(), out.data(), kFrames);
            for (uint32_t i = 0; i < kFrames; ++i) {
                badPairs += std::memcmp(&out[2 * i], &in[i * kChannels + a], sizeof(float)) != 0;
                badPairs += std::memcmp(&out[2 * i + 1], &in[i * kChannels + b], sizeof(float)) != 0;
            }
        }
    }
    CHECK(badPairs == 0, "stereo strips at unity altered or misrouted %u samples", badPairs);

    // L-only source through a stereo strip: nothing leaks into the right side.
    std::vector<float> leftOnly(kFrames * 2, 0.0f);
    for (uint32_t i = 0; i < kFrames; ++i) { leftOnly[2 * i] = AMTestSample(i, 0); }
    Strip wide = stereo(0, 1);
    wide.gainDb = 6.0f;
    Mixer(2, { wide }).process(leftOnly.data(), out.data(), kFrames);
    uint32_t leaked = 0, missing = 0;
    for (uint32_t i = 0; i < kFrames; ++i) { leaked += out[2 * i + 1] != 0.0f; missing += out[2 * i] == 0.0f; }
    CHECK(leaked == 0 && missing == 0, "L-only source: %u samples leaked right, %u missing left", leaked, missing);

    // Negative zero and other bit patterns pass a unity stereo strip untouched.
    const uint32_t patterns[4] = { 0x80000000u, 0x00000001u, 0x3F800000u, 0xBF000000u };
    float special[4], specialOut[4];
    std::memcpy(special, patterns, sizeof(special));
    Mixer(2, { stereo(0, 1) }).process(special, specialOut, 2);
    CHECK(std::memcmp(special, specialOut, sizeof(special)) == 0, "unity stereo strip altered bit patterns");
}

static void testMixerMath()
{
    enum { kFrames = 257, kChannels = 4 };
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    std::vector<float> in(kFrames * kChannels);
    for (float& v : in) { v = dist(rng); }

    Strip guitar = stereo(0, 1);
    guitar.gainDb = -3.0f;
    guitar.pan = 0.25f;
    Strip voice = mono(2, 0.0f);
    voice.gainDb = 2.0f;
    Strip aside = mono(3, -0.5f);
    Strip muted = stereo(1, 0);
    muted.mute = true;
    const std::vector<Strip> strips = { guitar, voice, aside, muted };

    std::vector<float> out(kFrames * 2);
    Mixer(kChannels, strips).process(in.data(), out.data(), kFrames);

    double worst = 0.0;
    for (uint32_t i = 0; i < kFrames; ++i) {
        double left = 0.0, right = 0.0;
        for (const Strip& s : strips) {
            if (s.mute) { continue; }
            const double gain = std::pow(10.0, s.gainDb / 20.0);
            const double a = in[i * kChannels + s.left];
            const double b = in[i * kChannels + (s.kind == Strip::Kind::Stereo ? s.right : s.left)];
            if (s.kind == Strip::Kind::Mono) {
                left += a * gain * std::sqrt((1.0 - s.pan) / 2.0);
                right += b * gain * std::sqrt((1.0 + s.pan) / 2.0);
            } else {
                left += a * gain * std::min(1.0, 1.0 - s.pan);
                right += b * gain * std::min(1.0, 1.0 + s.pan);
            }
        }
        worst = std::max({ worst, std::fabs(left - out[2 * i]), std::fabs(right - out[2 * i + 1]) });
    }
    CHECK(worst < 2e-6, "mix differs from the reference by %g", worst);

    // The voice sits in the centre: identical in both sides.
    Mixer(kChannels, { voice }).process(in.data(), out.data(), kFrames);
    uint32_t offCentre = 0;
    for (uint32_t i = 0; i < kFrames; ++i) { offCentre += out[2 * i] != out[2 * i + 1]; }
    CHECK(offCentre == 0, "a centred mono strip differs between sides in %u frames", offCentre);

    // No strips, or only muted ones: silence.
    for (float& v : out) { v = 9.0f; }
    Mixer(kChannels, { muted }).process(in.data(), out.data(), kFrames);
    uint32_t nonZero = 0;
    for (float v : out) { nonZero += v != 0.0f; }
    CHECK(nonZero == 0, "muted mix is not silent");

    bool threw = false;
    try { Mixer(2, { stereo(0, 2) }); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "a strip beyond the input's channels must be rejected");
}

#pragma mark - Engine core

// Feeds an EngineCore the coded signal and checks the mix frame by frame.
struct Rig {
    static constexpr uint32_t kChannels = 8, kLeft = 2, kRight = 5;

    EngineCore core;
    uint64_t fed = 0;               // next source frame to capture
    // What came out
    uint64_t good = 0, silent = 0, torn = 0, jumps = 0;
    bool haveLast = false;
    uint32_t last = 0;
    uint64_t silentAfterStart = 0;

    Rig(uint32_t captureBlock, uint32_t slack) : core(config(captureBlock, slack)) {}

    static EngineConfig config(uint32_t captureBlock, uint32_t slack)
    {
        EngineConfig c;
        c.inputChannels = kChannels;
        c.strips = { stereo(kLeft, kRight) };
        c.captureBlock = captureBlock;
        c.slack = slack;
        return c;
    }

    void capture(uint32_t frames)
    {
        const auto block = coded(fed, frames, kChannels);
        core.capture(block.data(), frames);
        fed += frames;
    }

    void check(const float* out, uint32_t frames)
    {
        for (uint32_t i = 0; i < frames; ++i) {
            const float l = out[2 * i], r = out[2 * i + 1];
            uint32_t fl = 0, cl = 0, fr = 0, cr = 0;
            if (l == 0.0f && r == 0.0f) {
                silent++;
                silentAfterStart += haveLast;
            } else if (AMTestDecode(l, &fl, &cl) && AMTestDecode(r, &fr, &cr) && fl == fr && cl == kLeft && cr == kRight) {
                good++;
                if (haveLast && fl != ((last + 1) & (AM_TEST_FRAME_PERIOD - 1))) { jumps++; }
                last = fl;
                haveLast = true;
            } else {
                torn++;
            }
        }
    }

    void render(uint32_t frames)
    {
        std::vector<float> out(static_cast<size_t>(frames) * 2, -7.0f);
        core.render(out.data(), frames);
        check(out.data(), frames);
    }
};

static void testEnginePriming()
{
    Rig rig(256, 128);
    const uint32_t target = rig.core.targetFill(256);
    CHECK(target == 256 + 256 + 128, "target fill %u", target);
    CHECK(rig.core.highFill(256) == target + 256 + 128, "high fill %u", rig.core.highFill(256));

    // Nothing captured: silence, not garbage.
    rig.render(256);
    CHECK(rig.silent == 256 && rig.good == 0 && rig.torn == 0, "render before any capture");

    // Below the target: still silent.
    rig.capture(256);
    rig.capture(256);
    rig.render(256);
    CHECK(rig.silent == 512 && !rig.core.stats().primed, "render below the target must stay silent");

    // More than the target: starts from exactly the target, so the oldest
    // frames are skipped and latency does not depend on how long it waited.
    rig.capture(256);
    rig.capture(256);
    rig.render(256);
    CHECK(rig.good == 256 && rig.core.stats().primed, "render at the target: %llu good", (unsigned long long)rig.good);
    CHECK(rig.core.stats().fill == target - 256, "fill after the first block %u", rig.core.stats().fill);
    CHECK(rig.last == 1024 - target + 255, "first block ended at frame %u", rig.last);

    // Steady state: one block in, one block out, forever in order.
    for (int i = 0; i < 2000; ++i) { rig.capture(256); rig.render(256); }
    const EngineStats s = rig.core.stats();
    CHECK(rig.jumps == 0 && rig.torn == 0 && rig.silentAfterStart == 0, "steady state: %llu jumps, %llu torn",
          (unsigned long long)rig.jumps, (unsigned long long)rig.torn);
    CHECK(s.underruns == 0 && s.trims == 0 && s.droppedFrames == 0, "steady state counted events");
    CHECK(s.mixedFrames == rig.good && s.silentFrames == rig.silent, "frame counters disagree with the output");
    CHECK(rig.core.takeInputPeak(Rig::kLeft) >= 0.25f && rig.core.takeSendPeak(0) >= 0.25f, "peak meters read nothing");
    CHECK(rig.core.takeInputPeak(Rig::kLeft) == 0.0f, "reading a peak must reset it");
}

static void testEngineUnderrunAndTrim()
{
    Rig rig(256, 128);
    for (int i = 0; i < 4; ++i) { rig.capture(256); }
    for (int i = 0; i < 50; ++i) { rig.render(256); rig.capture(256); }
    CHECK(rig.jumps == 0 && rig.core.stats().underruns == 0, "warm-up");

    // The input stops: the cushion plays out, then silence. One underrun.
    for (int i = 0; i < 10; ++i) { rig.render(256); }
    EngineStats s = rig.core.stats();
    CHECK(s.underruns == 1 && !s.primed && rig.torn == 0, "stopped input: %llu underruns", (unsigned long long)s.underruns);
    const uint64_t goodBefore = rig.good;

    // It comes back: silent until the whole cushion is rebuilt, then it carries
    // on with the very next frame. An underrun costs a gap, not any audio.
    rig.capture(256);
    rig.render(256);
    CHECK(rig.good == goodBefore, "resumed before the cushion was rebuilt");
    for (int i = 0; i < 50; ++i) { rig.capture(256); rig.render(256); }
    s = rig.core.stats();
    CHECK(s.primed && s.underruns == 1 && rig.jumps == 0 && rig.torn == 0, "recovery: %llu jumps", (unsigned long long)rig.jumps);
    CHECK(rig.silentAfterStart > 0, "an underrun must be heard as silence");

    // The input runs ahead: once past the high mark the FIFO is cut back to
    // the target. One trim, one jump in the frame numbers, no silence.
    const uint64_t silentBefore = rig.silent;
    for (int i = 0; i < 6; ++i) { rig.capture(256); }
    for (int i = 0; i < 50; ++i) { rig.render(256); rig.capture(256); }
    s = rig.core.stats();
    CHECK(s.trims == 1 && s.trimmedFrames > 0 && rig.jumps == 1 && rig.silent == silentBefore && rig.torn == 0,
          "trim: %llu trims, %llu jumps", (unsigned long long)s.trims, (unsigned long long)rig.jumps);
    CHECK(s.fill <= rig.core.highFill(256), "fill %u above the high mark after a trim", s.fill);

    // A flood larger than the FIFO is refused and counted, never overwritten.
    for (int i = 0; i < 400; ++i) { rig.capture(256); }
    CHECK(rig.core.stats().droppedFrames > 0, "overflow was not counted");
    for (int i = 0; i < 50; ++i) { rig.render(256); rig.capture(256); }
    CHECK(rig.torn == 0, "overflow produced %llu torn frames", (unsigned long long)rig.torn);
}

// Runs both callbacks on a simulated clock. `inputRate` is the capture
// device's real rate; the master runs at exactly 48000. `jitter` delays each
// capture callback by up to that many frames' worth of time.
static void simulate(Rig& rig, double seconds, double inputRate, uint32_t captureBlock, uint32_t renderBlock, uint32_t jitterFrames)
{
    std::mt19937 rng(11);
    const double capturePeriod = captureBlock / inputRate, renderPeriod = renderBlock / 48000.0;
    double nextCapture = 0.0, nextRender = 0.0031;
    uint64_t captures = 0;
    while (std::min(nextCapture, nextRender) < seconds) {
        if (nextCapture <= nextRender) {
            rig.capture(captureBlock);
            captures++;
            const double jitter = jitterFrames ? (rng() % (jitterFrames + 1)) / 48000.0 : 0.0;
            nextCapture = static_cast<double>(captures) * capturePeriod + jitter;
        } else {
            rig.render(renderBlock);
            nextRender += renderPeriod;
        }
    }
}

static void testEngineClocks()
{
    // Same rate, different block sizes on the two sides: nothing is lost.
    for (const auto& blocks : { std::pair<uint32_t, uint32_t>{ 256, 256 }, { 512, 128 }, { 128, 512 }, { 480, 512 }, { 441, 333 } }) {
        Rig rig(blocks.first, 128);
        simulate(rig, 120.0, 48000.0, blocks.first, blocks.second, 0);
        const EngineStats s = rig.core.stats();
        CHECK(s.underruns == 0 && s.trims == 0 && rig.jumps == 0 && rig.torn == 0 && rig.silentAfterStart == 0,
              "blocks %u/%u: %llu underruns, %llu trims, %llu jumps", blocks.first, blocks.second,
              (unsigned long long)s.underruns, (unsigned long long)s.trims, (unsigned long long)rig.jumps);
        CHECK(rig.good > 5000000, "blocks %u/%u: only %llu frames", blocks.first, blocks.second, (unsigned long long)rig.good);
        CHECK(s.fill <= rig.core.highFill(blocks.second), "blocks %u/%u: fill %u", blocks.first, blocks.second, s.fill);
    }

    // Capture callbacks arriving up to the slack late do not cause an underrun.
    {
        Rig rig(256, 128);
        simulate(rig, 120.0, 48000.0, 256, 256, 120);
        const EngineStats s = rig.core.stats();
        CHECK(s.underruns == 0 && s.trims == 0 && rig.jumps == 0 && rig.torn == 0, "jitter: %llu underruns, %llu trims",
              (unsigned long long)s.underruns, (unsigned long long)s.trims);
    }

    // Ten minutes with the input 100 ppm fast: the FIFO grows 4.8 frames per
    // second and is trimmed now and then. Every trim is one jump; no silence.
    {
        Rig rig(256, 128);
        simulate(rig, 600.0, 48000.0 * (1.0 + 100e-6), 256, 256, 0);
        const EngineStats s = rig.core.stats();
        CHECK(s.trims >= 2 && s.trims <= 12 && s.underruns == 0, "fast input: %llu trims, %llu underruns",
              (unsigned long long)s.trims, (unsigned long long)s.underruns);
        CHECK(rig.jumps == s.trims && rig.torn == 0 && rig.silentAfterStart == 0, "fast input: %llu jumps for %llu trims",
              (unsigned long long)rig.jumps, (unsigned long long)s.trims);
    }

    // And 100 ppm slow: it runs dry now and then. Every underrun is a short
    // silence, after which the stream carries on where it stopped.
    {
        Rig rig(256, 128);
        simulate(rig, 600.0, 48000.0 * (1.0 - 100e-6), 256, 256, 0);
        const EngineStats s = rig.core.stats();
        CHECK(s.underruns >= 2 && s.underruns <= 12 && s.trims == 0, "slow input: %llu underruns, %llu trims",
              (unsigned long long)s.underruns, (unsigned long long)s.trims);
        CHECK(rig.jumps == 0 && rig.torn == 0, "slow input: %llu jumps for %llu underruns",
              (unsigned long long)rig.jumps, (unsigned long long)s.underruns);
        CHECK(rig.silentAfterStart >= s.underruns * 256, "slow input: gaps too short to rebuild the cushion");
        // Each gap lasts about as long as it takes to rebuild the cushion.
        CHECK(rig.silentAfterStart <= s.underruns * 4 * 256, "slow input: %llu silent frames", (unsigned long long)rig.silentAfterStart);
    }
}

// The two callbacks on real threads, as fast as they can go, with the capture
// side starved and flooded at random. Whatever the interleaving, a frame of
// the mix is either silence or one whole source frame.
static void testEngineThreads()
{
    Rig rig(256, 128);
    std::atomic<bool> stop{false};
    std::thread capture([&] {
        std::mt19937 rng(5);
        while (!stop.load()) {
            // Mostly keep up; now and then starve the mix or flood it.
            const uint32_t mood = rng() % 2000;
            if (mood == 0) { std::this_thread::sleep_for(std::chrono::microseconds(200)); }
            const uint32_t limit = mood == 1 ? 20000 : 4000;
            while (rig.core.stats().fill < limit && !stop.load()) { rig.capture(1 + rng() % 512); }
        }
    });
    std::mt19937 rng(6);
    for (int i = 0; i < 200000; ++i) { rig.render(1 + rng() % 512); }
    stop.store(true);
    capture.join();
    const EngineStats s = rig.core.stats();
    CHECK(rig.torn == 0, "threads: %llu torn frames", (unsigned long long)rig.torn);
    CHECK(rig.good > 1000000, "threads: only %llu good frames", (unsigned long long)rig.good);
    CHECK(s.mixedFrames == rig.good && s.silentFrames == rig.silent, "threads: counters disagree with the output");
    std::printf("threads: %llu good, %llu silent, %llu torn frames; %llu underruns, %llu trims\n",
                (unsigned long long)rig.good, (unsigned long long)rig.silent, (unsigned long long)rig.torn,
                (unsigned long long)rig.core.stats().underruns, (unsigned long long)rig.core.stats().trims);
}

int main()
{
    testSignal();
    testFifo();
    testFifoThreads();
    testGains();
    testParse();
    testMixerRouting();
    testMixerMath();
    testEnginePriming();
    testEngineUnderrunAndTrim();
    testEngineClocks();
    testEngineThreads();
    std::printf("%d checks, %d failed\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
