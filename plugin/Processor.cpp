#include "Processor.h"

using sameroom::Engine;

juce::AudioProcessorEditor* makeEditor(Processor&);

Processor::Processor()
    : AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo())
                                      .withOutput("Output", juce::AudioChannelSet::stereo())),
      Thread("SameRoom network") {
    link_.onReceive = [this](const uint8_t* d, size_t n) {
        const juce::ScopedLock g(engineLock_);
        if (engine_) engine_->receive(d, n);
    };
    for (auto& b : beats_) b = unknown;
    for (auto& b : barStarts_) b = noBar;
    startThread(Thread::Priority::high);
}

Processor::~Processor() {
    meeting_.cancel();
    stopThread(2000);
    link_.close();
}

juce::File Processor::takeFolder() {
    if (otherTakeFolder() != juce::File()) return otherTakeFolder();
    return juce::File::getSpecialLocation(juce::File::userMusicDirectory).getChildFile("SameRoom Takes");
}

void Processor::rebuild() {
    std::shared_ptr<Engine> fresh;
    if (rate_ > 0 && choice_ != Choice::None) {
        const auto folder = takeFolder();
        folder.createDirectory();
        fresh = std::make_shared<Engine>(choice_ == Choice::Producer ? Role::Producer : Role::Singer,
                                         (uint32_t) rate_, folder.getFullPathName().toStdString());
        fresh->setTrim(trim_);
        fresh->setLoopback(loopback_);
        fresh->setMonitor(monitor_);
        fresh->send = [this](const uint8_t* d, size_t n) { link_.send(d, n); };
    }
    // The old engine is destroyed after both locks are released.
    const juce::ScopedLock audio(getCallbackLock());
    const juce::ScopedLock g(engineLock_);
    engine_.swap(fresh);
}

void Processor::choose(Choice c) {
    if (c == choice_) return;
    meeting_.cancel();
    link_.close();
    choice_ = c;
    rebuild();
}

void Processor::prepareToPlay(double rate, int block) {
    scratch_.setSize(2, std::max(block, 4096));
    if (rate == rate_ && engine_) return;   // keep the session alive when only the buffer size changes
    if (rate_ > 0 && rate != rate_) loopback_ = (int) (loopback_ * rate / rate_);
    rate_ = rate;
    rebuild();
}

bool Processor::isBusesLayoutSupported(const BusesLayout& l) const {
    const auto in = l.getMainInputChannelSet(), out = l.getMainOutputChannelSet();
    const auto mono = juce::AudioChannelSet::mono(), stereo = juce::AudioChannelSet::stereo();
    return (in == mono && (out == mono || out == stereo)) || (in == stereo && out == stereo);
}

void Processor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) {
    const juce::ScopedNoDenormals nd;
    lastBlock_ = juce::jmax<juce::uint32>(1, juce::Time::getMillisecondCounter());
    const int n = buffer.getNumSamples(), outs = getTotalNumOutputChannels(), ins = getTotalNumInputChannels();
    if (!engine_ || n == 0) {
        for (int ch = ins; ch < outs; ++ch) buffer.clear(ch, 0, n);
        return;   // until a role is chosen the plugin passes audio through
    }

    sameroom::HostState h;
    h.offline = isNonRealtime();
    if (auto* ph = getPlayHead())
        if (const auto p = ph->getPosition()) {
            h.playing = p->getIsPlaying();
            h.pos = p->getTimeInSamples().orFallback(0);
            if (h.playing) learnBars(*p, h.pos);
            const auto loop = p->getLoopPoints();
            const auto ppq = p->getPpqPosition();
            const auto bpm = p->getBpm();
            if (p->getIsLooping() && loop && ppq && bpm && *bpm > 0 && loop->ppqEnd > loop->ppqStart) {
                const double perBeat = getSampleRate() * 60.0 / *bpm;
                h.looping = true;
                h.loopStart = h.pos + (juce::int64) std::llround((loop->ppqStart - *ppq) * perBeat);
                h.loopEnd = h.pos + (juce::int64) std::llround((loop->ppqEnd - *ppq) * perBeat);
            }
        }

    if (h.playing) {
        // Also after a jump, because Logic can report a nonsense position in the first block.
        const bool wrapped = h.looping && h.pos < expectedPos_ && std::abs(expectedPos_ - h.loopEnd) <= 64;
        if (!hostPlaying_ || (!wrapped && std::abs(h.pos - expectedPos_) > 64)) { playFrom_ = h.pos; playPos_ = h.pos + n; }
        else playPos_ = juce::jmax(playPos_.load(), h.pos + n);   // in a cycle, how far it got
        expectedPos_ = h.pos + n;
    }
    hostPlaying_ = h.playing;
    const float fall = std::exp(-(float) n / (0.3f * (float) getSampleRate()));
    levelIn_ = juce::jmax(levelIn_ * fall, buffer.getMagnitude(0, 0, n));

    const int cap = scratch_.getNumSamples();
    for (int at = 0; at < n; at += cap) {
        const int m = std::min(cap, n - at);
        const float* inL = buffer.getReadPointer(0, at);
        const float* inR = ins > 1 ? buffer.getReadPointer(1, at) : inL;
        engine_->process(inL, inR, scratch_.getWritePointer(0), scratch_.getWritePointer(1), m, h);
        for (int ch = 0; ch < outs; ++ch)
            buffer.copyFrom(ch, at, scratch_, std::min(ch, 1), 0, m);
        h.pos += m;
    }
    levelOut_ = juce::jmax(levelOut_ * fall, buffer.getMagnitude(0, 0, n));
}

