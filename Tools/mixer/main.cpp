// mixer — the engine as a command-line tool.
//
//   mixer devices
//   mixer run INPUT [--strip SPEC]... [INPUT [--strip SPEC]...]... [--monitor DEVICE] [options]
//   mixer loop INPUT [--strip SPEC]... --monitor DEVICE [options]
//
// An INPUT is one of
//   --input <UID or part of name>    a real input device
//   --test-input <channels>          the coded test signal, for exact routing checks
//   --test-tone <rate>               two test tones from a pretend device at <rate> Hz
//
// `run` captures the inputs, each at its own rate and on its own clock, mixes
// their strips into stereo and plays the result into the hidden "Audio Mixer
// Sink"; any app can then record it from "Audio Mixer Out". With --monitor a
// second mix of the same strips, at its own levels, plays on headphones or
// speakers. It runs until interrupted or for --seconds.
//
// `loop` measures the monitoring delay: it plays a few short test sounds on
// the monitor device and times how long they take to come back in through
// the inputs.
//
// Capturing from a device needs microphone permission for the app this tool
// is started from (Terminal, an IDE, ...). Without it macOS delivers silence.

#include <algorithm>
#include <csignal>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

#include "Identity.h"
#include "Session.h"

using namespace am;

namespace {

volatile std::sig_atomic_t gInterrupted = 0;

void onSignal(int) { gInterrupted = 1; }

void usage(std::FILE* out)
{
    std::fputs(
        "usage:\n"
        "  mixer devices\n"
        "  mixer run INPUT [--strip SPEC]... [INPUT [--strip SPEC]...]... [--monitor DEVICE] [options]\n"
        "  mixer loop INPUT [--strip SPEC]... --monitor DEVICE [options]\n"
        "\n"
        "inputs (several can be mixed; each keeps its own sample rate and clock):\n"
        "  --input <UID or part of name>           a real input device\n"
        "  --test-input <channels>                 coded test signal, for exact routing checks\n"
        "  --test-tone <rate>                      two test tones from a pretend device at <rate> Hz\n"
        "\n"
        "strips belong to the input before them (channels count from 1;\n"
        "default: stereo:1/2, or mono:1 for a one-channel input):\n"
        "  mono:CH[:OPTION]...                     one channel\n"
        "  stereo:L/R[:OPTION]...                  any two channels, kept apart\n"
        "strip options:\n"
        "  gain=DB  pan=P  mute                    pan -1 left .. 0 centre .. 1 right (balance for stereo)\n"
        "  send=DB  send=off                       its level in what apps record, or keep it out of that\n"
        "  mon=DB   mon=off                        its level in the monitor mix, or keep it out of that\n"
        "\n"
        "monitoring:\n"
        "  --monitor <UID or part of name>         also play the mix on this output device\n"
        "  --monitor-gain DB                       level of everything played there (default 0)\n"
        "  An input that is the monitor device itself (an interface with headphones on it)\n"
        "  is heard without added delay. A microphone near monitor speakers will feed back:\n"
        "  give its strip mon=off.\n"
        "\n"
        "options:\n"
        "  --buffer N     IO buffer in frames at the mix's rate (default 256)\n"
        "  --slack N      extra cushion per input in frames (default 128)\n"
        "  --seconds S    stop after S seconds (default: run until Ctrl-C)\n"
        "  --quiet        no status lines every second\n"
        "\n"
        "examples:\n"
        "  stereo guitar from an 8-channel interface plus a separate microphone,\n"
        "  heard on the interface's headphones, the voice kept out of them:\n"
        "    mixer run --input \"HX Stomp\" --strip stereo:1/2 --input \"MacBook\" --strip mono:1:gain=-6:mon=off \\\n"
        "              --monitor \"HX Stomp\"\n"
        "  how long from the microphone to the speakers (plays six short chirps):\n"
        "    mixer loop --input \"MacBook\" --monitor \"Speakers\"\n", out);
}

int listCommand()
{
    std::printf("%3s %3s %7s  %-11s %-34s %s\n", "in", "out", "rate", "type", "name", "UID");
    for (const DeviceInfo& d : listDevices()) {
        std::printf("%3u %3u %7.0f  %-11s %-34s %s\n", d.inputChannels, d.outputChannels, d.sampleRate,
                    transportName(d.transport), d.name.c_str(), d.uid.c_str());
    }
    if (const auto sink = deviceForUID(AM_SINK_UID)) {
        const std::string version = firmwareVersion(sink->id);
        std::printf("\n\"%s\" (hidden) is installed, driver version %s.\n", AM_SINK_NAME,
                    version.empty() ? "older than this build" : version.c_str());
    } else {
        std::printf("\nThe Audio Mixer driver is not installed; run `make install-driver`.\n");
    }
    return 0;
}

uint32_t parseCount(const char* option, const char* text, uint32_t low, uint32_t high)
{
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || value < low || value > high) {
        throw std::invalid_argument(std::string(option) + " must be " + std::to_string(low) + ".." + std::to_string(high));
    }
    return static_cast<uint32_t>(value);
}

