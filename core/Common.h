#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace sameroom {

constexpr int kGrid = 128;      // backing-track block, stereo frames
constexpr int kVocalMax = 256;  // vocal packet, mono frames

// All audio crosses the network as 24-bit integers, the native depth of an
// audio interface, so a microphone signal survives bit for bit.
inline int32_t toInt24(float x) {
    const double v = std::nearbyint((double) x * 8388608.0);
    return (int32_t) std::clamp(v, -8388608.0, 8388607.0);
}
inline float fromInt24(int32_t v) { return (float) ((double) v / 8388608.0); }

// Single-producer single-consumer queue. Neither side ever blocks or allocates.
template <typename T, size_t N>
class Spsc {
    static_assert((N & (N - 1)) == 0);
public:
    bool push(const T& v) {
        const auto w = write_.load(std::memory_order_relaxed);
        if (w - read_.load(std::memory_order_acquire) >= N) return false;
        items_[w & (N - 1)] = v;
        write_.store(w + 1, std::memory_order_release);
        return true;
    }
    bool pop(T& v) {
        const auto r = read_.load(std::memory_order_relaxed);
        if (r == write_.load(std::memory_order_acquire)) return false;
        v = items_[r & (N - 1)];
        read_.store(r + 1, std::memory_order_release);
        return true;
    }
private:
    std::vector<T> items_ = std::vector<T>(N);
    alignas(64) std::atomic<size_t> write_{0};
    alignas(64) std::atomic<size_t> read_{0};
};

// Hands over only the newest value. An idle reader never finds a queue of old ones.
template <typename T>
class Latest {
public:
    void put(const T& v) { slot_[(size_t) w_] = v; w_ = mid_.exchange(w_ | 4, std::memory_order_acq_rel) & 3; }
    bool take(T& v) {
        if (!(mid_.load(std::memory_order_acquire) & 4)) return false;
        r_ = mid_.exchange(r_, std::memory_order_acq_rel) & 3;
        v = slot_[(size_t) r_];
        return true;
    }
private:
    std::array<T, 3> slot_{};
    std::atomic<int> mid_{1};
    int w_ = 0, r_ = 2;
};

// The backing track, stored by song position. The network thread writes and
// allocates; the audio thread only reads.
class SongCache {
public:
    static constexpr int kPageBlocks = 512;
    static constexpr int kPageFrames = kPageBlocks * kGrid;
    static constexpr int kPages = 4096;
    static constexpr int64_t kOffset = (int64_t) kPageFrames * 1024;  // room for negative positions

    explicit SongCache(int channels = 2) : ch_(channels) {}
    ~SongCache() { for (auto& p : pages_) delete p.load(); }

    static bool inRange(int64_t pos) {
        return pos + kOffset >= 0 && pos + kOffset < (int64_t) kPageFrames * kPages;
    }

