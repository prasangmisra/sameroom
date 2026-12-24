#pragma once
#include "Common.h"
#include <cstdio>
#include <string>

namespace sameroom {

// A mono 24-bit WAV that can be filled in any order, so audio that arrives late
// still lands in the right place. Carries its song position as a BWF timestamp.
class TakeFile {
public:
    TakeFile(std::string path, uint32_t rate, int64_t songPos) : path_(std::move(path)), rate_(rate), pos_(songPos) {
        f_ = std::fopen(path_.c_str(), "wb+");
        writeHeader();
    }
    ~TakeFile() { finish(); }
    TakeFile(const TakeFile&) = delete;
    TakeFile& operator=(const TakeFile&) = delete;

    void write(int64_t offset, const int32_t* s, int n) {
        if (offset < 0) { s -= offset; n += (int) offset; offset = 0; }   // before the file begins
        if (!f_ || n <= 0) return;
        std::vector<uint8_t> b((size_t) n * 3);
        for (int i = 0; i < n; ++i)
            for (int k = 0; k < 3; ++k) b[(size_t) (i * 3 + k)] = (uint8_t) (s[i] >> (8 * k));
        seek(kHeader + offset * 3);
        if (std::fwrite(b.data(), 1, b.size(), f_) != b.size()) error_ = true;
        received_ += n;
        length_ = std::max(length_, offset + n);
    }
    void finish() {
        if (!f_) return;
        if (length_ & 1) { seek(kHeader + length_ * 3); std::fputc(0, f_); }
        writeHeader();
        std::fclose(f_);
        f_ = nullptr;
    }
    bool complete() const { return !error_ && length_ > 0 && received_ == length_; }
    int64_t length() const { return length_; }
    uint32_t rate() const { return rate_; }
    const std::string& path() const { return path_; }

private:
    static constexpr int kBext = 602;
    static constexpr int kHeader = 12 + 8 + kBext + 8 + 16 + 8;
    void seek(int64_t p) { ::fseeko(f_, (off_t) p, SEEK_SET); }
    void writeHeader() {
        if (!f_) return;
        std::vector<uint8_t> h;
        auto str = [&](const char* s) { h.insert(h.end(), s, s + 4); };
        auto num = [&](uint64_t v, int bytes) { for (int i = 0; i < bytes; ++i) h.push_back((uint8_t) (v >> (8 * i))); };
        const auto data = (uint32_t) (length_ * 3);
        str("RIFF"); num((uint32_t) kHeader - 8 + data + (data & 1), 4); str("WAVE");
        str("bext"); num(kBext, 4);
        const size_t b = h.size();
        h.resize(b + kBext, 0);
        std::memcpy(&h[b], "SameRoom vocal take", 19);
        const auto ref = (uint64_t) std::max<int64_t>(0, pos_);
        for (int i = 0; i < 8; ++i) h[b + 338 + (size_t) i] = (uint8_t) (ref >> (8 * i));
        h[b + 346] = 1;
        str("fmt "); num(16, 4); num(1, 2); num(1, 2); num(rate_, 4); num(rate_ * 3, 4); num(3, 2); num(24, 2);
        str("data"); num(data, 4);
        seek(0);
        if (std::fwrite(h.data(), 1, h.size(), f_) != h.size()) error_ = true;
        std::fflush(f_);
    }
    std::string path_;
    uint32_t rate_;
    int64_t pos_, length_ = 0, received_ = 0;
    std::FILE* f_ = nullptr;
    bool error_ = false;
};

} // namespace sameroom
