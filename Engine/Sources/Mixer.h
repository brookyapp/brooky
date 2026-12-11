// Mixer.h — strips and a stereo bus.
//
// A strip takes one channel (mono) or any two channels (stereo) of one source
// — an input device — and places them in the stereo mix. A stereo strip never
// blends its two sides: left stays left and right stays right.
//
// There are two buses, each mixed by its own Mixer: Send, which goes to the
// virtual input, and Monitor, which goes to headphones or speakers. A strip
// feeds each of them at its own level, or not at all.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace am {

struct Strip {
    enum class Kind : uint8_t { Mono, Stereo };

    uint32_t    source = 0;     // which input device, counted from 0
    Kind        kind = Kind::Mono;
    uint32_t    left = 0;       // source channel, counted from 0; a mono strip's only channel
    uint32_t    right = 0;      // source channel of a stereo strip's right side
    float       gainDb = 0.0f;
    float       pan = 0.0f;     // -1 left … 0 centre … +1 right; balance for stereo strips
    bool        mute = false;   // silences the strip in both buses
    // How much of the strip each bus gets, on top of gainDb, and whether it
    // gets any.
    float       sendDb = 0.0f;
    bool        send = true;
    float       monitorDb = 0.0f;
    bool        monitor = true;
};

enum class Bus : uint8_t { Send, Monitor };

// The strip as one bus sees it: that bus's level folded into gainDb, and
// muted if the strip does not feed the bus. This is what a Mixer is given.
Strip stripFor(const Strip& strip, Bus bus) noexcept;

// 0 dB is exactly 1; -120 dB and below is exactly 0.
float dbToLinear(float db) noexcept;

// Linear gains from a strip's sources to the left and right of the mix.
//
// Mono: constant-power pan. Centre puts the signal 3 dB down in both sides,
// hard left or right puts it at full level in one side and nothing in the other.
// Stereo: balance. Centre leaves both sides at full level; moving off centre
// turns the opposite side down.
struct StripGains { float left; float right; };
StripGains stripGains(const Strip& strip) noexcept;

// Parses "mono:CH[:option]..." or "stereo:L/R[:option]...", where an option
// is gain=DB, pan=P, mute, send=DB, send=off, mon=DB or mon=off.
// Channels are counted from 1, as users see them. The source is left at 0.
// Throws std::invalid_argument.
Strip parseStrip(const std::string& spec);

class Mixer {
public:
    // `sourceChannels[s]` is the channel count of source s. Throws
    // std::invalid_argument if a strip names a source or channel that does
    // not exist.
    Mixer(const std::vector<uint32_t>& sourceChannels, const std::vector<Strip>& strips);

    uint32_t sources() const noexcept { return static_cast<uint32_t>(sourceChannels_.size()); }
    uint32_t channels(uint32_t source) const noexcept { return sourceChannels_[source]; }

    // Realtime. `inputs[s]` holds `frames` interleaved frames of source s, or
    // is null while that source has nothing to give; its strips are then
    // left out. `out` receives `frames` interleaved stereo frames.
    //
    // A single stereo strip at 0 dB with centred balance copies its two source
    // channels through bit for bit.
    void process(const float* const* inputs, float* out, uint32_t frames) const noexcept;

private:
    struct Route { uint32_t source, sourceLeft, sourceRight; float gainLeft, gainRight; };

    std::vector<uint32_t>   sourceChannels_;
    std::vector<Route>      routes_;    // muted strips are left out
};

}   // namespace am