std::string level(float peak)
{
    if (peak <= 0.0f) { return "  -inf"; }
    char text[16];
    std::snprintf(text, sizeof(text), "%6.1f", 20.0 * std::log10(static_cast<double>(peak)));
    return text;
}

std::string describe(const Strip& strip)
{
    char text[96];
    if (strip.kind == Strip::Kind::Stereo) {
        std::snprintf(text, sizeof(text), "stereo %u/%u", strip.left + 1, strip.right + 1);
    } else {
        std::snprintf(text, sizeof(text), "mono %u", strip.left + 1);
    }
    std::string out = text;
    std::snprintf(text, sizeof(text), ", %+.1f dB, pan %+.2f%s", static_cast<double>(strip.gainDb),
                  static_cast<double>(strip.pan), strip.mute ? ", muted" : "");
    out += text;
    // Only what differs from "in both mixes at the strip's own level".
    const auto bus = [&](const char* name, bool fed, float db) {
        if (!fed) { out += std::string(", ") + name + " off"; return; }
        if (db == 0.0f) { return; }
        std::snprintf(text, sizeof(text), ", %s %+.1f dB", name, static_cast<double>(db));
        out += text;
    };
    bus("send", strip.send, strip.sendDb);
    bus("monitor", strip.monitor, strip.monitorDb);
    return out;
}

double parseDb(const char* option, const char* text)
{
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0' || !(value >= -120.0 && value <= 24.0)) {
        throw std::invalid_argument(std::string(option) + " must be -120..24 dB");
    }
    return value;
}

// How one input stands against one bus's clock.
std::string clockText(EngineCore& core, uint32_t n, const SourceStats& s, double hal, const char* master)
{
    char text[96];
    if (core.resampled(n)) {
        // off: frames waiting beyond the intended cushion, now and the
        // furthest this second. rate: the device against the bus's clock
        // as the engine learned it, and as the HAL reports it.
        std::snprintf(text, sizeof(text), "off %+6.1f max %5.1f | rate %+7.1f ppm, HAL %+7.1f", s.errorFrames,
                      static_cast<double>(core.takeErrorPeak(n)), s.driftPPM, hal);
    } else {
        std::snprintf(text, sizeof(text), "on %s clock", master);
    }
    return text;
}

uint64_t sum(const EngineCore& core, uint64_t SourceStats::*field)
{
    uint64_t total = 0;
    for (uint32_t i = 0; i < core.sources(); ++i) { total += core.stats(i).*field; }
    return total;
}

struct Options {
    SessionConfig   config;
    uint32_t        seconds = 0;
    bool            quiet = false;
};

