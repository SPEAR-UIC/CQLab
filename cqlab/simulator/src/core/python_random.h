#pragma once

// Python's random.Random(seed).randrange(n), number for number: the Mersenne Twister as CPython seeds
// and reads it. So the engine makes the same picks as a scheduler in Python that draws lots.

#include <array>
#include <cstddef>
#include <cstdint>

class PythonRandom {
public:
    explicit PythonRandom(std::uint32_t seed) {
        // init_by_array({seed}), what CPython does with a whole number below 2^32.
        state_[0] = 19650218u;
        for (std::size_t i = 1; i < N; ++i) state_[i] = 1812433253u * (state_[i - 1] ^ (state_[i - 1] >> 30)) + static_cast<std::uint32_t>(i);
        std::size_t i = 1;
        for (std::size_t k = 0; k < N; ++k) {
            state_[i] = (state_[i] ^ ((state_[i - 1] ^ (state_[i - 1] >> 30)) * 1664525u)) + seed;
            if (++i >= N) { state_[0] = state_[N - 1]; i = 1; }
        }
        for (std::size_t k = 0; k < N - 1; ++k) {
            state_[i] = (state_[i] ^ ((state_[i - 1] ^ (state_[i - 1] >> 30)) * 1566083941u)) - static_cast<std::uint32_t>(i);
            if (++i >= N) { state_[0] = state_[N - 1]; i = 1; }
        }
        state_[0] = 0x80000000u;
    }

    // A whole number from 0 to n - 1, each as likely.
    std::uint32_t below(std::uint32_t n) {
        int bits = 0;
        while (bits < 32 && (n >> bits) != 0) ++bits;
        std::uint32_t r;
        do r = next() >> (32 - bits); while (r >= n);
        return r;
    }

private:
    static constexpr std::size_t N = 624, M = 397;

    std::uint32_t next() {
        if (at_ >= N) {
            for (std::size_t k = 0; k < N; ++k) {
                const std::uint32_t y = (state_[k] & 0x80000000u) | (state_[(k + 1) % N] & 0x7fffffffu);
                state_[k] = state_[(k + M) % N] ^ (y >> 1) ^ ((y & 1u) ? 0x9908b0dfu : 0u);
            }
            at_ = 0;
        }
        std::uint32_t y = state_[at_++];
        y ^= y >> 11;
        y ^= (y << 7) & 0x9d2c5680u;
        y ^= (y << 15) & 0xefc60000u;
        return y ^ (y >> 18);
    }

    std::array<std::uint32_t, N> state_{};
    std::size_t at_ = N;
};
