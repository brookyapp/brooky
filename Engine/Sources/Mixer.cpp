#include "Mixer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace am {

float dbToLinear(float db) noexcept
{
    if (db <= -120.0f) { return 0.0f; }
    if (db == 0.0f) { return 1.0f; }
    return std::pow(10.0f, db / 20.0f);
}

StripGains stripGains(const Strip& strip) noexcept
{
    const float gain = dbToLinear(strip.gainDb);
    const float pan = std::clamp(strip.pan, -1.0f, 1.0f);
    if (strip.kind == Strip::Kind::Mono) {
        // left² + right² = 1 at every position; the ends are exactly 1 and 0.
        return { gain * std::sqrt((1.0f - pan) * 0.5f), gain * std::sqrt((1.0f + pan) * 0.5f) };
    }
    return { gain * std::min(1.0f, 1.0f - pan), gain * std::min(1.0f, 1.0f + pan) };
}

Strip stripFor(const Strip& strip, Bus bus) noexcept
{
    Strip seen = strip;
    const bool fed = bus == Bus::Send ? strip.send : strip.monitor;
    const float level = bus == Bus::Send ? strip.sendDb : strip.monitorDb;
    // Adding 0 dB leaves the gain exactly as it was, so a strip at unity
    // still passes its channels through bit for bit.
    if (level != 0.0f) { seen.gainDb += level; }
    seen.mute = strip.mute || !fed;
    return seen;
}

namespace {

uint32_t parseChannel(const std::string& text, const std::string& spec)
{
    size_t used = 0;
    unsigned long value = 0;
    try { value = std::stoul(text, &used); } catch (const std::exception&) { used = 0; }
    if (used == 0 || used != text.size() || value < 1 || value > 1024) {
        throw std::invalid_argument("bad channel \"" + text + "\" in strip \"" + spec + "\": channels count from 1");
    }
    return static_cast<uint32_t>(value - 1);
}

float parseNumber(const std::string& text, const std::string& spec)
{
    size_t used = 0;
    float value = 0.0f;
    try { value = std::stof(text, &used); } catch (const std::exception&) { used = 0; }
    if (used == 0 || used != text.size() || !std::isfinite(value)) {
        throw std::invalid_argument("bad number \"" + text + "\" in strip \"" + spec + "\"");
    }
    return value;
}

}   // namespace

Strip parseStrip(const std::string& spec)
{
    std::vector<std::string> parts;
    for (size_t start = 0;;) {
        const size_t colon = spec.find(':', start);
        parts.push_back(spec.substr(start, colon == std::string::npos ? colon : colon - start));
        if (colon == std::string::npos) { break; }
        start = colon + 1;
    }
    if (parts.size() < 2) {
        throw std::invalid_argument("bad strip \"" + spec + "\": expected mono:CH or stereo:L/R");
    }

    Strip strip;
    if (parts[0] == "mono") {
        strip.kind = Strip::Kind::Mono;
        strip.left = strip.right = parseChannel(parts[1], spec);
    } else if (parts[0] == "stereo") {
        strip.kind = Strip::Kind::Stereo;
        const size_t slash = parts[1].find('/');
        if (slash == std::string::npos) {
            throw std::invalid_argument("bad strip \"" + spec + "\": a stereo strip needs two channels, e.g. stereo:1/2");
        }
        strip.left = parseChannel(parts[1].substr(0, slash), spec);
        strip.right = parseChannel(parts[1].substr(slash + 1), spec);
    } else {
        throw std::invalid_argument("bad strip \"" + spec + "\": expected mono:CH or stereo:L/R");
    }

    for (size_t i = 2; i < parts.size(); ++i) {
        const std::string& option = parts[i];
        if (option == "mute") {
            strip.mute = true;
        } else if (option == "send=off") {
            strip.send = false;
        } else if (option == "mon=off") {
            strip.monitor = false;
        } else if (option.rfind("send=", 0) == 0) {
            strip.sendDb = parseNumber(option.substr(5), spec);
        } else if (option.rfind("mon=", 0) == 0) {
            strip.monitorDb = parseNumber(option.substr(4), spec);
        } else if (option.rfind("gain=", 0) == 0) {
            strip.gainDb = parseNumber(option.substr(5), spec);
        } else if (option.rfind("pan=", 0) == 0) {
            strip.pan = parseNumber(option.substr(4), spec);
            if (strip.pan < -1.0f || strip.pan > 1.0f) {
                throw std::invalid_argument("bad pan in strip \"" + spec + "\": use -1 (left) to 1 (right)");
            }
        } else {
            throw std::invalid_argument("unknown option \"" + option + "\" in strip \"" + spec + "\"");
        }
    }
    return strip;
}

