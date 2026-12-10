// Session.h — one input device mixed into the virtual input, on the real HAL.
//
// Wires an EngineCore between two IO callbacks: the input device's, which
// feeds the capture side, and the hidden sink's, which is the master clock and
// pulls the mix.

#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "EngineCore.h"
#include "Hal.h"

namespace am {

struct SessionConfig {
    // UID or part of the name of the input device. Ignored when testChannels > 0.
    std::string         input;
    // > 0: no device; a synthetic source of this many channels carrying the
    // coded test signal (Shared/TestSignal.h), generated on the master clock.
    uint32_t            testChannels = 0;
    // Empty: one stereo strip from channels 1/2, or a mono strip if the input
    // has a single channel.
    std::vector<Strip>  strips;
    uint32_t            bufferFrames = 256;     // IO buffer asked of both devices
    uint32_t            slack = 128;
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
    // id is kAudioObjectUnknown for the synthetic source.
    const DeviceInfo& input() const noexcept { return input_; }
    const std::vector<Strip>& strips() const noexcept { return strips_; }
    uint32_t sinkBufferFrames() const noexcept { return sinkBuffer_; }
    uint32_t inputBufferFrames() const noexcept { return inputBuffer_; }
    // Version of the loaded driver; empty for drivers older than 0.1.0's
    // version property.
    const std::string& driverVersion() const noexcept { return driverVersion_; }

    // False once a device has gone away (unplugged, or coreaudiod restarted).
    bool devicesAlive() const;

    // How fast the input device runs relative to the master clock, in parts
    // per million, as the HAL currently measures it. Positive: the input is
    // faster and the FIFO fills up. 0 until both callbacks have run.
    double driftPPM() const noexcept;

private:
    static OSStatus captureProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                                AudioBufferList*, const AudioTimeStamp*, void*);
    static OSStatus sinkProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                             AudioBufferList*, const AudioTimeStamp*, void*);

    DeviceInfo                  sink_;
    DeviceInfo                  input_;
    std::vector<Strip>          strips_;
    std::string                 driverVersion_;
    uint32_t                    sinkBuffer_ = 0;
    uint32_t                    inputBuffer_ = 0;
    uint32_t                    channels_ = 0;
    bool                        synthetic_ = false;

    std::unique_ptr<EngineCore> core_;
    std::unique_ptr<float[]>    scratch_;           // one IO thread only: capture, or sink when synthetic
    uint64_t                    syntheticFrame_ = 0;

    AudioDeviceIOProcID         captureProcID_ = nullptr;
    AudioDeviceIOProcID         sinkProcID_ = nullptr;
    bool                        running_ = false;

    std::atomic<double>         inputRateScalar_{0.0};
    std::atomic<double>         sinkRateScalar_{0.0};
};

}   // namespace am
