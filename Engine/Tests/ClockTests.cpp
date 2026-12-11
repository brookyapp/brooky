// ClockTests.cpp — the resampler, the drift controller, and whole devices
// running on their own clocks, all without audio hardware.
//
// The coded test signal does not survive resampling, so these tests use pure
// tones instead and measure what comes out: fit a sine to a stretch of the
// output and whatever is left over — distortion, noise, images, a wobbling
// pitch — is the residual. A clean path leaves about a millionth of a percent.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#include "Check.h"
#include "DriftController.h"
#include "EngineCore.h"
#include "Resampler.h"

using namespace am;

namespace {

#pragma mark - Measuring a tone

struct Fit { double amplitude = 0.0, residual = 0.0; };     // residual: mean square of what the sine leaves over

// Least-squares fit of a·sin(wn) + b·cos(wn) + c to every `stride`-th sample.
Fit fitAt(const float* y, size_t n, size_t stride, double w)
{
    double m[3][4] = {};
    for (size_t i = 0; i < n; ++i) {
        const double basis[3] = { std::sin(w * static_cast<double>(i)), std::cos(w * static_cast<double>(i)), 1.0 };
        const double v = y[i * stride];
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) { m[r][c] += basis[r] * basis[c]; }
            m[r][3] += basis[r] * v;
        }
    }
    for (int i = 0; i < 3; ++i) {
        int pivot = i;
        for (int r = i + 1; r < 3; ++r) { if (std::fabs(m[r][i]) > std::fabs(m[pivot][i])) { pivot = r; } }
        for (int c = 0; c < 4; ++c) { std::swap(m[i][c], m[pivot][c]); }
        for (int r = 0; r < 3; ++r) {
            if (r == i) { continue; }
            const double f = m[r][i] / m[i][i];
            for (int c = 0; c < 4; ++c) { m[r][c] -= f * m[i][c]; }
        }
    }
    const double a = m[0][3] / m[0][0], b = m[1][3] / m[1][1], dc = m[2][3] / m[2][2];
    Fit fit;
    fit.amplitude = std::sqrt(a * a + b * b);
    for (size_t i = 0; i < n; ++i) {
        const double e = y[i * stride] - (a * std::sin(w * static_cast<double>(i)) + b * std::cos(w * static_cast<double>(i)) + dc);
        fit.residual += e * e;
    }
    fit.residual /= static_cast<double>(n);
    return fit;
}

struct Tone {
    double amplitude = 0.0;
    double offsetPPM = 0.0;     // pitch relative to the expected one
    double residualDb = 0.0;    // everything that is not the tone, relative to the tone
};

// Fits a tone near angular frequency w0, letting the pitch move by up to searchPPM.
Tone measureTone(const float* y, size_t n, size_t stride, double w0, double searchPPM)
{
    double low = w0 * (1.0 - searchPPM * 1e-6), high = w0 * (1.0 + searchPPM * 1e-6);
    const double golden = 0.6180339887498949;
    double x1 = high - golden * (high - low), x2 = low + golden * (high - low);
    double f1 = fitAt(y, n, stride, x1).residual, f2 = fitAt(y, n, stride, x2).residual;
    for (int i = 0; i < 28 && searchPPM > 0.0; ++i) {
        if (f1 < f2) { high = x2; x2 = x1; f2 = f1; x1 = high - golden * (high - low); f1 = fitAt(y, n, stride, x1).residual; }
        else         { low = x1; x1 = x2; f1 = f2; x2 = low + golden * (high - low); f2 = fitAt(y, n, stride, x2).residual; }
    }
    const double w = searchPPM > 0.0 ? 0.5 * (low + high) : w0;
    const Fit fit = fitAt(y, n, stride, w);
    Tone tone;
    tone.amplitude = fit.amplitude;
    tone.offsetPPM = (w / w0 - 1.0) * 1e6;
    tone.residualDb = 10.0 * std::log10(fit.residual / (fit.amplitude * fit.amplitude / 2.0 + 1e-300) + 1e-30);
    return tone;
}

// The worst of a number of windows spread over one side of a stereo recording.
struct Purity {
    double worstResidualDb = -300.0;
    double maxOffsetPPM = 0.0;
    double minAmplitude = 1e9, maxAmplitude = 0.0;
    int windows = 0;
};

Purity purity(const std::vector<float>& stereo, uint32_t side, double hz, double rate, int maxWindows = 20)
{
    constexpr size_t kWindow = 4096;
    Purity p;
    const size_t frames = stereo.size() / 2;
    if (frames < kWindow) { return p; }
    const size_t count = std::min<size_t>(static_cast<size_t>(maxWindows), frames / kWindow);
    const size_t step = count > 1 ? (frames - kWindow) / (count - 1) : 0;
    for (size_t i = 0; i < count; ++i) {
        const Tone tone = measureTone(&stereo[(i * step) * 2 + side], kWindow, 2, 2.0 * M_PI * hz / rate, 300.0);
        p.worstResidualDb = std::max(p.worstResidualDb, tone.residualDb);
        p.maxOffsetPPM = std::max(p.maxOffsetPPM, std::fabs(tone.offsetPPM));
        p.minAmplitude = std::min(p.minAmplitude, tone.amplitude);
        p.maxAmplitude = std::max(p.maxAmplitude, tone.amplitude);
        p.windows++;
    }
    return p;
}

#pragma mark - Resampler

// Runs a tone of `hz` through a mono resampler at a fixed ratio and returns
// the output once the filter has filled.
std::vector<float> resampleTone(double inRate, double outRate, double ppm, double hz, uint32_t blocks = 60)
{
    const double ratio = inRate / outRate * (1.0 + ppm * 1e-6);
    Resampler resampler(1, inRate / outRate, 512);
    std::vector<float> out, block(512);
    uint64_t n = 0;
    const double w = 2.0 * M_PI * hz / inRate;
    for (uint32_t b = 0; b < blocks; ++b) {
        const uint32_t need = resampler.needed(512, ratio);
        float* in = resampler.input();
        for (uint32_t i = 0; i < need; ++i) { in[i] = static_cast<float>(0.5 * std::sin(w * static_cast<double>(n++))); }
        resampler.process(block.data(), 512, ratio);
        if (b >= 4) { out.insert(out.end(), block.begin(), block.end()); }
    }
    return out;
}