Options parseOptions(int argc, char** argv)
{
    Options options;
    SessionConfig& config = options.config;
    for (int i = 0; i < argc; ++i) {
        const std::string option = argv[i];
        const auto value = [&]() -> const char* {
            if (i + 1 >= argc) { throw std::invalid_argument(option + " needs a value"); }
            return argv[++i];
        };
        if (option == "--input") {
            InputConfig input;
            input.device = value();
            config.inputs.push_back(input);
        } else if (option == "--test-input") {
            InputConfig input;
            input.kind = InputConfig::Kind::TestCoded;
            input.testChannels = parseCount("--test-input", value(), 1, 8);
            config.inputs.push_back(input);
        } else if (option == "--test-tone") {
            InputConfig input;
            input.kind = InputConfig::Kind::TestTone;
            input.testRate = parseCount("--test-tone", value(), 8000, 192000);
            config.inputs.push_back(input);
        } else if (option == "--strip") {
            const Strip strip = parseStrip(value());
            if (config.inputs.empty()) { throw std::invalid_argument("--strip has to follow the input it takes its channels from"); }
            config.inputs.back().strips.push_back(strip);
        }
        else if (option == "--monitor") { config.monitor = value(); }
        else if (option == "--monitor-gain") { config.monitorGainDb = static_cast<float>(parseDb("--monitor-gain", value())); }
        else if (option == "--buffer") { config.bufferFrames = parseCount("--buffer", value(), 16, 4096); }
        else if (option == "--slack") { config.slack = parseCount("--slack", value(), 0, 4096); }
        else if (option == "--seconds") { options.seconds = parseCount("--seconds", value(), 1, 7 * 24 * 3600); }
        else if (option == "--quiet") { options.quiet = true; }
        else { throw std::invalid_argument("unknown option " + option); }
    }
    if (config.inputs.empty()) { throw std::invalid_argument("give at least one --input, --test-input or --test-tone"); }
    if (config.monitor.empty() && config.monitorGainDb != 0.0f) {
        throw std::invalid_argument("--monitor-gain needs --monitor");
    }
    return options;
}

// What the session was built from, one device a line.
void describeSession(Session& session)
{
    EngineCore& core = session.core();
    const uint32_t sinkBuffer = session.sinkBufferFrames();
    for (uint32_t n = 0; n < session.inputs(); ++n) {
        const DeviceInfo& info = session.input(n);
        const uint32_t channels = core.channels(n);
        std::printf("input %u: %s, %u channel%s, %.0f Hz, buffer %u; %s, %.1f ms through the engine\n", n + 1,
                    info.name.c_str(), channels, channels == 1 ? "" : "s", info.sampleRate, session.inputBufferFrames(n),
                    core.resampled(n) ? "own clock, resampled" : "on the mix's clock, passed through",
                    core.targetLatencyMs(n, sinkBuffer));
        for (const Strip& strip : session.strips()) {
            if (strip.source == n) { std::printf("  strip: %s\n", describe(strip).c_str()); }
        }
        if (session.monitoring()) {
            std::printf("  to the monitor: %s; %.1f ms in the computer, about %.1f ms from sound in to sound out\n",
                        session.playsMonitor(n) ? "the same device, passed straight through" : "resampled to the monitor's clock",
                        session.monitorPathMs(n), session.monitorLoopMs(n));
        }
    }
    std::printf("output:  %s -> %s, %.0f Hz, buffer %u\n", AM_SINK_NAME, AM_OUT_NAME, session.sink().sampleRate, sinkBuffer);
    if (session.monitoring()) {
        const DeviceInfo& monitor = session.monitor();
        char channels[32];
        if (session.monitorLeft() == session.monitorRight()) {
            std::snprintf(channels, sizeof(channels), "channel %u (both sides summed)", session.monitorLeft() + 1);
        } else {
            std::snprintf(channels, sizeof(channels), "channels %u/%u", session.monitorLeft() + 1, session.monitorRight() + 1);
        }
        std::printf("monitor: %s, %.0f Hz, buffer %u, %s\n", monitor.name.c_str(), monitor.sampleRate,
                    session.monitorBufferFrames(), channels);
    }
    if (session.driverVersion() != AM_DRIVER_VERSION) {
        std::printf("note:    the installed driver is %s, this build ships %s; `make install-driver` updates it\n",
                    session.driverVersion().empty() ? "older" : session.driverVersion().c_str(), AM_DRIVER_VERSION);
    }
    std::fflush(stdout);
}

