#include "LoopProbe.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace am {

namespace {

// A sweep from 1 kHz upwards with soft edges. Laptop speakers and microphones
// carry this range, and a sweep lines up with itself at one position only,
// which is what makes its arrival easy to find to within a frame.
std::vector<float> makePing(double rate, float amplitude)
{
    const double seconds = 0.03;
    const double from = 1000.0, to = std::min(6000.0, 0.3 * rate);
    const size_t frames = static_cast<size_t>(seconds * rate);
    std::vector<float> ping(frames);
    for (size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        const double phase = 2.0 * M_PI * (from * t + (to - from) * t * t / (2.0 * seconds));
        const double window = 0.5 - 0.5 * std::cos(2.0 * M_PI * static_cast<double>(i) / static_cast<double>(frames - 1));
        ping[i] = static_cast<float>(amplitude * window * std::sin(phase));
    }
    return ping;
}

}   // namespace

LoopProbe::LoopProbe(double sampleRate, const Options& options)
    : rate_(sampleRate),
      pings_(options.pings),
      lead_(static_cast<uint64_t>(options.leadSeconds * sampleRate)),
      interval_(static_cast<uint64_t>(options.intervalSeconds * sampleRate))
{
    if (!(sampleRate >= 8000.0) || options.pings == 0 || options.pings > 64 || !(options.amplitude > 0.0f) ||
        !(options.leadSeconds >= 0.0 && options.leadSeconds <= 60.0) || !(options.intervalSeconds <= 5.0)) {
        throw std::invalid_argument("the loop measurement was set up wrongly");
    }
    ping_ = makePing(sampleRate, options.amplitude);
    if (interval_ < 2 * ping_.size()) { throw std::invalid_argument("the pings are too close together"); }
    tape_.assign(lead_ + interval_ * pings_, 0.0f);
}

void LoopProbe::process(float* stereo, uint32_t frames) noexcept
{
    const uint64_t length = tape_.size();
    for (uint32_t i = 0; i < frames; ++i) {
        const uint64_t at = position_ + i;
        if (at < length) { tape_[at] = 0.5f * (stereo[2 * i] + stereo[2 * i + 1]); }

        float sound = 0.0f;
        if (at >= lead_ && at < length) {
            const uint64_t within = (at - lead_) % interval_;
            if (within < ping_.size()) { sound = ping_[within]; }
        }
        stereo[2 * i] = sound;
        stereo[2 * i + 1] = sound;
    }
    position_ += frames;
    if (position_ >= length) { finished_.store(true, std::memory_order_release); }
}

LoopProbe::Result LoopProbe::analyse() const
{
    Result result;
    result.sent = pings_;
    if (!finished()) { return result; }

    const size_t length = ping_.size();
    const size_t lags = interval_ - length;     // a later arrival would run into the next ping
    double energy = 0.0;
    for (float v : ping_) { energy += static_cast<double>(v) * v; }

    std::vector<double> delays, levels, match(lags);
    for (uint32_t k = 0; k < pings_; ++k) {
        // How well the mix, `lag` frames after the ping went out, matches the ping.
        const float* heard = &tape_[lead_ + interval_ * k];
        size_t best = 0;
        for (size_t lag = 0; lag < lags; ++lag) {
            double sum = 0.0;
            for (size_t i = 0; i < length; ++i) { sum += static_cast<double>(heard[lag + i]) * ping_[i]; }
            match[lag] = std::fabs(sum) / energy;
            if (match[lag] > match[best]) { best = lag; }
        }

        // It counts as heard if it stands well clear of everything else that
        // was going on: noise, and the room's echoes of the ping itself.
        double elsewhere = 0.0;
        size_t counted = 0;
        for (size_t lag = 0; lag < lags; ++lag) {
            if (lag + length < best || lag > best + length) { elsewhere += match[lag] * match[lag]; ++counted; }
        }
        const double floor = counted > 0 ? std::sqrt(elsewhere / static_cast<double>(counted)) : 0.0;
        if (match[best] < 1e-4 || match[best] < 8.0 * floor) { continue; }

        // The peak rarely falls exactly on a frame; a parabola through it and
        // its neighbours finds where between them it is.
        double delay = static_cast<double>(best);
        if (best > 0 && best + 1 < lags) {
            const double a = match[best - 1], b = match[best], c = match[best + 1];
            const double bend = a - 2.0 * b + c;
            if (bend < 0.0) { delay += 0.5 * (a - c) / bend; }
        }
        delays.push_back(delay);
        levels.push_back(match[best]);
    }

    result.heard = static_cast<uint32_t>(delays.size());
    if (delays.empty()) { return result; }
    std::vector<double> sorted = delays;
    std::sort(sorted.begin(), sorted.end());
    const double median = sorted.size() % 2 ? sorted[sorted.size() / 2]
                                            : 0.5 * (sorted[sorted.size() / 2 - 1] + sorted[sorted.size() / 2]);
    double spread = 0.0, level = 0.0;
    for (double d : delays) { spread = std::max(spread, std::fabs(d - median)); }
    for (double l : levels) { level += l / static_cast<double>(levels.size()); }
    result.milliseconds = median / rate_ * 1e3;
    result.spreadMs = spread / rate_ * 1e3;
    result.levelDb = 20.0 * std::log10(level);
    return result;
}

}   // namespace am
