#pragma once
#include <PeerLink.h>
#include <juce_data_structures/juce_data_structures.h>
#include <thread>
#if ! JUCE_WINDOWS
 #include <sys/stat.h>
#endif

// Cloudflare's relay, for networks that refuse a direct connection. Its two keys
// stay on this computer. Each link gets a temporary password made from them, and
// only one of the two people needs to set this up.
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
    bool configured() const { return id_.isNotEmpty() && token_.isNotEmpty(); }
    const juce::String& id() const { return id_; }
    State state() const { return state_; }

    // Gets a temporary password, unless the last one is still fresh.
    void refresh() {
        if (!configured() || state_ == State::Checking) return;
        if (state_ == State::Ready && juce::Time::currentTimeMillis() - madeAt_ < 12 * 3600 * 1000) return;
        if (worker_.joinable()) worker_.join();
        state_ = State::Checking;
        madeAt_ = juce::Time::currentTimeMillis();
        worker_ = std::thread([this, url = api + "/v1/turn/keys/" + juce::URL::addEscapeChars(id_, false) + "/credentials/generate-ice-servers", token = token_] {
            state_ = fetch(url, token) ? State::Ready : State::Failed;
        });
    }
    void applyTo(sameroom::PeerLink::Servers& s) const {
        const bool on = configured() && state_ == State::Ready;
        s.relay = on ? host_ : std::string();
        s.relayPort = port_; s.relayUser = user_; s.relayPassword = password_;
    }

    juce::String api = "https://rtc.live.cloudflare.com";

private:
    bool fetch(const juce::String& address, const juce::String& token) {
        int status = 0;
        const auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
            .withExtraHeaders("Authorization: Bearer " + token + "\r\nContent-Type: application/json")
            .withConnectionTimeoutMs(6000).withStatusCode(&status);
        const auto in = juce::URL(address).withPOSTData(juce::String("{\"ttl\": 172800}")).createInputStream(options);
        if (!in) return false;
        const auto reply = juce::JSON::parse(in->readEntireStreamAsString());
        if (status < 200 || status > 299) return false;
        if (const auto* servers = reply["iceServers"].getArray())
            for (const auto& s : *servers) {
                const auto user = s["username"].toString(), password = s["credential"].toString();
                const auto* urls = s["urls"].getArray();
                if (user.isEmpty() || password.isEmpty() || !urls) continue;
                for (const auto& u : *urls) {
                    const auto text = u.toString();   // turn:host:port?transport=udp
                    if (!text.startsWith("turn:") || text.contains("transport=tcp")) continue;
                    const auto hostPort = text.fromFirstOccurrenceOf("turn:", false, false).upToFirstOccurrenceOf("?", false, false);
                    host_ = hostPort.upToFirstOccurrenceOf(":", false, false).toStdString();
                    port_ = (uint16_t) (hostPort.containsChar(':') ? hostPort.fromLastOccurrenceOf(":", false, false).getIntValue() : 3478);
                    user_ = user.toStdString();
                    password_ = password.toStdString();
                    return true;
                }
            }
        return false;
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