int runCommand(int argc, char** argv)
{
    const Options options = parseOptions(argc, argv);
    const bool quiet = options.quiet;

    Session session(options.config);
    EngineCore& core = session.core();
    EngineCore* monitor = session.monitoring() ? &session.monitorCore() : nullptr;
    const uint32_t inputs = session.inputs();
    describeSession(session);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    session.start();

    std::string problem;
    std::vector<uint32_t> silentSeconds(inputs, 0);
    for (uint32_t elapsed = 0; !gInterrupted && (options.seconds == 0 || elapsed < options.seconds); ++elapsed) {
        sleep(1);
        problem = session.problem();
        if (!problem.empty()) { break; }

        for (uint32_t n = 0; n < inputs; ++n) {
            const SourceStats s = core.stats(n);
            std::string levels;
            float loudest = 0.0f;
            for (uint32_t c = 0; c < core.channels(n); ++c) {
                const float peak = core.takeInputPeak(n, c);
                loudest = std::max(loudest, peak);
                levels += level(peak);
            }
            const std::string clock = clockText(core, n, s, session.halDriftPPM(n), "the mix's");
            const bool device = session.input(n).id != kAudioObjectUnknown;
            silentSeconds[n] = (loudest > 0.0f || !device) ? 0 : silentSeconds[n] + 1;
            std::string monitorLine;
            if (monitor != nullptr) {
                const SourceStats m = monitor->stats(n);
                char text[200];
                std::snprintf(text, sizeof(text), "    mon %s wait %5u | %s | gaps %llu skips %llu\n", m.primed ? "run " : "hold",
                              m.fill, clockText(*monitor, n, m, session.halDriftPPM(n, Bus::Monitor), "the monitor's").c_str(),
                              static_cast<unsigned long long>(m.underruns), static_cast<unsigned long long>(m.trims));
                monitorLine = text;
            }
            if (quiet) { continue; }

            std::printf("[%u] %s wait %5u | %s | gaps %llu skips %llu | in dBFS%s\n%s", n + 1, s.primed ? "run " : "hold",
                        s.fill, clock.c_str(), static_cast<unsigned long long>(s.underruns),
                        static_cast<unsigned long long>(s.trims), levels.c_str(), monitorLine.c_str());
            if (silentSeconds[n] == 3) {
                std::printf("note: \"%s\" has been digitally silent for 3 s. If it should not be, check that the app you\n"
                            "      started this from has microphone access (System Settings > Privacy & Security).\n",
                            session.input(n).name.c_str());
            }
        }
        std::string mixes = "    mix dBFS L" + level(core.takeMixPeak(0));
        mixes += " R" + level(core.takeMixPeak(1));
        if (monitor != nullptr) {
            mixes += " | monitor dBFS L" + level(monitor->takeMixPeak(0));
            mixes += " R" + level(monitor->takeMixPeak(1));
        }
        if (!quiet) {
            std::printf("%s\n", mixes.c_str());
            std::fflush(stdout);
        }
    }
    session.stop();

    const auto summary = [&](EngineCore& bus, const char* what) {
        for (uint32_t n = 0; n < inputs; ++n) {
            const SourceStats s = bus.stats(n);
            std::printf("input %u%s: captured %llu frames; in the mix for %llu frames, held back for %llu; %llu gaps, "
                        "%llu skips (%llu frames), %llu dropped\n", n + 1, what,
                        static_cast<unsigned long long>(s.capturedFrames), static_cast<unsigned long long>(s.mixedFrames),
                        static_cast<unsigned long long>(s.silentFrames), static_cast<unsigned long long>(s.underruns),
                        static_cast<unsigned long long>(s.trims), static_cast<unsigned long long>(s.trimmedFrames),
                        static_cast<unsigned long long>(s.droppedFrames));
        }
    };
    summary(core, "");
    uint64_t gaps = sum(core, &SourceStats::underruns), skips = sum(core, &SourceStats::trims);
    if (monitor != nullptr) {
        summary(*monitor, " to the monitor");
        gaps += sum(*monitor, &SourceStats::underruns);
        skips += sum(*monitor, &SourceStats::trims);
    }
    std::printf("total: %llu gaps, %llu skips\n", static_cast<unsigned long long>(gaps), static_cast<unsigned long long>(skips));
    if (!problem.empty()) {
        std::fprintf(stderr, "error: %s\n", problem.c_str());
        return 1;
    }
    return 0;
}

