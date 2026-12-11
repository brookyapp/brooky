// StereoOut.h — placing a stereo mix into the buffers an output device hands over.
//
// An output device can have any number of channels, in one buffer or spread
// over several. The mix goes to two of them; the rest are left alone.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace am {

// One buffer of an output device: `frames` frames of `channels` interleaved.
struct ChannelBuffer {
    float*      data = nullptr;
    uint32_t    channels = 0;
    uint32_t    frames = 0;
};

// Writes `frames` frames of interleaved stereo, scaled by `gain`, into device
// channels `left` and `right`, starting `offset` frames into the buffers.
// Channels count from 0 across the buffers in order. If both sides name the
// same channel — a device with a single one — it gets half the sum. A channel
// the device does not have is skipped.
inline void placeStereo(const float* stereo, uint32_t frames, float gain, const ChannelBuffer* buffers, uint32_t count,
                        uint32_t left, uint32_t right, uint32_t offset = 0) noexcept
{
    const bool mono = left == right;
    uint32_t first = 0;     // the device channel this buffer starts with
    for (uint32_t b = 0; b < count; first += buffers[b].channels, ++b) {
        const ChannelBuffer& buffer = buffers[b];
        if (buffer.data == nullptr || offset >= buffer.frames) { continue; }
        const uint32_t n = std::min(frames, buffer.frames - offset);
        for (uint32_t side = 0; side < (mono ? 1u : 2u); ++side) {
            const uint32_t channel = side == 0 ? left : right;
            if (channel < first || channel - first >= buffer.channels) { continue; }
            float* out = buffer.data + static_cast<size_t>(offset) * buffer.channels + (channel - first);
            if (mono) {
                for (uint32_t i = 0; i < n; ++i) {
                    out[static_cast<size_t>(i) * buffer.channels] = 0.5f * gain * (stereo[2 * i] + stereo[2 * i + 1]);
                }
            } else {
                for (uint32_t i = 0; i < n; ++i) { out[static_cast<size_t>(i) * buffer.channels] = gain * stereo[2 * i + side]; }
            }
        }
    }
}

}   // namespace am