Mixer::Target Mixer::targetFor(const Strip& strip) noexcept
{
    Target target;
    target.used = true;
    target.source = strip.source;
    target.left = strip.left;
    target.right = strip.kind == Strip::Kind::Stereo ? strip.right : strip.left;
    if (!strip.mute) {
        const StripGains gains = stripGains(strip);
        target.gainLeft = gains.left;
        target.gainRight = gains.right;
    }
    return target;
}

void Mixer::check(uint32_t slot, const Strip& strip) const
{
    if (slot >= kMaxStrips) {
        throw std::invalid_argument("a bus has room for " + std::to_string(kMaxStrips) + " strips");
    }
    if (strip.source >= sourceChannels_.size()) {
        throw std::invalid_argument("a strip uses input " + std::to_string(strip.source + 1) + ", but there are only " +
                                    std::to_string(sourceChannels_.size()));
    }
    const uint32_t channels = sourceChannels_[strip.source];
    const uint32_t right = strip.kind == Strip::Kind::Stereo ? strip.right : strip.left;
    if (strip.left >= channels || right >= channels) {
        throw std::invalid_argument("a strip uses channel " + std::to_string(std::max(strip.left, right) + 1) +
                                    ", but the input has only " + std::to_string(channels));
    }
}

Mixer::Mixer(const std::vector<uint32_t>& sourceChannels, const std::vector<Strip>& strips, uint32_t rampFrames)
    : sourceChannels_(sourceChannels), rampFrames_(rampFrames)
{
    if (sourceChannels.empty()) { throw std::invalid_argument("there is no input"); }
    for (uint32_t channels : sourceChannels) {
        if (channels == 0) { throw std::invalid_argument("an input has no channels"); }
    }
    if (strips.size() > kMaxStrips) {
        throw std::invalid_argument("a bus has room for " + std::to_string(kMaxStrips) + " strips");
    }
    for (uint32_t slot = 0; slot < strips.size(); ++slot) {
        check(slot, strips[slot]);
        const Target target = targetFor(strips[slot]);
        wanted_.slots[slot] = target;
        // In effect from the first frame: nothing to ramp from.
        Live& live = live_[slot];
        live.routed = target.gainLeft != 0.0f || target.gainRight != 0.0f;
        live.source = target.source;
        live.left = target.left;
        live.right = target.right;
        live.gainLeft = live.toLeft = live.fromLeft = target.gainLeft;
        live.gainRight = live.toRight = live.fromRight = target.gainRight;
    }
    for (Table& table : tables_) { table = wanted_; }
}

void Mixer::setStrip(uint32_t slot, const Strip& strip)
{
    check(slot, strip);
    wanted_.slots[slot] = targetFor(strip);
    publish();
}

void Mixer::clearStrip(uint32_t slot)
{
    if (slot >= kMaxStrips) { throw std::invalid_argument("no such strip"); }
    wanted_.slots[slot] = Target{};
    publish();
}

// Control thread: hand the whole table over. The spare copy is filled, then
// swapped with the one in between, which becomes the next spare.
void Mixer::publish() noexcept
{
    tables_[back_] = wanted_;
    back_ = middle_.exchange(back_ | kFresh, std::memory_order_acq_rel) & 3u;
}

// Audio thread: take the newest table if there is one since the last block.
const Mixer::Table& Mixer::latest() noexcept
{
    if (middle_.load(std::memory_order_acquire) & kFresh) {
        front_ = middle_.exchange(front_, std::memory_order_acq_rel) & 3u;
    }
    return tables_[front_];
}

