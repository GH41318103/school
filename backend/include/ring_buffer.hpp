#pragma once

#include <array>
#include <atomic>
#include <cstddef>

namespace edge {

// Lock-free Single-Producer Single-Consumer (SPSC) Ring Buffer
// Provides zero-copy style in-place staging and deterministic O(1) throughput
// for high-frequency SECS/GEM telemetry ingestion & rolling 5-minute retention.
template <typename T, size_t Capacity>
class LockFreeRingBuffer {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of 2");

public:
    LockFreeRingBuffer() : head_(0), tail_(0), dropped_(0) {}

    bool try_push(const T& item) {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & (Capacity - 1);
        if (next == tail_.load(std::memory_order_acquire)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        buffer_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool try_pop(T& out) {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;
        }
        out = buffer_[tail];
        tail_.store((tail + 1) & (Capacity - 1), std::memory_order_release);
        return true;
    }

    size_t approx_size() const {
        const size_t h = head_.load(std::memory_order_acquire);
        const size_t t = tail_.load(std::memory_order_acquire);
        return (h - t) & (Capacity - 1);
    }

    uint64_t dropped_count() const {
        return dropped_.load(std::memory_order_relaxed);
    }

    constexpr size_t capacity() const { return Capacity - 1; }

private:
    alignas(64) std::atomic<size_t> head_;
    alignas(64) std::atomic<size_t> tail_;
    std::atomic<uint64_t> dropped_;
    std::array<T, Capacity> buffer_{};
};

} // namespace edge
