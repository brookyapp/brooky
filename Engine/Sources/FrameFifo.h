// FrameFifo.h — lock-free FIFO of interleaved audio frames.
//
// Exactly one thread may write and exactly one thread may read. Neither ever
// blocks, allocates or waits for the other, so both ends are safe to call from
// realtime IO threads.

#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>

namespace am {

class FrameFifo {
public:
    // The capacity is rounded up to a power of two.
    FrameFifo(uint32_t channels, uint32_t minCapacityFrames)
        : channels_(channels),
          capacity_(std::bit_ceil(std::max<uint32_t>(minCapacityFrames, 2))),
          mask_(capacity_ - 1),
          data_(new float[static_cast<size_t>(capacity_) * channels]()) {}

    uint32_t channels() const noexcept { return channels_; }
    uint32_t capacity() const noexcept { return capacity_; }

    // Writer. Stores as many whole frames as fit and returns how many.
    uint32_t write(const float* frames, uint32_t count) noexcept
    {
        const uint64_t w = write_.load(std::memory_order_relaxed);
        const uint64_t r = read_.load(std::memory_order_acquire);
        const uint32_t n = std::min(count, capacity_ - static_cast<uint32_t>(w - r));
        const uint32_t at = static_cast<uint32_t>(w) & mask_;
        const uint32_t head = std::min(n, capacity_ - at);
        std::memcpy(&data_[static_cast<size_t>(at) * channels_], frames, bytes(head));
        std::memcpy(&data_[0], frames + static_cast<size_t>(head) * channels_, bytes(n - head));
        write_.store(w + n, std::memory_order_release);
        return n;
    }

    // Frames ready to read. Exact for the reader; an estimate for anyone else.
    uint32_t available() const noexcept
    {
        const uint64_t r = read_.load(std::memory_order_relaxed);
        const uint64_t w = write_.load(std::memory_order_acquire);
        return static_cast<uint32_t>(w - r);
    }

    // Reader. Copies up to `count` frames and returns how many.
    uint32_t read(float* frames, uint32_t count) noexcept
    {
        const uint64_t r = read_.load(std::memory_order_relaxed);
        const uint64_t w = write_.load(std::memory_order_acquire);
        const uint32_t n = std::min(count, static_cast<uint32_t>(w - r));
        const uint32_t at = static_cast<uint32_t>(r) & mask_;
        const uint32_t head = std::min(n, capacity_ - at);
        std::memcpy(frames, &data_[static_cast<size_t>(at) * channels_], bytes(head));
        std::memcpy(frames + static_cast<size_t>(head) * channels_, &data_[0], bytes(n - head));
        read_.store(r + n, std::memory_order_release);
        return n;
    }

    // Reader. Drops up to `count` of the oldest frames and returns how many.
    uint32_t discard(uint32_t count) noexcept
    {
        const uint64_t r = read_.load(std::memory_order_relaxed);
        const uint64_t w = write_.load(std::memory_order_acquire);
        const uint32_t n = std::min(count, static_cast<uint32_t>(w - r));
        read_.store(r + n, std::memory_order_release);
        return n;
    }

private:
    size_t bytes(uint32_t frames) const noexcept { return static_cast<size_t>(frames) * channels_ * sizeof(float); }

    const uint32_t channels_;
    const uint32_t capacity_;
    const uint32_t mask_;
    const std::unique_ptr<float[]> data_;
    // Each index is written by one side only; keep them on separate cache lines.
    alignas(64) std::atomic<uint64_t> write_{0};
    alignas(64) std::atomic<uint64_t> read_{0};
};

}   // namespace am
