// Asks the service for a relay password and the relay for a place, the way the
// plugin does: relaycheck https://the-service
#include "../plugin/Relay.h"
#include <iostream>
using sameroom::PeerLink;

int main(int argc, char** argv) {
    if (argc < 2) { std::cout << "give the address of the service\n"; return 1; }
    juce::ScopedJuceInitialiser_GUI init;
    auto until = [](auto f, int ms) { for (int i = 0; i < ms / 20 && !f(); ++i) juce::Thread::sleep(20); return f(); };
    Relay relay(juce::File::createTempFile("xml"));
    relay.service = argv[1];
    relay.refresh();
    until([&] { return relay.state() != Relay::State::Checking; }, 15000);
    if (relay.state() != Relay::State::Ready) { std::cout << "FAILED: the service gave no relay password\n"; return 1; }
    PeerLink link;
    relay.applyTo(link.servers);
    link.createInvite();
    until([&] { return !link.code().empty(); }, 40000);
    const auto p = link.progress();
    const bool ok = p.find("relay") != std::string::npos;
    std::cout << p << (ok ? "\nPASSED\n" : "\nFAILED: the relay gave us no place\n");
    return !ok;
}
