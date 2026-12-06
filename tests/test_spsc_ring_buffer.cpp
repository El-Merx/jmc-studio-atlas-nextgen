#include "atlas/core/spsc_ring_buffer.hpp"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    constexpr size_t kTotalItems = 250000;
    atlas::core::SpscRingBuffer<uint32_t> ring(4096);

    std::atomic<bool> producerDone{false};
    std::vector<uint32_t> received;
    received.reserve(kTotalItems);

    std::thread producer([&]() {
        uint32_t chunk[64];
        size_t sent = 0;
        while (sent < kTotalItems) {
            const size_t n = (kTotalItems - sent) < 64 ? (kTotalItems - sent) : 64;
            for (size_t i = 0; i < n; ++i) {
                chunk[i] = static_cast<uint32_t>(sent + i);
            }
            size_t offset = 0;
            while (offset < n) {
                offset += ring.push(chunk + offset, n - offset);
            }
            sent += n;
        }
        producerDone.store(true, std::memory_order_release);
    });

    std::thread consumer([&]() {
        uint32_t chunk[96];
        while (received.size() < kTotalItems) {
            const size_t got = ring.pop(chunk, 96);
            if (got > 0) {
                received.insert(received.end(), chunk, chunk + got);
            }
        }
    });

    producer.join();
    consumer.join();

    if (received.size() != kTotalItems) {
        std::cerr << "FAIL: expected " << kTotalItems << " items, got " << received.size() << "\n";
        return 1;
    }

    for (size_t i = 0; i < kTotalItems; ++i) {
        if (received[i] != static_cast<uint32_t>(i)) {
            std::cerr << "FAIL: mismatch at index " << i << " (got " << received[i] << ")\n";
            return 1;
        }
    }

    std::cout << "PASS: SpscRingBuffer transferred " << kTotalItems << " items losslessly.\n";
    return 0;
}
