// LiveTests.cpp — changing strips while audio runs: gains ramp instead of
// jumping, strips come and go, channels change, and a strip at unity is bit
// for bit again once a change is over.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#include "Check.h"
#include "EngineCore.h"
#include "Mixer.h"
#include "TestSignal.h"

using namespace am;

namespace {

constexpr uint32_t kRamp = 480;

Strip stereoStrip(uint32_t left, uint32_t right, uint32_t source = 0)
{
    Strip s;
    s.kind = Strip::Kind::Stereo;
    s.left = left;
    s.right = right;
    s.source = source;
    return s;
}

Strip monoStrip(uint32_t channel, float pan)
{
    Strip s;
    s.left = s.right = channel;
    s.pan = pan;
    return s;
}

// `frames` frames of `channels` channels, channel c holding values[c] throughout.
std::vector<float> steady(uint32_t frames, std::vector<float> values)
{
    std::vector<float> v(static_cast<size_t>(frames) * values.size());
    for (uint32_t i = 0; i < frames; ++i) {
        for (size_t c = 0; c < values.size(); ++c) { v[i * values.size() + c] = values[c]; }
    }
    return v;
}

std::vector<float> coded(uint64_t first, uint32_t frames, uint32_t channels)
{
    std::vector<float> v(static_cast<size_t>(frames) * channels);
    for (uint32_t i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < channels; ++c) { v[static_cast<size_t>(i) * channels + c] = AMTestSample(first + i, c); }
    }
    return v;
}

// Mixes all of `in` (one source of `channels` channels) in blocks of `block`.
std::vector<float> run(Mixer& mixer, const std::vector<float>& in, uint32_t channels, uint32_t block)
{
    const uint32_t frames = static_cast<uint32_t>(in.size() / channels);
    std::vector<float> out(static_cast<size_t>(frames) * 2, -9.0f);
    for (uint32_t done = 0; done < frames; done += block) {
        const uint32_t n = std::min(block, frames - done);
        const float* source = in.data() + static_cast<size_t>(done) * channels;
        mixer.process(&source, out.data() + static_cast<size_t>(done) * 2, n);
    }
    return out;
}

// Largest change from one frame to the next on one side.
float largestStep(const std::vector<float>& stereo, uint32_t side)
{
    float worst = 0.0f;
    for (size_t i = 2 + side; i < stereo.size(); i += 2) { worst = std::max(worst, std::fabs(stereo[i] - stereo[i - 2])); }
    return worst;
}

bool sameBits(const float* a, const float* b, size_t count) { return std::memcmp(a, b, count * sizeof(float)) == 0; }

// The two source channels `left` and `right` of `in` as a stereo stream.
std::vector<float> pick(const std::vector<float>& in, uint32_t channels, uint32_t left, uint32_t right)
{
    const size_t frames = in.size() / channels;
    std::vector<float> out(frames * 2);
    for (size_t i = 0; i < frames; ++i) { out[2 * i] = in[i * channels + left]; out[2 * i + 1] = in[i * channels + right]; }
    return out;
}

void testGainRamp()
{
    Mixer mixer({ 2 }, { stereoStrip(0, 1) }, kRamp);
    const auto dc = steady(256, { 0.5f, 0.5f });
    auto out = run(mixer, dc, 2, 256);
    CHECK(sameBits(out.data(), dc.data(), dc.size()), "a strip from the start is not in effect at once");

    // -6 dB: down in a straight line over exactly the ramp, then steady.
    Strip quieter = stereoStrip(0, 1);
    quieter.gainDb = -6.0f;
    mixer.setStrip(0, quieter);
    const float g = dbToLinear(-6.0f);
    out = run(mixer, steady(2000, { 0.5f, 0.5f }), 2, 256);
    bool monotonic = true;
    for (size_t i = 2; i < out.size(); i += 2) { monotonic = monotonic && out[i] <= out[i - 2]; }
    const float step = 0.5f * (1.0f - g) / kRamp;
    CHECK(out[0] < 0.5f && out[0] >= 0.5f - 1.01f * step, "the ramp does not start from where it was: %g", out[0]);
    CHECK(monotonic && largestStep(out, 0) <= 1.01f * step + 1e-7f, "gain ramp is not smooth: step %g, allowed %g",
          largestStep(out, 0), step);
    bool settled = true;
    for (size_t i = 2 * (kRamp - 1); i < out.size(); ++i) { settled = settled && out[i] == 0.5f * g; }
    CHECK(settled, "after %u frames the gain is not exactly -6 dB", kRamp);
    CHECK(out[2 * (kRamp - 2)] != 0.5f * g, "the ramp ended early");

    // Back to 0 dB: once over, a unity stereo strip is bit for bit again.
    mixer.setStrip(0, stereoStrip(0, 1));
    run(mixer, steady(kRamp, { 0.25f, -0.25f }), 2, 100);
    const auto in = coded(1000, 700, 2);
    out = run(mixer, in, 2, 128);
    CHECK(sameBits(out.data(), in.data(), in.size()), "back at unity, the strip is not bit-exact");
}

