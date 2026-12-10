#include "Session.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <time.h>

#include "Identity.h"
#include "TestSignal.h"

namespace am {

namespace {

std::string rateText(double rate)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.0f Hz", rate);
    return text;
}

// A steady clock that is safe to read on an IO thread.
uint64_t nowNanos() noexcept { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

}   // namespace

struct Session::Input {
    Session*                    session = nullptr;
    uint32_t                    index = 0;
    InputConfig::Kind           kind = InputConfig::Kind::Device;
    DeviceInfo                  info;
    uint32_t                    channels = 0;
    uint32_t                    bufferFrames = 0;
    AudioDeviceIOProcID         procID = nullptr;
    bool                        started = false;
    std::unique_ptr<float[]>    scratch;            // this input's capture thread only
    std::atomic<double>         rateScalar{0.0};
    // Synthetic sources; touched on the sink's IO thread only.
    uint64_t                    frame = 0;          // next frame to generate
    double                      carry = 0.0;        // fraction of a frame owed to the next block
};

Session::Session(const SessionConfig& config)
{
    const std::optional<DeviceInfo> sink = deviceForUID(AM_SINK_UID);
    if (!sink) {
        throw std::runtime_error("the Audio Mixer driver is not installed (no \"" AM_SINK_NAME "\"); run `make install-driver`");
    }
    sink_ = *sink;
    driverVersion_ = firmwareVersion(sink_.id);
    if (sink_.outputChannels != 2 || !streamsAreFloat32(sink_.id, kAudioObjectPropertyScopeOutput)) {
        throw std::runtime_error("\"" AM_SINK_NAME "\" does not look like this project's driver");
    }
    if (config.inputs.empty()) { throw std::runtime_error("there is nothing to mix: no input was given"); }

    // The IO buffer size is per process: this does not change what other apps
    // get from the same devices.
    sinkBuffer_ = setBufferFrameSize(sink_.id, config.bufferFrames);
    if (sinkBuffer_ == 0) { throw std::runtime_error("cannot read the IO buffer size of \"" AM_SINK_NAME "\""); }

    EngineConfig engine;
    engine.sessionRate = sink_.sampleRate;
    engine.slack = config.slack;

    for (const InputConfig& wanted : config.inputs) {
        auto input = std::make_unique<Input>();
        input->session = this;
        input->index = static_cast<uint32_t>(inputs_.size());
        input->kind = wanted.kind;

        SourceConfig source;
        switch (wanted.kind) {
            case InputConfig::Kind::TestCoded:
                if (wanted.testChannels < 1 || wanted.testChannels > AM_TEST_MAX_CHANNELS) {
                    throw std::runtime_error("the test source has 1 to " + std::to_string(AM_TEST_MAX_CHANNELS) + " channels");
                }
                input->info.name = "test source";
                input->info.inputChannels = wanted.testChannels;
                input->info.sampleRate = sink_.sampleRate;
                input->bufferFrames = sinkBuffer_;
                source.onMasterClock = true;
                break;

            case InputConfig::Kind::TestTone:
                if (!(wanted.testRate >= 8000.0 && wanted.testRate <= 192000.0)) {
                    throw std::runtime_error("the test tone's rate has to be 8000 to 192000 Hz");
                }
                input->info.name = "test tone";
                input->info.inputChannels = 2;
                input->info.sampleRate = wanted.testRate;
                input->bufferFrames = static_cast<uint32_t>(std::ceil(sinkBuffer_ * wanted.testRate / sink_.sampleRate));
                break;

            case InputConfig::Kind::Device: {
                input->info = findInputDevice(wanted.device);
                const DeviceInfo& info = input->info;
                if (info.uid == AM_OUT_UID) {
                    throw std::runtime_error("\"" AM_OUT_NAME "\" is the mixer's own output; feeding it back in would loop");
                }
                for (const auto& other : inputs_) {
                    if (other->kind == InputConfig::Kind::Device && other->info.uid == info.uid) {
                        throw std::runtime_error("\"" + info.name + "\" is given twice; list each device once and add strips to it");
                    }
                }
                if (!streamsAreFloat32(info.id, kAudioObjectPropertyScopeInput)) {
                    throw std::runtime_error("\"" + info.name + "\" does not deliver 32-bit float samples");
                }
                const double ratio = info.sampleRate / sink_.sampleRate;
                if (!(ratio >= 0.125 && ratio <= 8.0)) {
                    throw std::runtime_error("\"" + info.name + "\" runs at " + rateText(info.sampleRate) +
                                             ", too far from the mix's " + rateText(sink_.sampleRate));
                }
                // The same duration as the sink's buffer, at this device's rate.
                const uint32_t asked = static_cast<uint32_t>(std::lround(config.bufferFrames * ratio));
                input->bufferFrames = setBufferFrameSize(info.id, std::max<uint32_t>(asked, 1));
                if (input->bufferFrames == 0) {
                    throw std::runtime_error("cannot read the IO buffer size of \"" + info.name + "\"");
                }
                break;
            }
        }
        input->channels = input->info.inputChannels;
        input->scratch.reset(new float[static_cast<size_t>(EngineCore::kMaxBlock) * input->channels]());

        source.channels = input->channels;
        source.sampleRate = input->info.sampleRate;
        source.captureBlock = input->bufferFrames;
        engine.sources.push_back(source);

        std::vector<Strip> strips = wanted.strips;
        if (strips.empty()) {
            Strip strip;
            if (input->channels >= 2) {
                strip.kind = Strip::Kind::Stereo;
                strip.left = 0;
                strip.right = 1;
            }
            strips.push_back(strip);
        }
        for (Strip& strip : strips) {
            const uint32_t highest = std::max(strip.left, strip.kind == Strip::Kind::Stereo ? strip.right : strip.left);
            if (highest >= input->channels) {
                throw std::runtime_error("a strip uses channel " + std::to_string(highest + 1) + ", but \"" +
                                         input->info.name + "\" has only " + std::to_string(input->channels));
            }
            strip.source = input->index;
            strips_.push_back(strip);
        }
        inputs_.push_back(std::move(input));
    }

    engine.strips = strips_;
    try {
        core_ = std::make_unique<EngineCore>(engine);
    } catch (const std::invalid_argument& error) {
        throw std::runtime_error(error.what());
    }

    if (AudioDeviceCreateIOProcID(sink_.id, sinkProc, this, &sinkProcID_) != noErr) {
        throw std::runtime_error("cannot attach to \"" AM_SINK_NAME "\"");
    }
    for (const auto& input : inputs_) {
        if (input->kind != InputConfig::Kind::Device) { continue; }
        if (AudioDeviceCreateIOProcID(input->info.id, captureProc, input.get(), &input->procID) != noErr) {
            teardown();
            throw std::runtime_error("cannot attach to \"" + input->info.name + "\"");
        }
    }
}

Session::~Session() { teardown(); }

void Session::teardown() noexcept
{
    stop();
    for (const auto& input : inputs_) {
        if (input->procID != nullptr) { AudioDeviceDestroyIOProcID(input->info.id, input->procID); input->procID = nullptr; }
    }
    if (sinkProcID_ != nullptr) { AudioDeviceDestroyIOProcID(sink_.id, sinkProcID_); sinkProcID_ = nullptr; }
}

const DeviceInfo& Session::input(uint32_t index) const noexcept { return inputs_[index]->info; }

uint32_t Session::inputBufferFrames(uint32_t index) const noexcept { return inputs_[index]->bufferFrames; }

void Session::start()
{
    if (running_) { return; }
    // The master first: it plays silence until the capture side has built
    // the cushion.
    if (AudioDeviceStart(sink_.id, sinkProcID_) != noErr) {
        throw std::runtime_error("cannot start \"" AM_SINK_NAME "\"");
    }
    running_ = true;
    for (const auto& input : inputs_) {
        if (input->procID == nullptr) { continue; }
        if (AudioDeviceStart(input->info.id, input->procID) != noErr) {
            stop();
            throw std::runtime_error("cannot start \"" + input->info.name + "\"");
        }
        input->started = true;
    }
}

void Session::stop() noexcept
{
    if (!running_) { return; }
    // The master first: if capture stopped first, the mix would play out the
    // cushion and count an underrun that is only an artefact of shutting down.
    AudioDeviceStop(sink_.id, sinkProcID_);
    for (const auto& input : inputs_) {
        if (input->started) { AudioDeviceStop(input->info.id, input->procID); input->started = false; }
    }
    running_ = false;
}

std::string Session::problem() const
{
    if (!isAlive(sink_.id)) { return "\"" AM_SINK_NAME "\" went away (the audio server restarted, or the driver was removed)"; }
    for (const auto& input : inputs_) {
        if (input->kind != InputConfig::Kind::Device) { continue; }
        const DeviceInfo& info = input->info;
        if (!isAlive(info.id)) { return "\"" + info.name + "\" went away (unplugged, or the audio server restarted)"; }
        const double rate = nominalSampleRate(info.id);
        if (rate != info.sampleRate) {
            return "\"" + info.name + "\" changed its sample rate from " + rateText(info.sampleRate) + " to " + rateText(rate);
        }
    }
    return {};
}

double Session::halDriftPPM(uint32_t index) const noexcept
{
    // A rate scalar is host ticks per frame, actual over nominal: a device
    // that runs fast has a scalar below 1.
    const double input = inputs_[index]->rateScalar.load(std::memory_order_relaxed);
    const double sink = sinkRateScalar_.load(std::memory_order_relaxed);
    if (input <= 0.0 || sink <= 0.0) { return 0.0; }
    return (sink / input - 1.0) * 1e6;
}

// Realtime: an input device's IO thread.
OSStatus Session::captureProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* inInputData,
                              const AudioTimeStamp* inInputTime, AudioBufferList* outOutputData, const AudioTimeStamp*,
                              void* inContext)
{
    auto* input = static_cast<Input*>(inContext);
    EngineCore& core = *input->session->core_;

    // An interface such as the HX Stomp has outputs too, and this callback is
    // handed their buffers. We only capture, so play explicit silence there.
    if (outOutputData != nullptr) {
        for (UInt32 b = 0; b < outOutputData->mNumberBuffers; ++b) {
            AudioBuffer& buffer = outOutputData->mBuffers[b];
            if (buffer.mData != nullptr) { std::memset(buffer.mData, 0, buffer.mDataByteSize); }
        }
    }

    if (inInputData == nullptr || inInputData->mNumberBuffers == 0) { return noErr; }
    if (inInputTime != nullptr && (inInputTime->mFlags & kAudioTimeStampRateScalarValid)) {
        input->rateScalar.store(inInputTime->mRateScalar, std::memory_order_relaxed);
    }

    const uint32_t channels = input->channels;
    const AudioBuffer& first = inInputData->mBuffers[0];
    if (first.mData == nullptr || first.mNumberChannels == 0) { return noErr; }
    const uint32_t frames = first.mDataByteSize / (first.mNumberChannels * static_cast<uint32_t>(sizeof(float)));
    const uint64_t now = nowNanos();

    // The usual case: one stream that already holds every channel interleaved.
    if (inInputData->mNumberBuffers == 1 && first.mNumberChannels == channels) {
        core.capture(input->index, static_cast<const float*>(first.mData), frames, now);
        return noErr;
    }

    // Several streams: interleave them side by side, in stream order.
    for (uint32_t done = 0; done < frames;) {
        const uint32_t chunk = std::min(frames - done, EngineCore::kMaxBlock);
        uint32_t channel = 0;
        for (UInt32 b = 0; b < inInputData->mNumberBuffers && channel < channels; ++b) {
            const AudioBuffer& buffer = inInputData->mBuffers[b];
            const uint32_t width = buffer.mNumberChannels;
            const uint32_t held = width ? buffer.mDataByteSize / (width * static_cast<uint32_t>(sizeof(float))) : 0;
            const auto* source = static_cast<const float*>(buffer.mData);
            for (uint32_t c = 0; c < width && channel < channels; ++c, ++channel) {
                for (uint32_t i = 0; i < chunk; ++i) {
                    const bool present = source != nullptr && done + i < held;
                    input->scratch[static_cast<size_t>(i) * channels + channel] =
                        present ? source[static_cast<size_t>(done + i) * width + c] : 0.0f;
                }
            }
        }
        for (; channel < channels; ++channel) {
            for (uint32_t i = 0; i < chunk; ++i) { input->scratch[static_cast<size_t>(i) * channels + channel] = 0.0f; }
        }
        core.capture(input->index, input->scratch.get(), chunk, now);
        done += chunk;
    }
    return noErr;
}

