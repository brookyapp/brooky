// mixer — the engine as a command-line tool.
//
//   mixer devices
//   mixer run INPUT [--strip SPEC]... [INPUT [--strip SPEC]...]... [options]
//
// An INPUT is one of
//   --input <UID or part of name>    a real input device
//   --test-input <channels>          the coded test signal, for exact routing checks
//   --test-tone <rate>               two test tones from a pretend device at <rate> Hz
//
// `run` captures the inputs, each at its own rate and on its own clock, mixes
// their strips into stereo and plays the result into the hidden "Audio Mixer
// Sink"; any app can then record it from "Audio Mixer Out". It runs until
// interrupted or for --seconds.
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
        "  mixer run INPUT [--strip SPEC]... [INPUT [--strip SPEC]...]... [options]\n"
        "\n"
        "inputs (several can be mixed; each keeps its own sample rate and clock):\n"
        "  --input <UID or part of name>           a real input device\n"
        "  --test-input <channels>                 coded test signal, for exact routing checks\n"
        "  --test-tone <rate>                      two test tones from a pretend device at <rate> Hz\n"
        "\n"
        "strips belong to the input before them (channels count from 1;\n"
        "default: stereo:1/2, or mono:1 for a one-channel input):\n"
        "  mono:CH[:gain=DB][:pan=P][:mute]        pan -1 left .. 0 centre .. 1 right\n"
        "  stereo:L/R[:gain=DB][:pan=P][:mute]     any two channels; pan is balance\n"
        "\n"
        "options:\n"
        "  --buffer N     IO buffer in frames at the mix's rate (default 256)\n"
        "  --slack N      extra cushion per input in frames (default 128)\n"
        "  --seconds S    stop after S seconds (default: run until Ctrl-C)\n"
        "  --quiet        no status lines every second\n"
        "\n"
        "example: stereo guitar from an 8-channel interface plus a separate microphone\n"
        "  mixer run --input \"HX Stomp\" --strip stereo:1/2 --input \"MacBook\" --strip mono:1:gain=-6\n", out);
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
    return out + text;
}

uint64_t sum(const EngineCore& core, uint64_t SourceStats::*field)
{
    uint64_t total = 0;
    for (uint32_t i = 0; i < core.sources(); ++i) { total += core.stats(i).*field; }
    return total;
}

