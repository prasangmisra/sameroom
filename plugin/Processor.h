#pragma once
#include "Guide.h"
#include "Meeting.h"
#include "Relay.h"
#include <Engine.h>
#include <PeerLink.h>
#include <juce_audio_utils/juce_audio_utils.h>

class Processor : public juce::AudioProcessor, private juce::Thread {
public:
    Processor();
    ~Processor() override;

    using Role = sameroom::Engine::Role;
    enum class Choice { None, Producer, Singer };

    void choose(Choice);
    Choice choice() const { return choice_; }
    sameroom::PeerLink& link() { return link_; }
    Relay& relay() { return relay_; }
    Meeting& meeting() { return meeting_; }
    sameroom::Stats stats() const;
    bool calibrate();          // false when the DAW isn't running audio through the plugin
    bool audioRunning() const;
    float songLevel() const { return choice_ == Choice::Producer ? levelIn_ : levelOut_; }
    float voiceLevel() const { return choice_ == Choice::Producer ? levelOut_ : levelIn_; }
    void setTrim(int samples);
    int trim() const { return trim_; }
    void setMonitor(float gain);
    float monitor() const { return monitor_; }
    void setTestClick(bool);
    void setReplay(bool);      // producer: play the selected recording in time instead of the live singer
    void setRecord(bool);      // producer: save what the singer sings, on both computers, while the song plays
    std::vector<sameroom::TakeInfo> takes() const;
    std::vector<float> peaks(juce::uint32 take, int columns) const;
    void selectTake(juce::uint32 take);

    // Writes a recording as a file that begins exactly on a bar, a bar before the vocal, so that
    // it lands in time when dropped there. The same file is returned when asked again.
    struct Export { juce::File file; int bar = 0; juce::int64 start = 0; };   // bar 0: it begins at the start of the song
    Export exportTake(juce::uint32 take);
    Export plannedExport(const sameroom::TakeInfo&) const;   // where it would begin, without writing it
    Guide::Transport transport() const { return {hostPlaying_, playPos_, playFrom_}; }
    int barAt(juce::int64 songPos) const;   // 0 when it isn't known
    bool placed(const sameroom::Stats& s) const { return s.keptId != 0 && s.keptId == placed_; }
    static juce::File takeFolder();
    static juce::File& otherTakeFolder() { static juce::File f; return f; }   // for tests, which must not fill the real one
    void note(const juce::String&) const;   // adds a line to the log

    void prepareToPlay(double, int) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout&) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "SameRoom"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return std::numeric_limits<double>::infinity(); }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override;
    void setStateInformation(const void*, int) override;

private:
    void run() override;
    void rebuild();
    void keepLog(const sameroom::Stats&);

    std::atomic<Choice> choice_{Choice::None};
    std::atomic<int> trim_{0}, loopback_{0};
    std::atomic<float> monitor_{1};   // the singer hears themselves as soon as input monitoring is on
    juce::String lastLogged_;
    juce::uint32 lastLogTime_ = 0;
    std::atomic<bool> hostPlaying_{false};
    std::atomic<juce::int64> playPos_{0}, playFrom_{Guide::Transport::notPlayed};
    juce::int64 expectedPos_ = 0;
    std::atomic<juce::uint32> placed_{0};
    std::map<juce::uint32, Export> exports_;
    // Quarter notes at each whole second of the song, as Logic played through it, so
    // that bars stay right when the tempo changes. A changing meter would need more.
    void learnBars(const juce::AudioPlayHead::PositionInfo&, juce::int64 pos);
    static constexpr float unknown = -1.0e9f;
    std::vector<std::atomic<float>> beats_ = std::vector<std::atomic<float>>(4 * 3600);
    std::atomic<float> beatsPerSecond_{0}, beatsPerBar_{0};
    std::atomic<bool> meterChanges_{false};
    static constexpr juce::int64 noBar = INT64_MIN;
    std::vector<std::atomic<juce::int64>> barStarts_ = std::vector<std::atomic<juce::int64>>(8192);   // by bar number
    double rate_ = 0;
    std::atomic<juce::uint32> lastBlock_{0};
    std::atomic<float> levelIn_{0}, levelOut_{0};   // decaying peaks, for the picture
    // Guards the engine pointer everywhere except in processBlock, which is
    // protected by the processor's callback lock.
    mutable juce::CriticalSection engineLock_;
    std::shared_ptr<sameroom::Engine> engine_;
    juce::AudioBuffer<float> scratch_;
    Relay relay_;
    sameroom::PeerLink link_;
    Meeting meeting_{link_};
};
