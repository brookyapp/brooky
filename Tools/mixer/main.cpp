// mixer — the engine as a command-line tool.
//
//   mixer devices
//   mixer run --input <UID or part of name> [--strip SPEC]... [options]
//   mixer run --test-input <channels>       [--strip SPEC]... [options]
//
// `run` captures one input device, mixes the strips into stereo and plays the
// result into the hidden "Audio Mixer Sink"; any app can then record it from
// "Audio Mixer Out". It runs until interrupted or for --seconds.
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
        "  mixer run --input <UID or part of name> [--strip SPEC]... [options]\n"
        "  mixer run --test-input <channels>       [--strip SPEC]... [options]\n"
        "\n"
        "strips (channels count from 1; default: stereo:1/2, or mono:1 for a one-channel input):\n"
        "  mono:CH[:gain=DB][:pan=P][:mute]        pan -1 left .. 0 centre .. 1 right\n"
        "  stereo:L/R[:gain=DB][:pan=P][:mute]     any two channels; pan is balance\n"
        "\n"
        "options:\n"
        "  --buffer N     IO buffer in frames for both devices (default 256)\n"
        "  --slack N      extra FIFO cushion in frames (default 128)\n"
        "  --seconds S    stop after S seconds (default: run until Ctrl-C)\n"
        "  --quiet        no status line every second\n"
        "\n"
        "example: guitar in stereo from an 8-channel interface\n"
        "  mixer run --input \"HX Stomp\" --strip stereo:1/2\n", out);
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

int runCommand(int argc, char** argv)
{
    SessionConfig config;
    uint32_t seconds = 0;
    bool quiet = false, haveInput = false;

    for (int i = 0; i < argc; ++i) {
        const std::string option = argv[i];
        const auto value = [&]() -> const char* {
            if (i + 1 >= argc) { throw std::invalid_argument(option + " needs a value"); }
            return argv[++i];
        };
        if (option == "--input") { config.input = value(); haveInput = true; }
        else if (option == "--test-input") { config.testChannels = parseCount("--test-input", value(), 1, 8); haveInput = true; }
        else if (option == "--strip") { config.strips.push_back(parseStrip(value())); }
        else if (option == "--buffer") { config.bufferFrames = parseCount("--buffer", value(), 16, 4096); }
        else if (option == "--slack") { config.slack = parseCount("--slack", value(), 0, 4096); }
        else if (option == "--seconds") { seconds = parseCount("--seconds", value(), 1, 7 * 24 * 3600); }
        else if (option == "--quiet") { quiet = true; }
        else { throw std::invalid_argument("unknown option " + option); }
    }
    if (!haveInput) { throw std::invalid_argument("give --input or --test-input"); }

    Session session(config);
    EngineCore& core = session.core();
    const uint32_t channels = core.inputChannels();

    std::printf("input:  %s, %u channel%s, %.0f Hz, buffer %u\n", session.input().name.c_str(), channels,
                channels == 1 ? "" : "s", session.input().sampleRate, session.inputBufferFrames());
    std::printf("output: %s -> %s, buffer %u\n", AM_SINK_NAME, AM_OUT_NAME, session.sinkBufferFrames());
    for (const Strip& strip : session.strips()) { std::printf("strip:  %s\n", describe(strip).c_str()); }
    const uint32_t target = core.targetFill(session.sinkBufferFrames());
    std::printf("FIFO:   target %u frames (%.1f ms), trimmed above %u\n", target, target / session.sink().sampleRate * 1000.0,
                core.highFill(session.sinkBufferFrames()));
    if (session.driverVersion() != AM_DRIVER_VERSION) {
        std::printf("note:   the installed driver is %s, this build ships %s; `make install-driver` updates it\n",
                    session.driverVersion().empty() ? "older" : session.driverVersion().c_str(), AM_DRIVER_VERSION);
    }
    std::fflush(stdout);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    session.start();

    bool alive = true;
    uint32_t silentSeconds = 0;
    for (uint32_t elapsed = 0; !gInterrupted && (seconds == 0 || elapsed < seconds); ++elapsed) {
        sleep(1);
        if (!session.devicesAlive()) { alive = false; break; }

        const EngineStats s = core.stats();
        std::string inputs;
        float loudest = 0.0f;
        for (uint32_t c = 0; c < channels; ++c) {
            const float peak = core.takeInputPeak(c);
            loudest = std::max(loudest, peak);
            inputs += level(peak);
        }
        const std::string left = level(core.takeSendPeak(0)), right = level(core.takeSendPeak(1));
        silentSeconds = loudest > 0.0f ? 0 : silentSeconds + 1;
        if (!quiet) {
            std::printf("%s fill %5u | underruns %llu trims %llu | drift %+7.1f ppm | in dBFS%s | send L%s R%s\n",
                        s.primed ? "run " : "wait", s.fill, static_cast<unsigned long long>(s.underruns),
                        static_cast<unsigned long long>(s.trims), session.driftPPM(), inputs.c_str(), left.c_str(), right.c_str());
            if (silentSeconds == 3) {
                std::printf("note: the input has been digitally silent for 3 s. If it should not be, check that the app\n"
                            "      you started this from has microphone access (System Settings > Privacy & Security).\n");
            }
            std::fflush(stdout);
        }
    }
    session.stop();

    const EngineStats s = core.stats();
    std::printf("captured %llu frames, mixed %llu, silent %llu; %llu underruns, %llu trims (%llu frames), %llu dropped\n",
                static_cast<unsigned long long>(s.capturedFrames), static_cast<unsigned long long>(s.mixedFrames),
                static_cast<unsigned long long>(s.silentFrames), static_cast<unsigned long long>(s.underruns),
                static_cast<unsigned long long>(s.trims), static_cast<unsigned long long>(s.trimmedFrames),
                static_cast<unsigned long long>(s.droppedFrames));
    if (!alive) {
        std::fprintf(stderr, "error: a device went away (unplugged, or the audio server restarted)\n");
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