int runCommand(int argc, char** argv)
{
    SessionConfig config;
    uint32_t seconds = 0;
    bool quiet = false;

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
        else if (option == "--buffer") { config.bufferFrames = parseCount("--buffer", value(), 16, 4096); }
        else if (option == "--slack") { config.slack = parseCount("--slack", value(), 0, 4096); }
        else if (option == "--seconds") { seconds = parseCount("--seconds", value(), 1, 7 * 24 * 3600); }
        else if (option == "--quiet") { quiet = true; }
        else { throw std::invalid_argument("unknown option " + option); }
    }
    if (config.inputs.empty()) { throw std::invalid_argument("give at least one --input, --test-input or --test-tone"); }

    Session session(config);
    EngineCore& core = session.core();
    const uint32_t inputs = session.inputs();
    const uint32_t sinkBuffer = session.sinkBufferFrames();

    for (uint32_t n = 0; n < inputs; ++n) {
        const DeviceInfo& info = session.input(n);
        const uint32_t channels = core.channels(n);
        std::printf("input %u: %s, %u channel%s, %.0f Hz, buffer %u; %s, %.1f ms through the engine\n", n + 1,
                    info.name.c_str(), channels, channels == 1 ? "" : "s", info.sampleRate, session.inputBufferFrames(n),
                    core.resampled(n) ? "own clock, resampled" : "on the mix's clock, passed through",
                    core.targetLatencyMs(n, sinkBuffer));
        for (const Strip& strip : session.strips()) {
            if (strip.source == n) { std::printf("  strip: %s\n", describe(strip).c_str()); }
        }
    }
    std::printf("output:  %s -> %s, %.0f Hz, buffer %u\n", AM_SINK_NAME, AM_OUT_NAME, session.sink().sampleRate, sinkBuffer);
    if (session.driverVersion() != AM_DRIVER_VERSION) {
        std::printf("note:    the installed driver is %s, this build ships %s; `make install-driver` updates it\n",
                    session.driverVersion().empty() ? "older" : session.driverVersion().c_str(), AM_DRIVER_VERSION);
    }
    std::fflush(stdout);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    session.start();

    std::string problem;
    std::vector<uint32_t> silentSeconds(inputs, 0);
    for (uint32_t elapsed = 0; !gInterrupted && (seconds == 0 || elapsed < seconds); ++elapsed) {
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
            const float errorPeak = core.takeErrorPeak(n);
            const bool device = session.input(n).id != kAudioObjectUnknown;
            silentSeconds[n] = (loudest > 0.0f || !device) ? 0 : silentSeconds[n] + 1;
            if (quiet) { continue; }

            char clock[96];
            if (core.resampled(n)) {
                // off: frames waiting beyond the intended cushion, now and the
                // furthest this second. rate: the device against the mix's
                // clock as the engine learned it, and as the HAL reports it.
                std::snprintf(clock, sizeof(clock), "off %+6.1f max %5.1f | rate %+7.1f ppm, HAL %+7.1f", s.errorFrames,
                              static_cast<double>(errorPeak), s.driftPPM, session.halDriftPPM(n));
            } else {
                std::snprintf(clock, sizeof(clock), "on the mix's clock");
            }
            std::printf("[%u] %s wait %5u | %s | gaps %llu skips %llu | in dBFS%s\n", n + 1, s.primed ? "run " : "hold",
                        s.fill, clock, static_cast<unsigned long long>(s.underruns),
                        static_cast<unsigned long long>(s.trims), levels.c_str());
            if (silentSeconds[n] == 3) {
                std::printf("note: \"%s\" has been digitally silent for 3 s. If it should not be, check that the app you\n"
                            "      started this from has microphone access (System Settings > Privacy & Security).\n",
                            session.input(n).name.c_str());
            }
        }
        const std::string left = level(core.takeSendPeak(0)), right = level(core.takeSendPeak(1));
        if (!quiet) {
            std::printf("    mix dBFS L%s R%s\n", left.c_str(), right.c_str());
            std::fflush(stdout);
        }
    }
    session.stop();

    for (uint32_t n = 0; n < inputs; ++n) {
        const SourceStats s = core.stats(n);
        std::printf("input %u: captured %llu frames; in the mix for %llu frames, held back for %llu; %llu gaps, "
                    "%llu skips (%llu frames), %llu dropped\n", n + 1,
                    static_cast<unsigned long long>(s.capturedFrames), static_cast<unsigned long long>(s.mixedFrames),
                    static_cast<unsigned long long>(s.silentFrames), static_cast<unsigned long long>(s.underruns),
                    static_cast<unsigned long long>(s.trims), static_cast<unsigned long long>(s.trimmedFrames),
                    static_cast<unsigned long long>(s.droppedFrames));
    }
    std::printf("total: %llu gaps, %llu skips\n", static_cast<unsigned long long>(sum(core, &SourceStats::underruns)),
                static_cast<unsigned long long>(sum(core, &SourceStats::trims)));
    if (!problem.empty()) {
        std::fprintf(stderr, "error: %s\n", problem.c_str());
        return 1;
    }
    return 0;
}

}   // namespace

int main(int argc, char** argv)
{
    try {
        if (argc >= 2 && std::strcmp(argv[1], "devices") == 0 && argc == 2) { return listCommand(); }
        if (argc >= 2 && std::strcmp(argv[1], "run") == 0) { return runCommand(argc - 2, argv + 2); }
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
