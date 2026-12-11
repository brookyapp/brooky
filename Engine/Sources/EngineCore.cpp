#include "EngineCore.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace am {

namespace {

constexpr auto kRelaxed = std::memory_order_relaxed;

std::vector<uint32_t> channelCounts(const EngineConfig& config)
{
    std::vector<uint32_t> counts;
    for (const SourceConfig& source : config.sources) { counts.push_back(source.channels); }
    return counts;
}

uint32_t rampFramesFor(const EngineConfig& config)
{
    if (!(config.rampSeconds >= 0.0 && config.rampSeconds <= 1.0)) {
        throw std::invalid_argument("a strip's ramp has to be 0 to 1 s long");
    }
    return static_cast<uint32_t>(std::lround(config.rampSeconds * config.sessionRate));
}

}   // namespace

// One input device.
struct EngineCore::Source {
    Source(const SourceConfig& config, double sessionRate, uint32_t slackFrames);

    const uint32_t  channels;
    const double    rate;               // nominal, frames per second
    const double    ratio;              // nominal device frames per session frame
    const bool      direct;             // on the master clock: no resampler
    const bool      inStep;             // direct, and delivered block for block: no cushion
    const uint32_t  slack;              // in device frames
    FrameFifo       fifo;
    std::unique_ptr<Resampler> resampler;       // null when direct
    std::unique_ptr<float[]>   block;           // kMaxBlock session-rate frames for the mixer
    std::atomic<uint32_t>      captureBlock;    // largest capture block seen so far

    // Capture thread → master thread: how many frames have been written in
    // total, and when the last of them arrived. Published as a pair under a
    // sequence number that is odd while the pair is being replaced.
    uint64_t                written = 0;        // capture thread only
    std::atomic<uint32_t>   stampSequence{0};
    std::atomic<uint64_t>   stampFrames{0};
    std::atomic<uint64_t>   stampNanos{0};

    // Master thread only.
    DriftController controller;
    uint64_t        taken = 0;          // frames removed from the FIFO so far
    uint64_t        lastFrames = 0;     // the last pair read from the capture thread
    uint64_t        lastNanos = 0;
    bool            haveStamp = false;
    bool            primed = false;

    // Meters and counters, read from any thread.
    std::unique_ptr<std::atomic<float>[]> peaks;
    std::atomic<float>    errorPeak{0.0f};
    std::atomic<uint64_t> capturedFrames{0}, droppedFrames{0}, mixedFrames{0}, silentFrames{0};
    std::atomic<uint64_t> underruns{0}, trims{0}, trimmedFrames{0};
    std::atomic<bool>     primedFlag{false};
    std::atomic<double>   correction{0.0}, drift{0.0}, error{0.0};

    uint32_t need(uint32_t renderFrames) const noexcept
    {
        return direct ? renderFrames : static_cast<uint32_t>(std::ceil(renderFrames * ratio));
    }
    uint32_t target(uint32_t renderFrames) const noexcept
    {
        if (inStep) { return renderFrames; }
        return need(renderFrames) + captureBlock.load(kRelaxed) + slack;
    }
    uint32_t high(uint32_t renderFrames) const noexcept
    {
        if (inStep) { return renderFrames; }
        return target(renderFrames) + std::max(need(renderFrames), captureBlock.load(kRelaxed)) + slack;
    }
    uint32_t delay() const noexcept { return resampler ? resampler->taps() / 2 : 0; }

    void silent(uint32_t frames) noexcept { silentFrames.fetch_add(frames, kRelaxed); }
    void setPrimed(bool value) noexcept { primed = value; primedFlag.store(value, kRelaxed); }
    bool readStamp() noexcept;
};

