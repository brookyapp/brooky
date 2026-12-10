// DriftController.h — keeps a device on its own clock in step with the master.
//
// Two devices "at 48 kHz" still differ by some parts per million, so audio
// from one piles up or runs short when it is read at the pace of the other.
// The controller watches how far the read position trails the device (the
// error is that distance minus the intended one, in seconds) and returns a
// small correction to the resampling ratio that brings it back.
//
// It is a PI controller. The integral part ends up holding the device's
// actual drift; the proportional part removes what error remains. The error
// is smoothed first, because it is measured from callback times that jitter,
// and the loop is deliberately slow: corrections are a few parts per million
// spread over seconds, far below anything audible as a change of pitch.

#pragma once

#include <algorithm>
#include <cmath>

namespace am {

class DriftController {
public:
    // The loop settles like a critically damped spring with this natural
    // frequency: after a sudden change it is back within a few percent in
    // about 6 / kNaturalFrequency seconds.
    static constexpr double kNaturalFrequency = 0.1;        // rad/s
    static constexpr double kDamping = 1.0;
    // Corner of each of the two smoothing stages on the error: ten times
    // faster than the loop itself, so it does not get in the loop's way, and
    // a thousand times slower than the callbacks whose jitter it removes.
    static constexpr double kSmoothingHz = 0.2;
    // The correction never exceeds this. 1000 ppm is under 2 cents of pitch,
    // and no healthy device drifts that far.
    static constexpr double kMaxCorrection = 1000e-6;

    // Forgets the current error but keeps the drift learned so far: after a
    // gap the device's clock is still the same clock.
    void restart() noexcept { stage_ = smoothed_ = 0.0; }

    // Call once per master block. `errorSeconds` > 0 means more audio is
    // waiting than intended; `blockSeconds` is the length of the block.
    // Returns the correction c: read the device at nominal ratio × (1 + c).
    double update(double errorSeconds, double blockSeconds) noexcept
    {
        const double kp = 2.0 * kDamping * kNaturalFrequency;
        const double ki = kNaturalFrequency * kNaturalFrequency;

        const double blend = 1.0 - std::exp(-2.0 * M_PI * kSmoothingHz * blockSeconds);
        stage_ += blend * (errorSeconds - stage_);
        smoothed_ += blend * (stage_ - smoothed_);

        const double wanted = kp * smoothed_ + drift_;
        correction_ = std::clamp(wanted, -kMaxCorrection, kMaxCorrection);
        // While the output is pinned at a limit, do not let the integral run
        // further in that direction: it would take as long again to unwind.
        const bool pinned = wanted != correction_;
        if (!pinned || (wanted > 0.0) != (smoothed_ > 0.0)) {
            drift_ = std::clamp(drift_ + ki * smoothed_ * blockSeconds, -kMaxCorrection, kMaxCorrection);
        }
        return correction_;
    }

    double correction() const noexcept { return correction_; }
    // The device's rate relative to the master, minus one, as learned so far.
    double drift() const noexcept { return drift_; }

private:
    double stage_ = 0.0;
    double smoothed_ = 0.0;
    double drift_ = 0.0;
    double correction_ = 0.0;
};

}   // namespace am
