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
// Sings from 3.5 s to 9 s of the song, silent elsewhere, like a part in the middle of a song.
static float song(juce::int64 p) { return p < 168000 || p >= 432000 ? 0.0f : sameroom::fromInt24((int32_t) ((uint32_t) (p * 2654435761u) >> 9) - 0x400000); }

static int failed = 0;
static void check(bool ok, const juce::String& what) { std::cout << (ok ? "ok   " : "FAIL ") << what << std::endl; failed += !ok; }

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI gui;
    const auto folder = juce::File::createTempFile("takes");   // both plugins share it, as they run on one computer
    folder.createDirectory();
    Processor::otherTakeFolder() = folder;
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
    auto run = [&](double sec, bool score = false) {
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
    auto play = [&](double from, double sec, bool score = false) { host.pos = (juce::int64) (from * 48000); host.playing = true; run(sec, score); };
    auto stop = [&](double sec) { host.playing = false; run(sec); };
    auto shot = [](Processor& p, const char* f) {
        std::unique_ptr<juce::AudioProcessorEditor> e(p.createEditor());
        const auto img = e->createComponentSnapshot(e->getLocalBounds(), true, 2.0f);
        juce::File out = juce::File::getCurrentWorkingDirectory().getChildFile(f);
        out.deleteFile();
        juce::FileOutputStream o(out);
        juce::PNGImageFormat().writeImageToStream(img, o);
    };
    auto expect = [&](int step, const char* head, const char* file) {
        const auto st = a.stats();
        const auto g = Guide::forProducer(st, a.transport(), a.placed(st), [&](int64_t p) { return a.barAt(p); });
        check(g.step == step && g.head.startsWith(head), "step " + juce::String(g.step) + ": " + g.head);
        shot(a, file);
    };
    auto wavs = [&] { return folder.findChildFiles(juce::File::findFiles, true, "*.wav").size(); };
    juce::MemoryBlock st;   // set the known one-block loopback through the saved state
    { juce::ValueTree t("SameRoom"); t.setProperty("role", 2, nullptr); t.setProperty("loopback", B, nullptr); t.setProperty("rate", 48000.0, nullptr);
      t.setProperty("ownVoice", 0.0, nullptr);   // here the headphones are wired straight to the microphone
      juce::MemoryOutputStream o(st, false); t.writeToStream(o); }
    s.setStateInformation(st.getData(), (int) st.getSize());

    auto window = [](Processor& p) {   // everything written in boxes and labels, in both roles' windows
        std::unique_ptr<juce::AudioProcessorEditor> e(p.createEditor());
        juce::StringArray t;
        for (auto* c : e->getChildren()) {
            if (auto* l = dynamic_cast<juce::Label*>(c); l && l->isVisible()) t.add(l->getText());
            if (auto* b = dynamic_cast<juce::TextEditor*>(c); b && b->isVisible()) t.add(b->getText());
        }
        return t;
    };
    for (auto* p : {&a, &s}) {
        const auto t = window(*p);
        check(t.contains("Connected") && !t.joinIntoString(" ").containsIgnoreCase("relay"), "the window says just Connected");
        check(t.contains("Version " SAMEROOM_VERSION), "and shows the version");
    }
    run(1); expect(1, "Nothing is being recorded", "1-idle.png");
    play(2, 2.5); expect(1, "Live, not recording", "1-live.png"); shot(s, "singer-live.png"); stop(0.7);
    check(wavs() == 0 && a.takes().empty(), "playing without Record saves nothing");

    a.setRecord(true); run(0.2); expect(1, "Ready to record", "1-armed.png");
    play(1, 5); expect(1, "Recording 0:0", "1-recording.png"); shot(s, "singer-recording.png"); run(5); stop(1.2);
    check(!a.stats().armed, "stopping the song switches Record off");
    expect(2, "Take 1: bar 2 to bar 5", "2-take.png");

    // The file for the track: begins on a bar, and is right sample for sample.
    const auto first = a.stats().keptId;
    const auto e = a.exportTake(first);
    check(e.bar == 1 && e.start == 0 && e.file.getFileName() == "SameRoom take 1 - drop at bar 1.wav", e.file.getFileName());
    check(a.exportTake(first).file == e.file, "asking again gives the same file");
    { juce::WavAudioFormat wav;
      std::unique_ptr<juce::AudioFormatReader> r(wav.createReaderFor(new juce::FileInputStream(e.file), true));
      juce::AudioBuffer<float> x(1, r ? (int) r->lengthInSamples : 1); x.clear();
      if (r) r->read(&x, 0, x.getNumSamples(), 0, true, false);
      int64_t wrong = 0;
      for (int i = 0; i < x.getNumSamples(); ++i) wrong += x.getSample(0, i) != song(e.start + i);
      check(r && r->bitsPerSample == 24 && r->sampleRate == 48000 && x.getNumSamples() > 432000 && wrong == 0,
            juce::String(x.getNumSamples()) + " samples in the file, " + juce::String(wrong) + " out of place when dropped at that bar");
      check(r && r->metadataValues[juce::WavAudioFormat::bwavTimeReference].getLargeIntValue() == e.start, "its timestamp is that bar"); }

    a.setReplay(true); run(0.3); expect(3, "Record take 1 in Logic", "3-place.png");
    good = bad = 0;
    play(1, 5, true); expect(3, "Keep recording", "3-playing.png");
    run(3.6, true); expect(3, "Press Stop now", "3-stop.png");
    check(bad == 0 && good > 400000, "played onto the track: " + juce::String(good) + " samples exact, " + juce::String(bad) + " wrong");
    stop(0.3); expect(3, "Done", "3-done.png");
    a.setReplay(false); run(0.3); expect(1, "Nothing is being recorded", "1-after.png");

    a.setRecord(true); run(0.1); play(6, 4.2); stop(1.2);
    check(a.takes().size() == 2 && a.stats().keptNumber == 2, "a second recording is added, the first is still there");
    const auto second = a.exportTake(a.stats().keptId);
    check(second.bar == 3 && second.start == 4 * 48000, "it begins a bar before the vocal, on bar " + juce::String(second.bar) + ": " + second.file.getFileName());
    shot(a, "2-second.png");
    a.selectTake(first); run(0.1);
    check(a.stats().keptNumber == 1, "back to the first one");

    run(3.5);
    check(a.stats().lastTakeComplete, "the producer's file is complete");
    Processor fresh; shot(fresh, "start.png");
    fresh.prepareToPlay(48000, B); fresh.choose(Processor::Choice::Producer); shot(fresh, "producer-new.png");
    fresh.choose(Processor::Choice::Singer); shot(fresh, "singer-new.png");
    a.choose(Processor::Choice::None); s.choose(Processor::Choice::None);
    folder.deleteRecursively();
    std::cout << (failed ? "FAILED\n" : "PASSED\n");
    return failed != 0;
}