void testResamplerQuality()
{
    // A tone inside the audible band must come out at the same level with
    // nothing added. Limits sit a few dB above what was measured.
    struct Case { double inRate, outRate, ppm, hz, gainTolerance, residualLimit; };
    const Case cases[] = {
        // Same nominal rate, different clock: the everyday case.
        { 48000, 48000, +37, 100, 0.001, -110 },   { 48000, 48000, +37, 1000, 0.001, -105 },
        { 48000, 48000, +37, 10000, 0.001, -105 }, { 48000, 48000, -410, 20000, 0.001, -98 },
        // A 44.1 kHz device in a 48 kHz session.
        { 44100, 48000, +37, 1000, 0.001, -105 },  { 44100, 48000, +37, 10000, 0.001, -100 },
        { 44100, 48000, +37, 18000, 0.001, -95 },  { 44100, 48000, +37, 20000, 0.01, -65 },
        // Higher rates coming down.
        { 96000, 48000, +37, 1000, 0.001, -115 },  { 96000, 48000, +37, 20000, 0.001, -115 },
        { 192000, 48000, -80, 10000, 0.001, -120 }, { 88200, 48000, +12, 15000, 0.001, -105 },
        // A headset microphone at a telephone rate going up.
        { 16000, 48000, +37, 1000, 0.001, -120 },  { 16000, 48000, +37, 7000, 0.001, -105 },
        { 24000, 48000, -55, 10000, 0.001, -105 },
        // A session that is not at 48 kHz.
        { 48000, 44100, -80, 1000, 0.001, -105 },  { 48000, 44100, -80, 19000, 0.001, -100 },
    };
    for (const Case& c : cases) {
        const std::vector<float> out = resampleTone(c.inRate, c.outRate, c.ppm, c.hz);
        const double w = 2.0 * M_PI * c.hz / c.inRate * (c.inRate / c.outRate * (1.0 + c.ppm * 1e-6));
        const Tone tone = measureTone(out.data(), out.size(), 1, w, 0.0);
        const double gainDb = 20.0 * std::log10(tone.amplitude / 0.5);
        CHECK(std::fabs(gainDb) <= c.gainTolerance && tone.residualDb <= c.residualLimit,
              "%.0f -> %.0f Hz, %.0f Hz tone: gain %+.4f dB, residual %.1f dB (limit %.0f)", c.inRate, c.outRate, c.hz,
              gainDb, tone.residualDb, c.residualLimit);
    }

    // A tone above what the output rate can carry must not fold back into it.
    struct Leak { double inRate, outRate, hz, limit; };
    for (const Leak& l : { Leak{ 96000, 48000, 28000, -95 }, { 96000, 48000, 40000, -105 }, { 192000, 48000, 30000, -100 },
                           { 192000, 48000, 70000, -105 }, { 88200, 48000, 30000, -95 } }) {
        const std::vector<float> out = resampleTone(l.inRate, l.outRate, 37, l.hz);
        double power = 0.0;
        for (float v : out) { power += static_cast<double>(v) * v; }
        const double leakDb = 10.0 * std::log10(power / static_cast<double>(out.size()) / 0.125 + 1e-30);
        CHECK(leakDb <= l.limit, "%.0f -> %.0f Hz: a %.0f Hz tone leaks through at %.1f dB", l.inRate, l.outRate, l.hz, leakDb);
    }
}

void testResamplerBehaviour()
{
    // A constant comes out as the same constant at every position between
    // input frames: no ripple with the pitch of the rate difference.
    for (double nominal : { 1.0, 44100.0 / 48000.0, 2.0, 1.0 / 3.0 }) {
        Resampler resampler(2, nominal, 256);
        std::vector<float> out(512);
        double worst = 0.0;
        for (int b = 0; b < 40; ++b) {
            const double ratio = nominal * (1.0 + 123e-6);
            const uint32_t need = resampler.needed(256, ratio);
            for (uint32_t i = 0; i < need; ++i) { resampler.input()[2 * i] = 0.3f; resampler.input()[2 * i + 1] = -0.7f; }
            resampler.process(out.data(), 256, ratio);
            if (b < 4) { continue; }
            for (uint32_t i = 0; i < 256; ++i) {
                worst = std::max({ worst, std::fabs(out[2 * i] - 0.3), std::fabs(out[2 * i + 1] + 0.7) });
            }
        }
        CHECK(worst < 2e-6, "nominal ratio %.4f: a constant ripples by %g", nominal, worst);
    }

    // At a ratio of exactly 1 the output is the input, frame for frame: the
    // output position sits on input frames and the delay is taps()/2 frames of
    // lookahead, nothing else.
    {
        Resampler resampler(1, 1.0, 256);
        CHECK(resampler.taps() == 2 * Resampler::kHalfWidth, "taps %u", resampler.taps());
        CHECK(resampler.needed(256, 1.0) == 256 + resampler.taps() / 2, "first block needs %u", resampler.needed(256, 1.0));
        std::mt19937 rng(3);
        std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
        std::vector<float> in, out(256);
        double worst = 0.0;
        uint64_t produced = 0;
        for (int b = 0; b < 20; ++b) {
            const uint32_t need = resampler.needed(256, 1.0);
            for (uint32_t i = 0; i < need; ++i) { const float v = dist(rng); in.push_back(v); resampler.input()[i] = v; }
            resampler.process(out.data(), 256, 1.0);
            for (uint32_t i = 0; i < 256; ++i) { worst = std::max(worst, std::fabs(static_cast<double>(out[i]) - in[produced + i])); }
            produced += 256;
            CHECK(resampler.needed(256, 1.0) == 256, "steady state needs %u", resampler.needed(256, 1.0));
        }
        CHECK(worst < 1e-6, "ratio 1: output differs from input by %g", worst);
        CHECK(std::fabs(resampler.ahead() - (resampler.taps() / 2 - 1.0)) < 1e-9, "ahead() = %f", resampler.ahead());
    }

    // The channels of a device share one position: what a channel carries
    // never depends on what its neighbours carry, to the last bit.
    {
        Resampler pair(2, 1.0, 300), twin(2, 1.0, 300), eight(8, 1.0, 300);
        std::mt19937 rng(9);
        std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
        std::vector<float> a(600), b(600), c(2400);
        uint32_t differs = 0, apart = 0;
        for (int block = 0; block < 30; ++block) {
            const uint32_t frames = 1 + rng() % 300;
            const double ratio = 1.0 + (static_cast<int>(rng() % 801) - 400) * 1e-6;
            const uint32_t need = pair.needed(frames, ratio);
            CHECK(twin.needed(frames, ratio) == need && eight.needed(frames, ratio) == need, "resamplers out of step");
            for (uint32_t i = 0; i < need; ++i) {
                const float left = dist(rng), right = dist(rng);
                pair.input()[2 * i] = left;  pair.input()[2 * i + 1] = right;
                twin.input()[2 * i] = left;  twin.input()[2 * i + 1] = left;
                for (uint32_t ch = 0; ch < 8; ++ch) { eight.input()[8 * i + ch] = ch == 5 ? right : left; }
            }
            pair.process(a.data(), frames, ratio);
            twin.process(b.data(), frames, ratio);
            eight.process(c.data(), frames, ratio);
            for (uint32_t i = 0; i < frames; ++i) {
                differs += std::memcmp(&a[2 * i], &b[2 * i], sizeof(float)) != 0;      // left, whatever is on the right
                apart += std::memcmp(&b[2 * i], &b[2 * i + 1], sizeof(float)) != 0;     // same signal on both sides
                differs += std::memcmp(&c[8 * i + 5], &a[2 * i + 1], sizeof(float)) != 0;
                differs += std::memcmp(&c[8 * i + 2], &a[2 * i], sizeof(float)) != 0;
            }
        }
        CHECK(differs == 0, "a channel's output depended on its neighbours in %u frames", differs);
        CHECK(apart == 0, "two channels with the same signal came apart in %u frames", apart);
    }

    // Blocks of any size, the ratio moved now and then: the tone stays clean
    // and the input consumed adds up to the output produced times the ratio.
    {
        Resampler resampler(1, 44100.0 / 48000.0, 700);
        std::mt19937 rng(21);
        std::vector<float> out, block(700);
        uint64_t n = 0, produced = 0;
        double expected = 0.0;
        const double w = 2.0 * M_PI * 3000.0 / 44100.0;
        for (int b = 0; b < 400; ++b) {
            const uint32_t frames = 1 + rng() % 700;
            // Changed while the first part runs; the tone is measured afterwards.
            const double ratio = resampler.nominalRatio() * (1.0 + (b < 20 ? (static_cast<int>(rng() % 801) - 400) * 1e-6 : 50e-6));
            const uint32_t need = resampler.needed(frames, ratio);
            for (uint32_t i = 0; i < need; ++i) { resampler.input()[i] = static_cast<float>(0.5 * std::sin(w * static_cast<double>(n++))); }
            resampler.process(block.data(), frames, ratio);
            produced += frames;
            expected += frames * ratio;
            if (b >= 20) { out.insert(out.end(), block.begin(), block.begin() + frames); }
        }
        const double consumed = static_cast<double>(n) - 1.0 - resampler.ahead();   // position reached in the input
        CHECK(std::fabs(consumed - expected) < 1e-6, "position %f after %llu frames, expected %f", consumed,
              static_cast<unsigned long long>(produced), expected);
        const Tone tone = measureTone(out.data(), 8192, 1, w * resampler.nominalRatio() * (1.0 + 50e-6), 5.0);
        CHECK(tone.residualDb < -100.0, "ragged blocks: residual %.1f dB", tone.residualDb);
    }

    // reset() really forgets: the output afterwards is that of a new resampler.
    {
        Resampler used(2, 2.0, 128), fresh(2, 2.0, 128);
        std::vector<float> a(256), b(256);
        for (uint32_t i = 0; i < used.needed(128, 2.0003); ++i) { used.input()[2 * i] = 0.9f; used.input()[2 * i + 1] = -0.4f; }
        used.process(a.data(), 128, 2.0003);
        used.reset();
        CHECK(used.ahead() == -1.0 && used.needed(128, 2.0) == fresh.needed(128, 2.0), "reset() left state behind");
        const uint32_t need = fresh.needed(128, 2.0);
        for (uint32_t i = 0; i < need * 2; ++i) { used.input()[i] = fresh.input()[i] = static_cast<float>(i % 7) * 0.1f; }
        used.process(a.data(), 128, 2.0);
        fresh.process(b.data(), 128, 2.0);
        CHECK(std::memcmp(a.data(), b.data(), sizeof(float) * 256) == 0, "after reset() the output differs from a new resampler's");
    }

    bool threw = false;
    try { Resampler(2, 9.0, 256); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "a ratio of 9 must be rejected");
    threw = false;
    try { Resampler(0, 1.0, 256); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "zero channels must be rejected");
}

