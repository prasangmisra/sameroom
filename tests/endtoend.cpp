// Two real plugin instances, connected by real encrypted UDP on this machine, in real time.
#include "../plugin/Processor.h"
#include <iostream>

struct FakeLogic : juce::AudioPlayHead {
    bool playing = false; juce::int64 pos = 0;
    juce::Optional<PositionInfo> getPosition() const override {
        PositionInfo i; i.setIsPlaying(playing); i.setTimeInSamples(pos);
        i.setBpm(120); i.setPpqPosition((double) pos / 24000.0); i.setTimeSignature(TimeSignature{4, 4}); return i;
    }
};
static float song(juce::int64 p) { return sameroom::fromInt24((int32_t) ((uint32_t) (p * 2654435761u) >> 9) - 0x400000); }

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI gui;
    Processor a, s;
    FakeLogic host;
    a.setPlayHead(&host);
    constexpr int B = 256;
    for (auto* p : {&a, &s}) p->prepareToPlay(48000, B);
    a.choose(Processor::Choice::Producer);
    s.choose(Processor::Choice::Singer);

    auto waitFor = [](auto f, int ms) { for (int i = 0; i < ms / 20 && !f(); ++i) juce::Thread::sleep(20); return f(); };
    using St = sameroom::PeerLink::State;
    a.link().createInvite();
    if (!waitFor([&] { return !a.link().code().empty(); }, 40000)) { std::cout << "FAIL no invite\n"; return 1; }
    std::cout << "invite is " << a.link().code().size() << " characters\n";
    if (s.link().acceptInvite("hello") != sameroom::PeerLink::Accepted::NotACode || s.link().acceptInvite("Hi! " + a.link().code().insert(80, "\n")) != sameroom::PeerLink::Accepted::Yes) { std::cout << "FAIL invite\n"; return 1; }
    if (!waitFor([&] { return !s.link().code().empty(); }, 40000)) { std::cout << "FAIL no reply\n"; return 1; }
    if (argc > 1) juce::Thread::sleep(1000 * std::atoi(argv[1]));   // someone is slow to paste
    if (a.link().acceptReply("SR-REPLY-AAAA") || !a.link().acceptReply(s.link().code())) { std::cout << "FAIL reply\n"; return 1; }
    if (!waitFor([&] { return a.link().state() == St::Connected && s.link().state() == St::Connected; }, 20000)) { std::cout << "FAIL connect\n"; return 1; }
    std::cout << "connected " << a.link().route() << "\n";

    juce::AudioBuffer<float> ba(2, B), bs(2, B), heard(2, B);
    juce::MidiBuffer m;
    heard.clear();
    int64_t good = 0, bad = 0;
    auto next = juce::Time::getMillisecondCounterHiRes();
    auto run = [&](double sec, bool score) {
        for (int k = 0; k < (int) (sec * 48000 / B); ++k) {
            for (int i = 0; i < B; ++i) for (int ch = 0; ch < 2; ++ch) ba.setSample(ch, i, host.playing ? song(host.pos + i) : 0.0f);
            a.processBlock(ba, m);
            if (score) for (int i = 0; i < B; ++i) (ba.getSample(0, i) == song(host.pos + i) ? good : bad)++;
            if (host.playing) host.pos += B;
            bs.makeCopyOf(heard);              // the singer returns exactly what was heard, one block later
            s.processBlock(bs, m);
            heard.makeCopyOf(bs);
            next += B * 1000.0 / 48000;
            while (juce::Time::getMillisecondCounterHiRes() < next) juce::Thread::sleep(1);
        }
    };
    juce::MemoryBlock st;   // set the known one-block loopback through the saved state
    { juce::ValueTree t("SameRoom"); t.setProperty("role", 2, nullptr); t.setProperty("loopback", B, nullptr); t.setProperty("rate", 48000.0, nullptr);
      t.setProperty("ownVoice", 0.0, nullptr);   // here the headphones are wired straight to the microphone
      juce::MemoryOutputStream o(st, false); t.writeToStream(o); }
    s.setStateInformation(st.getData(), (int) st.getSize());

    run(1, false);
    host.playing = true; run(6, false);
    host.playing = false; run(1, false);
    host.pos = 0; host.playing = true; run(1, false); run(2, true);
    auto shot = [](Processor& p, const char* f) {
        std::unique_ptr<juce::AudioProcessorEditor> e(p.createEditor());
        const auto img = e->createComponentSnapshot(e->getLocalBounds(), true, 2.0f);
        juce::File out = juce::File::getCurrentWorkingDirectory().getChildFile(f);
        out.deleteFile();
        juce::FileOutputStream o(out);
        juce::PNGImageFormat().writeImageToStream(img, o);
    };
    shot(a, "producer.png"); shot(s, "singer.png");
    const auto pass = a.stats().pass;
    host.playing = false; run(5, false);
    // The vocal is loaded and recorded in one go, with the panel's advice checked along the way.
    auto advice = [&] { const auto st2 = a.stats(); return Guide::forProducer(st2, a.transport(), a.lastVocalUsed(st2), [&](int64_t p) { return a.barAt(p); }); };
    int steps = 0;
    auto expect = [&](int step, const char* head, const char* file) {
        const auto g = advice(); const bool yes = g.step == step && g.head.startsWith(head);
        std::cout << (yes ? "ok   " : "FAIL ") << g.step << " | " << g.head << "\n"; steps += yes; shot(a, file);
    };
    expect(2, "Vocal saved: bar 1 to bar 2", "step2.png");
    a.setReplay(true); run(0.3, false); expect(3, "Record it in Logic", "step3.png");
    host.pos = 0; host.playing = true; run(1.5, false); expect(3, "Keep recording", "step3-rec.png");
    run(3, false); expect(3, "Press Stop now", "step3-stop.png");
    host.playing = false; run(0.3, false); expect(3, "Done", "step3-done.png");
    a.setReplay(false); run(0.3, false); expect(1, "Let your singer sing it first", "step1.png");
    host.pos = 0; host.playing = true; run(2, false); expect(1, "Saving the vocal", "step1-sing.png");
    host.playing = false; run(1, false);
    Processor fresh; shot(fresh, "start.png");
    fresh.prepareToPlay(48000, B); fresh.choose(Processor::Choice::Producer); shot(fresh, "producer-new.png");
    fresh.choose(Processor::Choice::Singer); shot(fresh, "singer-new.png");

    std::cout << good << " samples exact, " << bad << " wrong, take file " << a.stats().lastTake
              << (a.stats().lastTakeComplete ? " complete" : " INCOMPLETE") << "\n";
    const bool ok = steps == 7 && pass == sameroom::Pass::Take && bad == 0 && good > 90000 && a.stats().lastTakeComplete;
    std::cout << (ok ? "PASSED\n" : "FAILED\n");
    return ok ? 0 : 1;
}
