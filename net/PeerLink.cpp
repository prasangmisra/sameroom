#include "PeerLink.h"
#include "Seal.h"
#include <algorithm>
#include <cstring>
#include <juice/juice.h>

namespace sameroom {

namespace {
const std::string kInvite = "SR-INVITE-", kReply = "SR-REPLY-";
const char* const kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

constexpr uint8_t kGoodbye = 0xff;

std::string encode(const std::vector<uint8_t>& in) {
    std::string out;
    uint32_t acc = 0; int bits = 0;
    for (auto b : in) {
        acc = acc << 8 | b; bits += 8;
        while (bits >= 6) { bits -= 6; out += kAlphabet[(acc >> bits) & 63]; }
    }
    if (bits) out += kAlphabet[(acc << (6 - bits)) & 63];
    return out;
}
std::vector<uint8_t> decode(const std::string& text, const std::string& prefix) {
    // Messengers add line breaks and spaces, so ignore anything outside the alphabet.
    const auto at = text.find(prefix);
    std::vector<uint8_t> out;
    if (at == std::string::npos) return out;
    uint32_t acc = 0; int bits = 0;
    for (size_t i = at + prefix.size(); i < text.size(); ++i) {
        const char* p = text[i] ? std::strchr(kAlphabet, text[i]) : nullptr;
        if (!p) continue;
        acc = acc << 6 | (uint32_t) (p - kAlphabet); bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back((uint8_t) (acc >> bits)); }
    }
    return out;
}
// "local, public, relay, IPv6": the kinds of address in one side's description.
std::string kinds(const std::string& sdp) {
    std::string out;
    auto add = [&](bool on, const char* what) { if (on) out += (out.empty() ? "" : ", ") + std::string(what); };
    add(sdp.find("typ host") != std::string::npos, "local");
    add(sdp.find("typ srflx") != std::string::npos, "public");
    add(sdp.find("typ relay") != std::string::npos, "relay");
    bool six = false;
    for (size_t at = 0; (at = sdp.find("a=candidate:", at)) != std::string::npos; ++at) {
        // Fields: foundation, component, protocol, priority, address
        size_t p = at + 12;
        for (int i = 0; i < 4 && p != std::string::npos; ++i) { p = sdp.find(' ', p); if (p != std::string::npos) ++p; }
        if (p == std::string::npos) break;
        const auto address = sdp.substr(p, sdp.find(' ', p) - p);
        six |= address.find(':') != std::string::npos && (address[0] == '2' || address[0] == '3');
    }
    add(six, "IPv6");
    return out.empty() ? "none" : out;
}
} // namespace

bool PeerLink::open() {
    juice_set_log_level(JUICE_LOG_LEVEL_ERROR);
    juice_config_t c{};
    c.concurrency_mode = JUICE_CONCURRENCY_MODE_THREAD;
    c.stun_server_host = servers.finder.c_str();
    c.stun_server_port = servers.finderPort;
    juice_turn_server_t relay{};
    if (!servers.relay.empty()) {
        relay.host = servers.relay.c_str(); relay.port = servers.relayPort;
        relay.username = servers.relayUser.c_str(); relay.password = servers.relayPassword.c_str();
        c.turn_servers = &relay;
        c.turn_servers_count = 1;
    }
    c.user_ptr = this;
    c.cb_state_changed = [](juice_agent_t*, juice_state_t s, void* u) {
        auto& me = *static_cast<PeerLink*>(u);
        if (s == JUICE_STATE_CONNECTED || s == JUICE_STATE_COMPLETED) {
            me.pathOpen_ = true;
        } else if (s == JUICE_STATE_FAILED) {
            me.pathOpen_ = false;
            if (me.state_ != State::EndedByPeer) me.state_ = State::Failed;
        }
    };
    c.cb_gathering_done = [](juice_agent_t*, void* u) { static_cast<PeerLink*>(u)->gathered(); };
    c.cb_recv = [](juice_agent_t*, const char* d, size_t n, void* u) {
        static_cast<PeerLink*>(u)->received(reinterpret_cast<const uint8_t*>(d), n);
    };
    state_ = State::Preparing;
    pathOpen_ = false;
    const std::lock_guard<std::mutex> g(agentMutex_);
    agent_ = juice_create(&c);
    return agent_ != nullptr;
}

void PeerLink::createInvite() {
    close();
    inviter_ = true;
    randomBytes(key_.data(), key_.size());
    if (!open() || juice_gather_candidates(agent_) != 0) state_ = State::Failed;
}