#pragma mark - Drift controller

void testController()
{
    const double dt = 256.0 / 48000.0;
    // The loop in isolation: the error grows by (drift − correction) per second.
    const auto run = [&](DriftController& c, double& error, double drift, double seconds, double noise, std::mt19937& rng,
                         double* peakError = nullptr, double* correctionSpread = nullptr) {
        std::uniform_real_distribution<double> jitter(-noise, noise);
        double sum = 0.0, sumSquares = 0.0;
        int steps = 0;
        for (double t = 0.0; t < seconds; t += dt) {
            const double correction = c.update(error + (noise > 0.0 ? jitter(rng) : 0.0), dt);
            error += (drift - correction) * dt;
            if (peakError != nullptr) { *peakError = std::max(*peakError, std::fabs(error)); }
            sum += correction;
            sumSquares += correction * correction;
            steps++;
        }
        if (correctionSpread != nullptr) { *correctionSpread = std::sqrt(std::max(0.0, sumSquares / steps - (sum / steps) * (sum / steps))); }
    };
    std::mt19937 rng(1);

    // A device 100 ppm fast: learned within two minutes, and on the way the
    // cushion never moves by more than half a millisecond.
    {
        DriftController c;
        double error = 0.0, peak = 0.0;
        run(c, error, 100e-6, 60.0, 0.0, rng, &peak);
        CHECK(std::fabs(c.drift() - 100e-6) < 3e-6, "learned %.2f ppm for a 100 ppm drift after a minute", c.drift() * 1e6);
        run(c, error, 100e-6, 60.0, 0.0, rng, &peak);
        CHECK(std::fabs(c.drift() - 100e-6) < 0.1e-6, "learned %.2f ppm for a 100 ppm drift after two", c.drift() * 1e6);
        CHECK(std::fabs(error) < 1e-6, "error left after two minutes: %.2f us", error * 1e6);
        CHECK(peak < 450e-6, "the cushion moved by %.0f us while learning", peak * 1e6);
        // No overshoot to speak of: the error does not swing to the other side.
        double negativePeak = 0.0, e2 = 0.0;
        DriftController d;
        for (double t = 0.0; t < 120.0; t += dt) { e2 += (100e-6 - d.update(e2, dt)) * dt; negativePeak = std::min(negativePeak, e2); }
        CHECK(negativePeak > -20e-6, "overshoot of %.1f us", -negativePeak * 1e6);
    }

    // Noisy measurements (callback times jitter by ±100 µs) barely reach the
    // ratio: a few ppm, slowly, which is far below any audible change of pitch.
    {
        DriftController c;
        double error = 0.0, spread = 0.0, peak = 0.0;
        run(c, error, -40e-6, 120.0, 100e-6, rng);
        run(c, error, -40e-6, 120.0, 100e-6, rng, &peak, &spread);
        CHECK(spread < 2e-6, "jitter moves the correction by %.2f ppm rms", spread * 1e6);
        CHECK(std::fabs(c.drift() + 40e-6) < 3e-6, "learned %.2f ppm for a -40 ppm drift under jitter", c.drift() * 1e6);
        CHECK(peak < 40e-6, "jitter moved the cushion by %.1f us", peak * 1e6);
    }

    // A drift beyond the limit: the correction stops at the limit and the
    // integral does not run away, so control is back soon after the drift is.
    {
        DriftController c;
        double error = 0.0;
        run(c, error, 3000e-6, 10.0, 0.0, rng);
        CHECK(c.correction() == DriftController::kMaxCorrection && c.drift() <= DriftController::kMaxCorrection,
              "saturation: correction %.0f ppm, integral %.0f ppm", c.correction() * 1e6, c.drift() * 1e6);
        run(c, error, 50e-6, 240.0, 0.0, rng);
        CHECK(std::fabs(c.drift() - 50e-6) < 1e-6 && std::fabs(error) < 5e-6, "after saturation: %.2f ppm, error %.1f us",
              c.drift() * 1e6, error * 1e6);
    }

    // restart() keeps what was learned.
    {
        DriftController c;
        double error = 0.0;
        run(c, error, 75e-6, 120.0, 0.0, rng);
        const double learned = c.drift();
        c.restart();
        CHECK(c.drift() == learned, "restart() forgot the drift");
        CHECK(std::fabs(c.update(0.0, dt) - learned) < 1e-9, "after restart() the correction is not the learned drift");
    }
}

