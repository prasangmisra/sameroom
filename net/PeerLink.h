#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

struct juice_agent;

namespace sameroom {

// A direct, encrypted UDP connection between two computers. The two people swap
// one code each over any messenger, or Meeting swaps them through a short code.
class PeerLink {
public:
    enum class State { Idle, Preparing, WaitingForPeer, Connected, Failed, EndedByPeer };

    // The address finder is needed by everyone. The relay is optional: with one, the
    // link also works where both networks refuse direct connections.
    struct Servers {
        std::string finder = "stun.l.google.com"; uint16_t finderPort = 19302;
        std::string relay, relayUser, relayPassword; uint16_t relayPort = 3478;
    };
    Servers servers;

    ~PeerLink() { close(); }

    void createInvite();
    enum class Accepted { Yes, NotACode, UsedBefore };
    Accepted acceptInvite(const std::string& code);   // the answer to send back appears in code()
    bool acceptReply(const std::string& code);
    void close();
    void disconnect();                            // tells the other side, then closes

    void send(const uint8_t* data, size_t size);
    std::function<void(const uint8_t*, size_t)> onReceive;   // called on the network library's thread
    std::function<void()> onConnected;

    State state() const { return state_; }
    std::string code() const { const std::lock_guard<std::mutex> g(codeMutex_); return code_; }
    std::string route() const;
    bool relayed() const;   // audio is going through the relay, not directly
    // False when the network hid our public address, so only the same building can reach us.
    bool foundPublicAddress() const { return publicAddress_; }
    // For the log: which kinds of address each side offered, and how far it got. No addresses.
    std::string progress() const;

private:
    bool open();
    void gathered();
    void received(const uint8_t*, size_t);

    mutable std::mutex agentMutex_;
    juice_agent* agent_ = nullptr;
    bool inviter_ = false;
    std::array<uint8_t, 32> key_{};
    std::atomic<State> state_{State::Idle};
    // The network path can open on one side before the other person has pasted the
    // reply, so Connected also needs a genuine packet from them.
    std::atomic<bool> pathOpen_{false};
    mutable std::mutex codeMutex_;
    std::string code_, offered_, received_;   // the last two are kinds of address, for progress()
    std::vector<std::array<uint8_t, 32>> used_;
    std::atomic<bool> publicAddress_{false};
};

} // namespace sameroom