PeerLink::Accepted PeerLink::acceptInvite(const std::string& text) {
    const auto b = decode(text, kInvite);
    if (b.size() <= 32) return Accepted::NotACode;
    std::array<uint8_t, 32> key;
    std::copy(b.begin(), b.begin() + 32, key.begin());
    // The inviter can only ever use one reply, so answering twice would hang.
    if (std::find(used_.begin(), used_.end(), key) != used_.end()) return Accepted::UsedBefore;
    close();
    inviter_ = false;
    key_ = key;
    const std::string sdp(b.begin() + 32, b.end());
    if (!open() || juice_set_remote_description(agent_, sdp.c_str()) != 0 || juice_gather_candidates(agent_) != 0) {
        close();
        return Accepted::NotACode;
    }
    used_.push_back(key);
    { const std::lock_guard<std::mutex> g(codeMutex_); received_ = kinds(sdp); }
    return Accepted::Yes;
}

bool PeerLink::acceptReply(const std::string& text) {
    if (!agent_ || !inviter_) return false;
    const auto b = decode(text, kReply);
    const auto plain = unseal(key_, 2, b.data(), b.size());
    if (plain.empty()) return false;   // damaged, or an answer to an older invite
    const std::string sdp(plain.begin(), plain.end());
    if (juice_set_remote_description(agent_, sdp.c_str()) != 0) return false;
    const std::lock_guard<std::mutex> g(codeMutex_);
    received_ = kinds(sdp);
    return true;
}

void PeerLink::gathered() {
    char sdp[JUICE_MAX_SDP_STRING_LEN];
    if (juice_get_local_description(agent_, sdp, sizeof sdp) != 0) { state_ = State::Failed; return; }
    const std::string s(sdp);
    publicAddress_ = s.find("typ srflx") != std::string::npos;
    std::string text;
    if (inviter_) {
        std::vector<uint8_t> b(key_.begin(), key_.end());
        b.insert(b.end(), s.begin(), s.end());
        text = kInvite + encode(b);
    } else {
        text = kReply + encode(seal(key_, 2, reinterpret_cast<const uint8_t*>(s.data()), s.size()));
    }
    { const std::lock_guard<std::mutex> g(codeMutex_); code_ = text; offered_ = kinds(s); }
    auto expected = State::Preparing;
    state_.compare_exchange_strong(expected, State::WaitingForPeer);
}

void PeerLink::received(const uint8_t* d, size_t n) {
    const auto plain = unseal(key_, inviter_ ? 1 : 0, d, n);
    if (plain.size() == 1 && plain[0] == kGoodbye) {
        // Our own thread owns the agent, so only note it here. A later close() cleans up.
        pathOpen_ = false;
        state_ = State::EndedByPeer;
        return;
    }
    if (plain.empty()) return;
    if (!pathOpen_) return;
    if (state_.exchange(State::Connected) != State::Connected && onConnected) onConnected();
    if (onReceive) onReceive(plain.data(), plain.size());
}

void PeerLink::send(const uint8_t* d, size_t n) {
    if (!pathOpen_) return;
    const auto b = seal(key_, inviter_ ? 0 : 1, d, n);
    const std::lock_guard<std::mutex> g(agentMutex_);
    // 46 is "expedited forwarding", which some routers use to put audio first.
    if (agent_) juice_send_diffserv(agent_, reinterpret_cast<const char*>(b.data()), b.size(), 46 << 2);
}

std::string PeerLink::route() const {
    const std::lock_guard<std::mutex> g(agentMutex_);
    char l[JUICE_MAX_ADDRESS_STRING_LEN], r[JUICE_MAX_ADDRESS_STRING_LEN];
    if (!agent_ || juice_get_selected_addresses(agent_, l, sizeof l, r, sizeof r) != 0) return {};
    return std::string(l) + " to " + r;
}

bool PeerLink::relayed() const {
    const std::lock_guard<std::mutex> g(agentMutex_);
    char l[JUICE_MAX_CANDIDATE_SDP_STRING_LEN], r[JUICE_MAX_CANDIDATE_SDP_STRING_LEN];
    if (!agent_ || juice_get_selected_candidates(agent_, l, sizeof l, r, sizeof r) != 0) return false;
    return std::strstr(l, "typ relay") || std::strstr(r, "typ relay");
}

void PeerLink::disconnect() {
    for (int i = 0; i < 3; ++i) send(&kGoodbye, 1);   // repeated, as any one packet may be lost
    close();
}

void PeerLink::close() {
    juice_agent* old;
    { const std::lock_guard<std::mutex> g(agentMutex_); old = agent_; agent_ = nullptr; }
    if (old) juice_destroy(old);   // joins the library's thread, so never hold the lock here
    pathOpen_ = false;
    state_ = State::Idle;
    const std::lock_guard<std::mutex> g(codeMutex_);
    code_.clear();
    offered_.clear();
    received_.clear();
}

std::string PeerLink::progress() const {
    const std::lock_guard<std::mutex> g(codeMutex_);
    if (code_.empty()) return {};
    return "we offer " + offered_ + (received_.empty() ? std::string(", their code not used yet") : ", they offer " + received_)
         + (pathOpen_ ? ", path open" : ", no path");
}

} // namespace sameroom
