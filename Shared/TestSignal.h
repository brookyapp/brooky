// TestSignal.h — a test signal in which every sample says where it came from.
//
// The sample for (frame, channel) encodes both numbers exactly in a Float32,
// so a tool that records the mix can tell which source channel each output
// channel carries and whether any frame was lost, repeated or reordered.
// Used by the engine's synthetic source, the engine tests and `probe --decode`.
//
// Values lie in [0.25, 0.75): never zero, so a coded sample is never mistaken
// for silence. They only survive gains of exactly 1, and they do not survive
// the resampler. For paths that resample there is a second signal: a pure
// tone on each of two channels, at different pitches, which `probe --tone`
// measures for level, pitch and distortion.

#ifndef AM_TEST_SIGNAL_H
#define AM_TEST_SIGNAL_H

#include <stdint.h>

#define AM_TEST_MAX_CHANNELS    8u
#define AM_TEST_FRAME_PERIOD    (1u << 20)   // the coded frame index wraps here

static inline float AMTestSample(uint64_t frame, uint32_t channel)
{
    const uint32_t n = ((uint32_t)frame & (AM_TEST_FRAME_PERIOD - 1u)) * AM_TEST_MAX_CHANNELS
                     + (channel & (AM_TEST_MAX_CHANNELS - 1u));
    return 0.25f + (float)n / 16777216.0f;   // n < 2^23, step 2^-24: exact
}

// Returns 1 and fills the outputs if `sample` is a coded sample, else 0.
static inline int AMTestDecode(float sample, uint32_t* outFrame, uint32_t* outChannel)
{
    if (!(sample >= 0.25f && sample < 0.75f)) { return 0; }
    const float scaled = (sample - 0.25f) * 16777216.0f;
    const uint32_t n = (uint32_t)scaled;
    if ((float)n != scaled) { return 0; }
    *outFrame = n / AM_TEST_MAX_CHANNELS;
    *outChannel = n % AM_TEST_MAX_CHANNELS;
    return 1;
}

// The tone source: two channels, one tone each.
#define AM_TEST_TONE_LEFT_HZ    997.0
#define AM_TEST_TONE_RIGHT_HZ   1499.0
#define AM_TEST_TONE_AMPLITUDE  0.5

#endif
