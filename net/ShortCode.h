#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace sameroom {

// A code short enough to say aloud, such as K7QM-4XPT, turned into a strong key.
// The first half only says where to meet and is known to the service. The second
// half is secret and never leaves the two computers in any form that can be
// tested offline (this is the CPace method). Anyone who doesn't know it, the
// service included, gets a single one-in-a-million guess, and a wrong guess
// makes the code useless.
class ShortCode {
public:
    static std::string random();
    // Accepts lower case, spaces and look-alike letters. Empty when it isn't a code.
    static std::string tidy(const std::string& typed);
    static std::string room(const std::string& code) { return code.substr(0, 4); }

    explicit ShortCode(const std::string& code);
    ~ShortCode();

    const std::vector<uint8_t>& hello() const { return hello_; }   // send this to the other side
    // The singer's half: makes the key and the proof that lets the producer check it.
    std::vector<uint8_t> join(const std::vector<uint8_t>& producerHello);
    // The producer's half: false when the other side used a different code.
    bool admit(const std::vector<uint8_t>& helloAndProof);

    std::vector<uint8_t> seal(uint8_t note, const std::string& text) const;
    std::string unseal(uint8_t note, const std::vector<uint8_t>&) const;

private:
    bool agree(const uint8_t* theirs, const uint8_t* producer, const uint8_t* singer);

    std::string code_;
    std::array<uint8_t, 32> secret_{}, key_{}, proof_{};
    std::vector<uint8_t> hello_;
};

} // namespace sameroom