namespace {

uint32_t checkedSlack(uint32_t slack)
{
    if (slack > EngineCore::kMaxBlock) { throw std::invalid_argument("slack is limited to 4096 frames"); }
    return slack;
}

double checkedRatio(const SourceConfig& config, double sessionRate)
{
    if (config.channels == 0) { throw std::invalid_argument("an input has no channels"); }
    if (!(sessionRate >= 8000.0 && sessionRate <= 384000.0)) { throw std::invalid_argument("unsupported session rate"); }
    if (!(config.sampleRate > 0.0)) { throw std::invalid_argument("an input has no sample rate"); }
    const double ratio = config.sampleRate / sessionRate;
    if (config.onMasterClock && ratio != 1.0) {
        throw std::invalid_argument("a master-clock source has to run at the session rate");
    }
    if (config.inStep && !config.onMasterClock) {
        throw std::invalid_argument("only a master-clock source can be in step");
    }
    if (!(ratio >= 0.125 && ratio <= 8.0)) {
        throw std::invalid_argument("an input's rate has to be within 1/8 to 8 times the session rate");
    }
    return ratio;
}

// Room for twice the high mark at the largest blocks on both sides.
uint32_t fifoFrames(double ratio, uint32_t slack)
{
    const uint32_t need = static_cast<uint32_t>(std::ceil(EngineCore::kMaxBlock * ratio * (1.0 + Resampler::kMaxDeviation)));
    return 2 * (2 * need + 2 * EngineCore::kMaxBlock + 2 * slack + 8 * Resampler::kHalfWidth);
}

}   // namespace

EngineCore::Source::Source(const SourceConfig& config, double sessionRate, uint32_t slackFrames)
    : channels(config.channels),
      rate(config.sampleRate),
      ratio(checkedRatio(config, sessionRate)),
      direct(config.onMasterClock),
      inStep(config.inStep),
      slack(static_cast<uint32_t>(std::ceil(checkedSlack(slackFrames) * ratio))),
      fifo(config.channels, fifoFrames(ratio, slack)),
      resampler(direct ? nullptr : new Resampler(config.channels, ratio, kMaxBlock)),
      block(new float[static_cast<size_t>(kMaxBlock) * config.channels]()),
      captureBlock(std::clamp<uint32_t>(config.captureBlock, 1, kMaxBlock)),
      peaks(new std::atomic<float>[config.channels])
{
    for (uint32_t c = 0; c < config.channels; ++c) { peaks[c].store(0.0f, kRelaxed); }
}

// Takes the newest (frames, time) pair from the capture thread, if one can be
// read cleanly. Never waits: on a collision the previous pair stays in use,
// which is just as valid, only a little older.
bool EngineCore::Source::readStamp() noexcept
{
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t before = stampSequence.load();
        if (before == 0) { break; }                 // nothing captured yet
        if (before & 1u) { continue; }
        const uint64_t frames = stampFrames.load();
        const uint64_t nanos = stampNanos.load();
        if (stampSequence.load() != before) { continue; }
        lastFrames = frames;
        lastNanos = nanos;
        haveStamp = true;
        break;
    }
    return haveStamp;
}

EngineCore::EngineCore(const EngineConfig& config)
    : sessionRate_(config.sessionRate), mixer_(channelCounts(config), config.strips, rampFramesFor(config))
{
    for (const SourceConfig& source : config.sources) {
        sources_.push_back(std::make_unique<Source>(source, config.sessionRate, config.slack));
    }
    inputs_.assign(sources_.size(), nullptr);
    mixPeaks_[0].store(0.0f, kRelaxed);
    mixPeaks_[1].store(0.0f, kRelaxed);
}

EngineCore::~EngineCore() = default;

bool EngineCore::resampled(uint32_t source) const noexcept
{
    return source < sources_.size() && !sources_[source]->direct;
}

uint32_t EngineCore::targetFill(uint32_t source, uint32_t renderFrames) const noexcept
{
    return source < sources_.size() ? sources_[source]->target(renderFrames) : 0;
}

uint32_t EngineCore::highFill(uint32_t source, uint32_t renderFrames) const noexcept
{
    return source < sources_.size() ? sources_[source]->high(renderFrames) : 0;
}

uint32_t EngineCore::resamplerDelay(uint32_t source) const noexcept
{
    return source < sources_.size() ? sources_[source]->delay() : 0;
}

double EngineCore::targetLatencyMs(uint32_t source, uint32_t renderFrames) const noexcept
{
    if (source >= sources_.size()) { return 0.0; }
    const Source& s = *sources_[source];
    if (s.inStep) { return 0.0; }
    return (s.target(renderFrames) + s.delay()) / s.rate * 1000.0;
}

// One writer per peak; a reset racing with a raise can lose one block's peak,
// which a meter does not notice.
void EngineCore::raisePeak(std::atomic<float>& peak, float value) noexcept
{
    if (value > peak.load(kRelaxed)) { peak.store(value, kRelaxed); }
}

