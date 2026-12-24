#include "Engine.h"
#include <algorithm>
#include <chrono>
#include <random>
#include <thread>

namespace sameroom {

namespace {
constexpr uint8_t kVersion = 2;
enum : uint8_t { pktClock = 1, pktBacking, pktTalk, pktVocal, pktAck, pktPing, pktPong, pktStatus };
constexpr int64_t kTolerance = 64;       // Logic's playhead can be off by a few samples
constexpr double kMaxBytesPerSec = 1.0e6; // ceiling for bursts and repairs

struct Writer {
    std::vector<uint8_t>& b;
    template <typename T> void put(T v) {
        for (size_t i = 0; i < sizeof(T); ++i) b.push_back((uint8_t) ((uint64_t) v >> (8 * i)));
    }
    void s24(int32_t v) { b.push_back((uint8_t) v); b.push_back((uint8_t) (v >> 8)); b.push_back((uint8_t) (v >> 16)); }
};
struct Reader {
    const uint8_t* p; const uint8_t* end; bool ok = true;
    template <typename T> T get() {
        if (end - p < (ptrdiff_t) sizeof(T)) { ok = false; return T{}; }
        uint64_t v = 0;
        for (size_t i = 0; i < sizeof(T); ++i) v |= (uint64_t) p[i] << (8 * i);
        p += sizeof(T);
        return (T) v;
    }
    int32_t s24() {
        if (end - p < 3) { ok = false; return 0; }
        const auto v = (int32_t) ((uint32_t) p[0] << 8 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 24) >> 8;
        p += 3;
        return v;
    }
};

// Advances a song position by n samples, following the cycle region.
int64_t advance(int64_t pos, int64_t n, bool looping, int64_t ls, int64_t le) {
    const auto end = pos + n;
    if (!looping || le <= ls || pos >= le || end < le) return end;
    return ls + (end - le) % (le - ls);
}
int64_t advance(const SongClock& c, int64_t pos, int64_t n) {
    return advance(pos, n, c.looping, c.loopStart, c.loopEnd);
}
} // namespace

// Selective-repeat delivery: every packet is resent until acknowledged, but each
// is handed over the moment it arrives, never held back waiting for another.
class Reliable {
public:
    static constexpr uint32_t kWindow = 1024;
    struct Item { std::vector<uint8_t> bytes; int64_t sent = -1; int tries = 0; bool acked = false; int64_t pos = 0; int n = 0; };

    // sender
    uint32_t base = 0;
    std::deque<Item> items;
    size_t next = 0;     // index of the first never-sent item
    uint32_t nextSeq() const { return base + (uint32_t) items.size(); }

    template <typename F> void ack(uint32_t cum, const std::array<uint64_t, kWindow / 64>& bits, F&& delivered) {
        for (size_t i = 0; i < items.size() && i < next; ++i) {
            const uint32_t seq = base + (uint32_t) i;
            const auto d = (int32_t) (seq - cum);
            const bool got = d < 0 || (d < (int32_t) kWindow && ((bits[(size_t) d / 64] >> (d % 64)) & 1));
            if (got && !items[i].acked) { items[i].acked = true; delivered(items[i]); }
        }
        while (!items.empty() && items.front().acked) { items.pop_front(); ++base; if (next) --next; }
    }

