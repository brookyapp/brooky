// BrookyEngine.cpp — the C interface over Session. No logic of its own
// beyond translating types and turning exceptions into messages.

#include "BrookyEngine.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>

#include "Identity.h"
#include "Session.h"

using namespace am;

struct am_session {
    std::unique_ptr<Session> session;
};

namespace {

void copyText(char* out, size_t size, const std::string& text)
{
    if (out == nullptr || size == 0) { return; }
    std::snprintf(out, size, "%s", text.c_str());
}

Strip toStrip(const am_strip& in)
{
    Strip strip;
    strip.source = in.input;
    strip.kind = in.kind == AM_STRIP_STEREO ? Strip::Kind::Stereo : Strip::Kind::Mono;
    strip.left = in.left;
    strip.right = strip.kind == Strip::Kind::Stereo ? in.right : in.left;
    strip.gainDb = in.gain_db;
    strip.pan = std::clamp(in.pan, -1.0f, 1.0f);
    strip.mute = in.mute;
    strip.send = in.send;
    strip.sendDb = in.send_db;
    strip.monitor = in.monitor;
    strip.monitorDb = in.monitor_db;
    return strip;
}

EngineCore* coreFor(am_session* session, am_bus bus)
{
    if (session == nullptr) { return nullptr; }
    Session& s = *session->session;
    if (bus == AM_BUS_SEND) { return &s.core(); }
    return s.monitoring() ? &s.monitorCore() : nullptr;
}

}   // namespace

