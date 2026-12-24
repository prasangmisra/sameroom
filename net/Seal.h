#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <monocypher.h>
#include <random>
#include <vector>

namespace sameroom {

inline void randomBytes(uint8_t* p, size_t n) {
    std::random_device rd;   // the operating system's secure generator on macOS and Linux
    for (size_t i = 0; i < n; ++i) p[i] = (uint8_t) rd();
}

// Layout: 24 byte random nonce, 16 byte tag, ciphertext. The direction byte stops
// a packet from being reflected back at its sender.
inline std::vector<uint8_t> seal(const std::array<uint8_t, 32>& key, uint8_t direction, const uint8_t* d, size_t n) {
    static thread_local std::array<uint8_t, 16> prefix = [] { std::array<uint8_t, 16> p; randomBytes(p.data(), p.size()); return p; }();
    static thread_local uint64_t counter = 0;
    std::vector<uint8_t> out(40 + n);
    std::memcpy(out.data(), prefix.data(), 16);
    ++counter;
    for (int i = 0; i < 8; ++i) out[16 + (size_t) i] = (uint8_t) (counter >> (8 * i));
    crypto_aead_lock(out.data() + 40, out.data() + 24, key.data(), out.data(), &direction, 1, d, n);
    return out;
}
inline std::vector<uint8_t> unseal(const std::array<uint8_t, 32>& key, uint8_t direction, const uint8_t* d, size_t n) {
    std::vector<uint8_t> out;
    if (n <= 40) return out;
    out.resize(n - 40);
    if (crypto_aead_unlock(out.data(), d + 24, key.data(), d, &direction, 1, d + 40, n - 40) != 0) out.clear();
    return out;
}

} // namespace sameroom