#pragma mark - Devices on their own clocks

// One simulated input device.
struct SimDevice {
    double      nominalRate = 48000.0;
    double      drift = 0.0;            // true rate = nominal × (1 + drift)
    double      driftSwing = 0.0;       // the drift itself wanders by ± this …
    double      driftPeriod = 300.0;    // … with this period, as a warming crystal does
    uint32_t    channels = 1;
    uint32_t    block = 256;
    double      jitter = 0.0;           // callbacks arrive up to this many seconds late
    std::vector<double> hz;             // one tone per channel
    double      stallFrom = -1.0, stallTo = -1.0;   // no callbacks in between: the device hung
    // state
    uint64_t    delivered = 0;
    double      blockStart = 0.0;       // when the block being recorded began
    double      nextIdeal = 0.0, next = 0.0;    // when it is delivered: on time, and actually
};

// Runs an EngineCore against simulated devices and a simulated master clock.
struct Sim {
    std::vector<SimDevice>      devices;
    std::vector<Strip>          strips;
    uint32_t                    renderBlock = 256;
    double                      renderJitter = 0.0;
    // The master: the virtual device for Send, the headphones for Monitor.
    double                      masterRate = 48000.0;
    double                      masterDrift = 0.0;
    double                      masterStallFrom = -1.0, masterStallTo = -1.0;
    uint32_t                    slack = 128;
    double                      recordFrom = 1e18;

    std::unique_ptr<EngineCore> core;
    std::vector<float>          recorded;       // stereo, from recordFrom on
    double                      firstRecordedTime = 0.0;
    std::mt19937                rng{17};
    double                      time = 0.0;
    double                      nextRenderIdeal = 0.0013, nextRender = 0.0013;
    std::vector<float>          scratch, out;
    std::vector<double>         maxError;       // per device, since noteErrors() was reset

    void build()
    {
        EngineConfig config;
        config.sessionRate = masterRate;
        config.slack = slack;
        config.strips = strips;
        for (SimDevice& d : devices) {
            SourceConfig source;
            source.channels = d.channels;
            source.sampleRate = d.nominalRate;
            source.captureBlock = d.block;
            config.sources.push_back(source);
            d.nextIdeal = d.next = d.block / trueRate(d, 0.0);
        }
        core = std::make_unique<EngineCore>(config);
        maxError.assign(devices.size(), 0.0);
    }

    static double trueRate(const SimDevice& d, double t)
    {
        return d.nominalRate * (1.0 + d.drift + d.driftSwing * std::sin(2.0 * M_PI * t / d.driftPeriod));
    }

    static uint64_t nanos(double seconds) { return static_cast<uint64_t>(seconds * 1e9 + 0.5); }

    double late(double most) { return most > 0.0 ? std::uniform_real_distribution<double>(0.0, most)(rng) : 0.0; }

    void capture(uint32_t index)
    {
        SimDevice& d = devices[index];
        const bool stalled = d.next >= d.stallFrom && d.next < d.stallTo;
        if (!stalled) {
            scratch.resize(static_cast<size_t>(d.block) * d.channels);
            for (uint32_t i = 0; i < d.block; ++i) {
                // The block's frames were recorded evenly over the time since
                // the previous block; the tone is a real sound, so its phase
                // follows real time, not the device's count of frames.
                const double when = d.blockStart + i * (d.nextIdeal - d.blockStart) / d.block;
                for (uint32_t c = 0; c < d.channels; ++c) {
                    scratch[static_cast<size_t>(i) * d.channels + c] = static_cast<float>(0.25 * std::sin(2.0 * M_PI * d.hz[c] * when));
                }
            }
            core->capture(index, scratch.data(), d.block, nanos(d.next));
        }
        d.delivered += d.block;
        d.blockStart = d.nextIdeal;
        d.nextIdeal += d.block / trueRate(d, d.nextIdeal);
        d.next = d.nextIdeal + late(d.jitter);
    }

    void render()
    {
        const bool stalled = nextRender >= masterStallFrom && nextRender < masterStallTo;
        if (!stalled) {
            out.assign(static_cast<size_t>(renderBlock) * 2, 9.0f);
            core->render(out.data(), renderBlock, nanos(nextRender));
            if (nextRender >= recordFrom) {
                if (recorded.empty()) { firstRecordedTime = nextRenderIdeal; }
                recorded.insert(recorded.end(), out.begin(), out.end());
            }
            for (size_t i = 0; i < devices.size(); ++i) {
                maxError[i] = std::max(maxError[i], static_cast<double>(core->takeErrorPeak(static_cast<uint32_t>(i))));
            }
        }
        nextRenderIdeal += renderBlock / (masterRate * (1.0 + masterDrift));
        nextRender = nextRenderIdeal + late(renderJitter);
    }

    void run(double until)
    {
        for (;;) {
            size_t soonest = devices.size();
            double at = nextRender;
            for (size_t i = 0; i < devices.size(); ++i) { if (devices[i].next <= at) { at = devices[i].next; soonest = i; } }
            if (at >= until) { break; }
            time = at;
            if (soonest < devices.size()) { capture(static_cast<uint32_t>(soonest)); } else { render(); }
        }
    }

    void forgetErrors() { for (double& e : maxError) { e = 0.0; } }
    uint64_t events() const
    {
        uint64_t total = 0;
        for (uint32_t i = 0; i < devices.size(); ++i) {
            const SourceStats s = core->stats(i);
            total += s.underruns + s.trims + s.droppedFrames;
        }
        return total;
    }
};