void EngineCore::capture(uint32_t source, const float* interleaved, uint32_t frames, uint64_t nowNanos) noexcept
{
    if (source >= sources_.size()) { return; }
    Source& s = *sources_[source];

    for (uint32_t c = 0; c < s.channels; ++c) {
        float peak = 0.0f;
        for (uint32_t i = 0; i < frames; ++i) {
            peak = std::max(peak, std::fabs(interleaved[static_cast<size_t>(i) * s.channels + c]));
        }
        raisePeak(s.peaks[c], peak);
    }

    if (frames > s.captureBlock.load(kRelaxed)) { s.captureBlock.store(std::min(frames, kMaxBlock), kRelaxed); }
    const uint32_t stored = s.fifo.write(interleaved, frames);
    s.capturedFrames.fetch_add(stored, kRelaxed);
    if (stored < frames) { s.droppedFrames.fetch_add(frames - stored, kRelaxed); }

    if (!s.direct) {
        s.written += stored;
        const uint32_t sequence = s.stampSequence.load(kRelaxed);
        s.stampSequence.store(sequence + 1);
        s.stampFrames.store(s.written);
        s.stampNanos.store(nowNanos);
        s.stampSequence.store(sequence + 2);
    }
}

void EngineCore::render(float* stereoOut, uint32_t frames, uint64_t nowNanos) noexcept
{
    for (uint32_t done = 0; done < frames;) {
        const uint32_t chunk = std::min(frames - done, kMaxBlock);
        renderBlock(stereoOut + static_cast<size_t>(done) * 2, chunk, nowNanos);
        done += chunk;
    }
}

void EngineCore::renderBlock(float* stereoOut, uint32_t frames, uint64_t nowNanos) noexcept
{
    for (size_t i = 0; i < sources_.size(); ++i) { inputs_[i] = pull(*sources_[i], frames, nowNanos); }
    mixer_.process(inputs_.data(), stereoOut, frames);

    float peaks[2] = { 0.0f, 0.0f };
    for (uint32_t i = 0; i < frames; ++i) {
        peaks[0] = std::max(peaks[0], std::fabs(stereoOut[2 * i]));
        peaks[1] = std::max(peaks[1], std::fabs(stereoOut[2 * i + 1]));
    }
    raisePeak(mixPeaks_[0], peaks[0]);
    raisePeak(mixPeaks_[1], peaks[1]);
}

const float* EngineCore::pull(Source& s, uint32_t frames, uint64_t nowNanos) noexcept
{
    const float* block = s.direct ? pullDirect(s, frames) : pullResampled(s, frames, nowNanos);
    if (block != nullptr) { s.mixedFrames.fetch_add(frames, kRelaxed); } else { s.silent(frames); }
    return block;
}

// A source on the master clock: frames go through as they are. The cushion
// only has to cover the two sides running in different block sizes.
const float* EngineCore::pullDirect(Source& s, uint32_t frames) noexcept
{
    const uint32_t target = s.target(frames);
    const uint32_t available = s.fifo.available();

    if (!s.primed) {
        if (available < target) { return nullptr; }
        // Start from exactly the target so the latency is the same every time.
        s.fifo.discard(available - target);
        s.setPrimed(true);
    } else if (available < frames) {
        // Ran dry. Go silent and rebuild the whole cushion: resuming with a
        // nearly empty FIFO would only underrun again a moment later.
        s.underruns.fetch_add(1, kRelaxed);
        s.setPrimed(false);
        return nullptr;
    } else if (available > s.high(frames)) {
        s.trims.fetch_add(1, kRelaxed);
        s.trimmedFrames.fetch_add(available - target, kRelaxed);
        s.fifo.discard(available - target);
    }
    s.fifo.read(s.block.get(), frames);
    return s.block.get();
}

