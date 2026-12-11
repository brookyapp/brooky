// EngineCore.h — capture → FIFO → resampler → strips → one stereo bus, without
// any Core Audio.
//
// Every source (input device) has its own capture thread that hands over what
// the device recorded. The master thread — the IO thread of the device the bus
// plays to — asks for the next block of the mix; its clock sets the pace.
//
// One core serves one bus. A session runs one for Send, paced by the virtual
// device, and, when monitoring, a second one for Monitor, paced by the
// headphones or speakers. Each input device hands its audio to both.
//
// A device runs on its own clock and possibly at its own rate. Its audio waits
// in a FIFO, and a resampler reads it at a ratio that a drift controller keeps
// adjusting by a few parts per million, so that the amount waiting stays
// constant: nothing piles up, nothing runs dry, and no frame is dropped or
// repeated. Each device has its own FIFO, controller and resampler, so one
// device misbehaving does not disturb the others.
//
// A source can instead be marked as produced on the master clock itself. It
// is then passed through untouched, bit for bit. The synthetic test source is
// one; so is an interface whose own outputs the bus plays to, and that one is
// even delivered block for block ("in step"), so it is not delayed at all.

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "DriftController.h"
#include "FrameFifo.h"
#include "Mixer.h"
#include "Resampler.h"

namespace am {

struct SourceConfig {
    uint32_t    channels = 2;
    double      sampleRate = 48000.0;       // the device's nominal rate
    // True only for a source whose capture() is called from the master thread,
    // in step with render(), at the session rate. Never resampled.
    bool        onMasterClock = false;
    // With onMasterClock: capture() is called right before every render()
    // with exactly the frames that render() will ask for. Such a source needs
    // no cushion and adds no delay at all. This is a device that is both an
    // input and the output the bus plays to: one callback hands over what was
    // recorded and takes what is to be played.
    bool        inStep = false;
    uint32_t    captureBlock = 512;         // frames per capture callback, at the device's rate
};

struct EngineConfig {
    double                      sessionRate = 48000.0;
    std::vector<SourceConfig>   sources;
    std::vector<Strip>          strips;
    uint32_t                    slack = 128;    // extra cushion for jitter, in session-rate frames
    // How long a change of a strip takes to come into effect, in seconds;
    // see Mixer. Short enough to feel immediate, long enough not to click.
    double                      rampSeconds = 0.010;
};

struct SourceStats {
    uint64_t capturedFrames = 0;    // accepted from the capture thread
    uint64_t droppedFrames = 0;     // rejected because the FIFO was full
    uint64_t mixedFrames = 0;       // mix frames this source took part in
    uint64_t silentFrames = 0;      // mix frames it sat out while building its cushion
    uint64_t underruns = 0;         // times its FIFO ran dry
    uint64_t trims = 0;             // times too much was waiting and the oldest frames were dropped
    uint64_t trimmedFrames = 0;
    uint32_t fill = 0;              // device frames waiting in the FIFO right now
    bool     primed = false;        // audio is flowing
    // Resampled sources only; zero for a master-clock source.
    double   correctionPPM = 0.0;   // what the controller applies right now
    double   driftPPM = 0.0;        // the device's rate against the master, as learned so far
    double   errorFrames = 0.0;     // device frames waiting beyond the intended amount, last block
};

class EngineCore {
public:
    static constexpr uint32_t kMaxBlock = 4096;     // the HAL's largest IO buffer

    // Throws std::invalid_argument for a bad configuration.
    explicit EngineCore(const EngineConfig& config);
    ~EngineCore();

    uint32_t sources() const noexcept { return mixer_.sources(); }
    uint32_t channels(uint32_t source) const noexcept { return mixer_.channels(source); }
    double   sessionRate() const noexcept { return sessionRate_; }
    bool     resampled(uint32_t source) const noexcept;

    // The source's capture thread, realtime. `frames` interleaved frames of
    // channels(source). `nowNanos` is the current time on any steady clock
    // that render() uses too.
    void capture(uint32_t source, const float* interleaved, uint32_t frames, uint64_t nowNanos) noexcept;

    // Master thread, realtime. Fills `frames` interleaved stereo frames.
    void render(float* stereoOut, uint32_t frames, uint64_t nowNanos) noexcept;

    // Changing strips while audio runs; see Mixer. One control thread at a
    // time, never an audio thread. Slots are numbered as the config's strips
    // were, from 0, up to Mixer::kMaxStrips. Throw std::invalid_argument.
    void setStrip(uint32_t slot, const Strip& strip) { mixer_.setStrip(slot, strip); }
    void clearStrip(uint32_t slot) { mixer_.clearStrip(slot); }
    uint32_t rampFrames() const noexcept { return mixer_.rampFrames(); }

    // Any thread.
    SourceStats stats(uint32_t source) const noexcept;
    // Highest absolute sample since the previous call; 0-based channel.
    float takeInputPeak(uint32_t source, uint32_t channel) noexcept;
    // Same for the mix: 0 = left, 1 = right.
    float takeMixPeak(uint32_t side) noexcept;
    // Largest distance from the intended cushion since the previous call, in
    // device frames. Stays near zero while the controller is in control.
    float takeErrorPeak(uint32_t source) noexcept;

    // How much of a source the engine keeps waiting before a master block of
    // `renderFrames`, in device frames: what that block consumes, one capture
    // block and the slack. For a resampled source this is counted up to the
    // moment of the block, including what the device has recorded but not yet
    // delivered; add resamplerDelay() for the distance to the output.
    uint32_t targetFill(uint32_t source, uint32_t renderFrames) const noexcept;
    // Beyond this the excess is dropped at once instead of being worked off.
    uint32_t highFill(uint32_t source, uint32_t renderFrames) const noexcept;
    // Device frames the resampler looks ahead; 0 for a master-clock source.
    uint32_t resamplerDelay(uint32_t source) const noexcept;
    // The whole way through the engine for this source, in milliseconds, as
    // intended: from a sound reaching the device's buffer to the mix block
    // that contains it.
    double targetLatencyMs(uint32_t source, uint32_t renderFrames) const noexcept;

private:
    struct Source;

    static void raisePeak(std::atomic<float>& peak, float value) noexcept;
    void renderBlock(float* stereoOut, uint32_t frames, uint64_t nowNanos) noexcept;
    // Returns `frames` frames of the source at the session rate, or null.
    const float* pull(Source& source, uint32_t frames, uint64_t nowNanos) noexcept;
    const float* pullDirect(Source& source, uint32_t frames) noexcept;
    const float* pullResampled(Source& source, uint32_t frames, uint64_t nowNanos) noexcept;

    const double                            sessionRate_;
    Mixer                                   mixer_;
    std::vector<std::unique_ptr<Source>>    sources_;
    std::vector<const float*>               inputs_;        // master thread only
    std::atomic<float>                      mixPeaks_[2];
};

}   // namespace am