void Processor::run() {
    bool wasConnected = false;
    while (!threadShouldExit()) {
        std::shared_ptr<Engine> e;
        { const juce::ScopedLock g(engineLock_); e = engine_; }
        if (e) {
            const bool connected = link_.state() == sameroom::PeerLink::State::Connected;
            if (connected && !wasConnected) e->onLinkOpened();
            wasConnected = connected;
            // Audio stopped mid-measurement: give up instead of waiting forever.
            if (!audioRunning() && e->stats().calibrating) e->cancelCalibration();
            e->tick((int64_t) (juce::Time::getMillisecondCounterHiRes() * 1000.0));
            if (choice_ == Choice::Singer && e->loopback() > 0) loopback_ = e->loopback();
            keepLog(e->stats());
        }
        wait(2);
    }
}

// A short text history next to the takes, to trace what happened in a session.
void Processor::keepLog(const sameroom::Stats& s) {
    const auto now = juce::Time::getMillisecondCounter();
    if (now - lastLogTime_ < 250) return;
    static const char* const links[] = {"idle", "preparing", "waiting", "connected", "failed", "ended by peer"};
    static const char* const passes[] = {"stopped", "learning", "take"};
    static const char* const relays[] = {"", ", relay checking", ", relay ready", ", relay NOT answering"};
    static const char* const meetings[] = {"", ", code opening", ", code waiting for singer", ", code joining", ", code used", ", code failed"};
    const bool audio = audioRunning();
    juce::String state;
    state << (choice_ == Choice::Producer ? "producer" : "singer") << ", link " << links[(int) link_.state()]
          << (link_.relayed() ? " through relay" : "") << (s.linked ? "" : " (silent)") << (link_.code().empty() || link_.foundPublicAddress() ? "" : ", no public address") << (link_.progress().empty() ? juce::String() : " [" + juce::String(link_.progress()) + "]") << relays[(int) relay_.state()] << meetings[(int) meeting_.state()] << ", audio " << (audio ? "running" : "NOT running")
          << ", logic " << (hostPlaying_ ? "playing" : "stopped") << ", " << passes[(int) s.pass] << (s.recording ? ", RECORDING" : s.armed ? ", record armed" : "")
          << (s.pastLoadedTrack ? ", past loaded track" : "") << (s.lateSamples > 0 ? ", vocal late" : "")
          << (s.rateMismatch ? ", sample rates differ (" + juce::String(s.rate) + " here, " + juce::String(s.peerRate) + " there)" : juce::String()) << (s.versionMismatch ? ", versions differ" : "")
          << (audio && songLevel() > 0.001f ? ", song heard" : ", song silent")
          << (audio && voiceLevel() > 0.001f ? ", voice heard" : ", voice silent");
    // Sound coming and going only matters during a pass. Logged all day, it would push the useful lines out.
    const auto key = s.pass == sameroom::Pass::Stopped ? state.upToFirstOccurrenceOf(", song ", false, false) : state;
    if (key == lastLogged_ && (s.pass == sameroom::Pass::Stopped || now - lastLogTime_ < 10000)) return;
    lastLogged_ = key;
    lastLogTime_ = now;
    note(state + ", round trip " + juce::String(s.rttMs, 0) + " ms, early by " + juce::String(s.marginMs, 0)
                    + " ms, missed " + juce::String((int) s.lateSamples) + " samples, gaps " + juce::String((int) s.gapSamples) + " samples, jitter " + juce::String(s.jitterMs, 0) + " ms, interface " + juce::String(s.loopbackMs, 1) + " ms, last vocal " + juce::String(s.keptSeconds, 0) + (s.replaying ? " s (playing back), resent " : " s, resent ") + juce::String((int) s.resent) + ", loaded " + juce::String(s.loadedSeconds, 0) + " s");
}

