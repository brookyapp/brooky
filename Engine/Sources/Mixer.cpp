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

Mixer::Mixer(const std::vector<uint32_t>& sourceChannels, const std::vector<Strip>& strips)
    : sourceChannels_(sourceChannels)
{
    if (sourceChannels.empty()) { throw std::invalid_argument("there is no input"); }
    for (uint32_t channels : sourceChannels) {
        if (channels == 0) { throw std::invalid_argument("an input has no channels"); }
    }
    for (const Strip& strip : strips) {
        if (strip.source >= sourceChannels.size()) {
            throw std::invalid_argument("a strip uses input " + std::to_string(strip.source + 1) + ", but there are only " +
                                        std::to_string(sourceChannels.size()));
        }
        const uint32_t channels = sourceChannels[strip.source];
        const uint32_t right = strip.kind == Strip::Kind::Stereo ? strip.right : strip.left;
        if (strip.left >= channels || right >= channels) {
            throw std::invalid_argument("a strip uses channel " + std::to_string(std::max(strip.left, right) + 1) +
                                        ", but the input has only " + std::to_string(channels));
        }
        if (strip.mute) { continue; }
        const StripGains gains = stripGains(strip);
        routes_.push_back({ strip.source, strip.left, right, gains.left, gains.right });
    }
}

void Mixer::process(const float* const* inputs, float* out, uint32_t frames) const noexcept
{
    bool first = true;
    for (const Route& route : routes_) {
        const float* in = inputs[route.source];
        if (in == nullptr) { continue; }
        const size_t stride = sourceChannels_[route.source];
        const float* left = in + route.sourceLeft;
        const float* right = in + route.sourceRight;
        if (first) {
            // Assign rather than add to zero: x * 1 keeps every bit of x.
            for (uint32_t i = 0; i < frames; ++i) {
                out[2 * i]     = left[i * stride] * route.gainLeft;
                out[2 * i + 1] = right[i * stride] * route.gainRight;
            }
            first = false;
        } else {
            for (uint32_t i = 0; i < frames; ++i) {
                out[2 * i]     += left[i * stride] * route.gainLeft;
                out[2 * i + 1] += right[i * stride] * route.gainRight;
            }
        }
    }
    if (first) { std::memset(out, 0, static_cast<size_t>(frames) * 2 * sizeof(float)); }
}

}   // namespace am
