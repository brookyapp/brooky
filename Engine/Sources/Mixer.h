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

#include <atomic>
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

// Mixes the strips of a bus. The strips can be changed while audio runs.
//
// A bus has kMaxStrips slots; a strip lives in one of them. The control
// thread changes a slot with setStrip() or empties it with clearStrip(); the
// audio thread picks the change up at its next block. Neither side waits for
// the other or allocates: the control thread fills a spare copy of the whole
// table and swaps it in (a triple buffer), and the audio thread takes the
// newest copy when there is one.
//
// Changes are never applied in one step, which would click. Every slot's two
// gains move to their new values in a straight line over rampFrames frames.
// A strip that is muted, switched off or removed fades out; a new strip
// fades in. A strip whose channels change fades out on the old channels and
// in on the new ones. Once a ramp is over the gains are exactly the values
// asked for, so a stereo strip at unity is bit for bit again.
class Mixer {
public:
    static constexpr uint32_t kMaxStrips = 64;
    static constexpr uint32_t kDefaultRampFrames = 480;   // 10 ms at 48 kHz

    // `sourceChannels[s]` is the channel count of source s. The strips take
    // slots 0, 1, … and are in effect from the first frame, without a ramp.
    // Throws std::invalid_argument if a strip names a source or channel that
    // does not exist, or if there are more than kMaxStrips.
    Mixer(const std::vector<uint32_t>& sourceChannels, const std::vector<Strip>& strips,
          uint32_t rampFrames = kDefaultRampFrames);

    Mixer(const Mixer&) = delete;
    Mixer& operator=(const Mixer&) = delete;

    uint32_t sources() const noexcept { return static_cast<uint32_t>(sourceChannels_.size()); }
    uint32_t channels(uint32_t source) const noexcept { return sourceChannels_[source]; }
    uint32_t rampFrames() const noexcept { return rampFrames_; }

    // Control thread: one at a time, never the audio thread. Puts `strip`
    // into `slot`, replacing whatever was there. Throws std::invalid_argument
    // for a slot, source or channel that does not exist; nothing changes then.
    void setStrip(uint32_t slot, const Strip& strip);
    // Control thread. Empties the slot: its strip fades out.
    void clearStrip(uint32_t slot);

    // Realtime, one thread. `inputs[s]` holds `frames` interleaved frames of
    // source s, or is null while that source has nothing to give; its strips
    // are then left out, though their ramps go on. `out` receives `frames`
    // interleaved stereo frames.
    //
    // A single stereo strip at 0 dB with centred balance copies its two source
    // channels through bit for bit.
    void process(const float* const* inputs, float* out, uint32_t frames) noexcept;

private:
    // What a slot should be doing, as the control thread last said.
    struct Target {
        bool     used = false;
        uint32_t source = 0, left = 0, right = 0;
        float    gainLeft = 0.0f, gainRight = 0.0f;     // 0 for a muted strip
    };
    struct Table { Target slots[kMaxStrips]; };

    // What a slot is doing; the audio thread only.
    struct Live {
        bool     routed = false;            // has channels and may be heard
        uint32_t source = 0, left = 0, right = 0;
        float    gainLeft = 0.0f, gainRight = 0.0f;
        float    toLeft = 0.0f, toRight = 0.0f;         // where the ramp ends
        float    fromLeft = 0.0f, fromRight = 0.0f;     // where it started
        uint32_t done = 0, length = 0;                  // frames of the ramp gone, and in all
    };

    static Target targetFor(const Strip& strip) noexcept;
    void check(uint32_t slot, const Strip& strip) const;
    void publish() noexcept;
    const Table& latest() noexcept;
    void mixSlot(Live& live, const float* in, float* out, uint32_t frames, bool first) const noexcept;

    const std::vector<uint32_t> sourceChannels_;
    const uint32_t              rampFrames_;

    Table                       wanted_;        // control thread: the table as it should be
    Table                       tables_[3];     // the triple buffer
    uint32_t                    back_ = 0;      // control thread's spare copy
    uint32_t                    front_ = 1;     // audio thread's copy
    std::atomic<uint32_t>       middle_{2};     // the copy in between; kFresh when newer than front_
    static constexpr uint32_t   kFresh = 4;

    Live                        live_[kMaxStrips];
};

}   // namespace am