void Processor::note(const juce::String& line) const {
    const auto file = takeFolder().getChildFile("SameRoom log.txt");
    if (file.getSize() > 2000000) file.moveFileTo(takeFolder().getChildFile("SameRoom log (older).txt"));
    file.appendText(juce::Time::getCurrentTime().toString(true, true, true, true) + "  " + line + "\n");
}

sameroom::Stats Processor::stats() const {
    std::shared_ptr<Engine> e;
    { const juce::ScopedLock g(engineLock_); e = engine_; }
    return e ? e->stats() : sameroom::Stats{};
}

bool Processor::audioRunning() const {
    const auto last = lastBlock_.load();
    return last != 0 && juce::Time::getMillisecondCounter() - last < 1000;
}

bool Processor::calibrate() {
    const juce::ScopedLock g(engineLock_);
    if (!engine_ || !audioRunning()) return false;
    engine_->startCalibration();
    return true;
}
void Processor::setTrim(int s) { trim_ = s; const juce::ScopedLock g(engineLock_); if (engine_) engine_->setTrim(s); }
void Processor::setMonitor(float v) { monitor_ = v; const juce::ScopedLock g(engineLock_); if (engine_) engine_->setMonitor(v); }
void Processor::setReplay(bool on) {
    const auto s = stats();
    if (on) playFrom_ = Guide::Transport::notPlayed;
    else if (Guide::playedAll(s, transport())) placed_ = s.keptId;
    const juce::ScopedLock g(engineLock_);
    if (engine_) engine_->setReplay(on);
}

void Processor::setRecord(bool on) {
    if (on) setReplay(false);
    const juce::ScopedLock g(engineLock_);
    if (engine_) engine_->setRecord(on);
}
std::vector<sameroom::TakeInfo> Processor::takes() const {
    const juce::ScopedLock g(engineLock_);
    return engine_ ? engine_->takes() : std::vector<sameroom::TakeInfo>{};
}
std::vector<float> Processor::peaks(juce::uint32 take, int columns) const {
    const juce::ScopedLock g(engineLock_);
    return engine_ ? engine_->peaks(take, columns) : std::vector<float>{};
}
void Processor::selectTake(juce::uint32 take) { const juce::ScopedLock g(engineLock_); if (engine_) engine_->selectTake(take); }

Processor::Export Processor::plannedExport(const sameroom::TakeInfo& t) const {
    if (const int vocal = barAt(t.soundFrom >= 0 ? t.soundFrom : t.from); vocal > 0)
        for (int b = std::max(1, vocal - 1); b <= vocal; ++b)   // the bar before may never have been played
            if (b < (int) barStarts_.size() && barStarts_[(size_t) b] != noBar && barStarts_[(size_t) b] >= 0) return {{}, b, barStarts_[(size_t) b]};
    return {};
}

Processor::Export Processor::exportTake(juce::uint32 id) {
    if (const auto known = exports_.find(id); known != exports_.end() && known->second.file.existsAsFile()) return known->second;
    std::shared_ptr<const sameroom::SongCache> audio;
    { const juce::ScopedLock g(engineLock_); if (engine_) audio = engine_->takeAudio(id); }
    for (const auto& t : takes()) {
        if (t.id != id || !audio || !t.complete || t.soundFrom < 0 || rate_ <= 0) continue;
        auto e = plannedExport(t);
        const auto folder = takeFolder().getChildFile("For the track");
        folder.createDirectory();
        // A song may already be using an earlier file of this name, so it is never replaced.
        e.file = folder.getNonexistentChildFile("SameRoom take " + juce::String(t.number)
                                                + (e.bar > 0 ? " - drop at bar " + juce::String(e.bar) : juce::String(" - drop at the start of the song")), ".wav");
        sameroom::TakeFile out(e.file.getFullPathName().toStdString(), (uint32_t) rate_, e.start);
        std::vector<int32_t> block(4096);
        for (auto p = e.start; p < t.to; p += (juce::int64) block.size()) {
            const int n = (int) std::min<juce::int64>((juce::int64) block.size(), t.to - p);
            for (int i = 0; i < n; ++i) { float v = 0, same; block[(size_t) i] = audio->get(p + i, v, same) ? sameroom::toInt24(v) : 0; }
            out.write(p - e.start, block.data(), n);
        }
        out.finish();
        if (!out.complete()) { e.file.deleteFile(); return {}; }
        note("saved " + e.file.getFileName());
        return exports_[id] = e;
    }
    return {};
}

