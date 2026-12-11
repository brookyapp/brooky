// Session.h — input devices mixed into the virtual input, and into a monitor
// output, on the real HAL.
//
// Wires EngineCores between IO callbacks. The Send bus has one core: every
// input device's callback feeds it, and the hidden sink's callback, which is
// its master clock, pulls the mix. With monitoring there is a second core
// for the Monitor bus: the same input callbacks feed it too, and the monitor
// device's callback is its master clock.
//
// If the monitor device is also one of the inputs — an interface with a
// guitar plugged in and headphones on its own output — one callback both
// delivers what was recorded and takes what is to be played. That input
// reaches the headphones with no delay added by the engine: only the two IO
// buffers that the HAL puts between recording and playing in any program.
//
// Strips can be added, changed and removed while the session runs; the
// devices cannot: a different set of inputs or another monitor device needs
// a new Session.
//
// An input or monitor device that goes away (unplugged, Bluetooth out of
// range) does not end the session: that input falls silent, or the Monitor
// bus stops playing, and the rest goes on. When the device comes back with
// the same rate and channels, reopenInput() or reopenMonitor() attaches to it
// again while everything else keeps running.

#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "EngineCore.h"
#include "Hal.h"
#include "LoopProbe.h"
#include "StereoOut.h"

namespace am {

struct InputConfig {
    enum class Kind {
        Device,     // a real input device
        TestCoded,  // synthetic, on the Send bus's clock: the coded signal (Shared/TestSignal.h)
        TestTone,   // synthetic, at its own nominal rate and so resampled: two tones
    };

    Kind                kind = Kind::Device;
    std::string         device;             // Device: UID or part of the name
    uint32_t            testChannels = 0;   // TestCoded: 1…8
    double              testRate = 0.0;     // TestTone: nominal rate of the pretend device
    // Channels are those of this input; the strips' own `source` is ignored.
    // Empty: one stereo strip from channels 1/2, or a mono strip if the input
    // has a single channel — unless defaultStrip is false; then none, and
    // strips can be added later with Session::addStrip().
    std::vector<Strip>  strips;
    bool                defaultStrip = true;
};

struct SessionConfig {
    std::vector<InputConfig>    inputs;
    // IO buffer asked of the sink, in frames. Every other device is asked for
    // a buffer of the same duration at its own rate.
    uint32_t                    bufferFrames = 256;
    uint32_t                    slack = 128;
    // Where the Monitor bus plays: UID or part of the name of an output
    // device. Empty: no monitoring.
    std::string                 monitor;
    float                       monitorGainDb = 0.0f;
    // Instead of mixing, time the way from the monitor output back in through
    // the inputs (see LoopProbe.h). Needs `monitor`. Nothing is sent to the
    // virtual input meanwhile.
    bool                        measureLoop = false;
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

    // The Send bus.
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
    // Every strip, with `source` set to its input's index, in the order of
    // their ids. The strips given in the config have ids 0, 1, … in order.
    std::vector<Strip> strips() const;
    // Null for an id that has no strip.
    const Strip* strip(uint32_t id) const noexcept;

    // Changing strips while the session runs, or before it starts. Call from
    // one control thread at a time, never from an audio thread. A change
    // reaches both buses within one IO buffer and ramps in over 10 ms, so it
    // does not click. `source` is the input's index. Throw std::runtime_error
    // with a message meant for the user; nothing changes then.
    //
    // Adds a strip and returns its id.
    uint32_t addStrip(const Strip& strip);
    // Replaces the strip `id`: its gain, pan, mute, levels per bus, or its
    // channels, which then fade over from the old ones to the new.
    void setStrip(uint32_t id, const Strip& strip);
    // Fades the strip out and frees its id.
    void removeStrip(uint32_t id);

