#include "Session.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <mach/mach_time.h>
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

mach_timebase_info_data_t timebase() noexcept
{
    mach_timebase_info_data_t info{};
    mach_timebase_info(&info);
    if (info.denom == 0) { info.numer = info.denom = 1; }
    return info;
}
const mach_timebase_info_data_t kTimebase = timebase();

// When an IO cycle began, in nanoseconds of the host clock. The HAL's own
// figure is used when there is one: it follows the device's clock evenly,
// whereas a clock read inside the callback is late by however long the
// thread took to wake up this time, and that varies from cycle to cycle.
uint64_t cycleNanos(const AudioTimeStamp* now) noexcept
{
    if (now != nullptr && (now->mFlags & kAudioTimeStampHostTimeValid)) {
        return static_cast<uint64_t>(static_cast<__uint128_t>(now->mHostTime) * kTimebase.numer / kTimebase.denom);
    }
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

void silence(AudioBufferList* list) noexcept
{
    if (list == nullptr) { return; }
    for (UInt32 b = 0; b < list->mNumberBuffers; ++b) {
        AudioBuffer& buffer = list->mBuffers[b];
        if (buffer.mData != nullptr) { std::memset(buffer.mData, 0, buffer.mDataByteSize); }
    }
}

// Describes up to `most` of the list's buffers and returns how many; `frames`
// becomes the longest of them.
uint32_t collect(AudioBufferList* list, ChannelBuffer* buffers, uint32_t most, uint32_t& frames) noexcept
{
    frames = 0;
    if (list == nullptr) { return 0; }
    const uint32_t count = std::min<uint32_t>(list->mNumberBuffers, most);
    for (uint32_t b = 0; b < count; ++b) {
        const AudioBuffer& buffer = list->mBuffers[b];
        ChannelBuffer& out = buffers[b];
        out.data = static_cast<float*>(buffer.mData);
        out.channels = buffer.mNumberChannels;
        out.frames = (out.data != nullptr && out.channels > 0)
                         ? buffer.mDataByteSize / (out.channels * static_cast<uint32_t>(sizeof(float))) : 0;
        frames = std::max(frames, out.frames);
    }
    return count;
}

double gainFor(float db) { return std::pow(10.0, static_cast<double>(db) / 20.0); }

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
        throw std::runtime_error("the Brooky driver is not installed (no \"" AM_SINK_NAME "\"); run `make install-driver`");
    }
    sink_ = *sink;
    driverVersion_ = am::driverVersion(sink_.id);
    if (sink_.outputChannels != 2 || !streamsAreFloat32(sink_.id, kAudioObjectPropertyScopeOutput)) {
        throw std::runtime_error("\"" AM_SINK_NAME "\" does not look like this project's driver");
    }
    if (config.inputs.empty()) { throw std::runtime_error("there is nothing to mix: no input was given"); }
    if (config.measureLoop && config.monitor.empty()) {
        throw std::runtime_error("measuring the loop needs a monitor device to play the test sound");
    }
    measureLoop_ = config.measureLoop;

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
                // Harmless only while measuring: nothing is sent to it then.
                if (info.uid == AM_OUT_UID && !config.measureLoop) {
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
        if (strips.empty() && wanted.defaultStrip) {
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

    if (strips_.size() > Mixer::kMaxStrips) {
        throw std::runtime_error("a session has room for " + std::to_string(Mixer::kMaxStrips) + " strips");
    }
    for (const auto& strip : strips_) {
        Strip seen = stripFor(*strip, Bus::Send);
        if (config.measureLoop) { seen.mute = true; }
        engine.strips.push_back(seen);
    }
    try {
        core_ = std::make_unique<EngineCore>(engine);
    } catch (const std::invalid_argument& error) {
        throw std::runtime_error(error.what());
    }
    if (!config.monitor.empty()) { setUpMonitor(config); }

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
    // An input that is the monitor device plays the monitor mix from its own
    // callback; any other monitor device gets a callback of its own.
    if (monitoring() && monitorInput_ == nullptr &&
        AudioDeviceCreateIOProcID(monitor_.id, monitorProc, this, &monitorProcID_) != noErr) {
        teardown();
        throw std::runtime_error("cannot attach to \"" + monitor_.name + "\"");
    }
}

void Session::setUpMonitor(const SessionConfig& config)
{
    monitor_ = findOutputDevice(config.monitor);
    if (!streamsAreFloat32(monitor_.id, kAudioObjectPropertyScopeOutput)) {
        throw std::runtime_error("\"" + monitor_.name + "\" does not take 32-bit float samples");
    }
    if (!(monitor_.sampleRate >= 8000.0 && monitor_.sampleRate <= 384000.0)) {
        throw std::runtime_error("\"" + monitor_.name + "\" runs at " + rateText(monitor_.sampleRate) + ", which is not supported");
    }
    const std::pair<uint32_t, uint32_t> channels = stereoChannels(monitor_);
    monitorLeft_ = channels.first;
    monitorRight_ = channels.second;
    monitorGain_ = static_cast<float>(gainFor(config.monitorGainDb));

    // The same duration as the sink's buffer, at this device's rate.
    const double toMonitor = monitor_.sampleRate / sink_.sampleRate;
    const uint32_t asked = static_cast<uint32_t>(std::lround(config.bufferFrames * toMonitor));
    monitorBuffer_ = setBufferFrameSize(monitor_.id, std::max<uint32_t>(asked, 1));
    if (monitorBuffer_ == 0) { throw std::runtime_error("cannot read the IO buffer size of \"" + monitor_.name + "\""); }

    EngineConfig engine;
    engine.sessionRate = monitor_.sampleRate;
    engine.slack = std::min<uint32_t>(static_cast<uint32_t>(std::ceil(config.slack * toMonitor)), EngineCore::kMaxBlock);
    for (const auto& input : inputs_) {
        SourceConfig source;
        source.channels = input->channels;
        source.sampleRate = input->info.sampleRate;
        source.captureBlock = input->bufferFrames;
        if (input->kind == InputConfig::Kind::Device && input->info.uid == monitor_.uid) {
            // One device, one callback: what it recorded and what it plays
            // next change hands together.
            source.onMasterClock = true;
            source.inStep = true;
            monitorInput_ = input.get();
        } else {
            const double ratio = input->info.sampleRate / monitor_.sampleRate;
            if (!(ratio >= 0.125 && ratio <= 8.0)) {
                throw std::runtime_error("\"" + input->info.name + "\" runs at " + rateText(input->info.sampleRate) +
                                         ", too far from the " + rateText(monitor_.sampleRate) + " of \"" + monitor_.name + "\"");
            }
        }
        engine.sources.push_back(source);
    }
    for (const auto& strip : strips_) { engine.strips.push_back(stripFor(*strip, Bus::Monitor)); }
    try {
        monitorCore_ = std::make_unique<EngineCore>(engine);
    } catch (const std::invalid_argument& error) {
        throw std::runtime_error(error.what());
    }
    monitorScratch_.reset(new float[static_cast<size_t>(EngineCore::kMaxBlock) * 2]());
    if (config.measureLoop) {
        try {
            probe_ = std::make_unique<LoopProbe>(monitor_.sampleRate, LoopProbe::Options{});
        } catch (const std::invalid_argument& error) {
            throw std::runtime_error(error.what());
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
    if (monitorProcID_ != nullptr) { AudioDeviceDestroyIOProcID(monitor_.id, monitorProcID_); monitorProcID_ = nullptr; }
    if (sinkProcID_ != nullptr) { AudioDeviceDestroyIOProcID(sink_.id, sinkProcID_); sinkProcID_ = nullptr; }
}

bool Session::playsMonitor(uint32_t index) const noexcept { return monitorInput_ == inputs_[index].get(); }

double Session::monitorPathMs(uint32_t index) const noexcept
{
    if (!monitoring()) { return 0.0; }
    const double buffer = monitorBuffer_ / monitor_.sampleRate * 1e3;
    if (playsMonitor(index)) { return 2.0 * buffer; }
    return monitorCore_->targetLatencyMs(index, monitorBuffer_) + buffer;
}

double Session::monitorLoopMs(uint32_t index) const noexcept
{
    if (!monitoring()) { return 0.0; }
    const Input& input = *inputs_[index];
    double ms = monitorPathMs(index);
    if (input.kind == InputConfig::Kind::Device) {
        ms += reportedLatency(input.info.id, kAudioObjectPropertyScopeInput) / input.info.sampleRate * 1e3;
    }
    return ms + reportedLatency(monitor_.id, kAudioObjectPropertyScopeOutput) / monitor_.sampleRate * 1e3;
}

const DeviceInfo& Session::input(uint32_t index) const noexcept { return inputs_[index]->info; }

std::vector<Strip> Session::strips() const
{
    std::vector<Strip> out;
    for (const auto& strip : strips_) {
        if (strip) { out.push_back(*strip); }
    }
    return out;
}

const Strip* Session::strip(uint32_t id) const noexcept
{
    return id < strips_.size() && strips_[id] ? &*strips_[id] : nullptr;
}

uint32_t Session::addStrip(const Strip& strip)
{
    uint32_t id = 0;
    while (id < strips_.size() && strips_[id]) { ++id; }
    if (id >= Mixer::kMaxStrips) {
        throw std::runtime_error("there is room for " + std::to_string(Mixer::kMaxStrips) + " strips");
    }
    setStrip(id, strip);
    return id;
}

void Session::setStrip(uint32_t id, const Strip& strip)
{
    if (id >= Mixer::kMaxStrips) { throw std::runtime_error("there is no strip " + std::to_string(id)); }
    if (strip.source >= inputs_.size()) { throw std::runtime_error("a strip names an input the session does not have"); }
    const Input& input = *inputs_[strip.source];
    const uint32_t highest = std::max(strip.left, strip.kind == Strip::Kind::Stereo ? strip.right : strip.left);
    if (highest >= input.channels) {
        throw std::runtime_error("a strip uses channel " + std::to_string(highest + 1) + ", but \"" + input.info.name +
                                 "\" has only " + std::to_string(input.channels));
    }
    Strip send = stripFor(strip, Bus::Send);
    if (measureLoop_) { send.mute = true; }
    try {
        // Checked above, so neither bus refuses it and they stay alike.
        core_->setStrip(id, send);
        if (monitorCore_) { monitorCore_->setStrip(id, stripFor(strip, Bus::Monitor)); }
    } catch (const std::invalid_argument& error) {
        throw std::runtime_error(error.what());
    }
    if (id >= strips_.size()) { strips_.resize(id + 1); }
    strips_[id] = strip;
}

void Session::removeStrip(uint32_t id)
{
    if (strip(id) == nullptr) { return; }
    core_->clearStrip(id);
    if (monitorCore_) { monitorCore_->clearStrip(id); }
    strips_[id].reset();
}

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
    if (monitorProcID_ != nullptr) {
        if (AudioDeviceStart(monitor_.id, monitorProcID_) != noErr) {
            stop();
            throw std::runtime_error("cannot start \"" + monitor_.name + "\"");
        }
        monitorStarted_ = true;
    }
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
    // The masters first: if capture stopped first, the mixes would play out
    // their cushions and count underruns that are only an artefact of
    // shutting down.
    AudioDeviceStop(sink_.id, sinkProcID_);
    if (monitorStarted_) { AudioDeviceStop(monitor_.id, monitorProcID_); monitorStarted_ = false; }
    for (const auto& input : inputs_) {
        if (input->started) { AudioDeviceStop(input->info.id, input->procID); input->started = false; }
    }
    running_ = false;
}

std::string Session::problem() const
{
    if (!isAlive(sink_.id)) { return "\"" AM_SINK_NAME "\" went away (the audio server restarted, or the driver was removed)"; }
    // That device is both an input and the Monitor bus's clock; it is not
    // attached again on its own.
    if (monitorInput_ != nullptr && !monitorPresent()) {
        if (!isAlive(monitor_.id)) { return "\"" + monitor_.name + "\" went away (unplugged, or the audio server restarted)"; }
        return "\"" + monitor_.name + "\" changed its sample rate from " + rateText(monitor_.sampleRate) + " to " +
               rateText(nominalSampleRate(monitor_.id));
    }
    return {};
}

bool Session::inputPresent(uint32_t index) const
{
    const Input& input = *inputs_[index];
    if (input.kind != InputConfig::Kind::Device) { return true; }
    return isAlive(input.info.id) && nominalSampleRate(input.info.id) == input.info.sampleRate;
}

bool Session::monitorPresent() const
{
    if (!monitoring()) { return true; }
    return isAlive(monitor_.id) && nominalSampleRate(monitor_.id) == monitor_.sampleRate;
}

bool Session::reopenInput(uint32_t index)
{
    Input& input = *inputs_[index];
    if (input.kind != InputConfig::Kind::Device || &input == monitorInput_) { return false; }
    const std::optional<DeviceInfo> found = deviceForUID(input.info.uid);
    if (!found || !isAlive(found->id) || found->inputChannels != input.channels ||
        found->sampleRate != input.info.sampleRate || !streamsAreFloat32(found->id, kAudioObjectPropertyScopeInput)) {
        return false;
    }
    // The old device's callback no longer runs; let go of it.
    if (input.procID != nullptr) {
        if (input.started) { AudioDeviceStop(input.info.id, input.procID); }
        AudioDeviceDestroyIOProcID(input.info.id, input.procID);
        input.procID = nullptr;
        input.started = false;
    }
    input.info = *found;
    input.rateScalar.store(0.0, std::memory_order_relaxed);
    const double ratio = input.info.sampleRate / sink_.sampleRate;
    const uint32_t asked = static_cast<uint32_t>(std::lround(sinkBuffer_ * ratio));
    const uint32_t frames = setBufferFrameSize(input.info.id, std::max<uint32_t>(asked, 1));
    if (frames != 0) { input.bufferFrames = frames; }
    if (AudioDeviceCreateIOProcID(input.info.id, captureProc, &input, &input.procID) != noErr) {
        input.procID = nullptr;
        return false;
    }
    // The engine picks it up as it does any source that ran dry: it sits out
    // until its cushion is back, then plays again.
    if (running_) {
        if (AudioDeviceStart(input.info.id, input.procID) != noErr) {
            AudioDeviceDestroyIOProcID(input.info.id, input.procID);
            input.procID = nullptr;
            return false;
        }
        input.started = true;
    }
    return true;
}

bool Session::reopenMonitor()
{
    if (!monitoring() || monitorInput_ != nullptr) { return false; }
    const std::optional<DeviceInfo> found = deviceForUID(monitor_.uid);
    if (!found || !isAlive(found->id) || found->sampleRate != monitor_.sampleRate || found->outputChannels == 0 ||
        !streamsAreFloat32(found->id, kAudioObjectPropertyScopeOutput)) {
        return false;
    }
    const std::pair<uint32_t, uint32_t> channels = stereoChannels(*found);
    if (monitorProcID_ != nullptr) {
        if (monitorStarted_) { AudioDeviceStop(monitor_.id, monitorProcID_); }
        AudioDeviceDestroyIOProcID(monitor_.id, monitorProcID_);
        monitorProcID_ = nullptr;
        monitorStarted_ = false;
    }
    monitor_ = *found;
    monitorLeft_ = channels.first;
    monitorRight_ = channels.second;
    monitorRateScalar_.store(0.0, std::memory_order_relaxed);
    const uint32_t frames = setBufferFrameSize(monitor_.id, std::max<uint32_t>(monitorBuffer_, 1));
    if (frames != 0) { monitorBuffer_ = frames; }
    if (AudioDeviceCreateIOProcID(monitor_.id, monitorProc, this, &monitorProcID_) != noErr) {
        monitorProcID_ = nullptr;
        return false;
    }
    if (running_) {
        if (AudioDeviceStart(monitor_.id, monitorProcID_) != noErr) {
            AudioDeviceDestroyIOProcID(monitor_.id, monitorProcID_);
            monitorProcID_ = nullptr;
            return false;
        }
        monitorStarted_ = true;
    }
    return true;
}

double Session::halDriftPPM(uint32_t index, Bus bus) const noexcept
{
    // A rate scalar is host ticks per frame, actual over nominal: a device
    // that runs fast has a scalar below 1.
    const Input& input = *inputs_[index];
    const bool device = input.kind == InputConfig::Kind::Device;
    if (bus == Bus::Send && !device) { return 0.0; }
    // A synthetic source is produced on the sink's thread, so on its clock.
    const double own = (device ? input.rateScalar : sinkRateScalar_).load(std::memory_order_relaxed);
    const double master = (bus == Bus::Send ? sinkRateScalar_ : monitorRateScalar_).load(std::memory_order_relaxed);
    if (own <= 0.0 || master <= 0.0) { return 0.0; }
    return (master / own - 1.0) * 1e6;
}

// Realtime: hands a block from one input to every bus.
void Session::capture(const Input& input, const float* interleaved, uint32_t frames, uint64_t now) noexcept
{
    core_->capture(input.index, interleaved, frames, now);
    if (monitorCore_) { monitorCore_->capture(input.index, interleaved, frames, now); }
}

// Realtime, the monitor device's IO thread: the next `frames` of the Monitor
// mix, placed `offset` frames into the device's buffers.
void Session::renderMonitor(const ChannelBuffer* buffers, uint32_t count, uint32_t offset, uint32_t frames,
                            uint64_t now) noexcept
{
    float* mix = monitorScratch_.get();
    monitorCore_->render(mix, frames, now);
    if (probe_) { probe_->process(mix, frames); }
    placeStereo(mix, frames, monitorGain_, buffers, count, monitorLeft_, monitorRight_, offset);
}

// Realtime: an input device's IO thread.
OSStatus Session::captureProc(AudioObjectID, const AudioTimeStamp* inNow, const AudioBufferList* inInputData,
                              const AudioTimeStamp* inInputTime, AudioBufferList* outOutputData,
                              const AudioTimeStamp* inOutputTime, void* inContext)
{
    auto* input = static_cast<Input*>(inContext);
    Session& self = *input->session;
    const uint64_t now = cycleNanos(inNow);

    // An interface such as the HX Stomp has outputs too, and this callback is
    // handed their buffers. Unless the Monitor bus plays there, they get
    // explicit silence.
    silence(outOutputData);
    const bool plays = self.monitorInput_ == input;
    ChannelBuffer outputs[kMaxOutputBuffers];
    uint32_t outputFrames = 0;
    const uint32_t outputCount = plays ? collect(outOutputData, outputs, kMaxOutputBuffers, outputFrames) : 0;
    if (plays && inOutputTime != nullptr && (inOutputTime->mFlags & kAudioTimeStampRateScalarValid)) {
        self.monitorRateScalar_.store(inOutputTime->mRateScalar, std::memory_order_relaxed);
    }

    const uint32_t channels = input->channels;
    uint32_t frames = 0;
    bool whole = false;     // one stream that already holds every channel interleaved: the usual case
    if (inInputData != nullptr && inInputData->mNumberBuffers > 0) {
        const AudioBuffer& first = inInputData->mBuffers[0];
        if (first.mData != nullptr && first.mNumberChannels > 0) {
            frames = first.mDataByteSize / (first.mNumberChannels * static_cast<uint32_t>(sizeof(float)));
            whole = inInputData->mNumberBuffers == 1 && first.mNumberChannels == channels;
        }
        if (inInputTime != nullptr && (inInputTime->mFlags & kAudioTimeStampRateScalarValid)) {
            input->rateScalar.store(inInputTime->mRateScalar, std::memory_order_relaxed);
        }
    }

    // Hand over what was recorded and take what is to be played, a block at
    // a time. For the monitor device the two are the same length, so its own
    // input passes straight through.
    const uint32_t total = std::max(frames, outputFrames);
    for (uint32_t done = 0; done < total;) {
        const uint32_t chunk = std::min(total - done, EngineCore::kMaxBlock);
        if (done < frames) {
            const uint32_t count = std::min(chunk, frames - done);
            if (whole) {
                const auto* data = static_cast<const float*>(inInputData->mBuffers[0].mData);
                self.capture(*input, data + static_cast<size_t>(done) * channels, count, now);
            } else {
                // Several streams: interleave them side by side, in stream order.
                uint32_t channel = 0;
                for (UInt32 b = 0; b < inInputData->mNumberBuffers && channel < channels; ++b) {
                    const AudioBuffer& buffer = inInputData->mBuffers[b];
                    const uint32_t width = buffer.mNumberChannels;
                    const uint32_t held = width ? buffer.mDataByteSize / (width * static_cast<uint32_t>(sizeof(float))) : 0;
                    const auto* source = static_cast<const float*>(buffer.mData);
                    for (uint32_t c = 0; c < width && channel < channels; ++c, ++channel) {
                        for (uint32_t i = 0; i < count; ++i) {
                            const bool present = source != nullptr && done + i < held;
                            input->scratch[static_cast<size_t>(i) * channels + channel] =
                                present ? source[static_cast<size_t>(done + i) * width + c] : 0.0f;
                        }
                    }
                }
                for (; channel < channels; ++channel) {
                    for (uint32_t i = 0; i < count; ++i) { input->scratch[static_cast<size_t>(i) * channels + channel] = 0.0f; }
                }
                self.capture(*input, input->scratch.get(), count, now);
            }
        }
        if (done < outputFrames) { self.renderMonitor(outputs, outputCount, done, std::min(chunk, outputFrames - done), now); }
        done += chunk;
    }
    return noErr;
}

// Realtime: the IO thread of a monitor device that is not also an input. It
// is the master clock of the Monitor bus.
OSStatus Session::monitorProc(AudioObjectID, const AudioTimeStamp* inNow, const AudioBufferList*, const AudioTimeStamp*,
                              AudioBufferList* outOutputData, const AudioTimeStamp* inOutputTime, void* inContext)
{
    auto* self = static_cast<Session*>(inContext);
    const uint64_t now = cycleNanos(inNow);
    silence(outOutputData);
    if (inOutputTime != nullptr && (inOutputTime->mFlags & kAudioTimeStampRateScalarValid)) {
        self->monitorRateScalar_.store(inOutputTime->mRateScalar, std::memory_order_relaxed);
    }
    ChannelBuffer outputs[kMaxOutputBuffers];
    uint32_t frames = 0;
    const uint32_t count = collect(outOutputData, outputs, kMaxOutputBuffers, frames);
    for (uint32_t done = 0; done < frames;) {
        const uint32_t chunk = std::min(frames - done, EngineCore::kMaxBlock);
        self->renderMonitor(outputs, count, done, chunk, now);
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
        capture(input, out, chunk, now);
        input.frame += chunk;
        frames -= chunk;
    }
}

// Realtime: the sink's IO thread, the master clock of the Send bus.
OSStatus Session::sinkProc(AudioObjectID, const AudioTimeStamp* inNow, const AudioBufferList*, const AudioTimeStamp*,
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
    const uint64_t now = cycleNanos(inNow);

    for (const auto& input : self->inputs_) {
        if (input->kind != InputConfig::Kind::Device) { self->generate(*input, frames, now); }
    }
    self->core_->render(static_cast<float*>(buffer.mData), frames, now);
    return noErr;
}

}   // namespace am
