// LoopProbe.h — times the way from the monitor output back in through an input.
//
// What a musician feels as latency is the whole loop: a sound enters an input
// device, passes through the engine and leaves through the monitor device.
// The devices report figures for their part, but those are often wrong, so
// this measures the loop instead.
//
// It sits where the Monitor mix is handed to the output device. Instead of
// the mix it plays short test sounds, and it records the mix that would have
// been played. If the sound finds its way back — through the air from
// speakers to a microphone, or through a cable from an output to an input —
// it shows up in that mix, later by exactly the loop. Because the mix itself
// is not played while measuring, nothing can feed back.

#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

namespace am {

class LoopProbe {
public:
    struct Options {
        uint32_t    pings = 6;
        double      leadSeconds = 1.0;          // silence first, while the inputs settle
        double      intervalSeconds = 0.75;     // between pings; the longest loop that can be timed
        float       amplitude = 0.1f;           // peak of a ping, −20 dBFS
    };

    struct Result {
        uint32_t    sent = 0;
        uint32_t    heard = 0;          // pings that came back clearly
        double      milliseconds = 0.0; // the loop: median over the pings heard
        double      spreadMs = 0.0;     // how far any of them is from the median
        double      levelDb = 0.0;      // how loud they came back, relative to how they were sent
    };

    LoopProbe(double sampleRate, const Options& options);

    double seconds() const noexcept { return static_cast<double>(tape_.size()) / rate_; }
    const std::vector<float>& ping() const noexcept { return ping_; }

    // Realtime, the monitor thread. Takes `frames` interleaved stereo frames
    // of the Monitor mix and replaces them with what is to be played.
    void process(float* stereo, uint32_t frames) noexcept;

    // Any thread.
    bool finished() const noexcept { return finished_.load(std::memory_order_acquire); }

    // After finished(). Not realtime: takes a moment.
    Result analyse() const;

private:
    const double            rate_;
    const uint32_t          pings_;
    const uint64_t          lead_;          // frames before the first ping
    const uint64_t          interval_;      // frames from one ping to the next
    std::vector<float>      ping_;
    std::vector<float>      tape_;          // the mix, both sides averaged
    uint64_t                position_ = 0;  // monitor thread only
    std::atomic<bool>       finished_{false};
};

}   // namespace am