    // The Monitor bus. Everything below needs monitoring() to be true.
    bool monitoring() const noexcept { return monitorCore_ != nullptr; }
    EngineCore& monitorCore() noexcept { return *monitorCore_; }
    const DeviceInfo& monitor() const noexcept { return monitor_; }
    uint32_t monitorBufferFrames() const noexcept { return monitorBuffer_; }
    // The device channels the mix is played on, counted from 0.
    uint32_t monitorLeft() const noexcept { return monitorLeft_; }
    uint32_t monitorRight() const noexcept { return monitorRight_; }
    // True for the input that is the monitor device itself.
    bool playsMonitor(uint32_t index) const noexcept;
    // The part of the way from this input to the monitor output that is
    // spent in the computer, in milliseconds. The HAL hands over a recorded
    // block when it is complete, and wants a block to play one buffer ahead
    // of time. For the input that is the monitor device that is all: two
    // buffers. For any other input it is the engine's cushion for that
    // device plus the monitor device's one buffer.
    double monitorPathMs(uint32_t index) const noexcept;
    // The whole loop for this input, from a sound entering the input device
    // to its leaving the monitor device: the above plus what the two devices
    // report for their own part. An estimate; `measureLoop` measures.
    double monitorLoopMs(uint32_t index) const noexcept;
    // With measureLoop; null otherwise.
    const LoopProbe* loopProbe() const noexcept { return probe_.get(); }

    // Empty while the session can go on. Otherwise why it cannot — the
    // driver went away, or the monitor device that is also an input did — in
    // words meant for the user. The session has to be rebuilt then.
    std::string problem() const;

    // Whether a device is still the one the session was built with: false
    // once it went away or changed its sample rate. Always true for a
    // synthetic input, and for the monitor when not monitoring.
    bool inputPresent(uint32_t index) const;
    bool monitorPresent() const;
    // Attach again to a device that came back under the same UID, while the
    // session runs or before it starts. False, with nothing changed, when it
    // is not there yet or no longer matches (another rate or channel count):
    // the session has to be rebuilt for it then. Control thread only.
    bool reopenInput(uint32_t index);
    bool reopenMonitor();

    // How fast the input device runs relative to the bus's master clock, in
    // parts per million, as the HAL itself currently measures it. An
    // independent check on what the engine's drift controller learns. 0 until
    // both callbacks have run.
    double halDriftPPM(uint32_t index, Bus bus = Bus::Send) const noexcept;

private:
    struct Input;
    static constexpr uint32_t kMaxOutputBuffers = 64;

    static OSStatus captureProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                                AudioBufferList*, const AudioTimeStamp*, void*);
    static OSStatus sinkProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                             AudioBufferList*, const AudioTimeStamp*, void*);
    static OSStatus monitorProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                                AudioBufferList*, const AudioTimeStamp*, void*);
    void setUpMonitor(const SessionConfig& config);
    void capture(const Input& input, const float* interleaved, uint32_t frames, uint64_t nowNanos) noexcept;
    void generate(Input& input, uint32_t sinkFrames, uint64_t nowNanos) noexcept;
    void renderMonitor(const ChannelBuffer* buffers, uint32_t count, uint32_t offset, uint32_t frames,
                       uint64_t nowNanos) noexcept;
    void teardown() noexcept;

    DeviceInfo                          sink_;
    std::string                         driverVersion_;
    uint32_t                            sinkBuffer_ = 0;
    std::vector<std::unique_ptr<Input>> inputs_;
    std::vector<std::optional<Strip>>   strips_;        // by id; empty where removed
    bool                                measureLoop_ = false;
    std::unique_ptr<EngineCore>         core_;
    AudioDeviceIOProcID                 sinkProcID_ = nullptr;
    bool                                running_ = false;
    std::atomic<double>                 sinkRateScalar_{0.0};

    DeviceInfo                          monitor_;
    uint32_t                            monitorBuffer_ = 0;
    uint32_t                            monitorLeft_ = 0, monitorRight_ = 1;
    float                               monitorGain_ = 1.0f;
    std::unique_ptr<EngineCore>         monitorCore_;
    std::unique_ptr<LoopProbe>          probe_;
    Input*                              monitorInput_ = nullptr;    // the input that is the monitor device, if any
    AudioDeviceIOProcID                 monitorProcID_ = nullptr;   // only when no input is
    bool                                monitorStarted_ = false;
    std::unique_ptr<float[]>            monitorScratch_;            // the monitor device's IO thread only
    std::atomic<double>                 monitorRateScalar_{0.0};
};

}   // namespace am
