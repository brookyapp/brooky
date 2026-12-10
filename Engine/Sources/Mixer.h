// Mixer.h — strips and the stereo Send bus.
//
// A strip takes one channel (mono) or any two channels (stereo) of the input
// device and places them in the stereo mix. A stereo strip never blends its
// two sides: left stays left and right stays right.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace am {

struct Strip {
    enum class Kind : uint8_t { Mono, Stereo };

    Kind        kind = Kind::Mono;
    uint32_t    left = 0;       // source channel, counted from 0; a mono strip's only channel
    uint32_t    right = 0;      // source channel of a stereo strip's right side
    float       gainDb = 0.0f;
    float       pan = 0.0f;     // -1 left … 0 centre … +1 right; balance for stereo strips
    bool        mute = false;
};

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

// Parses "mono:CH[:gain=DB][:pan=P][:mute]" or "stereo:L/R[:gain=DB][:pan=P][:mute]".
// Channels are counted from 1, as users see them. Throws std::invalid_argument.
Strip parseStrip(const std::string& spec);

class Mixer {
public:
    // Throws std::invalid_argument if a strip names a channel the input lacks.
    Mixer(uint32_t inputChannels, const std::vector<Strip>& strips);

    uint32_t inputChannels() const noexcept { return inputChannels_; }

    // Realtime. `in` holds `frames` interleaved frames of inputChannels();
    // `out` receives `frames` interleaved stereo frames.
    //
    // A single stereo strip at 0 dB with centred balance copies its two source
    // channels through bit for bit.
    void process(const float* in, float* out, uint32_t frames) const noexcept;

private:
    struct Route { uint32_t sourceLeft, sourceRight; float gainLeft, gainRight; };

    uint32_t            inputChannels_;
    std::vector<Route>  routes_;    // muted strips are left out
};

}   // namespace am