extern "C" {

uint32_t am_list_devices(am_device* devices, uint32_t capacity)
{
    try {
        const std::vector<DeviceInfo> all = listDevices();
        for (uint32_t i = 0; i < all.size() && i < capacity && devices != nullptr; ++i) {
            am_device& out = devices[i];
            const DeviceInfo& info = all[i];
            copyText(out.uid, sizeof(out.uid), info.uid);
            copyText(out.name, sizeof(out.name), info.name);
            out.input_channels = info.inputChannels;
            out.output_channels = info.outputChannels;
            out.sample_rate = info.sampleRate;
            out.transport = info.transport;
            out.is_mixer_output = info.uid == AM_OUT_UID;
        }
        return static_cast<uint32_t>(all.size());
    } catch (const std::exception&) {
        return 0;
    }
}

const char* am_transport_name(uint32_t transport) { return transportName(transport); }

am_driver_state am_driver_status(char* version, size_t size)
{
    copyText(version, size, "");
    try {
        const std::optional<DeviceInfo> sink = deviceForUID(AM_SINK_UID);
        if (!sink) { return AM_DRIVER_MISSING; }
        const std::string loaded = driverVersion(sink->id);
        copyText(version, size, loaded);
        return loaded == AM_DRIVER_VERSION ? AM_DRIVER_CURRENT : AM_DRIVER_DIFFERENT;
    } catch (const std::exception&) {
        return AM_DRIVER_MISSING;
    }
}

const char* am_build_driver_version(void) { return AM_DRIVER_VERSION; }
const char* am_driver_bundle_id(void) { return AM_DRIVER_BUNDLE_ID; }
const char* am_virtual_input_name(void) { return AM_OUT_NAME; }
const char* am_virtual_input_uid(void) { return AM_OUT_UID; }
const char* am_sink_uid(void) { return AM_SINK_UID; }

am_session* am_session_create(const am_session_desc* desc, char* error, size_t error_size)
{
    copyText(error, error_size, "");
    if (desc == nullptr) { copyText(error, error_size, "no session description"); return nullptr; }
    try {
        SessionConfig config;
        for (uint32_t i = 0; i < desc->input_count; ++i) {
            const am_input& in = desc->inputs[i];
            InputConfig input;
            if (in.kind == AM_INPUT_TEST_TONE) {
                input.kind = InputConfig::Kind::TestTone;
                input.testRate = in.test_rate;
            } else {
                input.device = in.device_uid != nullptr ? in.device_uid : "";
                if (input.device.empty()) { throw std::runtime_error("an input has no device"); }
            }
            input.defaultStrip = false;
            config.inputs.push_back(input);
        }
        for (uint32_t i = 0; i < desc->strip_count; ++i) {
            if (desc->strips[i].input >= config.inputs.size()) {
                throw std::runtime_error("a strip names an input that is not in the session");
            }
        }
        if (desc->monitor_uid != nullptr) { config.monitor = desc->monitor_uid; }
        if (desc->buffer_frames != 0) { config.bufferFrames = desc->buffer_frames; }

        // The app states every strip itself, with ids in its own order, so the
        // inputs start with none and the strips are put in one by one.
        auto out = std::make_unique<am_session>();
        out->session = std::make_unique<Session>(config);
        for (uint32_t i = 0; i < desc->strip_count; ++i) { out->session->setStrip(i, toStrip(desc->strips[i])); }
        return out.release();
    } catch (const std::exception& e) {
        copyText(error, error_size, e.what());
        return nullptr;
    }
}

void am_session_destroy(am_session* session) { delete session; }

bool am_session_start(am_session* session, char* error, size_t error_size)
{
    copyText(error, error_size, "");
    if (session == nullptr) { return false; }
    try {
        session->session->start();
        return true;
    } catch (const std::exception& e) {
        copyText(error, error_size, e.what());
        return false;
    }
}

void am_session_stop(am_session* session)
{
    if (session != nullptr) { session->session->stop(); }
}

int32_t am_session_add_strip(am_session* session, const am_strip* strip, char* error, size_t error_size)
{
    copyText(error, error_size, "");
    if (session == nullptr || strip == nullptr) { return -1; }
    try {
        return static_cast<int32_t>(session->session->addStrip(toStrip(*strip)));
    } catch (const std::exception& e) {
        copyText(error, error_size, e.what());
        return -1;
    }
}

bool am_session_set_strip(am_session* session, uint32_t id, const am_strip* strip, char* error, size_t error_size)
{
    copyText(error, error_size, "");
    if (session == nullptr || strip == nullptr) { return false; }
    try {
        session->session->setStrip(id, toStrip(*strip));
        return true;
    } catch (const std::exception& e) {
        copyText(error, error_size, e.what());
        return false;
    }
}

void am_session_remove_strip(am_session* session, uint32_t id)
{
    if (session != nullptr) { session->session->removeStrip(id); }
}

uint32_t am_session_input_count(const am_session* session) { return session ? session->session->inputs() : 0; }

uint32_t am_session_input_channels(const am_session* session, uint32_t input)
{
    if (session == nullptr || input >= session->session->inputs()) { return 0; }
    return session->session->input(input).inputChannels;
}

bool am_session_monitoring(const am_session* session) { return session && session->session->monitoring(); }

double am_session_rate(const am_session* session, am_bus bus)
{
    if (session == nullptr) { return 0.0; }
    const Session& s = *session->session;
    if (bus == AM_BUS_SEND) { return s.sink().sampleRate; }
    return s.monitoring() ? s.monitor().sampleRate : 0.0;
}

uint32_t am_session_buffer_frames(const am_session* session, am_bus bus)
{
    if (session == nullptr) { return 0; }
    const Session& s = *session->session;
    if (bus == AM_BUS_SEND) { return s.sinkBufferFrames(); }
    return s.monitoring() ? s.monitorBufferFrames() : 0;
}

float am_session_take_input_peak(am_session* session, uint32_t input, uint32_t channel)
{
    // Both buses are handed the same audio; the Send core keeps the meter.
    EngineCore* core = coreFor(session, AM_BUS_SEND);
    return core ? core->takeInputPeak(input, channel) : 0.0f;
}

float am_session_take_mix_peak(am_session* session, am_bus bus, uint32_t side)
{
    EngineCore* core = coreFor(session, bus);
    return core ? core->takeMixPeak(side) : 0.0f;
}

bool am_session_input_stats(am_session* session, uint32_t input, am_bus bus, am_input_stats* stats)
{
    EngineCore* core = coreFor(session, bus);
    if (core == nullptr || stats == nullptr || input >= core->sources()) { return false; }
    const Session& s = *session->session;
    const SourceStats in = core->stats(input);
    *stats = am_input_stats{};
    stats->running = in.primed;
    stats->resampled = core->resampled(input);
    stats->captured_frames = in.capturedFrames;
    stats->gaps = in.underruns;
    stats->skips = in.trims;
    stats->dropped_frames = in.droppedFrames;
    stats->drift_ppm = in.driftPPM;
    stats->hal_drift_ppm = s.halDriftPPM(input, bus == AM_BUS_SEND ? Bus::Send : Bus::Monitor);
    stats->error_frames = in.errorFrames;
    stats->latency_ms = bus == AM_BUS_SEND ? core->targetLatencyMs(input, s.sinkBufferFrames()) : s.monitorPathMs(input);
    return true;
}

size_t am_session_problem(const am_session* session, char* text, size_t size)
{
    copyText(text, size, "");
    if (session == nullptr) { return 0; }
    try {
        const std::string problem = session->session->problem();
        copyText(text, size, problem);
        return problem.size();
    } catch (const std::exception& e) {
        copyText(text, size, e.what());
        return std::strlen(e.what());
    }
}


bool am_session_input_present(const am_session* session, uint32_t input)
{
    if (session == nullptr || input >= session->session->inputs()) { return false; }
    try { return session->session->inputPresent(input); } catch (const std::exception&) { return false; }
}

bool am_session_monitor_present(const am_session* session)
{
    if (session == nullptr) { return false; }
    try { return session->session->monitorPresent(); } catch (const std::exception&) { return false; }
}

bool am_session_reopen_input(am_session* session, uint32_t input)
{
    if (session == nullptr || input >= session->session->inputs()) { return false; }
    try { return session->session->reopenInput(input); } catch (const std::exception&) { return false; }
}

bool am_session_reopen_monitor(am_session* session)
{
    if (session == nullptr) { return false; }
    try { return session->session->reopenMonitor(); } catch (const std::exception&) { return false; }
}

}   // extern "C"