// Realtime, the sink's IO thread: what a synthetic source "records" during
// one master block of `sinkFrames`.
void Session::generate(Input& input, uint32_t sinkFrames, uint64_t now) noexcept
{
    const uint32_t channels = input.channels;
    // A tone source pretends to be a device at its own rate, so it delivers
    // a different, generally fractional, number of frames per master block.
    const double owed = input.carry + sinkFrames * input.info.sampleRate / sink_.sampleRate;
    uint32_t frames = static_cast<uint32_t>(owed);
    input.carry = owed - frames;

    while (frames > 0) {
        const uint32_t chunk = std::min(frames, EngineCore::kMaxBlock);
        float* out = input.scratch.get();
        if (input.kind == InputConfig::Kind::TestCoded) {
            for (uint32_t i = 0; i < chunk; ++i) {
                for (uint32_t c = 0; c < channels; ++c) { out[static_cast<size_t>(i) * channels + c] = AMTestSample(input.frame + i, c); }
            }
        } else {
            const double left = 2.0 * M_PI * AM_TEST_TONE_LEFT_HZ / input.info.sampleRate;
            const double right = 2.0 * M_PI * AM_TEST_TONE_RIGHT_HZ / input.info.sampleRate;
            for (uint32_t i = 0; i < chunk; ++i) {
                const double n = static_cast<double>(input.frame + i);
                out[2 * i]     = static_cast<float>(AM_TEST_TONE_AMPLITUDE * std::sin(left * n));
                out[2 * i + 1] = static_cast<float>(AM_TEST_TONE_AMPLITUDE * std::sin(right * n));
            }
        }
        core_->capture(input.index, out, chunk, now);
        input.frame += chunk;
        frames -= chunk;
    }
}

// Realtime: the sink's IO thread, the master clock.
OSStatus Session::sinkProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                           AudioBufferList* outOutputData, const AudioTimeStamp* inOutputTime, void* inContext)
{
    auto* self = static_cast<Session*>(inContext);
    if (outOutputData == nullptr || outOutputData->mNumberBuffers == 0) { return noErr; }
    if (inOutputTime != nullptr && (inOutputTime->mFlags & kAudioTimeStampRateScalarValid)) {
        self->sinkRateScalar_.store(inOutputTime->mRateScalar, std::memory_order_relaxed);
    }

    AudioBuffer& buffer = outOutputData->mBuffers[0];
    if (buffer.mData == nullptr || buffer.mNumberChannels != 2) { return noErr; }
    const uint32_t frames = buffer.mDataByteSize / (2 * static_cast<uint32_t>(sizeof(float)));
    const uint64_t now = nowNanos();

    for (const auto& input : self->inputs_) {
        if (input->kind != InputConfig::Kind::Device) { self->generate(*input, frames, now); }
    }
    self->core_->render(static_cast<float*>(buffer.mData), frames, now);
    return noErr;
}

}   // namespace am
