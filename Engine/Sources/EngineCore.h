// EngineCore.h — capture → FIFO → strips → Send, without any Core Audio.
//
// Two threads drive the core. The capture thread hands over what the input
// device recorded. The master thread — the IO thread of the virtual device —
// asks for the next block of the mix; its clock sets the pace.
//
// Stage 2 has no resampler, so the input device must run at the session rate.
// The two clocks still drift apart by a few frames per second. The FIFO takes
// that up for a while; when it runs dry the mix goes silent until the cushion
// is rebuilt, and when it grows too long the oldest frames are dropped. Both
// are audible and both are counted. Stage 3 replaces this with a resampler
// that follows the drift.

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "FrameFifo.h"
#include "Mixer.h"

namespace am {

struct EngineConfig {
    uint32_t            inputChannels = 2;
    std::vector<Strip>  strips;
    uint32_t            captureBlock = 512;     // frames per capture callback
    uint32_t            slack = 128;            // extra cushion for jitter and drift, frames
};

struct EngineStats {
    uint64_t capturedFrames = 0;    // accepted from the capture thread
    uint64_t droppedFrames = 0;     // rejected because the FIFO was full
    uint64_t mixedFrames = 0;       // rendered from captured audio
    uint64_t silentFrames = 0;      // rendered as silence while building the cushion
    uint64_t underruns = 0;         // times the FIFO ran dry
    uint64_t trims = 0;             // times the FIFO grew too long
    uint64_t trimmedFrames = 0;     // frames dropped by trims
    uint32_t fill = 0;              // frames waiting in the FIFO right now
    bool     primed = false;        // audio is flowing
};

class EngineCore {
public:
    static constexpr uint32_t kMaxBlock = 4096;     // the HAL's largest IO buffer

    // Throws std::invalid_argument for a bad configuration.
    explicit EngineCore(const EngineConfig& config);

    uint32_t inputChannels() const noexcept { return mixer_.inputChannels(); }

    // Capture thread, realtime. `frames` interleaved frames of inputChannels().
    void capture(const float* interleaved, uint32_t frames) noexcept;

    // Master thread, realtime. Fills `frames` interleaved stereo frames.
    void render(float* stereoOut, uint32_t frames) noexcept;

    // Any thread.
    EngineStats stats() const noexcept;
    // Highest absolute sample since the previous call; 0-based input channel.
    float takeInputPeak(uint32_t channel) noexcept;
    // Same for the mix: 0 = left, 1 = right.
    float takeSendPeak(uint32_t side) noexcept;

    // The cushion render() builds before it lets audio through, for a master
    // block of `renderFrames`: one master block, one capture block and the slack.
    uint32_t targetFill(uint32_t renderFrames) const noexcept;
    // Above this the FIFO is trimmed back to the target.
    uint32_t highFill(uint32_t renderFrames) const noexcept;

private:
    static void raisePeak(std::atomic<float>& peak, float value) noexcept;

    Mixer                               mixer_;
    FrameFifo                           fifo_;
    const uint32_t                      slack_;
    std::atomic<uint32_t>               captureBlock_;      // largest block seen so far
    std::unique_ptr<float[]>            scratch_;           // master thread only
    bool                                primed_ = false;    // master thread only

    std::unique_ptr<std::atomic<float>[]> inputPeaks_;
    std::atomic<float>                  sendPeaks_[2];

    std::atomic<uint64_t> capturedFrames_{0}, droppedFrames_{0}, mixedFrames_{0}, silentFrames_{0};
    std::atomic<uint64_t> underruns_{0}, trims_{0}, trimmedFrames_{0};
    std::atomic<bool>     primedFlag_{false};
};

}   // namespace am
