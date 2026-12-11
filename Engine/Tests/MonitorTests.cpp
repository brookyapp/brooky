// MonitorTests.cpp — what monitoring adds: a strip's separate levels for the
// two buses, the input that shares the monitor device and so is not delayed,
// placing the mix into an output device's buffers, and timing the loop.

#include <cmath>
#include <cstring>
#include <deque>
#include <random>
#include <stdexcept>
#include <vector>

#include "Check.h"
#include "EngineCore.h"
#include "LoopProbe.h"
#include "Mixer.h"
#include "StereoOut.h"
#include "TestSignal.h"

using namespace am;

namespace {

bool rejects(const char* spec)
{
    try { parseStrip(spec); } catch (const std::invalid_argument&) { return true; }
    return false;
}

std::vector<float> coded(uint64_t first, uint32_t frames, uint32_t channels)
{
    std::vector<float> v(static_cast<size_t>(frames) * channels);
    for (uint32_t i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < channels; ++c) { v[static_cast<size_t>(i) * channels + c] = AMTestSample(first + i, c); }
    }
    return v;
}

#pragma mark - A strip's two sends

void testStripBuses()
{
    Strip s = parseStrip("stereo:1/2");
    CHECK(s.send && s.monitor && s.sendDb == 0.0f && s.monitorDb == 0.0f, "a strip feeds both buses at its own level by default");
    s = parseStrip("mono:3:gain=-3:send=-6:mon=off");
    CHECK(s.gainDb == -3.0f && s.send && s.sendDb == -6.0f && !s.monitor, "send level and monitor off");
    s = parseStrip("mono:1:send=off:mon=4.5");
    CHECK(!s.send && s.monitor && s.monitorDb == 4.5f, "send off and monitor level");
    for (const char* bad : { "mono:1:send=", "mono:1:mon=loud", "mono:1:send=nan", "mono:1:monitor=off", "mono:1:mon" }) {
        CHECK(rejects(bad), "\"%s\" must be rejected", bad);
    }

    // What each bus sees.
    s = parseStrip("mono:3:gain=-3:send=-6:mon=off");
    CHECK(stripFor(s, Bus::Send).gainDb == -9.0f && !stripFor(s, Bus::Send).mute, "Send sees the strip 6 dB down");
    CHECK(stripFor(s, Bus::Monitor).mute, "Monitor does not get the strip");
    s = parseStrip("stereo:1/2:mute");
    CHECK(stripFor(s, Bus::Send).mute && stripFor(s, Bus::Monitor).mute, "a muted strip is silent in both buses");

    // Both buses from the same input, each with its own strips: a stereo pair
    // goes to both and stays bit-exact in both; a third channel is heard on
    // the monitor only, a fourth is sent only.
    std::vector<Strip> strips = { parseStrip("stereo:1/2"), parseStrip("mono:3:pan=-1:send=off"),
                                  parseStrip("mono:4:pan=1:mon=off:send=-6.0206") };
    std::vector<Strip> forSend, forMonitor;
    for (const Strip& strip : strips) {
        forSend.push_back(stripFor(strip, Bus::Send));
        forMonitor.push_back(stripFor(strip, Bus::Monitor));
    }
    const Mixer send({ 4 }, forSend), monitor({ 4 }, forMonitor);
    const uint32_t frames = 64;
    const std::vector<float> in = coded(100, frames, 4);
    const float* inputs[1] = { in.data() };
    std::vector<float> sent(frames * 2), heard(frames * 2);
    send.process(inputs, sent.data(), frames);
    monitor.process(inputs, heard.data(), frames);
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        const float c1 = in[i * 4], c2 = in[i * 4 + 1], c3 = in[i * 4 + 2], c4 = in[i * 4 + 3];
        wrong += sent[2 * i] != c1;                                             // channel 3 is not sent
        wrong += std::fabs(sent[2 * i + 1] - (c2 + 0.5f * c4)) > 1e-5f;         // channel 4, 6 dB down
        wrong += std::fabs(heard[2 * i] - (c1 + c3)) > 1e-6f;                   // channel 3 on the monitor
        wrong += heard[2 * i + 1] != c2;                                        // channel 4 is not heard
    }
    CHECK(wrong == 0, "the two buses carry different mixes of the same input: %u samples wrong", wrong);
}