// A device on its own clock.
//
// What the controller holds constant is the distance from the device's
// "now" to the read position, in device frames:
//
//   distance = frames written − frames taken        (waiting in the FIFO)
//            + what the device has recorded since its last callback
//            + what the resampler holds ahead of its read position
//
// The second term turns the staircase of whole capture blocks into a smooth
// line, so the controller is not kicked every time a block lands.
const float* EngineCore::pullResampled(Source& s, uint32_t frames, uint64_t nowNanos) noexcept
{
    if (!s.readStamp()) { return nullptr; }

    const double block = s.captureBlock.load(kRelaxed);
    const double sinceCapture = (static_cast<double>(nowNanos) - static_cast<double>(s.lastNanos)) * 1e-9 * s.rate;
    // If callbacks stop coming, do not pretend the device is still delivering.
    const double pending = std::clamp(sinceCapture, -block, 2.0 * block);
    const auto distance = [&] {
        return static_cast<double>(static_cast<int64_t>(s.lastFrames - s.taken)) + pending + 1.0 + s.resampler->ahead();
    };

    const uint32_t target = s.target(frames);
    const double wanted = static_cast<double>(target + s.delay());
    const uint32_t available = s.fifo.available();
    double now = distance();

    if (!s.primed) {
        if (now < wanted) { return nullptr; }
        // Start from exactly the intended distance, whatever has piled up.
        const uint32_t excess = static_cast<uint32_t>(now - wanted);
        if (available < excess || available - excess < s.need(frames) + s.delay() + 2) { return nullptr; }
        s.fifo.discard(excess);
        s.taken += excess;
        s.controller.restart();
        s.setPrimed(true);
        now = distance();
    } else if (now > static_cast<double>(s.high(frames) + s.delay())) {
        // Far too much is waiting, e.g. after the master thread was held up.
        // Working that off through the ratio would take long; skip it instead.
        const uint32_t excess = std::min(available, static_cast<uint32_t>(now - wanted));
        s.fifo.discard(excess);
        s.taken += excess;
        s.trims.fetch_add(1, kRelaxed);
        s.trimmedFrames.fetch_add(excess, kRelaxed);
        s.controller.restart();
        now = distance();
    }

    const double error = now - wanted;
    const double correction = s.controller.update(error / s.rate, frames / sessionRate_);
    const double ratio = s.ratio * (1.0 + correction);
    s.error.store(error, kRelaxed);
    s.correction.store(correction, kRelaxed);
    s.drift.store(s.controller.drift(), kRelaxed);
    raisePeak(s.errorPeak, static_cast<float>(std::fabs(error)));

    const uint32_t needed = s.resampler->needed(frames, ratio);
    if (s.fifo.available() < needed) {
        // Ran dry: the device stopped delivering. Go silent and start over
        // once the cushion is back. The drift learned so far is kept.
        s.underruns.fetch_add(1, kRelaxed);
        s.setPrimed(false);
        s.resampler->reset();
        return nullptr;
    }
    s.fifo.read(s.resampler->input(), needed);
    s.taken += needed;
    s.resampler->process(s.block.get(), frames, ratio);
    return s.block.get();
}

SourceStats EngineCore::stats(uint32_t source) const noexcept
{
    SourceStats out;
    if (source >= sources_.size()) { return out; }
    const Source& s = *sources_[source];
    out.capturedFrames = s.capturedFrames.load(kRelaxed);
    out.droppedFrames = s.droppedFrames.load(kRelaxed);
    out.mixedFrames = s.mixedFrames.load(kRelaxed);
    out.silentFrames = s.silentFrames.load(kRelaxed);
    out.underruns = s.underruns.load(kRelaxed);
    out.trims = s.trims.load(kRelaxed);
    out.trimmedFrames = s.trimmedFrames.load(kRelaxed);
    out.fill = s.fifo.available();
    out.primed = s.primedFlag.load(kRelaxed);
    out.correctionPPM = s.correction.load(kRelaxed) * 1e6;
    out.driftPPM = s.drift.load(kRelaxed) * 1e6;
    out.errorFrames = s.error.load(kRelaxed);
    return out;
}

float EngineCore::takeInputPeak(uint32_t source, uint32_t channel) noexcept
{
    if (source >= sources_.size() || channel >= sources_[source]->channels) { return 0.0f; }
    return sources_[source]->peaks[channel].exchange(0.0f, kRelaxed);
}

float EngineCore::takeMixPeak(uint32_t side) noexcept
{
    return side < 2 ? mixPeaks_[side].exchange(0.0f, kRelaxed) : 0.0f;
}

float EngineCore::takeErrorPeak(uint32_t source) noexcept
{
    return source < sources_.size() ? sources_[source]->errorPeak.exchange(0.0f, kRelaxed) : 0.0f;
}

}   // namespace am
