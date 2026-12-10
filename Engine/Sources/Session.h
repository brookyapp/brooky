// Session.h — input devices mixed into the virtual input, on the real HAL.
//
// Wires an EngineCore between IO callbacks: one per input device, feeding the
// capture side, and the hidden sink's, which is the master clock and pulls
// the mix.

#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "EngineCore.h"
#include "Hal.h"

namespace am {

struct InputConfig {
    enum class Kind {
        Device,     // a real input device
        TestCoded,  // synthetic, on the master clock: the coded signal (Shared/TestSignal.h)
        TestTone,   // synthetic, at its own nominal rate and so resampled: two tones
    };

    Kind                kind = Kind::Device;
    std::string         device;             // Device: UID or part of the name
    uint32_t            testChannels = 0;   // TestCoded: 1…8
    double              testRate = 0.0;     // TestTone: nominal rate of the pretend device
    // Channels are those of this input; the strips' own `source` is ignored.
    // Empty: one stereo strip from channels 1/2, or a mono strip if the input
    // has a single channel.
    std::vector<Strip>  strips;
};

struct SessionConfig {
    std::vector<InputConfig>    inputs;
    // IO buffer asked of the sink, in frames. Each input device is asked for
    // a buffer of the same duration at its own rate.
    uint32_t                    bufferFrames = 256;
    uint32_t                    slack = 128;
};

class Session {
public:
    // Finds the devices and prepares everything. Throws std::runtime_error
    // with a message meant for the user.
    explicit Session(const SessionConfig& config);
    ~Session();

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    void start();
    void stop() noexcept;

    EngineCore& core() noexcept { return *core_; }
    const DeviceInfo& sink() const noexcept { return sink_; }
    uint32_t sinkBufferFrames() const noexcept { return sinkBuffer_; }
    // Version of the loaded driver; empty for drivers older than 0.1.0's
    // version property.
    const std::string& driverVersion() const noexcept { return driverVersion_; }

    uint32_t inputs() const noexcept { return static_cast<uint32_t>(inputs_.size()); }
    // id is kAudioObjectUnknown for a synthetic source.
    const DeviceInfo& input(uint32_t index) const noexcept;
    uint32_t inputBufferFrames(uint32_t index) const noexcept;
    // Every strip, with `source` set to its input's index.
    const std::vector<Strip>& strips() const noexcept { return strips_; }

    // Empty while all is well. Otherwise what stopped being true since the
    // start — a device was unplugged or changed its sample rate — in words
    // meant for the user. The session has to be rebuilt then.
    std::string problem() const;

    // How fast the input device runs relative to the master clock, in parts
    // per million, as the HAL itself currently measures it. An independent
    // check on what the engine's drift controller learns. 0 until both
    // callbacks have run, and for synthetic sources.
    double halDriftPPM(uint32_t index) const noexcept;

private:
    struct Input;

    static OSStatus captureProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                                AudioBufferList*, const AudioTimeStamp*, void*);
    static OSStatus sinkProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                             AudioBufferList*, const AudioTimeStamp*, void*);
    void generate(Input& input, uint32_t sinkFrames, uint64_t nowNanos) noexcept;
    void teardown() noexcept;

    DeviceInfo                          sink_;
    std::string                         driverVersion_;
    uint32_t                            sinkBuffer_ = 0;
    std::vector<std::unique_ptr<Input>> inputs_;
    std::vector<Strip>                  strips_;
    std::unique_ptr<EngineCore>         core_;
    AudioDeviceIOProcID                 sinkProcID_ = nullptr;
    bool                                running_ = false;
    std::atomic<double>                 sinkRateScalar_{0.0};
};

}   // namespace am