Strip strip(uint32_t source, Strip::Kind kind, uint32_t left, uint32_t right, float pan)
{
    Strip s;
    s.source = source;
    s.kind = kind;
    s.left = left;
    s.right = kind == Strip::Kind::Stereo ? right : left;
    s.pan = pan;
    return s;
}

SimDevice device(double rate, double driftPPM, uint32_t block, std::vector<double> hz)
{
    SimDevice d;
    d.nominalRate = rate;
    d.drift = driftPPM * 1e-6;
    d.block = block;
    d.channels = static_cast<uint32_t>(hz.size());
    d.hz = std::move(hz);
    return d;
}

// One device, one tone, hard left: runs `seconds`, records the last third and
// checks that nothing was dropped and the tone is clean and on pitch.
void checkOneDevice(const char* what, SimDevice d, uint32_t renderBlock, double renderJitter, double seconds,
                    double residualLimit, double pitchLimitPPM, double errorLimitFrames)
{
    Sim sim;
    sim.devices = { d };
    sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, -1.0f) };
    sim.renderBlock = renderBlock;
    sim.renderJitter = renderJitter;
    sim.build();
    sim.run(seconds * 2.0 / 3.0);
    sim.forgetErrors();
    sim.recordFrom = sim.time;
    sim.run(seconds);

    const SourceStats s = sim.core->stats(0);
    CHECK(sim.events() == 0, "%s: %llu gaps, %llu skips, %llu dropped", what, (unsigned long long)s.underruns,
          (unsigned long long)s.trims, (unsigned long long)s.droppedFrames);
    CHECK(s.primed && s.silentFrames < 48000, "%s: held back for %llu frames", what, (unsigned long long)s.silentFrames);
    CHECK(std::fabs(s.driftPPM - d.drift * 1e6) < 1.5 + pitchLimitPPM / 4.0, "%s: learned %+.2f ppm, the device is at %+.2f",
          what, s.driftPPM, d.drift * 1e6);
    CHECK(sim.maxError[0] < errorLimitFrames, "%s: the cushion moved by %.2f frames", what, sim.maxError[0]);

    const Purity p = purity(sim.recorded, 0, d.hz[0], 48000.0);
    std::printf("%-34s residual %6.1f dB, pitch within %5.2f ppm, cushion within %5.2f frames, learned %+7.2f ppm\n", what,
                p.worstResidualDb, p.maxOffsetPPM, sim.maxError[0], s.driftPPM);
    CHECK(p.windows >= 10, "%s: too little recorded", what);
    CHECK(p.worstResidualDb < residualLimit, "%s: residual %.1f dB (limit %.0f)", what, p.worstResidualDb, residualLimit);
    CHECK(p.maxOffsetPPM < pitchLimitPPM, "%s: pitch off by up to %.2f ppm", what, p.maxOffsetPPM);
    CHECK(std::fabs(p.minAmplitude - 0.25) < 1e-4 && std::fabs(p.maxAmplitude - 0.25) < 1e-4, "%s: level %.5f..%.5f", what,
          p.minAmplitude, p.maxAmplitude);
    // Hard left: the right side is exactly silent.
    uint64_t rightSide = 0;
    for (size_t i = 1; i < sim.recorded.size(); i += 2) { rightSide += sim.recorded[i] != 0.0f; }
    CHECK(rightSide == 0, "%s: %llu samples leaked to the right", what, (unsigned long long)rightSide);
}

void testDevices()
{
    // The same nominal rate on a different clock, with ideal timing.
    checkOneDevice("48k +50 ppm", device(48000, +50, 256, { 1000 }), 256, 0.0, 240, -100, 0.5, 0.5);
    checkOneDevice("48k -120 ppm, blocks 512/128", device(48000, -120, 512, { 5000 }), 128, 0.0, 240, -95, 0.5, 0.5);

    // Callbacks that arrive up to 300 µs late on both sides, as real ones do.
    {
        SimDevice d = device(48000, +37, 256, { 1000 });
        d.jitter = 300e-6;
        checkOneDevice("48k +37 ppm, jitter 300 us", d, 256, 300e-6, 240, -85, 5, 35);
    }

    // Other rates.
    checkOneDevice("44.1k +20 ppm", device(44100, +20, 256, { 10000 }), 256, 0.0, 210, -95, 0.5, 0.5);
    checkOneDevice("96k -30 ppm", device(96000, -30, 512, { 15000 }), 256, 0.0, 210, -100, 0.5, 1.0);
    checkOneDevice("16k +100 ppm", device(16000, +100, 128, { 3000 }), 256, 0.0, 210, -100, 0.5, 0.5);
    checkOneDevice("24k -90 ppm, large master block", device(24000, -90, 256, { 2000 }), 1024, 0.0, 210, -100, 0.5, 0.5);
}

// Two devices at once, drifting in opposite directions, one at another rate.
// Each is kept in step on its own and neither is heard in the other's side.
void testTwoDevices()
{
    Sim sim;
    SimDevice guitar = device(48000, +60, 256, { 997, 1499 });
    SimDevice voice = device(44100, -40, 256, { 3000 });
    voice.jitter = 100e-6;
    sim.devices = { guitar, voice };
    sim.strips = { strip(0, Strip::Kind::Mono, 1, 1, -1.0f), strip(1, Strip::Kind::Mono, 0, 0, 1.0f) };
    sim.build();
    sim.run(150);
    sim.forgetErrors();
    sim.recordFrom = sim.time;
    sim.run(200);

    CHECK(sim.events() == 0, "two devices: %llu events", (unsigned long long)sim.events());
    const SourceStats a = sim.core->stats(0), b = sim.core->stats(1);
    CHECK(std::fabs(a.driftPPM - 60.0) < 1.0 && std::fabs(b.driftPPM + 40.0) < 3.0, "two devices: learned %+.2f and %+.2f ppm",
          a.driftPPM, b.driftPPM);
    const Purity left = purity(sim.recorded, 0, 1499, 48000.0), right = purity(sim.recorded, 1, 3000, 48000.0);
    std::printf("two devices: residual %.1f / %.1f dB, pitch within %.2f / %.2f ppm, learned %+.2f / %+.2f ppm\n",
                left.worstResidualDb, right.worstResidualDb, left.maxOffsetPPM, right.maxOffsetPPM, a.driftPPM, b.driftPPM);
    CHECK(left.worstResidualDb < -100 && right.worstResidualDb < -90, "two devices: residual %.1f dB left, %.1f dB right",
          left.worstResidualDb, right.worstResidualDb);
    CHECK(left.maxOffsetPPM < 0.5 && right.maxOffsetPPM < 6.0, "two devices: pitch off by %.2f / %.2f ppm", left.maxOffsetPPM,
          right.maxOffsetPPM);
}

