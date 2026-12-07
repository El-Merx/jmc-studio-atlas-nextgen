#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace atlas::core {

/// Lock-free Single-Producer Single-Consumer (SPSC) ring buffer.
/// Preallocated at construction; zero heap allocations and zero locks during push/pop.
template <typename T>
class SpscRingBuffer {
public:
    explicit SpscRingBuffer(size_t requestedCapacity) {
        size_t cap = 1;
        while (cap < requestedCapacity + 1) {
            cap <<= 1;
        }
        buffer_.resize(cap);
        mask_ = cap - 1;
    }

    [[nodiscard]] size_t capacity() const noexcept {
        return mask_; // usable capacity is size - 1
    }

    [[nodiscard]] size_t availableToRead() const noexcept {
        const size_t w = writeIndex_.load(std::memory_order_acquire);
        const size_t r = readIndex_.load(std::memory_order_relaxed);
        return (w - r) & mask_;
    }

    [[nodiscard]] size_t availableToWrite() const noexcept {
        return capacity() - availableToRead();
    }

    /// Push up to `count` elements (called only by producer thread).
    /// Returns number of elements actually written.
    size_t push(const T* data, size_t count) noexcept {
        const size_t r = readIndex_.load(std::memory_order_acquire);
        const size_t w = writeIndex_.load(std::memory_order_relaxed);
        const size_t freeSpace = (r - w - 1) & mask_;
        const size_t toWrite = count < freeSpace ? count : freeSpace;
        if (toWrite == 0) {
            return 0;
        }

        const size_t firstPart = buffer_.size() - w;
        const size_t n1 = toWrite < firstPart ? toWrite : firstPart;
        std::memcpy(buffer_.data() + w, data, n1 * sizeof(T));
        const size_t n2 = toWrite - n1;
        if (n2 > 0) {
            std::memcpy(buffer_.data(), data + n1, n2 * sizeof(T));
        }

        writeIndex_.store((w + toWrite) & mask_, std::memory_order_release);
        return toWrite;
    }

    /// Pop up to `count` elements (called only by consumer thread).
    /// Returns number of elements actually read.
    size_t pop(T* dest, size_t count) noexcept {
        const size_t w = writeIndex_.load(std::memory_order_acquire);
        const size_t r = readIndex_.load(std::memory_order_relaxed);
        const size_t avail = (w - r) & mask_;
        const size_t toRead = count < avail ? count : avail;
        if (toRead == 0) {
            return 0;
        }

        const size_t firstPart = buffer_.size() - r;
        const size_t n1 = toRead < firstPart ? toRead : firstPart;
        std::memcpy(dest, buffer_.data() + r, n1 * sizeof(T));
        const size_t n2 = toRead - n1;
        if (n2 > 0) {
            std::memcpy(dest + n1, buffer_.data(), n2 * sizeof(T));
        }

        readIndex_.store((r + toRead) & mask_, std::memory_order_release);
        return toRead;
    }

    /// Single-element convenience push (RT-safe, lock-free).
    bool push(const T& item) noexcept { return push(&item, 1) == 1; }

    /// Single-element convenience pop (RT-safe, lock-free).
    bool pop(T& dest) noexcept { return pop(&dest, 1) == 1; }

    void reset() noexcept {
        readIndex_.store(0, std::memory_order_release);
        writeIndex_.store(0, std::memory_order_release);
    }

private:
    std::vector<T> buffer_;
    size_t mask_{0};

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324) // structure was padded due to alignment specifier (intentional false-sharing avoidance)
#endif
    alignas(64) std::atomic<size_t> writeIndex_{0};
    alignas(64) std::atomic<size_t> readIndex_{0};
#ifdef _MSC_VER
#pragma warning(pop)
#endif
};

} // namespace atlas::core