    // receiver
    uint32_t cum = 0;
    std::array<uint64_t, kWindow / 64> got{};
    bool any = false;
    bool accept(uint32_t seq) {   // true when seen for the first time
        any = true;
        const auto d = (int32_t) (seq - cum);
        if (d < 0 || d >= (int32_t) kWindow) return false;
        auto& w = got[(size_t) d / 64];
        if ((w >> (d % 64)) & 1) return false;
        w |= 1ull << (d % 64);
        while (got[0] & 1) {
            for (size_t i = 0; i < got.size(); ++i)
                got[i] = (got[i] >> 1) | (i + 1 < got.size() ? got[i + 1] << 63 : 0);
            ++cum;
        }
        return true;
    }
};

Engine::Engine(Role role, uint32_t rate, std::string folder)
    : role_(role), rate_(rate), folder_(std::move(folder)), session_(std::random_device{}() | 1u),
      tx_(new Reliable), rx_(new Reliable) {
    cur_.rate = rate;
    // Starting anywhere but 1 keeps a restarted producer from reusing the singer's current epoch.
    cur_.epoch = role == Role::Producer ? 1 + (std::random_device{}() & 0x3fffff) : 0;
    if (role == Role::Producer) cur_.lead = talkLead();
    epochNow_ = cur_.epoch;
    calOut_.assign((size_t) (rate * 3), 0.0f);
    calIn_.assign((size_t) (rate * 3), 0.0f);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> d(-0.25f, 0.25f);
    const int len = (int) rate / 50;
    std::vector<float> burst((size_t) len);
    for (int i = 0; i < len; ++i)
        burst[(size_t) i] = d(rng) * (float) std::sin(3.14159265358979 * (i + 0.5) / len);
    for (int k = 0; k < 5; ++k)
        std::copy(burst.begin(), burst.end(), calOut_.begin() + (int) rate / 2 * k + (int) rate / 10);
}
Engine::~Engine() = default;

// ---------------------------------------------------------------- audio thread

void Engine::process(const float* inL, const float* inR, float* outL, float* outR, int n, const HostState& host) {
    if (role_ == Role::Producer) processProducer(inL, inR, outL, outR, n, host);
    else processSinger(inL, inR, outL, outR, n);
}

void Engine::flush(Chunk& acc) {
    if (acc.n) chunks_.push(acc);
    acc.n = 0;
}

void Engine::append(Chunk& acc, Chunk::Type type, uint32_t epoch, int64_t u, int64_t pos, int64_t gridKey,
                    int grid, float a, float b, bool stereo, const Run* run) {
    if (acc.n) {
        const bool follows = acc.type == type && acc.epoch == epoch
            && (type == Chunk::Backing ? acc.pos + acc.n == pos : acc.u + acc.n == u);
        if (!follows) flush(acc);
    }
    if (acc.n == 0) {
        acc.type = type; acc.epoch = epoch; acc.u = u; acc.pos = pos; acc.playing = 0; acc.runU = 0;
        if (run) { acc.playing = run->playing; acc.runU = run->baseU; acc.pos = run->basePos; }
    }
    if (stereo) { acc.d[acc.n * 2] = a; acc.d[acc.n * 2 + 1] = b; }
    else acc.d[acc.n] = a;
    ++acc.n;
    if (((gridKey + 1) & (grid - 1)) == 0) flush(acc);
}

// While stopped the singer hears the producer this much late: enough for uneven
// arrival and for the repeat of a lost packet.
int32_t Engine::talkLead() const {
    return -(int32_t) (std::clamp(40 + 1.5 * jitterMs_, 70.0, 250.0) * rate_ / 1000.0);
}

void Engine::beginEpoch(bool playing, const HostState& h) {
    ++cur_.epoch;
    cur_.playing = playing;
    cur_.u = 0;
    cur_.pos = h.pos;
    cur_.looping = h.looping;
    cur_.loopStart = h.loopStart;
    cur_.loopEnd = h.loopEnd;
    cur_.ahead = 0;
    const double ms = rate_ / 1000.0, rtt = srttMs_, jitter = jitterMs_;
    if (!playing) {
        cur_.lead = talkLead();
    } else {
        // Far enough ahead for three resends of a lost packet to still arrive in time.
        const auto lead = (int32_t) (std::clamp(4 * rtt + std::max(300.0, 4 * jitter + 100), 400.0, 3000.0) * ms);
        bool loaded = peerSeen_;
        for (int64_t k = 0; loaded && k < 2 * (int64_t) rate_; k += kGrid)
            loaded = cache_.isDelivered(advance(cur_, h.pos, lead + k));
        cur_.ahead = loaded;
        // While loading, late is harmless but a hole is heard, so leave room for three resends here too.
        const auto behind = (int32_t) (std::clamp(3 * (rtt + jitter) + jitter + 30, 200.0, 2500.0) * ms);
        cur_.lead = loaded ? lead : -behind;
    }
    delay_ = 0;
    nextU_ = 0;
    heard_ = false;
    late_ = 0;
    gaps_ = 0;
    epochNow_ = cur_.epoch;
    leadNow_ = cur_.lead;
    passNow_ = playing ? (cur_.ahead ? 2 : 1) : 0;
}

void Engine::processProducer(const float* inL, const float* inR, float* outL, float* outR, int n, const HostState& h) {
    if (h.offline) {
        // A bounce loads the whole track without anyone having to listen through it.
        if (h.playing)
            for (int i = 0; i < n; ++i) {
                if (accA_.n + 1 >= kGrid) {
                    // The queue fills faster than real time, so wait for the network thread.
                    int spins = 0;
                    Chunk full = accA_;
                    if (((h.pos + i + 1) & (kGrid - 1)) == 0 && full.pos + full.n == h.pos + i) {
                        full.d[full.n * 2] = inL[i]; full.d[full.n * 2 + 1] = inR[i]; ++full.n;
                        while (!chunks_.push(full) && spins++ < 2000)
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        accA_.n = 0;
                        continue;
                    }
                }
                append(accA_, Chunk::Backing, 0, 0, h.pos + i, h.pos + i, kGrid, inL[i], inR[i], true, nullptr);
            }
        const auto* kept = replayNow_.load(std::memory_order_acquire);
        for (int i = 0; i < n; ++i) {
            float v = 0, unused;
            if (kept && h.playing) kept->get(h.pos + i + trim_, v, unused);
            outL[i] = outR[i] = v;
        }
        return;
    }

    if (cur_.playing) {
        const auto off = h.pos - nextPos_;
        if (!h.playing || std::abs(off) > kTolerance) {
            beginEpoch(false, h);
            pending_ = false;
        }
    }
    if (!cur_.playing) {
        // Logic can report a nonsense position in the first block of playback, so
        // wait for two blocks that agree.
        if (!h.playing) pending_ = false;
        else if (pending_ && std::abs(h.pos - pendingPos_) <= kTolerance) { beginEpoch(true, h); pending_ = false; }
        else { pending_ = true; pendingPos_ = h.pos + n; }
    }

    cur_.u = nextU_;
    cur_.pos = h.pos;
    cur_.looping = h.looping;
    cur_.loopStart = h.loopStart;
    cur_.loopEnd = h.loopEnd;
    clockOut_.push(cur_);
    uNow_ = cur_.u;

    const double ms = rate_ / 1000.0;
    int64_t delay = 0;
    if (!cur_.ahead) {
        // The round trip is measured afresh all the time. Following every small change would
        // chop the vocal, so only move when the delay has become clearly wrong.
        const double jitter = jitterMs_, spare = cur_.playing ? 2 * (srttMs_ + jitter) + 60 : 40 + 1.5 * jitter;
        const auto want = (int64_t) (-cur_.lead + peerLoopback_ + (srttMs_ + spare) * ms);
        if (delay_ == 0 || want > delay_ + (int64_t) (0.5 * spare * ms) || want < delay_ - (int64_t) ((spare + 100) * ms)) delay_ = want;
        delay = delay_;
    }
    delayNow_ = (int) delay;
    const auto* kept = cur_.playing ? replayNow_.load(std::memory_order_acquire) : nullptr;
    const int trim = cur_.ahead || kept ? trim_.load() : 0;
    const bool click = testClick_;

    for (int i = 0; i < n; ++i) {
        const auto u = cur_.u + i;
        const auto pos = advance(cur_, h.pos, i);
        const float l = inL[i], r = inR[i];
        if (cur_.playing) append(accA_, Chunk::Backing, 0, 0, pos, pos, kGrid, l, r, true, nullptr);
        else append(accA_, Chunk::Talk, cur_.epoch, u, pos, u, kGrid, l, r, true, nullptr);

        float v = 0;
        float unused;
        const bool got = kept ? kept->get(advance(cur_, pos, trim), v, unused) : ring_.get(cur_.epoch, u - delay + trim, v);
        if (kept) heard_ = false;
        else if (got) heard_ = true;
        else if (heard_) (cur_.ahead ? late_ : gaps_).fetch_add(1, std::memory_order_relaxed);
        if (click) {
            const auto p = pos + trim;
            v = cur_.playing && ((p % rate_) + rate_) % rate_ == 0 ? 0.9f : 0.0f;
        }
        outL[i] = outR[i] = v;
    }
    nextU_ += n;
    nextPos_ = advance(cur_, h.pos, n);
}

void Engine::pushRun(bool sameEpoch) {
    Run r;
    r.clock = localClock_; r.epoch = cur_.epoch; r.u = nextU_; r.playing = cur_.playing;
    // A take file is laid out from the first run of its epoch, also after a jump.
    r.baseU = nextU_; r.basePos = nextPos_;
    if (sameEpoch && runCount_) {
        const auto& last = runs_[(runCount_ - 1) % runs_.size()];
        r.baseU = last.baseU; r.basePos = last.basePos;
    }
    runs_[runCount_ % runs_.size()] = r;
    ++runCount_;
}

void Engine::acceptClock(const SongClock& c) {
    if (c.epoch != cur_.epoch || cur_.epoch == 0) {
        cur_ = c;
        nextU_ = c.u + c.lead;
        nextPos_ = advance(c, c.pos, c.lead);
        gain_ = 0;
        drift_ = 0; driftN_ = 0; behindN_ = 0;
        pastLoaded_ = false;
        gaps_ = 0;
        epochNow_ = c.epoch;
        leadNow_ = c.lead;
        passNow_ = c.playing ? (c.ahead ? 2 : 1) : 0;
        pushRun(false);
        return;
    }
    cur_.looping = c.looping; cur_.loopStart = c.loopStart; cur_.loopEnd = c.loopEnd;
    const double e = (double) (c.u + c.lead - nextU_);   // positive: the singer has fallen behind
    if (c.playing) {
        // Normally never jump during playback, that would break the take. But if this
        // computer froze for so long that every vocal now arrives too late, skip ahead.
        const double spare = c.ahead ? c.lead - srttMs_ * rate_ / 1000.0 : 0.2 * rate_;
        behindN_ = e > std::max(0.06 * rate_, 0.6 * spare) ? behindN_ + 1 : 0;
        if (behindN_ >= 10) {
            nextU_ += (int64_t) e;
            nextPos_ = advance(cur_, nextPos_, (int64_t) e);
            gain_ = 0;
            behindN_ = 0;
            pushRun(true);
        }
        return;
    }
    // The two interfaces' clocks slowly drift apart while stopped, so re-centre now and then.
    drift_ += (e - drift_) / ++driftN_;
    if (driftN_ >= 50) {
        if (std::abs(drift_) > 0.025 * rate_) {
            nextU_ += (int64_t) drift_;
            pushRun(true);
        }
        drift_ = 0; driftN_ = 0;
    }
}

void Engine::processSinger(const float* inL, const float*, float* outL, float* outR, int n) {
    SongClock c;
    if (clockIn_.take(c)) acceptClock(c);

    // Capture first: hosts may hand us the same memory for input and output.
    const int loopback = loopback_;
    if (calState_ == 1) { calPos_ = 0; calWait_ = 3 * (int64_t) rate_; calState_ = 2; }   // time to get the headphones to the microphone
    const bool calibrating = calState_ == 2;
    const float monitor = monitor_, fadeIn = 1.0f / (0.5f * (float) rate_), fadeOut = 1.0f / (0.01f * (float) rate_);
    if (calState_ != 0) quiet_ = 4 * (int64_t) rate_;   // and to take them away again
    const float step = 1.0f / (0.005f * (float) rate_), decay = std::exp(-1.0f / (0.002f * (float) rate_));

    for (int i = 0; i < n; ++i) {
        const float mic = inL[i];
        if (cur_.epoch && !calibrating) {
            // What was in the singer's headphones when this sample was sung?
            const auto when = localClock_ + i - loopback;
            for (uint64_t k = 0; k < std::min<uint64_t>(runCount_, runs_.size()); ++k) {
                const auto& r = runs_[(runCount_ - 1 - k) % runs_.size()];
                if (when < r.clock) continue;
                const auto u = r.u + (when - r.clock);
                append(accB_, Chunk::Vocal, r.epoch, u, 0, u, kVocalMax, mic, 0, false, &r);
                break;
            }
        }

        float l = 0, r = 0;
        bool got = false;
        if (calibrating) {
            if (calWait_ > 0) --calWait_;
            else if (calPos_ < calOut_.size()) {
                calIn_[calPos_] = mic;
                l = r = calOut_[calPos_++];
                if (calPos_ == calOut_.size()) calState_ = 3;
            }
        } else if (cur_.epoch) {
            const auto u = nextU_ + i;
            if (cur_.playing) {
                got = u >= 0 && cache_.get(nextPos_, l, r);
                if (!got && cur_.ahead) pastLoaded_ = true;
                else if (!got && u >= 0) gaps_.fetch_add(1, std::memory_order_relaxed);
                nextPos_ = advance(cur_, nextPos_, 1);
            } else {
                // Talkback samples are packed as mono pairs in the ring.
                got = ring_.get(cur_.epoch, u, l);
                r = l;
            }
            gain_ = std::min(1.0f, gain_ + step);
            l *= gain_; r *= gain_;
        }
        if (got || calibrating) { lastL_ = l; lastR_ = r; }
        else { lastL_ *= decay; lastR_ *= decay; l = lastL_; r = lastR_; }
        // Headphones held against the microphone would howl if the voice came straight back.
        if (quiet_ > 0) { --quiet_; ownGain_ = std::max(0.0f, ownGain_ - fadeOut); }
        else ownGain_ = std::min(1.0f, ownGain_ + fadeIn);
        const float own = mic * monitor * ownGain_;
        outL[i] = l + own;
        outR[i] = r + own;
    }
    nextU_ += n;
    localClock_ += n;
    uNow_ = nextU_;
}

// -------------------------------------------------------------- network thread

std::vector<uint8_t> Engine::header(uint8_t type) const {
    std::vector<uint8_t> b;
    b.reserve(900);
    Writer w{b};
    w.put(kVersion); w.put(session_); w.put(peer_); w.put(type);
    return b;
}

void Engine::sendPacket(std::vector<uint8_t>& b) { if (send) send(b.data(), b.size()); }

void Engine::receive(const uint8_t* d, size_t n) {
    const std::lock_guard<std::mutex> g(inMutex_);
    if (inbox_.size() < 8192) inbox_.emplace_back(d, d + n);
}

void Engine::onLinkOpened() { lastPing_ = 0; clockBurst_ = 5; }

void Engine::resetPeer(uint32_t peer) {
    peer_ = peer;
    tx_.reset(new Reliable);
    rx_.reset(new Reliable);
    vocalTx_.clear();
    vocalRx_.clear();
    lastEpochIn_ = 0;
    if (role_ == Role::Producer) {
        // A singer who restarted has an empty cache, so send again everything we hold.
        cache_.forgetDelivery();
        cache_.forEachBlock([this](int64_t p) { sendBacking(p, kGrid); });
    } else {
        cache_.invalidate();
    }
}

void Engine::sendBacking(int64_t pos, int n) {
    // Only contiguous valid audio may be sent, a block can be partly filled.
    for (int i = 0; i < n;) {
        float l, r;
        if (!cache_.get(pos + i, l, r)) { ++i; continue; }
        const int start = i;
        std::array<int32_t, kGrid * 2> s;
        bool silent = true;
        while (i < n && cache_.get(pos + i, l, r)) {
            s[(size_t) (i - start) * 2] = toInt24(l);
            s[(size_t) (i - start) * 2 + 1] = toInt24(r);
            silent = silent && l == 0 && r == 0;
            ++i;
        }
        auto b = header(pktBacking);
        Writer w{b};
        w.put(tx_->nextSeq()); w.put(pos + start); w.put((uint8_t) (i - start)); w.put((uint8_t) silent);
        if (!silent) for (int k = 0; k < (i - start) * 2; ++k) w.s24(s[(size_t) k]);
        Reliable::Item it;
        it.bytes = std::move(b); it.pos = pos + start; it.n = i - start;
        tx_->items.push_back(std::move(it));
    }
}

void Engine::writeTake(uint32_t epoch, int64_t songPos, int64_t offset, const int32_t* s, int n) {
    if (folder_.empty()) return;
    auto& t = takes_[epoch];
    if (!t.file) {
        const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const auto name = folder_ + "/take-" + std::to_string(stamp) + "-" + std::to_string(epoch)
            + "-at-" + std::to_string(songPos) + ".wav";
        t.file.reset(new TakeFile(name, rate_, songPos));
    }
    t.file->write(offset, s, n);
    t.lastWrite = now_;
}

void Engine::keepVocal(uint32_t epoch, int64_t pos, int64_t skip, const int32_t* s, int n) {
    auto it = sung_.find(epoch);
    if (it == sung_.end()) {
        if (replay_ || replayNow_ || epoch != clock_.epoch) return;
        it = sung_.emplace(epoch, Sung{std::make_unique<SongCache>(), clock_.looping != 0, clock_.loopStart, clock_.loopEnd}).first;
    }
    auto& v = it->second;
    int32_t peak = 0;
    for (int i = 0; i < n; ++i) {
        if (skip + i < 0) continue;
        const float x = fromInt24(s[i]);
        const auto at = advance(pos, skip + i, v.looping, v.loopStart, v.loopEnd);
        v.audio->set(at, x, x);
        peak = std::max(peak, std::abs(s[i]));
        if (std::abs(s[i]) > (1 << 23) / 100) {
            v.from = v.from < 0 ? at : std::min(v.from, at);
            v.to = std::max(v.to, at + 1);
        }
        v.end = std::max(v.end, at + 1);
        ++v.frames;
    }
    if (peak > (1 << 23) / 100) v.loud += n;
}

// Which vocal "the last one" is. A pass where nobody sang never replaces one where somebody did.
void Engine::chooseVocal() {
    while (!retired_.empty() && now_ - retired_.front().first > 3000000) retired_.pop_front();
    if (replay_) {
        const auto k = sung_.find(kept_);
        replayNow_.store(k == sung_.end() ? nullptr : k->second.audio.get(), std::memory_order_release);
        return;
    }
    replayNow_.store(nullptr, std::memory_order_release);
    const auto sang = [this](const Sung& s) { return s.loud > (int64_t) rate_ / 2; };
    for (auto& [epoch, s] : sung_) {
        const auto k = sung_.find(kept_);
        if (s.frames > (int64_t) rate_ && (k == sung_.end() || epoch > kept_) && (k == sung_.end() || sang(s) || !sang(k->second))) kept_ = epoch;
    }
    for (auto it = sung_.begin(); it != sung_.end();) {
        if (it->first == kept_ || it->first == epochNow_ || it->first == clock_.epoch) { ++it; continue; }
        // Give late audio of a pass that has just ended a moment before judging it.
        if (it->first > kept_ && epochNow_ - it->first < 2) { ++it; continue; }
        retired_.emplace_back(now_, std::move(it->second.audio));
        it = sung_.erase(it);
    }
}

void Engine::closeTake(uint32_t epoch) {
    auto it = takes_.find(epoch);
    if (it == takes_.end()) return;
    auto& f = *it->second.file;
    f.finish();
    if (f.length() < (int64_t) rate_) std::remove(f.path().c_str());
    else {
        const std::lock_guard<std::mutex> g(statsMutex_);
        stats_.lastTake = f.path();
        stats_.lastTakeComplete = f.complete();
    }
    takes_.erase(it);
}

void Engine::handlePacket(const std::vector<uint8_t>& pkt) {
    Reader r{pkt.data(), pkt.data() + pkt.size()};
    const auto ver = r.get<uint8_t>();
    const auto session = r.get<uint32_t>();
    const auto to = r.get<uint32_t>();
    const auto type = r.get<uint8_t>();
    if (!pkt.empty()) versionOk_ = ver == kVersion;
    if (!r.ok || ver != kVersion) return;
    if (session != peer_) resetPeer(session);
    lastHeard_ = now_;
    peerSeen_ = true;
    // Numbered packets meant for an earlier run of this plugin would confuse the counting.
    if ((type == pktBacking || type == pktVocal || type == pktAck) && to != session_) return;

    switch (type) {
    case pktClock: {
        if (role_ != Role::Singer) return;
        SongClock c;
        c.epoch = r.get<uint32_t>(); c.playing = r.get<uint8_t>(); c.ahead = r.get<uint8_t>(); c.looping = r.get<uint8_t>();
        c.u = r.get<int64_t>(); c.pos = r.get<int64_t>(); c.loopStart = r.get<int64_t>(); c.loopEnd = r.get<int64_t>();
        c.lead = r.get<int32_t>(); c.rate = r.get<uint32_t>();
        if (!r.ok) return;
        peerRate_ = (int) c.rate;
        if (c.rate != rate_ || (lastEpochIn_ && (int32_t) (c.epoch - lastEpochIn_) < 0)) return;
        lastEpochIn_ = c.epoch;
        clockIn_.put(c);
        break;
    }
    case pktBacking: {
        if (role_ != Role::Singer) return;
        const auto seq = r.get<uint32_t>(); const auto pos = r.get<int64_t>();
        const int n = r.get<uint8_t>(); const bool silent = r.get<uint8_t>();
        if (!r.ok || n > kGrid || (!silent && r.end - r.p < n * 6)) return;
        if (!rx_->accept(seq)) return;
        for (int i = 0; i < n; ++i) {
            const float a = silent ? 0 : fromInt24(r.s24()), b = silent ? 0 : fromInt24(r.s24());
            cache_.set(pos + i, a, b);
        }
        break;
    }
    case pktTalk: {
        if (role_ != Role::Singer) return;
        const auto epoch = r.get<uint32_t>(); const auto u = r.get<int64_t>(); const int n = r.get<uint8_t>();
        if (!r.ok || r.end - r.p < n * 3) return;
        for (int i = 0; i < n; ++i) ring_.set(epoch, u + i, fromInt24(r.s24()));
        break;
    }
    case pktVocal: {
        if (role_ != Role::Producer) return;
        const auto epoch = r.get<uint32_t>(); const bool playing = r.get<uint8_t>(); const auto seq = r.get<uint32_t>();
        const auto u = r.get<int64_t>(), runU = r.get<int64_t>(), runPos = r.get<int64_t>();
        const int n = r.get<uint16_t>();
        if (!r.ok || n > kVocalMax || r.end - r.p < n * 3) return;
        if (playing && !vocalRx_[epoch].accept(seq)) return;
        std::array<int32_t, kVocalMax> s;
        for (int i = 0; i < n; ++i) s[(size_t) i] = r.s24();
        if (epoch == epochNow_) {
            for (int i = 0; i < n; ++i) ring_.set(epoch, u + i, fromInt24(s[(size_t) i]));
            if (passNow_ == 2) {
                const float m = (float) (u - uNow_) * 1000.0f / (float) rate_;
                if (marginEpoch_ != epoch) { marginEpoch_ = epoch; margin_ = m; }
                margin_ = std::min(margin_ + 0.05f, m);
            }
        }
        if (playing) {
            // A singer who runs behind starts before the first note of the pass. That part is empty.
            const auto lead = std::max<int64_t>(0, -runU);
            writeTake(epoch, runPos + lead, u - runU - lead, s.data(), n);
            keepVocal(epoch, runPos + lead, u - runU - lead, s.data(), n);
        }
        break;
    }
    case pktAck: {
        const auto stream = r.get<uint32_t>(); const auto cum = r.get<uint32_t>();
        std::array<uint64_t, Reliable::kWindow / 64> bits;
        for (auto& b : bits) b = r.get<uint64_t>();
        if (!r.ok) return;
        if (role_ == Role::Producer) {
            if (stream == 0) tx_->ack(cum, bits, [this](const Reliable::Item& it) { cache_.setDelivered(it.pos, it.n); });
        } else if (const auto t = vocalTx_.find(stream); t != vocalTx_.end()) {
            t->second.ack(cum, bits, [](const Reliable::Item&) {});
        }
        break;
    }
    case pktPing: {
        const auto t = r.get<int64_t>();
        if (!r.ok) return;
        auto b = header(pktPong);
        Writer{b}.put(t);
        sendPacket(b);
        break;
    }
    case pktPong: {
        const auto t = r.get<int64_t>();
        if (!r.ok || t > now_) return;
        const double ms = (double) (now_ - t) / 1000.0;
        if (srtt_ == 0) { srtt_ = ms; rttvar_ = ms / 8; }
        rttvar_ += (std::abs(ms - srtt_) - rttvar_) / 4;
        srtt_ += (ms - srtt_) / 8;
        srttMs_ = (float) srtt_;
        jitterMs_ = (float) std::clamp(4 * rttvar_, 20.0, 400.0);
        break;
    }
    case pktStatus: {
        const auto lb = r.get<int32_t>(); const auto past = r.get<uint8_t>(); const auto rate = r.get<uint32_t>();
        if (!r.ok) return;
        peerLoopback_ = std::clamp(lb, 0, (int) rate_);
        peerPastLoaded_ = past != 0;
        peerRate_ = (int) rate;
        break;
    }
    default: break;
    }
}

void Engine::acknowledge(Reliable& rx, uint32_t stream) {
    if (!rx.any) return;
    rx.any = false;
    auto b = header(pktAck);
    Writer w{b};
    w.put(stream); w.put(rx.cum);
    for (auto v : rx.got) w.put(v);
    sendPacket(b);
}

void Engine::sendTalk(std::vector<uint8_t> b) {
    sendPacket(b);
    talkAgain_.emplace_back(now_ + 20000, std::move(b));   // apart, so one hiccup doesn't lose both
}

void Engine::pump(Reliable& t, double rto) {
    for (size_t i = 0; i < std::min(t.items.size(), (size_t) Reliable::kWindow) && tokens_ > 0; ++i) {
        auto& it = t.items[i];
        if (it.acked) continue;
        const bool fresh = i >= t.next;
        if (!fresh && (double) (now_ - it.sent) < rto * 1000 * std::min(4, 1 + it.tries / 4)) continue;
        sendPacket(it.bytes);
        tokens_ -= (double) it.bytes.size() + 70;
        it.sent = now_;
        if (fresh) t.next = i + 1;
        else { ++it.tries; const std::lock_guard<std::mutex> g(statsMutex_); ++stats_.resent; }
    }
}

void Engine::tick(int64_t now) {
    now_ = now;
    std::vector<std::vector<uint8_t>> in;
    { const std::lock_guard<std::mutex> g(inMutex_); in.swap(inbox_); }
    for (auto& p : in) handlePacket(p);

    Chunk c;
    while (chunks_.pop(c)) {
        if (c.type == Chunk::Backing) {
            bool same = true;
            for (int i = 0; i < c.n; ++i) {
                float l, r;
                const float a = fromInt24(toInt24(c.d[i * 2])), b = fromInt24(toInt24(c.d[i * 2 + 1]));
                if (!cache_.get(c.pos + i, l, r) || l != a || r != b) { same = false; cache_.set(c.pos + i, a, b); }
            }
            if (!same && peer_) sendBacking(c.pos, c.n);
        } else if (c.type == Chunk::Talk) {
            float peak = 0;
            for (int i = 0; i < c.n * 2; ++i) peak = std::max(peak, std::abs(c.d[i]));
            if (peak < 1.0e-5f || !peer_) continue;
            auto b = header(pktTalk);
            Writer w{b};
            w.put(c.epoch); w.put(c.u); w.put((uint8_t) c.n);
            for (int i = 0; i < c.n; ++i) w.s24(toInt24(0.5f * (c.d[i * 2] + c.d[i * 2 + 1])));
            sendTalk(std::move(b));
        } else {
            std::array<int32_t, kVocalMax> s;
            for (int i = 0; i < c.n; ++i) s[(size_t) i] = toInt24(c.d[i]);
            if (c.playing) {
                const auto lead = std::max<int64_t>(0, -c.runU);
                writeTake(c.epoch, c.pos + lead, c.u - c.runU - lead, s.data(), c.n);
            }
            if (!peer_) continue;
            // Takes are repeated until they arrive. Talk while stopped is just sent twice, as
            // late talk is useless and must never queue up in front of a take.
            auto* stream = c.playing ? &vocalTx_[c.epoch] : nullptr;
            auto b = header(pktVocal);
            Writer w{b};
            w.put(c.epoch); w.put(c.playing); w.put(stream ? stream->nextSeq() : 0u);
            w.put(c.u); w.put(c.runU); w.put(c.pos); w.put(c.n);
            for (int i = 0; i < c.n; ++i) w.s24(s[(size_t) i]);
            if (!stream) { sendTalk(std::move(b)); continue; }
            Reliable::Item it;
            it.bytes = std::move(b);
            stream->items.push_back(std::move(it));
        }
    }

    while (!talkAgain_.empty() && talkAgain_.front().first <= now) {
        sendPacket(talkAgain_.front().second);
        talkAgain_.pop_front();
    }

    // Tell the singer where the song is, at once when something changes.
    SongClock k;
    while (clockOut_.pop(k)) {
        if (!clockValid_ || k.epoch != clock_.epoch) clockBurst_ = 5;
        clock_ = k; clockValid_ = true;
    }
    if (role_ == Role::Producer && clockValid_ && (clockBurst_ > 0 || now - lastClock_ >= 20000)) {
        auto b = header(pktClock);
        Writer w{b};
        w.put(clock_.epoch); w.put(clock_.playing); w.put(clock_.ahead); w.put(clock_.looping);
        w.put(clock_.u); w.put(clock_.pos); w.put(clock_.loopStart); w.put(clock_.loopEnd);
        w.put(clock_.lead); w.put(rate_);
        sendPacket(b);
        lastClock_ = now;
        if (clockBurst_) --clockBurst_;
    }
    if (now - lastPing_ >= 200000) {
        auto b = header(pktPing);
        Writer{b}.put(now);
        sendPacket(b);
        lastPing_ = now;
    }
    if (role_ == Role::Singer && now - lastStatus_ >= 100000) {
        auto b = header(pktStatus);
        Writer w{b};
        w.put((int32_t) loopback_.load()); w.put((uint8_t) pastLoaded_.load()); w.put(rate_);
        sendPacket(b);
        lastStatus_ = now;
    }
    if (now - lastAck_ >= 10000) {
        lastAck_ = now;
        acknowledge(*rx_, 0);
        for (auto& [epoch, stream] : vocalRx_) acknowledge(stream, epoch);
        while (vocalRx_.size() > 64) vocalRx_.erase(vocalRx_.begin());
    }

    // Send new audio and repeat anything not acknowledged in time.
    const bool linked = lastHeard_ >= 0 && now - lastHeard_ < 3000000;
    if (linked) {
        tokens_ = std::min(kMaxBytesPerSec * 0.05, tokens_ + kMaxBytesPerSec * (double) (now - lastPump_) / 1e6);
        const double rto = (srtt_ > 0 ? srtt_ : 300) + std::max(20.0, 4 * rttvar_);
        pump(*tx_, rto);
        // Newest take first: finishing an older one must not delay the one being sung.
        for (auto t = vocalTx_.rbegin(); t != vocalTx_.rend(); ++t) pump(t->second, rto);
        for (auto t = vocalTx_.begin(); t != vocalTx_.end();)
            t = t->second.items.empty() && t->first != epochNow_ && t->first != std::prev(vocalTx_.end())->first ? vocalTx_.erase(t) : std::next(t);
    }
    lastPump_ = now;

    // A finished take stays open for a while so late audio can still be filled in.
    for (auto it = takes_.begin(); it != takes_.end();) {
        const auto epoch = it->first;
        const bool idle = now - it->second.lastWrite > 3000000;
        ++it;
        if (idle && epoch != epochNow_ && (linked || role_ == Role::Singer)) closeTake(epoch);
    }
    if (calState_ == 3) solveCalibration();
    if (role_ == Role::Producer) chooseVocal();

    float loaded = -1;
    if (now - lastCount_ > 500000) {
        lastCount_ = now;
        int64_t frames = 0;
        if (role_ == Role::Singer) frames = cache_.framesHeld();
        else cache_.forEachBlock([&](int64_t p) { for (int i = 0; i < kGrid; i += 64) frames += cache_.isDelivered(p + i) ? 64 : 0; });
        loaded = (float) frames / (float) rate_;
    }
    const std::lock_guard<std::mutex> g(statsMutex_);
    stats_.linked = linked;
    if (!linked) peerSeen_ = false;
    if (loaded >= 0) stats_.loadedSeconds = loaded;
    stats_.rttMs = (float) srtt_;
    stats_.marginMs = margin_;
    const auto kept = sung_.find(kept_);
    stats_.keptSeconds = kept == sung_.end() ? 0 : (float) kept->second.frames / (float) rate_;
    const auto rx = vocalRx_.find(kept_);
    stats_.keptComplete = kept != sung_.end() && (rx == vocalRx_.end()
        || std::all_of(rx->second.got.begin(), rx->second.got.end(), [](uint64_t w) { return w == 0; }));
    stats_.keptId = kept == sung_.end() ? 0 : kept_;
    stats_.keptFrom = kept == sung_.end() ? -1 : kept->second.from;
    stats_.keptTo = kept == sung_.end() ? -1 : kept->second.to;
    stats_.keptCut = kept != sung_.end() && !kept->second.looping && kept->second.from >= 0 && kept->second.end - kept->second.to < (int64_t) rate_ / 4;
    const auto live = sung_.find(epochNow_);
    stats_.heardFrom = live == sung_.end() ? -1 : live->second.from;
    stats_.heardTo = live == sung_.end() ? -1 : live->second.to;
    stats_.heardEnd = live == sung_.end() ? -1 : live->second.end;
    stats_.replaying = replayNow_ != nullptr;
}

void Engine::solveCalibration() {
    // Find the played bursts in the recording; the lag is the interface round trip.
    const int len = (int) rate_ / 50, maxLag = (int) rate_ * 2 / 5;
    float peak = 0;
    for (auto v : calIn_) peak = std::max(peak, std::abs(v));
    std::vector<int> lags;
    for (int k = 0; k < 5; ++k) {
        const int at = (int) rate_ / 2 * k + (int) rate_ / 10;
        double best = 0, sum = 0; int bestLag = 0;
        for (int lag = 0; lag < maxLag && at + lag + len <= (int) calIn_.size(); ++lag) {
            double c = 0;
            for (int i = 0; i < len; ++i) c += (double) calOut_[(size_t) (at + i)] * calIn_[(size_t) (at + lag + i)];
            sum += c * c;
            if (std::abs(c) > best) { best = std::abs(c); bestLag = lag; }
        }
        if (best > 0 && best > 6 * std::sqrt(sum / maxLag)) lags.push_back(bestLag);
    }
    std::sort(lags.begin(), lags.end());
    bool ok = lags.size() >= 3;
    if (ok) {
        const int m = lags[lags.size() / 2];
        const auto agree = std::count_if(lags.begin(), lags.end(), [&](int v) { return std::abs(v - m) <= 48; });
        ok = agree >= 3;
        if (ok) loopback_ = m;
    }
    calState_ = 0;
    const std::lock_guard<std::mutex> g(statsMutex_);
    stats_.calibrationFailed = !ok;
    stats_.microphoneSilent = !ok && peak < 1.0e-6f;
}

Stats Engine::stats() const {
    const std::lock_guard<std::mutex> g(statsMutex_);
    auto s = stats_;
    s.rate = (int) rate_;
    s.peerRate = peerRate_;
    s.rateMismatch = s.peerRate != 0 && s.peerRate != s.rate;
    s.versionMismatch = !versionOk_;
    s.leadMs = (float) leadNow_ * 1000.0f / (float) rate_;
    s.lateSamples = late_;
    s.gapSamples = gaps_;
    s.delayMs = (float) delayNow_ * 1000.0f / (float) rate_;
    s.jitterMs = jitterMs_;
    s.pastLoadedTrack = role_ == Role::Singer ? pastLoaded_ : peerPastLoaded_;
    s.loopbackMs = (float) (role_ == Role::Singer ? loopback_ : peerLoopback_) * 1000.0f / (float) rate_;
    s.calibrating = calState_ != 0;
    s.pass = (Pass) passNow_.load();
    return s;
}

} // namespace sameroom