// A stereo device: the two sides stay locked to each other and apart from each other.
void testStereoDevice()
{
    // The same tone on both channels of a pair comes out identical in both
    // sides of the mix, bit for bit: there is no way for them to slip.
    {
        Sim sim;
        sim.devices = { device(44100, +80, 256, { 1000, 1000 }) };
        sim.strips = { strip(0, Strip::Kind::Stereo, 0, 1, 0.0f) };
        sim.build();
        sim.recordFrom = 30.0;
        sim.run(60);
        uint64_t apart = 0, silent = 0;
        for (size_t i = 0; i + 1 < sim.recorded.size(); i += 2) {
            apart += std::memcmp(&sim.recorded[i], &sim.recorded[i + 1], sizeof(float)) != 0;
            silent += sim.recorded[i] == 0.0f;
        }
        CHECK(apart == 0 && silent < 100, "stereo pair: the sides differ in %llu frames", (unsigned long long)apart);
    }
    // Different tones on the two channels: each side carries only its own.
    {
        Sim sim;
        sim.devices = { device(48000, -25, 256, { 440, 6000, 997, 1499 }) };
        sim.strips = { strip(0, Strip::Kind::Stereo, 3, 2, 0.0f) };
        sim.build();
        sim.recordFrom = 60.0;
        sim.run(90);
        const Purity left = purity(sim.recorded, 0, 1499, 48000.0), right = purity(sim.recorded, 1, 997, 48000.0);
        CHECK(left.worstResidualDb < -100 && right.worstResidualDb < -100, "stereo strip 4/3: residual %.1f / %.1f dB",
              left.worstResidualDb, right.worstResidualDb);
        CHECK(sim.events() == 0, "stereo strip: %llu events", (unsigned long long)sim.events());
    }
}

// The Monitor bus is paced by the headphones, not by the virtual device: a
// master at another rate with a drift of its own. What the engine learns is
// the input device's rate against that master, and the tone arrives at the
// pitch it was played at.
void testOtherMaster()
{
    Sim sim;
    sim.masterRate = 44100.0;
    sim.masterDrift = -50e-6;
    sim.renderBlock = 235;
    sim.devices = { device(48000, +30, 256, { 1000 }), device(44100, -50, 235, { 3000 }) };
    sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, -1.0f), strip(1, Strip::Kind::Mono, 0, 0, 1.0f) };
    sim.build();
    sim.run(160);
    sim.forgetErrors();
    sim.recordFrom = sim.time;
    sim.run(210);

    const SourceStats a = sim.core->stats(0), b = sim.core->stats(1);
    CHECK(sim.events() == 0, "other master: %llu events", (unsigned long long)sim.events());
    // (1 + 30 ppm) / (1 − 50 ppm) for the first; the second runs exactly with the master.
    CHECK(std::fabs(a.driftPPM - 80.0) < 1.0 && std::fabs(b.driftPPM) < 1.0, "other master: learned %+.2f and %+.2f ppm",
          a.driftPPM, b.driftPPM);
    // The recording was made by a clock that is 50 ppm slow, so a true
    // 1000 Hz reads 50 ppm high when measured in its frames.
    const double seen = 1.0 / (1.0 + sim.masterDrift);
    const Purity left = purity(sim.recorded, 0, 1000 * seen, 44100.0), right = purity(sim.recorded, 1, 3000 * seen, 44100.0);
    std::printf("other master (44.1k -50 ppm): residual %.1f / %.1f dB, pitch within %.2f / %.2f ppm, learned %+.2f / %+.2f ppm\n",
                left.worstResidualDb, right.worstResidualDb, left.maxOffsetPPM, right.maxOffsetPPM, a.driftPPM, b.driftPPM);
    CHECK(left.worstResidualDb < -100 && right.worstResidualDb < -100, "other master: residual %.1f / %.1f dB",
          left.worstResidualDb, right.worstResidualDb);
    CHECK(left.maxOffsetPPM < 0.5 && right.maxOffsetPPM < 0.5, "other master: pitch off by %.2f / %.2f ppm", left.maxOffsetPPM,
          right.maxOffsetPPM);
    CHECK(sim.maxError[0] < 0.5 && sim.maxError[1] < 0.5, "other master: cushions moved by %.2f / %.2f frames", sim.maxError[0],
          sim.maxError[1]);
}

// The latency is what the engine says it is, and it is the same after
// minutes as at the start.
void testLatency()
{
    for (const auto& c : { std::pair<double, double>{ 48000, +70 }, { 44100, -30 }, { 96000, +15 } }) {
        Sim sim;
        SimDevice d = device(c.first, c.second, 256, { 1000 });
        sim.devices = { d };
        sim.strips = { strip(0, Strip::Kind::Stereo, 0, 0, 0.0f) };
        sim.build();
        const double expectedMs = sim.core->targetLatencyMs(0, 256);
        for (double from : { 5.0, 240.0 }) {
            sim.recorded.clear();
            sim.recordFrom = 1e18;
            sim.run(from);
            sim.recordFrom = sim.time;
            sim.run(from + 2.0);
            // The tone is sin(2π·hz·t) in real time. Output frame m is rendered
            // for master time t_m; the phase found there tells how old it is.
            const size_t frames = 48000;
            const double w = 2.0 * M_PI * 1000.0 / 48000.0;
            double s = 0.0, co = 0.0;
            for (size_t i = 0; i < frames; ++i) {
                s += sim.recorded[2 * i] * std::sin(w * static_cast<double>(i));
                co += sim.recorded[2 * i] * std::cos(w * static_cast<double>(i));
            }
            // recorded[i] = A·sin(2π·hz·(t0 + i/48000 − latency))
            const double phase = std::atan2(co, s);
            const double t0 = sim.firstRecordedTime;
            double latency = t0 - phase / (2.0 * M_PI * 1000.0);
            latency = std::fmod(latency, 1e-3);                 // known only modulo one period of the tone …
            const double expected = expectedMs * 1e-3;
            latency += std::round((expected - latency) / 1e-3) * 1e-3;     // … which is plenty to pin it down
            // While the controller is still learning the drift the cushion is
            // off by a fraction of a millisecond; after that it is exact.
            CHECK(std::fabs(latency - expected) < (from < 60.0 ? 500e-6 : 25e-6),
                  "%.0f Hz device after %.0f s: latency %.3f ms, the engine says %.3f ms", c.first, from, latency * 1e3, expectedMs);
        }
        CHECK(expectedMs > 5.0 && expectedMs < 20.0, "%.0f Hz device: target latency %.2f ms", c.first, expectedMs);
    }
}