#pragma mark - The input that is the monitor device

void testInStep()
{
    // Only a source on the master clock can be in step.
    {
        EngineConfig config;
        SourceConfig source;
        source.inStep = true;
        config.sources = { source };
        config.strips = { Strip{} };
        bool threw = false;
        try { EngineCore core(config); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw, "in step without being on the master clock must be rejected");
    }

    EngineConfig config;
    SourceConfig source;
    source.channels = 2;
    source.onMasterClock = true;
    source.inStep = true;
    config.sources = { source };
    Strip pair;
    pair.kind = Strip::Kind::Stereo;
    pair.left = 0;
    pair.right = 1;
    config.strips = { pair };
    EngineCore core(config);
    CHECK(core.targetLatencyMs(0, 256) == 0.0 && core.targetFill(0, 256) == 256, "an in-step source keeps no cushion");

    // Every block that goes in comes straight out, whatever its size, from
    // the very first one.
    std::mt19937 rng(5);
    uint64_t frame = 0, wrong = 0;
    std::vector<float> out;
    for (int block = 0; block < 400; ++block) {
        const uint32_t frames = block < 4 ? 256 : std::uniform_int_distribution<uint32_t>(1, EngineCore::kMaxBlock)(rng);
        const std::vector<float> in = coded(frame, frames, 2);
        core.capture(0, in.data(), frames, 0);
        out.assign(static_cast<size_t>(frames) * 2, 9.0f);
        core.render(out.data(), frames, 0);
        wrong += std::memcmp(in.data(), out.data(), in.size() * sizeof(float)) != 0;
        frame += frames;
    }
    SourceStats s = core.stats(0);
    CHECK(wrong == 0, "in step: %llu blocks did not come straight out", (unsigned long long)wrong);
    CHECK(s.underruns == 0 && s.trims == 0 && s.silentFrames == 0 && s.droppedFrames == 0 && s.fill == 0,
          "in step: %llu gaps, %llu skips, %llu silent frames, %u left waiting", (unsigned long long)s.underruns,
          (unsigned long long)s.trims, (unsigned long long)s.silentFrames, s.fill);

    // A cycle in which the device hands over nothing is silent, and the next
    // one is straight through again.
    out.assign(512, 9.0f);
    core.render(out.data(), 256, 0);
    uint32_t loud = 0;
    for (float v : out) { loud += v != 0.0f; }
    const std::vector<float> in = coded(frame, 256, 2);
    core.capture(0, in.data(), 256, 0);
    core.render(out.data(), 256, 0);
    s = core.stats(0);
    CHECK(loud == 0 && s.underruns == 1, "in step: a cycle without input gave %u loud samples and %llu gaps", loud,
          (unsigned long long)s.underruns);
    CHECK(std::memcmp(in.data(), out.data(), in.size() * sizeof(float)) == 0 && s.fill == 0,
          "in step: the block after an empty cycle is delayed");
}

#pragma mark - Placing the mix into a device's buffers

