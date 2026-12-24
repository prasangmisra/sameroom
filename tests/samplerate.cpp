// Two plugins whose projects use different sample rates: both must say so, name both
// rates, and recover without new codes once one project is changed.
#include "../plugin/Processor.h"
#include <iostream>

static int failed = 0;
static void check(bool ok, const char* what) { std::cout << (ok ? "ok   " : "FAIL ") << what << std::endl; failed += !ok; }

int main() {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto folder = juce::File::createTempFile("takes"); folder.createDirectory();
    Processor::otherTakeFolder() = folder;
    Processor a, s;
    a.prepareToPlay(48000, 256); s.prepareToPlay(44100, 256);
    a.choose(Processor::Choice::Producer); s.choose(Processor::Choice::Singer);
    juce::AudioBuffer<float> audio(2, 256);
    juce::MidiBuffer midi;
    auto until = [&](auto f, int ms) {
        for (int i = 0; i < ms / 5 && !f(); ++i) {
            for (auto* p : {&a, &s}) { audio.clear(); p->processBlock(audio, midi); }
            juce::Thread::sleep(5);
        }
        return f();
    };
    auto shot = [](Processor& p, const char* f) {
        std::unique_ptr<juce::AudioProcessorEditor> e(p.createEditor());
        juce::File out = juce::File::getCurrentWorkingDirectory().getChildFile(f);
        out.deleteFile();
        juce::FileOutputStream o(out);
        juce::PNGImageFormat().writeImageToStream(e->createComponentSnapshot(e->getLocalBounds(), true, 2.0f), o);
    };
    a.link().createInvite();
    until([&] { return !a.link().code().empty(); }, 40000);
    s.link().acceptInvite(a.link().code());
    until([&] { return !s.link().code().empty(); }, 40000);
    check(a.link().acceptReply(s.link().code()), "codes swapped");
    check(until([&] { return a.stats().linked && s.stats().linked; }, 20000), "different rates still connect");
    check(until([&] { return a.stats().rateMismatch && s.stats().rateMismatch; }, 5000), "both sides notice");
    check(a.stats().rate == 48000 && a.stats().peerRate == 44100, "the producer knows both rates");
    check(s.stats().rate == 44100 && s.stats().peerRate == 48000, "the singer knows both rates");
    shot(a, "rate-producer.png"); shot(s, "rate-singer.png");
    s.prepareToPlay(48000, 256);   // what Logic does when the project's rate is changed
    check(until([&] { return a.stats().linked && s.stats().linked && s.stats().peerRate == 48000 && !a.stats().rateMismatch && !s.stats().rateMismatch; }, 10000),
          "matching the rates clears it on both sides, without new codes");
    // Projects saved before 0.2.5 hold a 0 that nobody chose. A 0 saved since then is a choice.
    auto restored = [](const char* key, double v) {
        juce::ValueTree t("SameRoom"); t.setProperty("role", 2, nullptr); t.setProperty(key, v, nullptr);
        juce::MemoryBlock b; { juce::MemoryOutputStream o(b, false); t.writeToStream(o); }
        Processor p; p.setStateInformation(b.getData(), (int) b.getSize()); return p.monitor();
    };
    check(Processor().monitor() == 1 && restored("monitor", 0) == 1 && restored("monitor", 0.5) == 0.5f && restored("ownVoice", 0) == 0, "own voice is on by default, also in older projects");
    std::cout << (failed ? "FAILED\n" : "PASSED\n");
    return failed;
}
