#include "ShortCode.h"
#include "Seal.h"

namespace sameroom {

namespace {
// No I, L, O or U: they are easily misread.
const std::string kSymbols = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
}

std::string ShortCode::random() {
    std::array<uint8_t, 8> r;
    randomBytes(r.data(), r.size());
    std::string code;
    for (size_t i = 0; i < r.size(); ++i) {
        if (i == 4) code += '-';
        code += kSymbols[r[i] & 31];
    }
    return code;
}

std::string ShortCode::tidy(const std::string& typed) {
    std::string code;
    for (char c : typed) {
        if (c == ' ' || c == '-' || c == '\n' || c == '\r' || c == '\t') continue;
        if (c >= 'a' && c <= 'z') c = (char) (c - 'a' + 'A');
        if (c == 'O') c = '0';
        if (c == 'I' || c == 'L') c = '1';
        if (kSymbols.find(c) == std::string::npos) return {};
        if (code.size() == 4) code += '-';
        code += c;
    }
    return code.size() == 9 ? code : std::string();
}

ShortCode::ShortCode(const std::string& code) : code_(code), hello_(32) {
    const auto text = "SameRoom code 1 " + code_;
    std::array<uint8_t, 32> h, base;
    crypto_blake2b(h.data(), h.size(), reinterpret_cast<const uint8_t*>(text.data()), text.size());
    crypto_elligator_map(base.data(), h.data());
    randomBytes(secret_.data(), secret_.size());
    crypto_x25519(hello_.data(), secret_.data(), base.data());
}

ShortCode::~ShortCode() {
    crypto_wipe(secret_.data(), secret_.size());
    crypto_wipe(key_.data(), key_.size());
    crypto_wipe(proof_.data(), proof_.size());
}

bool ShortCode::agree(const uint8_t* theirs, const uint8_t* producer, const uint8_t* singer) {
    std::array<uint8_t, 32> shared;
    static const std::array<uint8_t, 32> zero{};
    crypto_x25519(shared.data(), secret_.data(), theirs);
    if (crypto_verify32(shared.data(), zero.data()) == 0) return false;   // a rigged hello
    std::array<uint8_t, 64> out;
    const auto text = "SameRoom key 1 " + room(code_);
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, out.size());
    crypto_blake2b_update(&ctx, reinterpret_cast<const uint8_t*>(text.data()), text.size());
    crypto_blake2b_update(&ctx, shared.data(), 32);
    crypto_blake2b_update(&ctx, producer, 32);
    crypto_blake2b_update(&ctx, singer, 32);
    crypto_blake2b_final(&ctx, out.data());
    std::copy(out.begin(), out.begin() + 32, key_.begin());
    std::copy(out.begin() + 32, out.end(), proof_.begin());
    crypto_wipe(shared.data(), shared.size());
    crypto_wipe(out.data(), out.size());
    return true;
}

std::vector<uint8_t> ShortCode::join(const std::vector<uint8_t>& theirs) {
    if (theirs.size() != 32 || !agree(theirs.data(), theirs.data(), hello_.data())) return {};
    auto out = hello_;
    out.insert(out.end(), proof_.begin(), proof_.end());
    return out;
}

bool ShortCode::admit(const std::vector<uint8_t>& b) {
    return b.size() == 64 && agree(b.data(), hello_.data(), b.data()) && crypto_verify32(b.data() + 32, proof_.data()) == 0;
}

std::vector<uint8_t> ShortCode::seal(uint8_t note, const std::string& text) const {
    return sameroom::seal(key_, note, reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

std::string ShortCode::unseal(uint8_t note, const std::vector<uint8_t>& b) const {
    const auto plain = sameroom::unseal(key_, note, b.data(), b.size());
    return {plain.begin(), plain.end()};
}

} // namespace sameroom