void Processor::learnBars(const juce::AudioPlayHead::PositionInfo& p, juce::int64 pos) {
    const auto ppq = p.getPpqPosition();
    const auto bpm = p.getBpm();
    const auto meter = p.getTimeSignature();
    if (!ppq || !bpm || !meter || *bpm <= 0 || meter->numerator <= 0 || meter->denominator <= 0 || pos < 0 || rate_ <= 0) return;
    const float perBar = (float) meter->numerator * 4.0f / (float) meter->denominator;
    if (beatsPerBar_ > 0 && std::abs(beatsPerBar_ - perBar) > 0.001f) meterChanges_ = true;
    beatsPerBar_ = perBar;
    beatsPerSecond_ = (float) (*bpm / 60.0);
    // Where the bar at the playhead began. Exact when it began in the block just before this one,
    // which every bar the song plays through does once.
    const double inBar = *ppq - std::floor(*ppq / perBar + 1.0e-9) * perBar;
    const auto bar = 1 + (juce::int64) std::floor(*ppq / perBar + 1.0e-9);
    if (bar >= 1 && bar < (juce::int64) barStarts_.size() && (inBar * 60.0 / *bpm < 0.1 || barStarts_[(size_t) bar] == noBar))
        barStarts_[(size_t) bar] = pos - (juce::int64) std::llround(inBar * 60.0 / *bpm * rate_);
    const double sec = (double) pos / rate_;
    if (const auto k = (size_t) sec; k < beats_.size()) beats_[k] = (float) (*ppq - (sec - (double) k) * *bpm / 60.0);
}

int Processor::barAt(juce::int64 songPos) const {
    if (songPos < 0 || rate_ <= 0 || meterChanges_ || beatsPerBar_ <= 0) return 0;
    const double sec = (double) songPos / rate_;
    for (auto k = (juce::int64) sec, last = k - 5; k >= 0 && k > last; --k) {
        if (k >= (juce::int64) beats_.size()) return 0;
        const float b = beats_[(size_t) k];
        if (b == unknown) continue;
        const float next = k + 1 < (juce::int64) beats_.size() ? beats_[(size_t) k + 1].load() : unknown;
        const double speed = next == unknown ? beatsPerSecond_.load() : next - b;
        const double at = b + (sec - (double) k) * speed;
        return at < -0.01 ? 0 : 1 + (int) std::floor(at / beatsPerBar_ + 0.001);
    }
    return 0;
}
void Processor::setTestClick(bool on) { const juce::ScopedLock g(engineLock_); if (engine_) engine_->setTestClick(on); }

void Processor::getStateInformation(juce::MemoryBlock& out) {
    juce::ValueTree t("SameRoom");
    t.setProperty("role", (int) choice_.load(), nullptr);
    t.setProperty("trim", trim_.load(), nullptr);
    t.setProperty("loopback", loopback_.load(), nullptr);
    t.setProperty("rate", rate_, nullptr);
    t.setProperty("ownVoice", monitor_.load(), nullptr);
    juce::MemoryOutputStream s(out, false);
    t.writeToStream(s);
}

void Processor::setStateInformation(const void* d, int n) {
    const auto t = juce::ValueTree::readFromData(d, (size_t) n);
    if (!t.hasType("SameRoom")) return;
    trim_ = t.getProperty("trim", 0);
    const double saved = t.getProperty("rate", 0.0);
    loopback_ = (int) ((int) t.getProperty("loopback", 0) * (rate_ > 0 && saved > 0 ? rate_ / saved : 1.0));
    // Up to 0.2.4 this was saved as "monitor" and began at 0, so a 0 there was rarely anybody's choice.
    const float before = t.getProperty("monitor", 0.0f);
    monitor_ = t.getProperty("ownVoice", before > 0 ? before : 1.0f);
    const auto c = (Choice) juce::jlimit(0, 2, (int) t.getProperty("role", 0));
    if (c != choice_) choose(c);
    else { setTrim(trim_); setMonitor(monitor_); const juce::ScopedLock g(engineLock_); if (engine_) engine_->setLoopback(loopback_); }
}

juce::AudioProcessorEditor* Processor::createEditor() { return makeEditor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
