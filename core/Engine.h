#pragma once
#include "Common.h"
#include "TakeFile.h"
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace sameroom {

// What the DAW says about its transport for one audio block.
struct HostState {
    bool playing = false;
    int64_t pos = 0;          // samples on the song timeline
    bool looping = false;
    int64_t loopStart = 0, loopEnd = 0;
    bool offline = false;     // bouncing faster than real time
};

// A shared description of "where the song is". An epoch is one uninterrupted
// stretch of playback (or of being stopped); u counts samples since it began on
// the producer's side.
struct SongClock {
    uint32_t epoch = 0;
    uint8_t playing = 0;
    uint8_t ahead = 0;        // 1: singer runs ahead of the producer, so vocals arrive on time
    uint8_t looping = 0;
    int64_t u = 0, pos = 0;
    int64_t loopStart = 0, loopEnd = 0;
    int32_t lead = 0;         // singer's u minus producer's u (negative: behind)
    uint32_t rate = 0;
    // The newest recording: the stretch [recU0, recU1) of one epoch, beginning at recPos in the
    // song. The singer normally runs behind, so they know of it before they get there.
    uint32_t recId = 0, recEpoch = 0;
    int64_t recU0 = 0, recU1 = 0, recPos = 0;
    static constexpr int64_t kOpen = INT64_MAX;   // recU1 while it is still being recorded
};

// A recording the producer can look at and put on a track. Positions are in song samples.
struct TakeInfo {
    uint32_t id = 0;
    int number = 0;                         // 1 for the first one of the session
    int64_t from = 0, to = 0;               // what was recorded
    int64_t soundFrom = -1, soundTo = -1;   // the first and last sound in it, -1 when silent
    bool complete = false;                  // everything has arrived
    bool cut = false;                       // it ended while there was still sound
};

enum class Pass { Stopped, Learning, Take };

struct Stats {
    bool linked = false;          // heard from the peer recently
    bool rateMismatch = false;
    int rate = 0, peerRate = 0;   // this project's sample rate, and the other side's once known
    bool versionMismatch = false; // the other side runs a different SameRoom
    float rttMs = 0;
    float leadMs = 0;
    float marginMs = 0;           // how early vocals arrive during a take
    float loadedSeconds = 0;      // backing track the singer has
    uint32_t gapSamples = 0;      // missing sound outside a take: the song for the singer, the vocal for the producer
    float keptSeconds = 0;        // producer: length of the last vocal, held by song position
    bool keptComplete = false;    // nothing known to be missing from it
    uint32_t keptId = 0;          // which recording it is
    int keptNumber = 0;
    bool armed = false;           // producer: Record is on
    bool recording = false;       // being saved right now, on both computers
    float recordedSeconds = 0;
    int64_t keptFrom = -1, keptTo = -1;   // where its first and last sound are in the song, -1 when silent
    bool keptCut = false;         // the song was stopped while there was still sound
    int64_t heardFrom = -1, heardTo = -1, heardEnd = -1;   // the same for the pass being sung now, and how far it has arrived
    bool replaying = false;       // producer: that vocal is played instead of the live singer
    float delayMs = 0;            // producer: how late the vocal plays when this is not a take
    float jitterMs = 0;           // how unevenly packets arrive
    uint32_t lateSamples = 0;     // vocal samples missing when Logic needed them, this take
    bool pastLoadedTrack = false; // singer ran beyond the loaded backing track
    float loopbackMs = 0;         // singer's own interface delay
    bool calibrating = false, calibrationFailed = false;
    bool microphoneSilent = false;  // the failed measurement recorded nothing at all
    Pass pass = Pass::Stopped;
    uint32_t resent = 0;
    std::string lastTake;
    bool lastTakeComplete = false;
};

class Reliable;

class Engine {
public:
    enum class Role { Producer, Singer };

    Engine(Role role, uint32_t sampleRate, std::string takeFolder);
    ~Engine();

    // --- audio thread ---
    // Producer: in = backing mix, out = the singer. Singer: in = microphone, out = backing mix.
    void process(const float* inL, const float* inR, float* outL, float* outR, int n, const HostState& host);

    // --- one network thread ---
    void tick(int64_t nowUs);
    void onLinkOpened();
    std::function<void(const uint8_t*, size_t)> send;

    // --- any thread ---
    void receive(const uint8_t* data, size_t size);
    Stats stats() const;
    void setTrim(int samples) { trim_ = samples; }         // producer: shifts the vocal earlier
    void setTestClick(bool on) { testClick_ = on; }        // producer: a click on each whole second
    void setReplay(bool on) { replay_ = on; }              // producer: play the last vocal by its timestamps
    void setRecord(bool on) { record_ = on; }              // producer: save while the song plays. Stopping it ends this too.
    void setLiveTake(bool on) { liveTake_ = on; }          // producer: let the singer run ahead on parts they have. Not offered in the plugin.
    std::vector<TakeInfo> takes() const;                   // producer: the last recordings, oldest first
    std::vector<float> peaks(uint32_t take, int columns) const;
    std::shared_ptr<const SongCache> takeAudio(uint32_t take) const;
    void selectTake(uint32_t take);
    void setMonitor(float gain) { monitor_ = gain; }       // singer: own voice in the output
    void setLoopback(int samples) { loopback_ = samples; } // singer: interface round trip
    int loopback() const { return loopback_; }
    void startCalibration() { calState_ = 1; }
    void cancelCalibration() { calState_ = 0; }

private:
    struct Chunk {
        enum Type : uint8_t { Backing, Talk, Vocal } type = Backing;
        uint8_t playing = 0;
        uint16_t n = 0;
        uint32_t epoch = 0;
        int64_t u = 0, pos = 0;         // vocal: pos is the song position at runU
        int64_t runU = 0;
        float d[kVocalMax];
    };
    struct Run { int64_t clock = 0; uint32_t epoch = 0; int64_t u = 0; int64_t baseU = 0, basePos = 0; uint8_t playing = 0; };
    struct OpenTake { std::unique_ptr<TakeFile> file; int64_t lastWrite = 0; };

    void processProducer(const float*, const float*, float*, float*, int, const HostState&);
    void processSinger(const float*, const float*, float*, float*, int);
    int32_t talkLead() const;
    void beginEpoch(bool playing, const HostState&);
    void acceptClock(const SongClock&);
    void pushRun(bool sameEpoch);
    void append(Chunk& acc, Chunk::Type, uint32_t epoch, int64_t u, int64_t pos, int64_t gridKey,
                int grid, float a, float b, bool stereo, const Run* run);
    void flush(Chunk& acc);

    void acknowledge(Reliable&, uint32_t stream);
    void handlePacket(const std::vector<uint8_t>&);
    void sendPacket(std::vector<uint8_t>&);
    std::vector<uint8_t> header(uint8_t type) const;
    void sendBacking(int64_t pos, int n);
    void resetPeer(uint32_t peer);
    struct Rec { uint32_t epoch = 0; int64_t u0 = 0, u1 = 0, pos = 0; bool looping = false; int64_t loopStart = 0, loopEnd = 0; };
    void noteRecording(const SongClock&);
    std::pair<const uint32_t, Rec>* recordingAt(uint32_t epoch, int64_t u, int n);
    void sendVocal(const Chunk&, std::pair<const uint32_t, Rec>*);
    void saveVocal(uint32_t rec, const Rec&, int64_t u, int64_t runU, const int32_t*, int);
    void writeTake(uint32_t rec, int64_t songPos, int64_t offset, const int32_t*, int);
    void closeTake(uint32_t rec);
    void keepVocal(uint32_t rec, const Rec&, int64_t u, const int32_t*, int);
    void chooseVocal();
    TakeInfo describe(uint32_t rec) const;
    void solveCalibration();

    const Role role_;
    const uint32_t rate_;
    const std::string folder_;
    const uint32_t session_;

    // audio -> network
    Spsc<Chunk, 4096> chunks_;
    Spsc<SongClock, 1024> clockOut_;
    // network -> audio
    Latest<SongClock> clockIn_;

    SongCache cache_;
    TaggedRing ring_;   // producer: vocals. singer: talkback.

    // audio thread state
    SongClock cur_;
    int64_t nextU_ = 0, nextPos_ = 0;
    int64_t delay_ = 0;       // producer, outside a take: how far back the vocal is read. Moving it is audible.
    bool pending_ = false;
    int64_t pendingPos_ = 0;
    Chunk accA_, accB_;
    std::array<Run, 256> runs_{};
    uint64_t runCount_ = 0;
    int64_t localClock_ = 0;
    float gain_ = 0, lastL_ = 0, lastR_ = 0;
    double drift_ = 0; int driftN_ = 0, behindN_ = 0;
    bool heard_ = false;
    bool recOn_ = false, ranArmed_ = false;   // producer
    uint32_t lastRec_ = 0;

    // shared
    std::atomic<int> trim_{0}, loopback_{0}, peerLoopback_{0}, calState_{0}, peerRate_{0};
    std::atomic<const SongCache*> replayNow_{nullptr};
    std::atomic<bool> record_{false}, liveTake_{false}, recNow_{false};
    std::atomic<int64_t> recFrames_{0};
    std::atomic<bool> replay_{false}, testClick_{false}, peerSeen_{false}, versionOk_{true}, pastLoaded_{false}, peerPastLoaded_{false};
    std::atomic<float> monitor_{0}, srttMs_{0}, jitterMs_{60};
    std::atomic<uint32_t> epochNow_{0}, late_{0}, gaps_{0};
    std::atomic<int64_t> uNow_{0};
    std::atomic<int> passNow_{0}, leadNow_{0}, delayNow_{0};

    // network thread state
    std::mutex inMutex_;
    std::vector<std::vector<uint8_t>> inbox_;
    std::unique_ptr<Reliable> tx_, rx_;              // the backing track
    std::map<uint32_t, Reliable> vocalTx_, vocalRx_;  // one per take, so an old one never holds up the next
    void pump(Reliable&, double rto);
    void sendTalk(std::vector<uint8_t>);
    std::deque<std::pair<int64_t, std::vector<uint8_t>>> talkAgain_;
    SongClock clock_; bool clockValid_ = false; int clockBurst_ = 0;
    uint32_t peer_ = 0, lastEpochIn_ = 0;
    int64_t now_ = 0, lastHeard_ = -1, lastClock_ = 0, lastPing_ = 0, lastStatus_ = 0, lastAck_ = 0, lastCount_ = 0;
    double srtt_ = 0, rttvar_ = 0, tokens_ = 0; int64_t lastPump_ = 0;
    float margin_ = 0; uint32_t marginEpoch_ = 0;
    std::map<uint32_t, OpenTake> takes_;
    std::map<uint32_t, Rec> recs_;
    std::deque<Chunk> recent_;   // singer: what was just sung without being recorded, in case word of a recording comes late
    // Recordings by song position, so they can be drawn and put on a track in time.
    struct Sung { std::shared_ptr<SongCache> audio; Rec rec; int number = 0; int64_t from = 0, to = 0, soundFrom = -1, soundTo = -1, endU = 0, lastWrite = 0; std::map<int64_t, float> peaks; };
    static constexpr int kPeakBin = 512;
    static constexpr size_t kTakesHeld = 10;
    static constexpr int kMinutesHeld = 40;   // about 450 MB. Older ones are still in the takes folder.
    mutable std::mutex takesMutex_;   // sung_, kept_
    std::map<uint32_t, Sung> sung_;
    uint32_t kept_ = 0;
    int takeCount_ = 0;
    std::deque<std::pair<int64_t, std::shared_ptr<SongCache>>> retired_;   // the audio thread may still be reading
    std::vector<float> calOut_, calIn_;
    size_t calPos_ = 0;
    int64_t calWait_ = 0, quiet_ = 0;   // the singer's own voice stays muted while the headphones are at the microphone
    float ownGain_ = 0;

    mutable std::mutex statsMutex_;
    Stats stats_;
    std::vector<TakeInfo> takeList_;
};

} // namespace sameroom
