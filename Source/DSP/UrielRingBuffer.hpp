//
//  UrielRingBuffer.hpp
//  UrielAU
//
//  Created by Wolf on 7/14/26.
//
//  Phase 2: a lock-free single-producer/single-consumer ring buffer. The
//  audio render thread is the only writer (write() does no allocation, no
//  locking, no syscalls — safe to call every sample); the UI/analysis
//  thread is the only reader, pulling the most recent N samples whenever
//  it wants to run an FFT. This is what actually separates spectrum
//  analysis from the real-time audio path, instead of computing envelope
//  followers inline in the render callback.
//
//  Not a template class (a red herring ruled out earlier). Two interop
//  issues surfaced here, both confirmed by measurement rather than guessed:
//
//  1. std::atomic is non-copyable by the C++ standard, which made this class
//     — and therefore UrielAUDSPKernel, which owns two of them — non-copyable
//     too. Swift's C++ interop silently refuses to import a value type it
//     can't copy (no error at the header itself, just "cannot find X in
//     scope" wherever it's later used, confirmed via a direct swift-frontend
//     diagnostic). Fixed by the explicit copy constructor/assignment below,
//     which snapshots the atomic's value into a freshly-constructed atomic.
//
//  2. The backing store is heap-allocated (std::vector), not an inline
//     std::array, even though the capacity is a fixed compile-time constant.
//     An inline std::array<float, 16384> member here (x2, one per buffer)
//     pushed sizeof(UrielAUDSPKernel) up to ~128KB+; constructing that as a
//     class's default stored-property value (`class Holder { var kernel =
//     UrielAUDSPKernel() }`, the exact pattern both the AU and the test
//     suite use) crashed with SIGBUS / "Thread stack size exceeded" —
//     confirmed via the actual crash report, not assumed — because Swift
//     materialized a stack temporary sized to the whole struct on a small
//     worker-thread stack (Swift Testing runs tests on the concurrency
//     thread pool, not the main thread). A std::vector's on-stack footprint
//     is a small pointer/size/capacity handle regardless of how much heap it
//     owns, which removes the whole class of risk. It's allocated once, in
//     the constructor — never resized afterward — so indexing it from
//     write() on the real-time audio thread remains exactly as real-time-safe
//     as the std::array version was (no allocation, no locking, per sample).

#pragma once

#include <vector>
#include <atomic>
#include <algorithm>
#include <cstddef>

static const size_t kUrielRingBufferCapacity = 16384;

class UrielRingBuffer {
public:
    UrielRingBuffer() : mBuffer(kUrielRingBufferCapacity, 0.0f) {}
    UrielRingBuffer(const UrielRingBuffer &other)
        : mBuffer(other.mBuffer), mWriteIndex(other.mWriteIndex.load(std::memory_order_relaxed)) {}
    UrielRingBuffer &operator=(const UrielRingBuffer &other) {
        if (this != &other) {
            mBuffer = other.mBuffer;
            mWriteIndex.store(other.mWriteIndex.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        return *this;
    }

    // Real-time safe: called from the audio thread, one sample at a time.
    inline void write(float sample) {
        size_t w = mWriteIndex.load(std::memory_order_relaxed);
        mBuffer[w % kUrielRingBufferCapacity] = sample;
        mWriteIndex.store(w + 1, std::memory_order_release);
    }

    // Not real-time — called from the UI/analysis thread only. Copies the
    // most recent `count` samples (oldest-to-newest) into dest and returns
    // how many were actually available (fewer than `count` only if the
    // buffer hasn't been written to yet, e.g. right after plugin load).
    size_t readLatest(float *dest, size_t count) const {
        size_t w = mWriteIndex.load(std::memory_order_acquire);
        size_t available = std::min(count, std::min(w, kUrielRingBufferCapacity));
        size_t start = w - available;
        for (size_t i = 0; i < available; ++i) {
            dest[i] = mBuffer[(start + i) % kUrielRingBufferCapacity];
        }
        return available;
    }

    void reset() {
        std::fill(mBuffer.begin(), mBuffer.end(), 0.0f);
        mWriteIndex.store(0, std::memory_order_relaxed);
    }

private:
    std::vector<float> mBuffer;
    std::atomic<size_t> mWriteIndex{0};
};
