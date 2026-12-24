#pragma once
#include "Relay.h"
#include <PeerLink.h>
#include <ShortCode.h>
#include <juce_events/juce_events.h>

// Connects two people from one short code. It passes the same invite and reply
// people can swap by hand, sealed, through the service in service/worker.js.
// While it is active, only this thread touches the link.
class Meeting : private juce::Thread {
public:
    enum class State { Off, Opening, Waiting, Joining, Linking, Failed };
    enum class Problem { None, NoService, NoSuchCode, WrongCode, UsedCode, NoAnswer, Busy, LinkFailed };

    explicit Meeting(sameroom::PeerLink& link) : Thread("SameRoom meeting"), link_(link) {}
    ~Meeting() override { cancel(); }

    juce::String service = SAMEROOM_SERVICE;   // empty: people swap the long codes themselves
    int patienceMs = 45000;                    // how long the singer waits for the producer's computer

    // Everything below is called on the message thread.
    void host(const sameroom::PeerLink::Servers& servers) { begin({}, servers); }
    void join(const std::string& code, const sameroom::PeerLink::Servers& servers) { begin(code, servers); }
    void cancel() {
        signalThreadShouldExit();
        notify();
        { const juce::ScopedLock g(requestLock_); if (request_) request_->cancel(); }
        stopThread(10000);
        state_ = State::Off;
        problem_ = Problem::None;
    }
    State state() const { return state_; }
    bool active() const { const auto s = state_.load(); return s != State::Off && s != State::Failed; }
    bool busy() const { return active() && state_ != State::Linking; }
    Problem problem() const { return problem_; }
    juce::String code() const { const juce::ScopedLock g(codeLock_); return code_; }

private:
    struct Reply { int status = 0; juce::String text; };
    enum : uint8_t { kInviteNote = 1, kReplyNote = 2 };

    void begin(const std::string& code, const sameroom::PeerLink::Servers& servers) {
        cancel();
        link_.close();
        link_.servers = servers;
        producer_ = code.empty();
        token_ = {};
        { const juce::ScopedLock g(codeLock_); code_ = code; }
        state_ = producer_ ? State::Opening : State::Joining;
        startThread();
    }

    void run() override {
        const auto p = producer_ ? runProducer() : runSinger();
        if (threadShouldExit()) return;
        problem_ = p;
        if (p != Problem::None) link_.close();
        state_ = p == Problem::None ? State::Linking : State::Failed;
    }

    Problem runProducer() {
        std::unique_ptr<sameroom::ShortCode> key;
        std::string code;
        Reply r;
        for (int i = 0; i < 5; ++i) {   // another pair may have the same meeting place
            code = sameroom::ShortCode::random();
            key = std::make_unique<sameroom::ShortCode>(code);
            r = ask("PUT", code, "/a1", pack(key->hello()));
            if (r.status != 409) break;
        }
        if (r.status != 201) return r.status == 429 ? Problem::Busy : Problem::NoService;
        token_ = r.text;
        { const juce::ScopedLock g(codeLock_); code_ = code; }
        state_ = State::Waiting;

        std::vector<uint8_t> b;
        if (const auto p = await(code, "/b1", 60 * 60 * 1000, b); p != Problem::None) return p;
        state_ = State::Joining;
        const bool right = key->admit(b);
        if (!right) { ask("DELETE", code, "", {}); return Problem::WrongCode; }

        link_.createInvite();
        const auto invite = ownCode();
        if (invite.empty()) return Problem::LinkFailed;
        if (ask("PUT", code, "/a2", pack(key->seal(kInviteNote, invite))).status != 201) return Problem::NoService;
        if (const auto p = await(code, "/b2", patienceMs * 2, b); p != Problem::None) return p;
        const bool linked = link_.acceptReply(key->unseal(kReplyNote, b));
        ask("DELETE", code, "", {});
        return linked ? Problem::None : Problem::WrongCode;
    }