// What happens when things go wrong, and that it stays contained.
void testTrouble()
{
    // A device stops delivering for half a second (a USB hiccup) while a
    // second device carries on. The first goes silent once and comes back by
    // itself; the second never notices.
    {
        Sim sim;
        SimDevice flaky = device(48000, +45, 256, { 1000 });
        flaky.stallFrom = 60.0;
        flaky.stallTo = 60.5;
        sim.devices = { flaky, device(48000, -20, 256, { 3000 }) };
        sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, -1.0f), strip(1, Strip::Kind::Mono, 0, 0, 1.0f) };
        sim.build();
        sim.run(59.0);
        const double learned = sim.core->stats(0).driftPPM;
        sim.recordFrom = 59.0;
        sim.run(62.0);
        SourceStats a = sim.core->stats(0), b = sim.core->stats(1);
        CHECK(a.underruns == 1 && a.trims == 0 && a.primed, "stalled device: %llu gaps, %llu skips, primed %d",
              (unsigned long long)a.underruns, (unsigned long long)a.trims, a.primed);
        CHECK(b.underruns == 0 && b.trims == 0, "the healthy device was disturbed: %llu gaps, %llu skips",
              (unsigned long long)b.underruns, (unsigned long long)b.trims);
        CHECK(std::fabs(a.driftPPM - learned) < 1.0, "the stall made the controller forget: %+.2f -> %+.2f ppm", learned, a.driftPPM);
        // The gap in the left side is about as long as the stall plus the
        // time to rebuild the cushion; the right side has none.
        uint64_t leftSilent = 0, rightSilent = 0;
        for (size_t i = 0; i + 1 < sim.recorded.size(); i += 2) { leftSilent += sim.recorded[i] == 0.0f; rightSilent += sim.recorded[i + 1] == 0.0f; }
        CHECK(leftSilent > 0.45 * 48000 && leftSilent < 0.6 * 48000, "stalled device: silent for %llu frames", (unsigned long long)leftSilent);
        CHECK(rightSilent < 10, "the healthy device went silent for %llu frames", (unsigned long long)rightSilent);
        const Purity right = purity(sim.recorded, 1, 3000, 48000.0);
        CHECK(right.worstResidualDb < -100, "the healthy device during the other's stall: residual %.1f dB", right.worstResidualDb);

        // Afterwards the first is clean again and nothing else happens.
        sim.recorded.clear();
        sim.recordFrom = 90.0;
        sim.run(120.0);
        a = sim.core->stats(0);
        CHECK(a.underruns == 1 && a.trims == 0, "after the stall: %llu gaps, %llu skips", (unsigned long long)a.underruns,
              (unsigned long long)a.trims);
        const Purity left = purity(sim.recorded, 0, 1000, 48000.0);
        CHECK(left.worstResidualDb < -100 && left.maxOffsetPPM < 1.0, "after the stall: residual %.1f dB, pitch %.2f ppm",
              left.worstResidualDb, left.maxOffsetPPM);
    }

    // The master misses one block. One block too many is now waiting; it is
    // worked off through the ratio — no skip — within the pitch limit.
    {
        Sim sim;
        sim.devices = { device(48000, +30, 256, { 1000 }) };
        sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, 0.0f) };
        sim.masterStallFrom = 60.0;
        sim.masterStallTo = 60.0 + 256.0 / 48000.0;
        sim.build();
        sim.run(61.0);
        const SourceStats mid = sim.core->stats(0);
        CHECK(mid.trims == 0 && mid.underruns == 0, "one missed block: %llu skips, %llu gaps", (unsigned long long)mid.trims,
              (unsigned long long)mid.underruns);
        CHECK(mid.errorFrames > 100 && mid.correctionPPM <= 1000.0 + 1e-9, "one missed block: error %.0f frames, correction %.0f ppm",
              mid.errorFrames, mid.correctionPPM);
        sim.run(160.0);
        const SourceStats end = sim.core->stats(0);
        CHECK(std::fabs(end.errorFrames) < 2.0 && end.trims == 0 && end.underruns == 0, "one missed block, 100 s later: error %.1f frames",
              end.errorFrames);
    }

    // The master is held up for 100 ms. That is too much to work off: the
    // excess is skipped at once, exactly once, and the stream carries on.
    {
        Sim sim;
        sim.devices = { device(48000, +30, 256, { 1000 }) };
        sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, 0.0f) };
        sim.masterStallFrom = 60.0;
        sim.masterStallTo = 60.1;
        sim.build();
        sim.run(61.0);
        const SourceStats mid = sim.core->stats(0);
        CHECK(mid.trims == 1 && mid.underruns == 0 && std::fabs(mid.errorFrames) < 3.0, "long master stall: %llu skips, error %.1f frames",
              (unsigned long long)mid.trims, mid.errorFrames);
        CHECK(mid.trimmedFrames > 4000 && mid.trimmedFrames < 5200, "long master stall: skipped %llu frames", (unsigned long long)mid.trimmedFrames);
        sim.recordFrom = 80.0;
        sim.run(110.0);
        const Purity p = purity(sim.recorded, 0, 1000, 48000.0);
        CHECK(sim.core->stats(0).trims == 1 && p.worstResidualDb < -100, "after a long master stall: residual %.1f dB", p.worstResidualDb);
    }

    // A device far outside any tolerance (0.5 % fast). The correction stops
    // at its limit; the excess is skipped now and then, counted, and what is
    // in between stays whole. Nothing breaks.
    {
        Sim sim;
        sim.devices = { device(48000, +5000, 256, { 1000 }) };
        sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, 0.0f) };
        sim.build();
        sim.run(30.0);
        const SourceStats s = sim.core->stats(0);
        CHECK(s.trims >= 10 && s.underruns == 0 && s.droppedFrames == 0 && s.correctionPPM <= 1000.0 + 1e-9,
              "runaway device: %llu skips, %llu gaps, correction %.0f ppm", (unsigned long long)s.trims,
              (unsigned long long)s.underruns, s.correctionPPM);
    }

    // A source that never delivers anything is simply absent.
    {
        Sim sim;
        SimDevice dead = device(48000, 0, 256, { 1000 });
        dead.stallFrom = 0.0;
        dead.stallTo = 1e9;
        sim.devices = { dead, device(48000, +10, 256, { 2000 }) };
        sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, -1.0f), strip(1, Strip::Kind::Mono, 0, 0, -1.0f) };
        sim.build();
        sim.recordFrom = 20.0;
        sim.run(40.0);
        const Purity p = purity(sim.recorded, 0, 2000, 48000.0);
        CHECK(sim.core->stats(0).mixedFrames == 0 && !sim.core->stats(0).primed, "a dead source took part in the mix");
        CHECK(p.worstResidualDb < -100 && sim.core->stats(1).underruns == 0, "next to a dead source: residual %.1f dB", p.worstResidualDb);
    }

    // Bad configurations are refused.
    const auto rejects = [](double rate, bool master, uint32_t channels) {
        SourceConfig source;
        source.sampleRate = rate;
        source.onMasterClock = master;
        source.channels = channels;
        EngineConfig config;
        config.sources = { source };
        try { EngineCore core(config); } catch (const std::invalid_argument&) { return true; }
        return false;
    };
    CHECK(rejects(44100, true, 2), "a master-clock source at another rate must be rejected");
    CHECK(rejects(4000, false, 2) && rejects(768000, false, 2), "rates beyond 1/8 … 8 must be rejected");
    CHECK(rejects(48000, false, 0), "a source without channels must be rejected");
    CHECK(!rejects(48000, true, 2) && !rejects(192000, false, 8) && !rejects(8000, false, 1), "valid sources were rejected");
}