namespace {

// Gains a ramp has reached after `done` of `length` frames. std::lerp gives
// exactly `to` at the end, so a ramp to unity ends at exactly 1.
inline float rampGain(float from, float to, uint32_t done, uint32_t length) noexcept
{
    if (done >= length) { return to; }
    return std::lerp(from, to, static_cast<float>(done) / static_cast<float>(length));
}

}   // namespace

void Mixer::mixSlot(Live& live, const float* in, float* out, uint32_t frames, bool first) const noexcept
{
    const size_t stride = sourceChannels_[live.source];
    const float* left = in + live.left;
    const float* right = in + live.right;
    uint32_t i = 0;

    // The ramp, a gain for every frame.
    const uint32_t ramp = std::min(frames, live.length - live.done);
    for (; i < ramp; ++i) {
        const uint32_t at = live.done + i + 1;
        const float gl = rampGain(live.fromLeft, live.toLeft, at, live.length);
        const float gr = rampGain(live.fromRight, live.toRight, at, live.length);
        const float l = left[i * stride] * gl;
        const float r = right[i * stride] * gr;
        if (first) { out[2 * i] = l; out[2 * i + 1] = r; } else { out[2 * i] += l; out[2 * i + 1] += r; }
    }
    live.done += ramp;
    live.gainLeft = rampGain(live.fromLeft, live.toLeft, live.done, live.length);
    live.gainRight = rampGain(live.fromRight, live.toRight, live.done, live.length);

    // Steady. Assign rather than add to zero for the first strip: x * 1
    // keeps every bit of x.
    const float gl = live.gainLeft, gr = live.gainRight;
    if (first) {
        for (; i < frames; ++i) {
            out[2 * i]     = left[i * stride] * gl;
            out[2 * i + 1] = right[i * stride] * gr;
        }
    } else {
        for (; i < frames; ++i) {
            out[2 * i]     += left[i * stride] * gl;
            out[2 * i + 1] += right[i * stride] * gr;
        }
    }
}

void Mixer::process(const float* const* inputs, float* out, uint32_t frames) noexcept
{
    const Table& table = latest();
    bool first = true;
    for (uint32_t slot = 0; slot < kMaxStrips; ++slot) {
        const Target& target = table.slots[slot];
        Live& live = live_[slot];
        if (!live.routed) {
            // Silent so far: start only for a strip that is to be heard, and
            // from nothing.
            if (!target.used || (target.gainLeft == 0.0f && target.gainRight == 0.0f)) { continue; }
            live = Live{};
            live.routed = true;
            live.source = target.source;
            live.left = target.left;
            live.right = target.right;
        }

        // Channels that changed are faded out first; the slot is then free
        // and picks the new channels up from nothing in a later block.
        const bool same = target.used && target.source == live.source && target.left == live.left &&
                          target.right == live.right;
        const float wantLeft = same ? target.gainLeft : 0.0f;
        const float wantRight = same ? target.gainRight : 0.0f;
        if (wantLeft != live.toLeft || wantRight != live.toRight) {
            live.fromLeft = live.gainLeft;
            live.fromRight = live.gainRight;
            live.toLeft = wantLeft;
            live.toRight = wantRight;
            live.done = 0;
            live.length = rampFrames_;
            if (rampFrames_ == 0) { live.gainLeft = wantLeft; live.gainRight = wantRight; }
        }

        const float* in = inputs[live.source];
        if (in != nullptr) {
            mixSlot(live, in, out, frames, first);
            first = false;
        } else {
            // Sitting out: the ramp still moves on with time.
            live.done = std::min(live.length, live.done + frames);
            live.gainLeft = rampGain(live.fromLeft, live.toLeft, live.done, live.length);
            live.gainRight = rampGain(live.fromRight, live.toRight, live.done, live.length);
        }
        // Faded out completely: leave the mix, so that it adds nothing at all,
        // not even zeros, to the strips that are left.
        if (live.done >= live.length && live.gainLeft == 0.0f && live.gainRight == 0.0f) { live.routed = false; }
    }
    if (first) { std::memset(out, 0, static_cast<size_t>(frames) * 2 * sizeof(float)); }
}

}   // namespace am