    Problem runSinger() {
        const auto code = this->code().toStdString();
        sameroom::ShortCode key(code);
        std::vector<uint8_t> b;
        if (const auto p = await(code, "/a1", 10000, b); p != Problem::None) return p;
        const auto proof = key.join(b);
        if (proof.empty()) return Problem::WrongCode;
        const auto r = ask("PUT", code, "/b1", pack(proof));
        if (r.status != 201) return r.status == 409 ? Problem::UsedCode : r.status == 404 ? Problem::NoSuchCode : r.status == 429 ? Problem::Busy : Problem::NoService;
        token_ = r.text;
        // The producer's computer throws the code away if ours was wrong.
        if (const auto p = await(code, "/a2", patienceMs, b); p != Problem::None) return p == Problem::NoSuchCode ? Problem::WrongCode : p;
        if (link_.acceptInvite(key.unseal(kInviteNote, b)) != sameroom::PeerLink::Accepted::Yes) return Problem::WrongCode;
        const auto reply = ownCode();
        if (reply.empty()) return Problem::LinkFailed;
        return ask("PUT", code, "/b2", pack(key.seal(kReplyNote, reply))).status == 201 ? Problem::None : Problem::NoService;
    }

    // Keeps asking until the note is there. Short network trouble is ridden out.
    Problem await(const std::string& code, const char* note, int ms, std::vector<uint8_t>& out) {
        const auto start = juce::Time::getMillisecondCounter();
        bool answered = false;
        while (!threadShouldExit()) {
            const auto r = ask("GET", code, note, {});
            if (r.status == 200) { out = unpack(r.text); return Problem::None; }
            if (r.status == 404) return Problem::NoSuchCode;
            answered |= r.status == 204;
            const auto waited = (int) (juce::Time::getMillisecondCounter() - start);
            if (waited > ms) return answered ? Problem::NoAnswer : Problem::NoService;
            wait(waited < 120000 ? 1000 : 3000);
        }
        return Problem::None;
    }

    std::string ownCode() {
        while (!threadShouldExit() && link_.code().empty() && link_.state() != sameroom::PeerLink::State::Failed) wait(20);
        return link_.code();
    }

    Reply ask(const char* method, const std::string& code, const char* note, const juce::String& body) {
        Reply r;
        juce::URL url(service + "/codes/" + sameroom::ShortCode::room(code) + note);
        if (body.isNotEmpty()) url = url.withPOSTData(body);
        {
            const juce::ScopedLock g(requestLock_);
            if (threadShouldExit()) return r;
            request_ = std::make_unique<juce::WebInputStream>(url, body.isNotEmpty());
        }
        request_->withCustomRequestCommand(method).withConnectionTimeout(8000);
        request_->withExtraHeaders("Content-Type: text/plain" + (token_.isEmpty() ? juce::String() : "\r\nAuthorization: Bearer " + token_));
        if (request_->connect(nullptr)) {
            r.status = request_->getStatusCode();
            if (r.status != 204) r.text = request_->readEntireStreamAsString();
        }
        const juce::ScopedLock g(requestLock_);
        request_ = nullptr;
        return r;
    }

    static juce::String pack(const std::vector<uint8_t>& b) { return juce::Base64::toBase64(b.data(), b.size()); }
    static std::vector<uint8_t> unpack(const juce::String& s) {
        juce::MemoryOutputStream o;
        if (!juce::Base64::convertFromBase64(o, s.trim())) return {};
        const auto* p = static_cast<const uint8_t*>(o.getData());
        return {p, p + o.getDataSize()};
    }

    sameroom::PeerLink& link_;
    std::atomic<State> state_{State::Off};
    std::atomic<Problem> problem_{Problem::None};
    bool producer_ = false;
    juce::String token_;
    juce::CriticalSection codeLock_, requestLock_;
    juce::String code_;
    std::unique_ptr<juce::WebInputStream> request_;
};