// Plays test sounds on the monitor device and times their way back in.
int loopCommand(int argc, char** argv)
{
    Options options = parseOptions(argc, argv);
    if (options.config.monitor.empty()) { throw std::invalid_argument("loop needs --monitor: the device that plays the test sound"); }
    if (options.seconds != 0) { throw std::invalid_argument("loop runs for as long as it needs; --seconds does not apply"); }
    options.config.measureLoop = true;

    Session session(options.config);
    const LoopProbe& probe = *session.loopProbe();
    describeSession(session);
    std::printf("loop:    playing test sounds on \"%s\" and listening on the input%s for %.1f s\n", session.monitor().name.c_str(),
                session.inputs() == 1 ? "" : "s", probe.seconds());
    std::fflush(stdout);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    session.start();
    // The devices take a moment to start; allow for that, but not for ever.
    std::string problem;
    for (uint32_t waited = 0; !gInterrupted && !probe.finished() && problem.empty(); ++waited) {
        usleep(100 * 1000);
        if (waited % 10 == 9) { problem = session.problem(); }
        if (waited > static_cast<uint32_t>(probe.seconds() * 10.0) + 100) { problem = "the monitor device is not asking for audio"; }
    }
    session.stop();
    if (!problem.empty()) {
        std::fprintf(stderr, "error: %s\n", problem.c_str());
        return 1;
    }
    if (!probe.finished()) { return 1; }

    const LoopProbe::Result result = probe.analyse();
    if (result.heard == 0) {
        std::printf("loop:    none of the %u test sounds came back.\n"
                    "         Is there a way from \"%s\" to an input (speakers to a microphone, or a cable from an output\n"
                    "         to an input), is the input's strip in the monitor mix, and is the sound loud enough\n"
                    "         (--monitor-gain)? Without microphone access macOS delivers silence.\n",
                    result.sent, session.monitor().name.c_str());
        return 1;
    }
    std::printf("loop:    %u of %u heard, %.1f dB quieter than they were sent\n", result.heard, result.sent, -result.levelDb);
    std::printf("loop:    %.2f ms from the monitor output back into the monitor mix (they agree within %.2f ms)\n",
                result.milliseconds, result.spreadMs);
    std::printf("         That is what a sound takes from entering the input to leaving the monitor output,\n"
                "         plus its way through the air or the cable.\n");
    return result.heard * 2 > result.sent ? 0 : 1;
}

}   // namespace

int main(int argc, char** argv)
{
    try {
        if (argc >= 2 && std::strcmp(argv[1], "devices") == 0 && argc == 2) { return listCommand(); }
        if (argc >= 2 && std::strcmp(argv[1], "run") == 0) { return runCommand(argc - 2, argv + 2); }
        if (argc >= 2 && std::strcmp(argv[1], "loop") == 0) { return loopCommand(argc - 2, argv + 2); }
        if (argc == 2 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) { usage(stdout); return 0; }
        usage(stderr);
        return 2;
    } catch (const std::invalid_argument& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
}