void testMuteAndPan()
{
    // A second strip on another input, muted live: once faded it leaves the
    // mix altogether, so even negative zero passes the first one untouched.
    Strip other = stereoStrip(0, 1, 1);
    other.gainDb = -6.0f;
    Mixer mixer({ 2, 2 }, { stereoStrip(0, 1), other }, kRamp);
    const auto a = steady(kRamp, { 0.25f, 0.25f }), b = steady(kRamp, { 0.5f, 0.5f });
    std::vector<float> out(kRamp * 2);
    other.mute = true;
    mixer.setStrip(1, other);
    const float* both[2] = { a.data(), b.data() };
    mixer.process(both, out.data(), kRamp);
    CHECK(out[0] > 0.25f && out[2 * kRamp - 2] == 0.25f, "mute did not fade: first %g, last %g", out[0], out[2 * kRamp - 2]);
    CHECK(largestStep(out, 0) <= 1.01f * 0.5f * dbToLinear(-6.0f) / kRamp, "mute faded too fast: %g", largestStep(out, 0));

    const uint32_t patterns[4] = { 0x80000000u, 0x00000001u, 0x3F800000u, 0xBF000000u };
    float special[4], specialOut[4];
    std::memcpy(special, patterns, sizeof(special));
    const float ones[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    const float* pair[2] = { special, ones };
    mixer.process(pair, specialOut, 2);
    CHECK(sameBits(special, specialOut, 4), "a muted strip still touches the bits of the mix");

    // Unmuting fades it back in from nothing.
    other.mute = false;
    mixer.setStrip(1, other);
    mixer.process(both, out.data(), kRamp);
    CHECK(out[0] > 0.25f && out[0] < 0.25f + 0.01f && out[2 * kRamp - 2] == 0.25f + 0.5f * dbToLinear(-6.0f),
          "unmute did not fade in: first %g, last %g", out[0], out[2 * kRamp - 2]);

    // Pan of a mono strip, centre to hard left: it ends at exactly full level
    // on the left and nothing on the right.
    Mixer mono({ 1 }, { monoStrip(0, 0.0f) }, kRamp);
    const auto in = coded(0, 2 * kRamp, 1);
    mono.setStrip(0, monoStrip(0, -1.0f));
    out = run(mono, in, 1, 64);
    bool hardLeft = true;
    for (uint32_t i = kRamp; i < 2 * kRamp; ++i) { hardLeft = hardLeft && out[2 * i] == in[i] && out[2 * i + 1] == 0.0f; }
    CHECK(hardLeft, "after the ramp the pan is not hard left");
    CHECK(std::fabs(out[0] / in[0] - std::sqrt(0.5f)) < 0.01f, "pan jumped instead of moving: %g", out[0] / in[0]);
}

void testAddRemoveAndChannels()
{
    // Added while running: fades in from silence, then bit for bit.
    Mixer mixer({ 4 }, {}, kRamp);
    auto out = run(mixer, coded(0, 100, 4), 4, 100);
    bool silent = true;
    for (float v : out) { silent = silent && v == 0.0f; }
    CHECK(silent, "a bus with no strips is not silent");

    mixer.setStrip(5, stereoStrip(0, 1));
    out = run(mixer, steady(kRamp, { 0.5f, 0.5f, 0.75f, 0.75f }), 4, 160);
    CHECK(out[0] > 0.0f && out[0] <= 1.01f * 0.5f / kRamp && out[2 * kRamp - 2] == 0.5f,
          "an added strip does not fade in: first %g, last %g", out[0], out[2 * kRamp - 2]);
    auto in = coded(500, 600, 4);
    out = run(mixer, in, 4, 256);
    CHECK(sameBits(out.data(), pick(in, 4, 0, 1).data(), out.size()), "an added strip is not bit-exact after its ramp");

    // Other channels: the old ones fade out, the new ones fade in, never both
    // at once and never in a jump.
    mixer.setStrip(5, stereoStrip(2, 3));
    out = run(mixer, steady(4 * kRamp, { 0.5f, 0.5f, 0.75f, 0.75f }), 4, 160);
    bool order = true;
    bool reachedZero = false;
    for (size_t i = 0; i < out.size(); i += 2) {
        if (out[i] == 0.0f) { reachedZero = true; }
        // Before the silence only the old level can appear, after it only the new.
        order = order && (reachedZero ? out[i] <= 0.75f : out[i] <= 0.5f);
    }
    CHECK(order && reachedZero, "changing channels mixed old and new, or never paused");
    CHECK(largestStep(out, 0) <= 1.01f * 0.75f / kRamp, "changing channels jumped by %g", largestStep(out, 0));
    in = coded(9000, 600, 4);
    out = run(mixer, in, 4, 256);
    CHECK(sameBits(out.data(), pick(in, 4, 2, 3).data(), out.size()), "the new channels are not bit-exact");

    // Removed: fades out, then the bus is silent with clean zeros.
    mixer.clearStrip(5);
    out = run(mixer, steady(kRamp + 200, { 0.5f, 0.5f, 0.75f, 0.75f }), 4, 160);
    CHECK(out[0] > 0.74f && largestStep(out, 0) <= 1.01f * 0.75f / kRamp, "removing did not fade out");
    bool zero = true;
    for (size_t i = 2 * kRamp; i < out.size(); ++i) {
        uint32_t bits = 0;
        std::memcpy(&bits, &out[i], sizeof(bits));
        zero = zero && bits == 0;
    }
    CHECK(zero, "after removing the last strip the bus is not silent");

    // A ramp goes on while its input sits out, and the input comes back at
    // the level it has reached by then.
    Mixer paused({ 2 }, { stereoStrip(0, 1) }, kRamp);
    Strip down = stereoStrip(0, 1);
    down.gainDb = -20.0f;
    paused.setStrip(0, down);
    const float* none = nullptr;
    std::vector<float> scratch(2 * kRamp);
    paused.process(&none, scratch.data(), kRamp);
    out = run(paused, steady(10, { 1.0f, 1.0f }), 2, 10);
    CHECK(out[0] == dbToLinear(-20.0f), "a ramp did not move on while its input sat out: %g", out[0]);
}

// Many changes in quick succession, more often than a ramp lasts: however
// they come, the level never moves faster than one ramp allows.
void testRapidChanges()
{
    Mixer mixer({ 2 }, { stereoStrip(0, 1) }, kRamp);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> db(-40.0f, 0.0f), pan(-1.0f, 1.0f);
    std::vector<float> all;
    const auto block = steady(32, { 1.0f, 1.0f });
    for (int i = 0; i < 1500; ++i) {
        Strip s = stereoStrip(0, 1);
        s.gainDb = db(rng);
        s.pan = pan(rng);
        s.mute = rng() % 7 == 0;
        mixer.setStrip(0, s);
        const auto out = run(mixer, block, 2, 32);
        all.insert(all.end(), out.begin(), out.end());
    }
    const float allowed = 1.0f / kRamp + 1e-6f;
    CHECK(largestStep(all, 0) <= allowed && largestStep(all, 1) <= allowed, "rapid changes: steps %g / %g, allowed %g",
          largestStep(all, 0), largestStep(all, 1), allowed);
}

void testRefused()
{
    Mixer mixer({ 2 }, { stereoStrip(0, 1) }, kRamp);
    bool threw = false;
    try { mixer.setStrip(0, stereoStrip(0, 2)); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "a channel beyond the input was accepted");
    threw = false;
    try { mixer.setStrip(Mixer::kMaxStrips, stereoStrip(0, 1)); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "a slot beyond the last was accepted");
    threw = false;
    try { mixer.setStrip(1, stereoStrip(0, 1, 1)); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "an input that does not exist was accepted");
    threw = false;
    try { Mixer({ 2 }, std::vector<Strip>(Mixer::kMaxStrips + 1, stereoStrip(0, 1))); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "more strips than slots were accepted");

    // A refused change leaves the strip as it was.
    const auto in = coded(0, 300, 2);
    const auto out = run(mixer, in, 2, 300);
    CHECK(sameBits(out.data(), in.data(), in.size()), "a refused change altered the mix");
}

// The control thread changes strips as fast as it can while the master
// thread renders. Every frame of the mix stays finite and bounded, and once
// the changes stop and the ramps are over, the strip is bit for bit.
void testLiveThreads()
{
    constexpr uint32_t kChannels = 8;
    SourceConfig source;
    source.channels = kChannels;
    source.onMasterClock = true;
    source.captureBlock = 256;
    EngineConfig config;
    config.sources = { source };
    config.strips = { stereoStrip(2, 5) };
    EngineCore core(config);
    CHECK(core.rampFrames() == kRamp, "ramp at 48 kHz is %u frames", core.rampFrames());

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> changes{0};
    std::thread control([&] {
        std::mt19937 rng(9);
        while (!stop.load()) {
            const uint32_t slot = rng() % 4;
            if (rng() % 5 == 0) { core.clearStrip(slot); changes++; continue; }
            Strip s;
            s.kind = rng() % 2 ? Strip::Kind::Stereo : Strip::Kind::Mono;
            s.left = rng() % kChannels;
            s.right = s.kind == Strip::Kind::Stereo ? rng() % kChannels : s.left;
            s.gainDb = static_cast<float>(rng() % 30) - 24.0f;
            s.pan = static_cast<float>(rng() % 21) / 10.0f - 1.0f;
            s.mute = rng() % 6 == 0;
            core.setStrip(slot, s);
            changes++;
        }
    });

    uint64_t fed = 0, bad = 0;
    std::mt19937 rng(10);
    std::vector<float> out(2 * 512);
    for (int i = 0; i < 60000; ++i) {
        const uint32_t frames = 1 + rng() % 512;
        const auto block = coded(fed, frames, kChannels);
        core.capture(0, block.data(), frames, 0);
        fed += frames;
        core.render(out.data(), frames, 0);
        for (uint32_t k = 0; k < 2 * frames; ++k) { bad += !(std::isfinite(out[k]) && std::fabs(out[k]) <= 4 * 2.0f); }
    }
    stop.store(true);
    control.join();
    CHECK(bad == 0, "live changes on another thread: %llu frames out of bounds", (unsigned long long)bad);
    CHECK(changes.load() > 1000, "the control thread made only %llu changes", (unsigned long long)changes.load());

    // Back to one unity stereo strip.
    core.setStrip(0, stereoStrip(2, 5));
    for (uint32_t slot = 1; slot < 4; ++slot) { core.clearStrip(slot); }
    for (int i = 0; i < 8; ++i) {
        const auto block = coded(fed, 256, kChannels);
        core.capture(0, block.data(), 256, 0);
        fed += 256;
        core.render(out.data(), 256, 0);
    }
    // The cushion holds exactly target − one block, so the frames in the
    // next block are known.
    const auto block = coded(fed, 256, kChannels);
    core.capture(0, block.data(), 256, 0);
    fed += 256;
    core.render(out.data(), 256, 0);
    uint32_t clean = 0;
    uint32_t previous = 0;
    for (uint32_t k = 0; k < 256; ++k) {
        uint32_t fl = 0, cl = 0, fr = 0, cr = 0;
        const bool ok = AMTestDecode(out[2 * k], &fl, &cl) && AMTestDecode(out[2 * k + 1], &fr, &cr) && fl == fr &&
                        cl == 2 && cr == 5 && (k == 0 || fl == ((previous + 1) & (AM_TEST_FRAME_PERIOD - 1)));
        clean += ok;
        previous = fl;
    }
    CHECK(clean == 256, "after live changes the unity strip is not bit-exact: %u of 256 frames", clean);

    bool threw = false;
    try { core.setStrip(Mixer::kMaxStrips, stereoStrip(0, 1)); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "the core accepted a slot beyond the last");
}

}   // namespace

void runLiveTests()
{
    testGainRamp();
    testMuteAndPan();
    testAddRemoveAndChannels();
    testRapidChanges();
    testRefused();
    testLiveThreads();
}
