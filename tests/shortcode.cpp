// Two real windows connecting with a short code through the service running on this
// computer or online: shortcode http://127.0.0.1:8788
#include "../plugin/Processor.h"
#include <ShortCode.h>
#include <iostream>
#include <juice/juice.h>

static int failed = 0;
static void check(bool ok, const juce::String& what) { std::cout << (ok ? "ok   " : "FAIL ") << what << std::endl; failed += !ok; }

struct Window {
    Window(Processor::Choice c, const juce::String& service) { p.meeting().service = p.relay().service = service; p.choose(c); p.prepareToPlay(48000, 256); e.reset(p.createEditor()); }
    template <typename T, typename F> T* find(F f) {
        for (auto* c : e->getChildren()) if (auto* t = dynamic_cast<T*>(c)) if (t->isVisible() && f(*t)) return t;
        return nullptr;
    }
    juce::TextButton* button(const juce::String& text) { return find<juce::TextButton>([&](auto& b) { return b.getButtonText() == text; }); }
    juce::TextEditor* box() { return find<juce::TextEditor>([](auto&) { return true; }); }
    bool says(const juce::String& text) { return find<juce::Label>([&](auto& l) { return l.getText().contains(text); }) != nullptr; }
    void press(const juce::String& text) {
        auto* b = button(text);
        check(b && b->isEnabled(), "can press " + text);
        if (b && b->isEnabled()) b->onClick();
    }
    void clear() { find<juce::Button>([](auto& b) { return b.getName() == "Clear the connection"; })->onClick(); }
    bool connected() { return p.link().state() == sameroom::PeerLink::State::Connected && box()->getText().startsWith("Connected") && box()->isReadOnly(); }
    void shot(const char* f) {
        auto out = juce::File::getCurrentWorkingDirectory().getChildFile(f);
        out.deleteFile();
        juce::FileOutputStream o(out);
        juce::PNGImageFormat().writeImageToStream(e->createComponentSnapshot(e->getLocalBounds(), true, 2.0f), o);
    }
    Processor p;
    std::unique_ptr<juce::AudioProcessorEditor> e;
};

int main(int argc, char** argv) {
    if (argc < 2) { std::cout << "give the address of the service\n"; return 1; }
    juce::ScopedJuceInitialiser_GUI gui;
    Processor::otherTakeFolder() = juce::File::createTempFile("takes"); Processor::otherTakeFolder().createDirectory();
    const juce::String service = argv[1];
    // The relay that the stand-in for Cloudflare points to.
    juice_server_credentials_t cred{"uu", "cc", 20};
    juice_server_config_t c{};
    c.credentials = &cred; c.credentials_count = 1; c.max_allocations = 20;
    c.bind_address = "127.0.0.1"; c.external_address = "127.0.0.1"; c.port = 3479; c.realm = "test";
    c.relay_port_range_begin = 50000; c.relay_port_range_end = 50100;
    check(juice_server_create(&c) != nullptr, "local relay runs");
    Window a(Processor::Choice::Producer, service), s(Processor::Choice::Singer, service);
    juce::AudioBuffer<float> audio(2, 256);
    juce::MidiBuffer midi;
    auto until = [&](auto f, int ms) {
        for (int i = 0; i < ms / 10 && !f(); ++i) {
            for (auto* w : {&a, &s}) { audio.clear(); w->p.processBlock(audio, midi); }
            juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
        }
        return f();
    };
    auto settle = [&] { until([] { return false; }, 200); };
    auto newCode = [&] {
        a.press("Create code");
        check(until([&] { return a.button("Copy code") && a.button("Copy code")->isEnabled(); }, 5000), "a code appears");
        const auto code = a.box()->getText();
        check(sameroom::ShortCode::tidy(code.toStdString()) == code.toStdString() && code.length() == 9, "it is short: " + code);
        return code;
    };
    auto type = [&](const juce::String& code) { s.box()->setText(code); settle(); s.press("Connect now"); };
    settle();
    a.shot("c-a1.png"); s.shot("c-s1.png");

    type("hello");
    check(until([&] { return s.says("isn't a complete code") && !s.box()->isReadOnly(); }, 8000), "nonsense is refused");   // the relay password comes first
    type("ZZZZ-0000");
    check(until([&] { return s.says("no session with that code"); }, 5000), "an unknown code is explained");

    auto code = newCode();
    a.shot("c-a2.png");
    type(code.substring(0, 8) + (code.endsWith("7") ? "8" : "7"));
    check(until([&] { return s.says("wasn't right") && a.says("typed a wrong code"); }, 10000), "one wrong letter cancels the code on both sides");
    s.shot("c-wrong.png");
    type(code);
    check(until([&] { return s.says("no session with that code"); }, 5000), "and it can't be tried again");

    code = newCode();
    type(" " + code.toLowerCase().replace("-", " ") + "\n");
    settle(); s.shot("c-s2.png");
    const auto t = juce::Time::getMillisecondCounter();
    check(until([&] { return a.connected() && s.connected() && a.p.stats().linked && s.p.stats().linked; }, 45000), "typing the code connects both, nothing sent back by hand");
    std::cout << "     took " << (juce::Time::getMillisecondCounter() - t) / 1000.0 << " s\n";
    const juce::String progress = a.p.link().progress();
    check(progress.fromFirstOccurrenceOf("we offer", false, false).upToFirstOccurrenceOf("they offer", false, false).contains("relay")
              && progress.fromFirstOccurrenceOf("they offer", false, false).contains("relay"), "both sides bring the relay: " + progress);
    settle(); a.shot("c-a3.png");
    Window third(Processor::Choice::Singer, service);
    third.box()->setText(code); until([&] { return false; }, 200); third.press("Connect now");
    check(until([&] { return third.says("no session") || third.says("already used"); }, 5000), "a third person can't use the code");

    s.clear();
    check(until([&] { return a.button("Create code") != nullptr && a.says("other side ended"); }, 3000), "x ends it for both");
    code = newCode();
    type(code);
    check(until([&] { return a.connected() && s.connected(); }, 45000), "a new code connects again");
    s.clear(); until([&] { return a.button("Create code") != nullptr; }, 3000);

    code = newCode();
    const auto began = juce::Time::getMillisecondCounter();
    a.clear();
    check(juce::Time::getMillisecondCounter() - began < 500 && a.button("Create code"), "x while waiting is immediate");
    s.p.meeting().patienceMs = 3000;
    type(code);
    check(until([&] { return s.says("isn't answering"); }, 10000), "a singer isn't left waiting for a producer who gave up");

    a.p.meeting().service = s.p.meeting().service = "http://127.0.0.1:1";
    a.press("Create code");
    check(until([&] { return a.button("Copy invite") && a.box()->getText().startsWith("SR-INVITE-"); }, 60000), "without the service the producer gets a long invite");
    check(a.says("isn't answering"), "and is told why");
    s.box()->setText(a.box()->getText()); settle(); s.press("Connect now");
    check(until([&] { return s.button("Copy reply") && s.button("Copy reply")->isEnabled(); }, 45000), "which the singer's box accepts too");
    std::cout << (failed ? "FAILED\n" : "PASSED\n");
    return failed;
}