void testPlaceStereo()
{
    const uint32_t frames = 16;
    std::vector<float> mix(frames * 2);
    for (uint32_t i = 0; i < frames; ++i) { mix[2 * i] = 0.25f + i; mix[2 * i + 1] = -0.5f - i; }
    const float kUntouched = 7.0f;

    // The usual device: one buffer, two channels.
    {
        std::vector<float> data(frames * 2, kUntouched);
        const ChannelBuffer buffers[1] = { { data.data(), 2, frames } };
        placeStereo(mix.data(), frames, 1.0f, buffers, 1, 0, 1);
        CHECK(std::memcmp(data.data(), mix.data(), mix.size() * sizeof(float)) == 0, "stereo device: not a plain copy");
    }
    // Six channels in one buffer, the mix on 3/4 and swapped, half as loud.
    {
        std::vector<float> data(frames * 6, kUntouched);
        const ChannelBuffer buffers[1] = { { data.data(), 6, frames } };
        placeStereo(mix.data(), frames, 0.5f, buffers, 1, 3, 2);
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < frames; ++i) {
            for (uint32_t c = 0; c < 6; ++c) {
                const float expected = c == 3 ? 0.5f * mix[2 * i] : c == 2 ? 0.5f * mix[2 * i + 1] : kUntouched;
                wrong += data[i * 6 + c] != expected;
            }
        }
        CHECK(wrong == 0, "six-channel device: %u samples wrong", wrong);
    }
    // One buffer per channel, the mix on the second and fourth; written in
    // two pieces, as a callback longer than one engine block would be.
    {
        std::vector<float> data[4];
        ChannelBuffer buffers[4];
        for (int b = 0; b < 4; ++b) { data[b].assign(frames, kUntouched); buffers[b] = { data[b].data(), 1, frames }; }
        placeStereo(mix.data(), 10, 1.0f, buffers, 4, 1, 3, 0);
        placeStereo(mix.data() + 20, frames - 10, 1.0f, buffers, 4, 1, 3, 10);
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < frames; ++i) {
            wrong += data[0][i] != kUntouched || data[2][i] != kUntouched;
            wrong += data[1][i] != mix[2 * i] || data[3][i] != mix[2 * i + 1];
        }
        CHECK(wrong == 0, "one buffer per channel: %u frames wrong", wrong);
    }
    // A device with one channel gets both sides, at half level each.
    {
        std::vector<float> data(frames, kUntouched);
        const ChannelBuffer buffers[1] = { { data.data(), 1, frames } };
        placeStereo(mix.data(), frames, 1.0f, buffers, 1, 0, 0);
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < frames; ++i) { wrong += data[i] != 0.5f * (mix[2 * i] + mix[2 * i + 1]); }
        CHECK(wrong == 0, "one-channel device: %u frames wrong", wrong);
    }
    // Nothing is written outside what the device handed over: a channel it
    // does not have, a buffer shorter than the mix, a buffer without memory.
    {
        std::vector<float> data(8 * 2 + 2, kUntouched);
        const ChannelBuffer buffers[2] = { { data.data(), 2, 8 }, { nullptr, 2, frames } };
        placeStereo(mix.data(), frames, 1.0f, buffers, 2, 0, 5);
        placeStereo(mix.data(), frames, 1.0f, buffers, 2, 0, 1, 8);
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < 8; ++i) { wrong += data[2 * i] != mix[2 * i] || data[2 * i + 1] != kUntouched; }
        CHECK(wrong == 0 && data[16] == kUntouched && data[17] == kUntouched, "placing wrote where it should not");
    }
}

#pragma mark - Timing the loop

LoopProbe::Options quick()
{
    LoopProbe::Options options;
    options.pings = 3;
    options.leadSeconds = 0.5;
    options.intervalSeconds = 0.2;
    return options;
}

// Runs a probe whose output comes back after `delay` frames, `gain` times as
// loud, with noise of `noise` RMS on top.
LoopProbe::Result echo(double rate, size_t delay, float gain, float noise)
{
    LoopProbe probe(rate, quick());
    std::mt19937 rng(11);
    std::normal_distribution<float> hiss(0.0f, noise > 0.0f ? noise : 1.0f);
    std::deque<float> air(delay, 0.0f);
    std::vector<float> block(2 * 256);
    while (!probe.finished()) {
        for (uint32_t i = 0; i < 256; ++i) {
            // The "microphone": what was played `delay` frames ago. The left
            // side only, so the mix of both sides is half as loud.
            const float heard = gain * air.front() + (noise > 0.0f ? hiss(rng) : 0.0f);
            air.pop_front();
            block[2 * i] = 2.0f * heard;
            block[2 * i + 1] = 0.0f;
            // One frame at a time, so that what is played now can be heard
            // `delay` frames later however short the delay.
            probe.process(&block[2 * i], 1);
            air.push_back(block[2 * i]);
        }
    }
    return probe.analyse();
}