    bool get(int64_t pos, float& l, float& r) const {
        if (!inRange(pos)) return false;
        const auto i = pos + kOffset;
        const auto* p = pages_[(size_t) (i / kPageFrames)].load(std::memory_order_acquire);
        if (!p) return false;
        const int f = (int) (i % kPageFrames);
        if (!bit(p->valid, f)) return false;
        l = p->audio[(size_t) (f * ch_)].load(std::memory_order_relaxed);
        r = p->audio[(size_t) (f * ch_ + ch_ - 1)].load(std::memory_order_relaxed);
        return true;
    }
    void set(int64_t pos, float l, float r) {
        if (!inRange(pos)) return;
        auto* p = page(pos);
        const int f = (int) ((pos + kOffset) % kPageFrames);
        p->audio[(size_t) (f * ch_)].store(l, std::memory_order_relaxed);
        p->audio[(size_t) (f * ch_ + ch_ - 1)].store(r, std::memory_order_relaxed);
        p->valid[(size_t) f / 64].fetch_or(1ull << (f % 64), std::memory_order_release);
    }
    void setDelivered(int64_t pos, int n) {
        for (int k = 0; k < n; ++k) {
            if (!inRange(pos + k)) continue;
            const int f = (int) ((pos + k + kOffset) % kPageFrames);
            page(pos + k)->delivered[(size_t) f / 64].fetch_or(1ull << (f % 64), std::memory_order_release);
        }
    }
    bool isDelivered(int64_t pos) const {
        if (!inRange(pos)) return false;
        const auto i = pos + kOffset;
        const auto* p = pages_[(size_t) (i / kPageFrames)].load(std::memory_order_acquire);
        return p && bit(p->delivered, (int) (i % kPageFrames));
    }
    // Marks everything as absent. Memory is kept because the audio thread may be reading.
    void invalidate() {
        for (auto& a : pages_)
            if (auto* p = a.load())
                for (size_t k = 0; k < p->valid.size(); ++k) { p->valid[k] = 0; p->delivered[k] = 0; }
    }
    void forgetDelivery() {
        for (auto& a : pages_)
            if (auto* p = a.load())
                for (auto& d : p->delivered) d = 0;
    }
    template <typename F> void forEachBlock(F&& f) const {
        for (int pg = 0; pg < kPages; ++pg)
            if (auto* p = pages_[(size_t) pg].load())
                for (int b = 0; b < kPageBlocks; ++b)
                    if (p->valid[(size_t) b * 2] | p->valid[(size_t) b * 2 + 1])
                        f((int64_t) pg * kPageFrames + (int64_t) b * kGrid - kOffset);
    }
    // Total seconds-worth of frames held, in block resolution.
    int64_t framesHeld() const {
        int64_t n = 0;
        forEachBlock([&](int64_t) { n += kGrid; });
        return n;
    }

private:
    struct Page {
        explicit Page(int channels) : audio((size_t) (kPageFrames * channels)) {}
        std::vector<std::atomic<float>> audio;
        std::array<std::atomic<uint64_t>, kPageFrames / 64> valid{}, delivered{};
    };
    template <typename A> static bool bit(const A& a, int f) {
        return (a[(size_t) f / 64].load(std::memory_order_acquire) >> (f % 64)) & 1;
    }
    Page* page(int64_t pos) {
        auto& slot = pages_[(size_t) ((pos + kOffset) / kPageFrames)];
        auto* p = slot.load(std::memory_order_acquire);
        if (!p) { p = new Page(ch_); slot.store(p, std::memory_order_release); }
        return p;
    }
    const int ch_;
    std::vector<std::atomic<Page*>> pages_ = std::vector<std::atomic<Page*>>(kPages);
};

// Audio addressed by (epoch, song clock). A slot only plays if its tag matches,
// so late or stale packets can never be heard at the wrong moment.
class TaggedRing {
public:
    static constexpr int64_t kSize = 1 << 19;
    void set(uint32_t epoch, int64_t u, float v) {
        const auto i = (size_t) (u & (kSize - 1));
        tag_[i].store(0, std::memory_order_relaxed);
        val_[i].store(v, std::memory_order_release);
        tag_[i].store(tag(epoch, u), std::memory_order_release);
    }
    bool get(uint32_t epoch, int64_t u, float& v) const {
        const auto i = (size_t) (u & (kSize - 1));
        if (tag_[i].load(std::memory_order_acquire) != tag(epoch, u)) return false;
        v = val_[i].load(std::memory_order_relaxed);
        return true;
    }
private:
    static uint64_t tag(uint32_t e, int64_t u) {
        return ((uint64_t) (e & 0xffffff) << 40) | ((uint64_t) (u + (1ll << 32)) & 0xffffffffffull);
    }
    std::vector<std::atomic<uint64_t>> tag_ = std::vector<std::atomic<uint64_t>>((size_t) kSize);
    std::vector<std::atomic<float>> val_ = std::vector<std::atomic<float>>((size_t) kSize);
};

} // namespace sameroom
