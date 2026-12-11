// Check.h — the few things the engine's test files share.

#pragma once

#include <cstdio>

extern int gChecks;
extern int gFailures;

#define CHECK(cond, ...) do {                                   \
    gChecks++;                                                  \
    if (!(cond)) {                                              \
        gFailures++;                                            \
        std::fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
        std::fprintf(stderr, __VA_ARGS__);                      \
        std::fprintf(stderr, "\n");                             \
    }                                                           \
} while (0)

// ClockTests.cpp: resampler, drift controller and devices on their own clocks.
void runClockTests(bool longRuns);
// MonitorTests.cpp: the two buses, the input that is the monitor device, the loop.
void runMonitorTests();
// LiveTests.cpp: changing strips while audio runs.
void runLiveTests();
