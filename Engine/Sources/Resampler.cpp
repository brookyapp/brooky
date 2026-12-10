#include "Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace am {

namespace {

// Filter positions tabulated between two neighbouring input frames; the
// coefficients for a position in between are interpolated linearly.
constexpr uint32_t kPhases = 1024;

// Kaiser window shape. Chosen by measurement (see the resampler tests): with
// 64 taps it keeps images and aliases about 100 dB down while the response
// stays flat to 20 kHz even for a 44.1 kHz device.
constexpr double kBeta = 10.0;

// Modified Bessel function of the first kind, order zero.
double besselI0(double x)
{
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 64; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < sum * 1e-17) { break; }
    }
    return sum;
}

double sinc(double x)
{
    if (std::fabs(x) < 1e-9) { return 1.0; }
    const double a = M_PI * x;
    return std::sin(a) / a;
}

uint32_t tapsFor(double nominalRatio)
{
    if (!(nominalRatio >= 0.125 && nominalRatio <= 8.0)) {
        throw std::invalid_argument("the resampler handles rates from 1/8 to 8 times the session rate");
    }
    // Lowering the rate needs a cutoff below the input's own limit, and a
    // filter that is longer by the same factor.
    const double stretch = std::max(1.0, nominalRatio);
    // Rounded up to a multiple of four frames.
    return 4 * static_cast<uint32_t>(std::ceil(Resampler::kHalfWidth * stretch / 2.0));
}

// Index of the input frame just before the output position of output frame k.
inline double position(double fraction, uint32_t k, double ratio) noexcept { return fraction + k * ratio; }

}   // namespace

Resampler::Resampler(uint32_t channels, double nominalRatio, uint32_t maxOutputFrames)
    : channels_(channels), nominalRatio_(nominalRatio), taps_(tapsFor(nominalRatio))
{
    if (channels == 0) { throw std::invalid_argument("the resampler needs at least one channel"); }

    const double cutoff = std::min(1.0, 1.0 / nominalRatio);    // relative to the input's limit
    const double half = taps_ / 2.0;
    const double i0Beta = besselI0(kBeta);

    table_.reset(new float[static_cast<size_t>(kPhases + 1) * taps_]);
    std::vector<double> row(taps_);
    for (uint32_t p = 0; p <= kPhases; ++p) {
        const double fraction = static_cast<double>(p) / kPhases;
        double sum = 0.0;
        for (uint32_t j = 0; j < taps_; ++j) {
            // Distance from the output position to input frame j of the window.
            const double x = (static_cast<double>(j) - (half - 1.0)) - fraction;
            const double u = x / half;
            const double window = std::fabs(u) < 1.0 ? besselI0(kBeta * std::sqrt(1.0 - u * u)) / i0Beta : 0.0;
            row[j] = cutoff * sinc(cutoff * x) * window;
            sum += row[j];
        }
        // Every position passes a constant signal at exactly unit gain.
        for (uint32_t j = 0; j < taps_; ++j) { table_[static_cast<size_t>(p) * taps_ + j] = static_cast<float>(row[j] / sum); }
    }

    capacity_ = static_cast<uint32_t>(std::ceil(std::max<uint32_t>(maxOutputFrames, 1) * maxRatio())) + taps_ + 8;
    buffer_.reset(new float[static_cast<size_t>(capacity_) * channels_]());
    coefficients_.reset(new float[taps_]());
    reset();
}

void Resampler::reset() noexcept
{
    // Silence stands in for the frames before the start, so the first output
    // is centred on the first real input frame.
    held_ = taps_ / 2 - 1;
    fraction_ = 0.0;
    std::memset(buffer_.get(), 0, static_cast<size_t>(held_) * channels_ * sizeof(float));
}

double Resampler::clamped(double ratio) const noexcept
{
    return std::clamp(ratio, minRatio(), maxRatio());
}

uint32_t Resampler::needed(uint32_t frames, double ratio) const noexcept
{
    if (frames == 0) { return 0; }
    const uint32_t last = static_cast<uint32_t>(position(fraction_, frames - 1, clamped(ratio)));
    const uint32_t total = last + taps_;
    return total > held_ ? total - held_ : 0;
}

void Resampler::process(float* out, uint32_t frames, double ratio) noexcept
{
    if (frames == 0) { return; }
    const double r = clamped(ratio);
    const uint32_t last = static_cast<uint32_t>(position(fraction_, frames - 1, r));
    held_ = std::max(held_, last + taps_);

    const uint32_t channels = channels_, taps = taps_;
    float* const coefficients = coefficients_.get();
    for (uint32_t k = 0; k < frames; ++k) {
        const double at = position(fraction_, k, r);
        // The clamps only matter if rounding puts `at` a hair past what
        // needed() computed; they keep the read inside the frames we hold.
        const uint32_t index = std::min(static_cast<uint32_t>(at), last);
        const double scaled = std::min(at - index, 1.0) * kPhases;
        const uint32_t phase = std::min(static_cast<uint32_t>(scaled), kPhases - 1);
        const float blend = static_cast<float>(scaled - phase);

        const float* a = &table_[static_cast<size_t>(phase) * taps];
        const float* b = a + taps;
        for (uint32_t j = 0; j < taps; ++j) { coefficients[j] = a[j] + blend * (b[j] - a[j]); }

        const float* __restrict in = &buffer_[static_cast<size_t>(index) * channels];
        float* __restrict frame = out + static_cast<size_t>(k) * channels;
        if (channels == 1) {
            // Four running sums instead of one long chain of additions; taps
            // is always a multiple of four.
            float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
            for (uint32_t j = 0; j < taps; j += 4) {
                s0 += in[j] * coefficients[j];
                s1 += in[j + 1] * coefficients[j + 1];
                s2 += in[j + 2] * coefficients[j + 2];
                s3 += in[j + 3] * coefficients[j + 3];
            }
            frame[0] = (s0 + s1) + (s2 + s3);
        } else {
            // Tap by tap across all channels at once: the channels are
            // independent, so the compiler can compute them side by side.
            for (uint32_t c = 0; c < channels; ++c) { frame[c] = 0.0f; }
            for (uint32_t j = 0; j < taps; ++j) {
                const float coefficient = coefficients[j];
                const float* __restrict x = in + static_cast<size_t>(j) * channels;
                for (uint32_t c = 0; c < channels; ++c) { frame[c] += x[c] * coefficient; }
            }
        }
    }

    const double end = position(fraction_, frames, r);
    const uint32_t advance = std::min(static_cast<uint32_t>(end), held_);
    fraction_ = end - static_cast<uint32_t>(end);
    held_ -= advance;
    std::memmove(buffer_.get(), &buffer_[static_cast<size_t>(advance) * channels], static_cast<size_t>(held_) * channels * sizeof(float));
}

}   // namespace am