void testLoopProbe()
{
    // A clean loop: the delay is found to a small fraction of a frame.
    for (const auto& c : { std::pair<double, size_t>{ 48000.0, 1234 }, { 44100.0, 97 }, { 96000.0, 5000 }, { 16000.0, 400 } }) {
        const LoopProbe::Result r = echo(c.first, c.second, 1.0f, 0.0f);
        const double expected = static_cast<double>(c.second) / c.first * 1e3;
        CHECK(r.sent == 3 && r.heard == 3, "loop at %.0f Hz: %u of %u pings heard", c.first, r.heard, r.sent);
        CHECK(std::fabs(r.milliseconds - expected) < 0.002 && r.spreadMs < 0.002, "loop at %.0f Hz: %.4f ms measured, %.4f ms true",
              c.first, r.milliseconds, expected);
        CHECK(std::fabs(r.levelDb) < 0.05, "loop at %.0f Hz: came back at %.2f dB", c.first, r.levelDb);
    }
    // Inverted, forty decibels down and buried in as much noise: still found.
    {
        const LoopProbe::Result r = echo(48000.0, 3001, -0.01f, 0.001f);
        CHECK(r.heard == 3 && std::fabs(r.milliseconds - 3001.0 / 48.0) < 0.02, "quiet noisy loop: %u heard, %.3f ms (true %.3f)",
              r.heard, r.milliseconds, 3001.0 / 48.0);
        CHECK(std::fabs(r.levelDb + 40.0) < 1.0, "quiet noisy loop: came back at %.1f dB", r.levelDb);
    }
    // Nothing comes back: nothing is claimed. Neither in silence nor in noise.
    CHECK(echo(48000.0, 500, 0.0f, 0.0f).heard == 0, "silence was taken for an echo");
    CHECK(echo(48000.0, 500, 0.0f, 0.05f).heard == 0, "noise was taken for an echo");
    // While measuring, only the test sound is played: the mix is not.
    {
        LoopProbe probe(48000.0, quick());
        std::vector<float> block(2 * 480, 0.7f);
        float loudest = 0.0f;
        for (int i = 0; i < 49; ++i) {      // not yet at the first ping
            block.assign(block.size(), 0.7f);
            probe.process(block.data(), 480);
            for (float v : block) { loudest = std::max(loudest, std::fabs(v)); }
        }
        CHECK(loudest == 0.0f, "the mix was played during the measurement (peak %.2f)", loudest);
        float pingPeak = 0.0f;
        while (!probe.finished()) {
            block.assign(block.size(), 0.7f);
            probe.process(block.data(), 480);
            for (float v : block) { pingPeak = std::max(pingPeak, std::fabs(v)); }
        }
        CHECK(pingPeak > 0.09f && pingPeak <= 0.1f, "pings peak at %.3f, expected 0.1", pingPeak);
    }
    for (double interval : { 0.01, 9.0 }) {
        LoopProbe::Options options;
        options.intervalSeconds = interval;
        bool threw = false;
        try { LoopProbe probe(48000.0, options); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw, "a ping interval of %.2f s must be rejected", interval);
    }
}

