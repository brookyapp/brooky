#include "Session.h"

#include <algorithm>

#include <cstdio>
#include <cstring>
#include <stdexcept>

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

}   // namespace

Session::Session(const SessionConfig& config)
    : strips_(config.strips)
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

    synthetic_ = config.testChannels > 0;
    if (synthetic_) {
        if (config.testChannels > AM_TEST_MAX_CHANNELS) {
            throw std::runtime_error("the test source has at most " + std::to_string(AM_TEST_MAX_CHANNELS) + " channels");
        }
        input_.name = "test source";
        input_.inputChannels = config.testChannels;
        input_.sampleRate = sink_.sampleRate;
    } else {
        input_ = findInputDevice(config.input);
        if (input_.uid == AM_OUT_UID) {
            throw std::runtime_error("\"" AM_OUT_NAME "\" is the mixer's own output; feeding it back in would loop");
        }
        if (input_.sampleRate != sink_.sampleRate) {
            throw std::runtime_error("\"" + input_.name + "\" runs at " + rateText(input_.sampleRate) + ", the mix at " +
                                     rateText(sink_.sampleRate) + ". Mixing devices at different rates needs the resampler "
                                     "(stage 3); until then set the device to " + rateText(sink_.sampleRate) +
                                     " in Audio MIDI Setup.");
        }
        if (!streamsAreFloat32(input_.id, kAudioObjectPropertyScopeInput)) {
            throw std::runtime_error("\"" + input_.name + "\" does not deliver 32-bit float samples");
        }
    }
    channels_ = input_.inputChannels;

    if (strips_.empty()) {
        Strip strip;
        if (channels_ >= 2) {
            strip.kind = Strip::Kind::Stereo;
            strip.left = 0;
            strip.right = 1;
        }
        strips_.push_back(strip);
    }

    // The IO buffer size is per process: this does not change what other apps
    // get from the same devices.
    sinkBuffer_ = setBufferFrameSize(sink_.id, config.bufferFrames);
    inputBuffer_ = synthetic_ ? sinkBuffer_ : setBufferFrameSize(input_.id, config.bufferFrames);
    if (sinkBuffer_ == 0 || inputBuffer_ == 0) { throw std::runtime_error("cannot read the devices' IO buffer size"); }

    EngineConfig engine;
    engine.inputChannels = channels_;
    engine.strips = strips_;
    engine.captureBlock = inputBuffer_;
    engine.slack = config.slack;
    try {
        core_ = std::make_unique<EngineCore>(engine);
    } catch (const std::invalid_argument& error) {
        throw std::runtime_error(error.what());
    }
    scratch_.reset(new float[static_cast<size_t>(EngineCore::kMaxBlock) * channels_]());

    if (AudioDeviceCreateIOProcID(sink_.id, sinkProc, this, &sinkProcID_) != noErr) {
        throw std::runtime_error("cannot attach to \"" AM_SINK_NAME "\"");
    }
    if (!synthetic_ && AudioDeviceCreateIOProcID(input_.id, captureProc, this, &captureProcID_) != noErr) {
        AudioDeviceDestroyIOProcID(sink_.id, sinkProcID_);
        throw std::runtime_error("cannot attach to \"" + input_.name + "\"");
    }
}

Session::~Session()
{
    stop();
    if (captureProcID_ != nullptr) { AudioDeviceDestroyIOProcID(input_.id, captureProcID_); }
    if (sinkProcID_ != nullptr) { AudioDeviceDestroyIOProcID(sink_.id, sinkProcID_); }
}

void Session::start()
{
    if (running_) { return; }
    // The master first: it plays silence until the capture side has built
    // the cushion.
    if (AudioDeviceStart(sink_.id, sinkProcID_) != noErr) {
        throw std::runtime_error("cannot start \"" AM_SINK_NAME "\"");
    }
    if (!synthetic_ && AudioDeviceStart(input_.id, captureProcID_) != noErr) {
        AudioDeviceStop(sink_.id, sinkProcID_);
        throw std::runtime_error("cannot start \"" + input_.name + "\"");
    }
    running_ = true;
}

void Session::stop() noexcept
{
    if (!running_) { return; }
    // The master first: if capture stopped first, the mix would play out the
    // cushion and count an underrun that is only an artefact of shutting down.
    AudioDeviceStop(sink_.id, sinkProcID_);
    if (!synthetic_) { AudioDeviceStop(input_.id, captureProcID_); }
    running_ = false;
}

bool Session::devicesAlive() const
{
    return isAlive(sink_.id) && (synthetic_ || isAlive(input_.id));
}

double Session::driftPPM() const noexcept
{
    // A rate scalar is host ticks per frame, actual over nominal: a device
    // that runs fast has a scalar below 1.
    const double input = inputRateScalar_.load(std::memory_order_relaxed);
    const double sink = sinkRateScalar_.load(std::memory_order_relaxed);
    if (input <= 0.0 || sink <= 0.0) { return 0.0; }
    return (sink / input - 1.0) * 1e6;
}

// Realtime: the input device's IO thread.
OSStatus Session::captureProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* inInputData,
                              const AudioTimeStamp* inInputTime, AudioBufferList* outOutputData, const AudioTimeStamp*,
                              void* inContext)
{
    auto* self = static_cast<Session*>(inContext);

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
        self->inputRateScalar_.store(inInputTime->mRateScalar, std::memory_order_relaxed);
    }

    const uint32_t channels = self->channels_;
    const AudioBuffer& first = inInputData->mBuffers[0];
    if (first.mData == nullptr || first.mNumberChannels == 0) { return noErr; }
    const uint32_t frames = first.mDataByteSize / (first.mNumberChannels * static_cast<uint32_t>(sizeof(float)));

    // The usual case: one stream that already holds every channel interleaved.
    if (inInputData->mNumberBuffers == 1 && first.mNumberChannels == channels) {
        self->core_->capture(static_cast<const float*>(first.mData), frames);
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
                    self->scratch_[static_cast<size_t>(i) * channels + channel] =
                        present ? source[static_cast<size_t>(done + i) * width + c] : 0.0f;
                }
            }
        }
        for (; channel < channels; ++channel) {
            for (uint32_t i = 0; i < chunk; ++i) { self->scratch_[static_cast<size_t>(i) * channels + channel] = 0.0f; }
        }
        self->core_->capture(self->scratch_.get(), chunk);
        done += chunk;
    }
    return noErr;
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

    if (self->synthetic_) {
        const uint32_t channels = self->channels_;
        for (uint32_t done = 0; done < frames;) {
            const uint32_t chunk = std::min(frames - done, EngineCore::kMaxBlock);
            for (uint32_t i = 0; i < chunk; ++i) {
                for (uint32_t c = 0; c < channels; ++c) {
                    self->scratch_[static_cast<size_t>(i) * channels + c] = AMTestSample(self->syntheticFrame_ + i, c);
                }
            }
            self->core_->capture(self->scratch_.get(), chunk);
            self->syntheticFrame_ += chunk;
            done += chunk;
        }
        self->inputRateScalar_.store(self->sinkRateScalar_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }

    self->core_->render(static_cast<float*>(buffer.mData), frames);
    return noErr;
}

}   // namespace am
