// Resampler.h — converts a device's stream to the session rate.
//
// A windowed-sinc filter evaluated at a fractional position that moves through
// the input by `ratio` input frames per output frame. The ratio may change
// from block to block by a few parts per million, which is how a device on
// its own clock is kept in step with the master clock (DriftController.h).
//
// All channels of a device share one position and one set of filter
// coefficients, so the channels of a stereo pair can never slide against
// each other.

#pragma once

#include <cstdint>
#include <memory>

namespace am {

class Resampler {
public:
    // The filter reaches this many input frames to each side of the output
    // position when it is not lowering the rate. Lowering the rate makes it
    // proportionally longer.
    static constexpr uint32_t kHalfWidth = 32;

    // `nominalRatio` is input rate / output rate. `maxOutputFrames` is the
    // largest block process() will be asked for. Allocates; not realtime.
    // Throws std::invalid_argument outside 1/8 … 8.
    Resampler(uint32_t channels, double nominalRatio, uint32_t maxOutputFrames);

    uint32_t channels() const noexcept { return channels_; }
    // Filter length in input frames. The filter looks taps()/2 frames ahead
    // of the output position: that is the delay the resampler adds.
    uint32_t taps() const noexcept { return taps_; }
    double   nominalRatio() const noexcept { return nominalRatio_; }
    // A ratio handed to process() is kept inside this range.
    double   minRatio() const noexcept { return nominalRatio_ * (1.0 - kMaxDeviation); }
    double   maxRatio() const noexcept { return nominalRatio_ * (1.0 + kMaxDeviation); }

    // Forgets everything: the next output is centred on the next input frame.
    void reset() noexcept;

    // New input frames the next process(…, frames, ratio) will consume.
    uint32_t needed(uint32_t frames, double ratio) const noexcept;
    // Where the caller writes those frames, interleaved, before process().
    float* input() noexcept { return &buffer_[static_cast<size_t>(held_) * channels_]; }

    // Realtime. Produces `frames` interleaved output frames from the frames
    // already held plus exactly needed(frames, ratio) new ones at input().
    void process(float* out, uint32_t frames, double ratio) noexcept;

    // Input frames already taken that lie ahead of the output position;
    // fractional, −1 right after reset().
    double ahead() const noexcept { return static_cast<double>(held_) - taps_ / 2 - fraction_; }

    static constexpr double kMaxDeviation = 0.01;

private:
    double clamped(double ratio) const noexcept;

    const uint32_t  channels_;
    const double    nominalRatio_;
    uint32_t        taps_ = 0;
    uint32_t        capacity_ = 0;              // frames buffer_ can hold
    std::unique_ptr<float[]> table_;            // (kPhases + 1) rows of taps_ coefficients
    std::unique_ptr<float[]> buffer_;           // held input, oldest first
    std::unique_ptr<float[]> coefficients_;     // taps_, scratch for one output frame
    uint32_t        held_ = 0;                  // frames in buffer_
    double          fraction_ = 0.0;            // output position past buffer_[taps_/2 - 1], in [0, 1)
};

}   // namespace am