// A crystal that warms up: the drift itself wanders. The controller follows
// without the cushion moving by more than a frame or two.
void testWanderingDrift()
{
    Sim sim;
    SimDevice d = device(48000, +30, 256, { 1000 });
    d.driftSwing = 10e-6;
    d.driftPeriod = 200.0;
    sim.devices = { d };
    sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, 0.0f) };
    sim.build();
    sim.run(120.0);
    sim.forgetErrors();
    sim.recordFrom = 120.0;
    sim.run(420.0);
    CHECK(sim.events() == 0, "wandering drift: %llu events", (unsigned long long)sim.events());
    CHECK(sim.maxError[0] < 3.0, "wandering drift: the cushion moved by %.2f frames", sim.maxError[0]);
    const Purity p = purity(sim.recorded, 0, 1000, 48000.0, 30);
    std::printf("wandering drift: residual %.1f dB, pitch within %.2f ppm, cushion within %.2f frames\n", p.worstResidualDb,
                p.maxOffsetPPM, sim.maxError[0]);
    CHECK(p.worstResidualDb < -100 && p.maxOffsetPPM < 2.0, "wandering drift: residual %.1f dB, pitch %.2f ppm", p.worstResidualDb,
          p.maxOffsetPPM);
}

// Two hours, two devices, real-life jitter: nothing dropped, nothing
// repeated, and the latency at the end is the latency at the start.
void testTwoHours()
{
    Sim sim;
    SimDevice a = device(48000, +37, 256, { 1000 });
    a.jitter = 200e-6;
    a.driftSwing = 3e-6;
    a.driftPeriod = 1500.0;
    SimDevice b = device(44100, -61, 256, { 3000 });
    b.jitter = 200e-6;
    sim.devices = { a, b };
    sim.strips = { strip(0, Strip::Kind::Mono, 0, 0, -1.0f), strip(1, Strip::Kind::Mono, 0, 0, 1.0f) };
    sim.renderJitter = 200e-6;
    sim.build();
    sim.run(120.0);
    sim.forgetErrors();
    double worst[2] = { 0.0, 0.0 };
    for (double t = 600.0; t <= 7200.0; t += 600.0) {
        sim.run(t);
        worst[0] = std::max(worst[0], sim.maxError[0]);
        worst[1] = std::max(worst[1], sim.maxError[1]);
    }
    sim.recordFrom = 7200.0;
    sim.run(7230.0);
    const SourceStats sa = sim.core->stats(0), sb = sim.core->stats(1);
    std::printf("two hours: %llu + %llu frames captured; events %llu; cushion moved by at most %.1f / %.1f frames; learned %+.2f / %+.2f ppm\n",
                (unsigned long long)sa.capturedFrames, (unsigned long long)sb.capturedFrames, (unsigned long long)sim.events(),
                worst[0], worst[1], sa.driftPPM, sb.driftPPM);
    CHECK(sim.events() == 0, "two hours: %llu events", (unsigned long long)sim.events());
    CHECK(worst[0] < 25.0 && worst[1] < 25.0, "two hours: the cushion moved by %.1f / %.1f frames", worst[0], worst[1]);
    CHECK(sa.mixedFrames > 7200ull * 48000 - 96000 && sb.mixedFrames > 7200ull * 48000 - 96000, "two hours: frames missing from the mix");
    const Purity left = purity(sim.recorded, 0, 1000, 48000.0), right = purity(sim.recorded, 1, 3000, 48000.0);
    CHECK(left.worstResidualDb < -90 && right.worstResidualDb < -90, "two hours: residual %.1f / %.1f dB", left.worstResidualDb,
          right.worstResidualDb);
}

// Capture and master on real threads against the real clock, briefly. The
// timing of a loaded test machine proves nothing about audio; this is here so
// that the sanitizers see the two threads share a resampled source.
void testThreads()
{
    SourceConfig source;
    source.channels = 2;
    source.sampleRate = 44100.0;
    source.captureBlock = 128;
    EngineConfig config;
    config.sources = { source };
    config.strips = { strip(0, Strip::Kind::Stereo, 0, 1, 0.0f) };
    EngineCore core(config);

    const auto now = [] {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    std::atomic<bool> stop{false};
    std::thread capture([&] {
        std::vector<float> block(256);
        uint64_t n = 0;
        auto next = std::chrono::steady_clock::now();
        while (!stop.load()) {
            for (uint32_t i = 0; i < 128; ++i, ++n) {
                block[2 * i] = block[2 * i + 1] = static_cast<float>(0.25 * std::sin(0.05 * static_cast<double>(n)));
            }
            core.capture(0, block.data(), 128, now());
            next += std::chrono::nanoseconds(static_cast<int64_t>(128.0 / 44100.0 * 1e9));
            std::this_thread::sleep_until(next);
        }
    });
    std::vector<float> out(512);
    uint64_t bad = 0, loud = 0;
    auto next = std::chrono::steady_clock::now();
    for (int i = 0; i < 400; ++i) {
        core.render(out.data(), 256, now());
        for (float v : out) { bad += !(std::fabs(v) <= 0.5f); loud += v != 0.0f; }
        core.stats(0);
        next += std::chrono::nanoseconds(static_cast<int64_t>(256.0 / 48000.0 * 1e9));
        std::this_thread::sleep_until(next);
    }
    stop.store(true);
    capture.join();
    const SourceStats s = core.stats(0);
    CHECK(bad == 0, "threads: %llu samples out of range", (unsigned long long)bad);
    CHECK(loud > 0 && s.mixedFrames > 0 && s.capturedFrames > 0, "threads: nothing came through");
    CHECK(s.mixedFrames + s.silentFrames == 400ull * 256, "threads: %llu + %llu frames accounted for",
          (unsigned long long)s.mixedFrames, (unsigned long long)s.silentFrames);
}

}   // namespace

void runClockTests(bool longRuns)
{
    testResamplerQuality();
    testResamplerBehaviour();
    testController();
    testDevices();
    testTwoDevices();
    testOtherMaster();
    testStereoDevice();
    testLatency();
    testTrouble();
    testWanderingDrift();
    testThreads();
    if (longRuns) { testTwoHours(); }
}
