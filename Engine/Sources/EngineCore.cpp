#include "EngineCore.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace am {

namespace {

constexpr auto kRelaxed = std::memory_order_relaxed;

uint32_t checkedSlack(uint32_t slack)
{
    if (slack > EngineCore::kMaxBlock) { throw std::invalid_argument("slack is limited to 4096 frames"); }
    return slack;
}

// Room for the highest fill mark at the largest block sizes, twice over.
uint32_t fifoFrames(uint32_t slack)
{
    return 2 * (3 * EngineCore::kMaxBlock + 2 * slack);
}

}   // namespace

EngineCore::EngineCore(const EngineConfig& config)
    : mixer_(config.inputChannels, config.strips),
      fifo_(config.inputChannels, fifoFrames(checkedSlack(config.slack))),
      slack_(config.slack),
      captureBlock_(std::clamp<uint32_t>(config.captureBlock, 1, kMaxBlock)),
      scratch_(new float[static_cast<size_t>(kMaxBlock) * config.inputChannels]()),
      inputPeaks_(new std::atomic<float>[config.inputChannels])
{
    for (uint32_t c = 0; c < config.inputChannels; ++c) { inputPeaks_[c].store(0.0f, kRelaxed); }
    sendPeaks_[0].store(0.0f, kRelaxed);
    sendPeaks_[1].store(0.0f, kRelaxed);
}

uint32_t EngineCore::targetFill(uint32_t renderFrames) const noexcept
{
    return renderFrames + captureBlock_.load(kRelaxed) + slack_;
}

uint32_t EngineCore::highFill(uint32_t renderFrames) const noexcept
{
    return targetFill(renderFrames) + std::max(renderFrames, captureBlock_.load(kRelaxed)) + slack_;
}

// One writer per peak; a reset racing with a raise can lose one block's peak,
// which a meter does not notice.
void EngineCore::raisePeak(std::atomic<float>& peak, float value) noexcept
{
    if (value > peak.load(kRelaxed)) { peak.store(value, kRelaxed); }
}

void EngineCore::capture(const float* interleaved, uint32_t frames) noexcept
{
    const uint32_t channels = mixer_.inputChannels();
    for (uint32_t c = 0; c < channels; ++c) {
        float peak = 0.0f;
        for (uint32_t i = 0; i < frames; ++i) {
            peak = std::max(peak, std::fabs(interleaved[static_cast<size_t>(i) * channels + c]));
        }
        raisePeak(inputPeaks_[c], peak);
    }

    if (frames > captureBlock_.load(kRelaxed)) {
        captureBlock_.store(std::min(frames, kMaxBlock), kRelaxed);
    }
    const uint32_t stored = fifo_.write(interleaved, frames);
    capturedFrames_.fetch_add(stored, kRelaxed);
    if (stored < frames) { droppedFrames_.fetch_add(frames - stored, kRelaxed); }
}

void EngineCore::render(float* stereoOut, uint32_t frames) noexcept
{
    const auto silence = [&] {
        std::memset(stereoOut, 0, static_cast<size_t>(frames) * 2 * sizeof(float));
        silentFrames_.fetch_add(frames, kRelaxed);
    };

    const uint32_t target = targetFill(frames);
    uint32_t available = fifo_.available();

    if (!primed_) {
        if (available < target) { silence(); return; }
        // Start from exactly the target so the latency is the same every time.
        fifo_.discard(available - target);
        primed_ = true;
        primedFlag_.store(true, kRelaxed);
    } else if (available < frames) {
        // Ran dry. Go silent and rebuild the whole cushion: resuming with a
        // nearly empty FIFO would only underrun again a moment later.
        underruns_.fetch_add(1, kRelaxed);
        primed_ = false;
        primedFlag_.store(false, kRelaxed);
        silence();
        return;
    } else if (available > highFill(frames)) {
        trims_.fetch_add(1, kRelaxed);
        trimmedFrames_.fetch_add(available - target, kRelaxed);
        fifo_.discard(available - target);
    }

    float peaks[2] = { 0.0f, 0.0f };
    for (uint32_t done = 0; done < frames;) {
        const uint32_t chunk = std::min(frames - done, kMaxBlock);
        fifo_.read(scratch_.get(), chunk);
        float* out = stereoOut + static_cast<size_t>(done) * 2;
        mixer_.process(scratch_.get(), out, chunk);
        for (uint32_t i = 0; i < chunk; ++i) {
            peaks[0] = std::max(peaks[0], std::fabs(out[2 * i]));
            peaks[1] = std::max(peaks[1], std::fabs(out[2 * i + 1]));
        }
        done += chunk;
    }
    raisePeak(sendPeaks_[0], peaks[0]);
    raisePeak(sendPeaks_[1], peaks[1]);
    mixedFrames_.fetch_add(frames, kRelaxed);
}

EngineStats EngineCore::stats() const noexcept
{
    EngineStats s;
    s.capturedFrames = capturedFrames_.load(kRelaxed);
    s.droppedFrames = droppedFrames_.load(kRelaxed);
    s.mixedFrames = mixedFrames_.load(kRelaxed);
    s.silentFrames = silentFrames_.load(kRelaxed);
    s.underruns = underruns_.load(kRelaxed);
    s.trims = trims_.load(kRelaxed);
    s.trimmedFrames = trimmedFrames_.load(kRelaxed);
    s.fill = fifo_.available();
    s.primed = primedFlag_.load(kRelaxed);
    return s;
}

float EngineCore::takeInputPeak(uint32_t channel) noexcept
{
    return channel < mixer_.inputChannels() ? inputPeaks_[channel].exchange(0.0f, kRelaxed) : 0.0f;
}

float EngineCore::takeSendPeak(uint32_t side) noexcept
{
    return side < 2 ? sendPeaks_[side].exchange(0.0f, kRelaxed) : 0.0f;
}

}   // namespace am
