#pragma once
#include <PeerLink.h>
#include <juce_data_structures/juce_data_structures.h>
#include <thread>
#if ! JUCE_WINDOWS
 #include <sys/stat.h>
#endif

#ifndef SAMEROOM_SERVICE
 #define SAMEROOM_SERVICE ""
#endif

// Cloudflare's relay, for networks that refuse a direct connection. The service in
// service/ hands out a temporary password. Without a service, people can enter
// two keys of their own, which stay on this computer. One side having it is enough.
class Relay {
public:
    enum class State { Off, Checking, Ready, Failed };

    explicit Relay(juce::File settings = defaultFile()) : file_(std::move(settings)) {
        if (const auto t = juce::ValueTree::fromXml(file_.loadFileAsString()); t.hasType("Relay")) {
            id_ = t["id"].toString();
            token_ = t["token"].toString();
        }
    }
    ~Relay() { if (worker_.joinable()) worker_.join(); }

    static juce::File defaultFile() {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
           #if JUCE_MAC
            .getChildFile("Application Support")
           #endif
            .getChildFile("SameRoom/relay.xml");
    }

    // Everything below is called on the message thread.
    void save(const juce::String& id, const juce::String& token) {
        id_ = id.trim(); token_ = token.trim();
        madeAt_ = 0;
        if (state_ != State::Checking) state_ = State::Off;
        if (!configured()) { file_.deleteFile(); return; }
        juce::ValueTree t("Relay");
        t.setProperty("id", id_, nullptr);
        t.setProperty("token", token_, nullptr);
        file_.getParentDirectory().createDirectory();
        file_.replaceWithText({});
       #if ! JUCE_WINDOWS
        ::chmod(file_.getFullPathName().toRawUTF8(), 0600);   // for this user's eyes only
       #endif
        file_.appendText(t.toXmlString());
        refresh();
    }
    bool available() const { return configured() || service.isNotEmpty(); }
    bool configured() const { return id_.isNotEmpty() && token_.isNotEmpty(); }
    const juce::String& id() const { return id_; }
    State state() const { return state_; }

    // Gets a temporary password, unless the last one is still fresh.
    void refresh() {
        if (!available() || state_ == State::Checking) return;
        if (state_ == State::Ready && juce::Time::currentTimeMillis() - madeAt_ < 12 * 3600 * 1000) return;
        if (worker_.joinable()) worker_.join();
        state_ = State::Checking;
        madeAt_ = juce::Time::currentTimeMillis();
        const auto url = configured() ? api + "/v1/turn/keys/" + juce::URL::addEscapeChars(id_, false) + "/credentials/generate-ice-servers"
                                      : service + "/relay";
        worker_ = std::thread([this, url, token = token_] {
            state_ = fetch(url, token) ? State::Ready : State::Failed;
        });
    }
    void applyTo(sameroom::PeerLink::Servers& s) const {
        const bool on = available() && state_ == State::Ready;
        s.relay = on ? host_ : std::string();
        s.relayPort = port_; s.relayUser = user_; s.relayPassword = password_;
    }

    // Picks the UDP relay out of Cloudflare's answer.
    static bool read(const juce::String& answer, sameroom::PeerLink::Servers& out) {
        const auto reply = juce::JSON::parse(answer);
        if (const auto* servers = reply["iceServers"].getArray())
            for (const auto& s : *servers) {
                const auto user = s["username"].toString(), password = s["credential"].toString();
                const auto* urls = s["urls"].getArray();
                if (user.isEmpty() || password.isEmpty() || !urls) continue;
                for (const auto& u : *urls) {
                    const auto text = u.toString();   // turn:host:port?transport=udp
                    if (!text.startsWith("turn:") || text.contains("transport=tcp")) continue;
                    const auto hostPort = text.fromFirstOccurrenceOf("turn:", false, false).upToFirstOccurrenceOf("?", false, false);
                    out.relay = hostPort.upToFirstOccurrenceOf(":", false, false).toStdString();
                    out.relayPort = (uint16_t) (hostPort.containsChar(':') ? hostPort.fromLastOccurrenceOf(":", false, false).getIntValue() : 3478);
                    out.relayUser = user.toStdString();
                    out.relayPassword = password.toStdString();
                    return true;
                }
            }
        return false;
    }

    juce::String service = SAMEROOM_SERVICE;
    juce::String api = "https://rtc.live.cloudflare.com";

private:
    bool fetch(const juce::String& address, const juce::String& token) {
        int status = 0;
        const auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
            .withExtraHeaders((token.isEmpty() ? juce::String() : "Authorization: Bearer " + token + "\r\n") + "Content-Type: application/json")
            .withConnectionTimeoutMs(6000).withStatusCode(&status);
        const auto in = juce::URL(address).withPOSTData(juce::String("{\"ttl\": 172800}")).createInputStream(options);
        if (!in) return false;
        const auto text = in->readEntireStreamAsString();
        sameroom::PeerLink::Servers found;
        if (status < 200 || status > 299 || !read(text, found)) return false;
        host_ = found.relay; port_ = found.relayPort; user_ = found.relayUser; password_ = found.relayPassword;
        return true;
    }
    juce::File file_;
    juce::String id_, token_;
    juce::int64 madeAt_ = 0;
    std::atomic<State> state_{State::Off};
    // Written by the worker while Checking, read only once Ready.
    std::string host_, user_, password_;
    uint16_t port_ = 3478;
    std::thread worker_;
};