// The probe on a whole Monitor bus, with the HAL's timing: a recorded block
// is handed over once it is complete, and a block to play is asked for one
// buffer ahead of when it sounds. `wire` frames pass between the device's
// output and its input.
//
// With `sameDevice` the input belongs to the monitor device and is in step.
// Otherwise it is another device with the same rate and blocks of its own
// size, followed through a cushion and the resampler.
double loopThroughEngine(bool sameDevice, uint32_t block, uint32_t inputBlock, uint32_t wire, double& expectedMs)
{
    const double rate = 48000.0;
    EngineConfig config;
    config.sessionRate = rate;
    SourceConfig source;
    source.channels = 1;
    source.sampleRate = rate;
    source.captureBlock = sameDevice ? block : inputBlock;
    source.onMasterClock = sameDevice;
    source.inStep = sameDevice;
    config.sources = { source };
    Strip strip;
    strip.pan = 0.0f;
    config.strips = { strip };
    EngineCore core(config);
    LoopProbe probe(rate, quick());

    // played[n]: what leaves the output at frame n of real time.
    std::vector<float> played(static_cast<size_t>((probe.seconds() + 1.0) * rate) + 4 * EngineCore::kMaxBlock, 0.0f);
    const auto recorded = [&](uint64_t n) { return n >= wire ? played[n - wire] : 0.0f; };
    std::vector<float> in, mix(2 * static_cast<size_t>(block));
    const auto nanos = [&](uint64_t frame) { return static_cast<uint64_t>(static_cast<double>(frame) / rate * 1e9 + 0.5); };

    // The other device's callbacks fall 100 frames after the monitor's.
    uint64_t nextCapture = sameDevice ? ~0ull : inputBlock + 100;
    for (uint64_t now = block; !probe.finished(); now += block) {
        for (; nextCapture <= now; nextCapture += inputBlock) {
            in.resize(inputBlock);
            for (uint32_t i = 0; i < inputBlock; ++i) { in[i] = recorded(nextCapture - inputBlock + i); }
            core.capture(0, in.data(), inputBlock, nanos(nextCapture));
        }
        if (sameDevice) {
            in.resize(block);
            for (uint32_t i = 0; i < block; ++i) { in[i] = recorded(now - block + i); }
            core.capture(0, in.data(), block, nanos(now));
        }
        core.render(mix.data(), block, nanos(now));
        probe.process(mix.data(), block);
        for (uint32_t i = 0; i < block; ++i) { played[now + block + i] = mix[2 * i]; }
    }
    const SourceStats s = core.stats(0);
    CHECK(s.underruns == 0 && s.trims == 0, "loop through the engine: %llu gaps, %llu skips", (unsigned long long)s.underruns,
          (unsigned long long)s.trims);

    // Two buffers of the monitor device for an input in step; for another
    // device, the engine's cushion for it and one buffer.
    const double buffers = sameDevice ? 2.0 * block : block;
    expectedMs = core.targetLatencyMs(0, block) + (buffers + wire) / rate * 1e3;
    const LoopProbe::Result r = probe.analyse();
    CHECK(r.heard == r.sent, "loop through the engine: %u of %u pings heard", r.heard, r.sent);
    return r.milliseconds;
}

void testLoopThroughEngine()
{
    double expected = 0.0;
    // The interface with the guitar and the headphones: two buffers, no more.
    for (uint32_t block : { 64u, 256u, 1024u }) {
        const double measured = loopThroughEngine(true, block, 0, 37, expected);
        std::printf("loop, same device, buffer %4u:   %.3f ms measured, %.3f ms expected\n", block, measured, expected);
        CHECK(std::fabs(measured - expected) < 0.002 && std::fabs(expected - (2.0 * block + 37) / 48.0) < 1e-9,
              "same device, buffer %u: loop %.4f ms, expected %.4f", block, measured, expected);
    }
    // A microphone on another device: its cushion comes on top.
    for (const auto& c : { std::pair<uint32_t, uint32_t>{ 256, 256 }, { 64, 512 }, { 512, 128 } }) {
        const double measured = loopThroughEngine(false, c.first, c.second, 37, expected);
        std::printf("loop, other device, buffers %u/%u: %.3f ms measured, %.3f ms expected\n", c.first, c.second, measured, expected);
        CHECK(std::fabs(measured - expected) < 0.03, "other device, buffers %u/%u: loop %.4f ms, expected %.4f", c.first, c.second,
              measured, expected);
    }
}

}   // namespace

void runMonitorTests()
{
    testStripBuses();
    testInStep();
    testPlaceStereo();
    testLoopProbe();
    testLoopThroughEngine();
}
