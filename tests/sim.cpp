// Runs both ends of a session against a simulated long-distance link, in virtual
// time, and checks the recorded vocal sample by sample.
#include "../core/Engine.h"
#include <cstdio>
#include <filesystem>
#include <queue>
#include <random>
#include <unistd.h>

using namespace sameroom;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); std::printf("  %s ", ok_ ? "ok  " : "FAIL"); std::printf(__VA_ARGS__); std::puts(""); if (!ok_) ++failures; } while (0)

struct Net {
    struct P { int64_t at; uint64_t id; std::vector<uint8_t> d; bool operator<(const P& o) const { return at != o.at ? at > o.at : id > o.id; } };
    std::priority_queue<P> q;
    std::mt19937 rng;
    double oneWayMs, jitterMs, loss;
    int64_t outFrom = -1, outTo = -1;
    uint64_t id = 0, bytes = 0;
    void send(int64_t now, const uint8_t* d, size_t n) {
        bytes += n + 68;
        std::uniform_real_distribution<double> u(0, 1);
        if (now >= outFrom && now < outTo) return;
        if (u(rng) < loss) return;
        q.push({now + (int64_t) ((oneWayMs + jitterMs * u(rng)) * 1000), id++, {d, d + n}});
    }
};

static float backing(int64_t pos, int ver = 0) {   // deterministic, never repeats, exact in 24 bits
    uint64_t x = (uint64_t) (pos + (1ll << 40)) * 0x9E3779B97F4A7C15ull + (uint64_t) ver * 977;
    x ^= x >> 29; x *= 0xBF58476D1CE4E5B9ull; x ^= x >> 32;
    return fromInt24((int32_t) (x & 0x7fffff) - 0x400000);
}

struct World {
    static constexpr int R = 48000;
    fs::path dirA, dirS;
    std::unique_ptr<Engine> a, s;
    Net toS, toA;
    int64_t now = 0;
    int bufA, bufS, loopback;
    double ppm;
    double nextA = 0, nextS = 0;
    // producer's DAW
    bool playing = false, looping = false; int64_t pos = 0, ls = 0, le = 0; int ver = 0; bool talk = false;
    std::map<int64_t, std::vector<float>> recorded;   // what lands on Logic's track, by song position
    bool rec = false; std::vector<float> stoppedOut;
    // singer: an acoustic path that returns what was heard, `loopback` samples later
    std::vector<float> path; size_t pathAt = 0; int64_t singerHeard = 0; bool sing = true;

    World(double ow, double jit, double loss, int ba, int bs, int lb, double ppm_, unsigned seed)
        : bufA(ba), bufS(bs), loopback(lb), ppm(ppm_) {
        dirA = fs::temp_directory_path() / ("sr_a_" + std::to_string(getpid()) + "_" + std::to_string(seed)); dirS = fs::temp_directory_path() / ("sr_s_" + std::to_string(getpid()) + "_" + std::to_string(seed));
        for (auto& d : {dirA, dirS}) { fs::remove_all(d); fs::create_directories(d); }
        a.reset(new Engine(Engine::Role::Producer, R, dirA.string()));
        s.reset(new Engine(Engine::Role::Singer, R, dirS.string()));
        for (auto* n : {&toS, &toA}) { n->oneWayMs = ow; n->jitterMs = jit; n->loss = loss; }
        toS.rng.seed(seed); toA.rng.seed(seed + 1);
        a->send = [this](const uint8_t* d, size_t n) { toS.send(now, d, n); };
        s->send = [this](const uint8_t* d, size_t n) { toA.send(now, d, n); };
        path.assign((size_t) lb, 0.0f);
        s->setLoopback(lb);
    }
    ~World() { a.reset(); s.reset(); for (auto& d : {dirA, dirS}) fs::remove_all(d); }
    int files() const { int n = 0; for (auto& d : {dirA, dirS}) for (auto& e : fs::directory_iterator(d)) { (void) e; ++n; } return n; }
    bool arm = false;       // press Record before each time the song starts
    float talkInMix = 0;    // the producer speaking into the bus while the song plays
    void run(double seconds) {
        const auto end = now + (int64_t) (seconds * 1e6);
        std::vector<float> l, r, ol, orr;
        for (; now < end; now += 1000) {
            while (!toS.q.empty() && toS.q.top().at <= now) { s->receive(toS.q.top().d.data(), toS.q.top().d.size()); toS.q.pop(); }
            while (!toA.q.empty() && toA.q.top().at <= now) { a->receive(toA.q.top().d.data(), toA.q.top().d.size()); toA.q.pop(); }
            while (nextA <= (double) now) {
                l.assign((size_t) bufA, 0); r = l; ol = l; orr = l;
                int done = 0;
                while (done < bufA) {   // like Logic, never let one call straddle the cycle end
                    int n = bufA - done;
                    if (playing && looping && pos < le) n = (int) std::min<int64_t>(n, le - pos);
                    for (int i = 0; i < n; ++i) {
                        l[(size_t) i] = playing ? backing(pos + i, ver) + talkInMix : (talk ? 0.25f : 0.0f);
                        r[(size_t) i] = playing ? -l[(size_t) i] : l[(size_t) i];
                    }
                    a->process(l.data(), r.data(), ol.data(), orr.data(), n, {playing, pos, looping, ls, le, false});
                    if (arm && !playing) a->setRecord(true);   // after the stop has been noticed, which switches it off
                    if (!playing) stoppedOut.assign(ol.begin(), ol.begin() + n);
                    if (rec) for (int i = 0; i < n; ++i) recorded[pos + i].push_back(ol[(size_t) i]);
                    if (playing) { pos += n; if (looping && pos == le) pos = ls; }
                    done += n;
                }
                nextA += bufA * 1e6 / R;
            }
            while (nextS <= (double) now) {
                l.assign((size_t) bufS, 0); ol = l; orr = l;
                for (int i = 0; i < bufS; ++i) l[(size_t) i] = sing ? path[(pathAt + (size_t) i) % path.size()] : 0;
                s->process(l.data(), l.data(), ol.data(), orr.data(), bufS, {});
                for (int i = 0; i < bufS; ++i) path[(pathAt + (size_t) i) % path.size()] = ol[(size_t) i];
                pathAt = (pathAt + (size_t) bufS) % path.size();
                nextS += bufS * 1e6 / (R * (1 + ppm * 1e-6));
            }
            a->tick(now); s->tick(now);
        }
    }
    // Returns {samples matching the song exactly, samples that differ} from `from` on.
    std::pair<int64_t, int64_t> score(int64_t from, int64_t to, size_t passIdx = 0) {
        int64_t good = 0, bad = 0;
        for (auto it = recorded.lower_bound(from); it != recorded.end() && it->first < to; ++it) {
            if (it->second.size() <= passIdx) continue;
            (it->second[passIdx] == backing(it->first, ver) ? good : bad)++;
        }
        return {good, bad};
    }
};

static std::vector<uint8_t> slurp(const fs::path& p) {
    std::vector<uint8_t> b((size_t) fs::file_size(p));
    if (auto* f = std::fopen(p.c_str(), "rb")) { if (std::fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); std::fclose(f); }
    return b;
}
// Compares a take file against the song. Skips the first 10 ms, where the singer's headphones fade in.
static std::pair<int64_t, int64_t> scoreFile(const fs::path& p, int64_t& start, int64_t& len) {
    const auto b = slurp(p);
    uint64_t ref = 0; for (int i = 0; i < 8; ++i) ref |= (uint64_t) b[20 + 338 + (size_t) i] << (8 * i);
    uint32_t bytes = 0; for (int i = 0; i < 4; ++i) bytes |= (uint32_t) b[650 + (size_t) i] << (8 * i);
    start = (int64_t) ref; len = bytes / 3;
    int64_t good = 0, bad = 0;
    for (int64_t i = 480; i < len; ++i) {
        const auto* q = &b[(size_t) (654 + i * 3)];
        const auto v = (int32_t) ((uint32_t) q[0] << 8 | (uint32_t) q[1] << 16 | (uint32_t) q[2] << 24) >> 8;
        (v == toInt24(backing(start + i)) ? good : bad)++;
    }
    return {good, bad};
}

static void session(const char* name, double ow, double jit, double loss, int ba, int bs, int lb, double ppm, unsigned seed) {
    std::printf("%s: %.0f ms each way, %.0f ms jitter, %.1f%% loss, clocks %.0f ppm apart, buffers %d/%d\n", name, ow, jit, loss * 100, ppm, ba, bs);
    World w(ow, jit, loss, ba, bs, lb, ppm, seed);
    constexpr int R = World::R;
    w.arm = true; w.a->setLiveTake(true);
    w.run(3);
    CHECK(w.a->stats().linked && w.s->stats().linked, "linked, round trip measured as %.0f ms", w.a->stats().rttMs);

    w.playing = true; w.pos = 0;
    w.run(20);
    CHECK(w.a->stats().pass == Pass::Learning, "first pass is a learning pass");
    w.playing = false; w.run(4);
    CHECK(w.s->stats().loadedSeconds > 19.9f, "singer has %.1f s of the track", w.s->stats().loadedSeconds);

    // A take from 4 s, recorded natively on the producer's track.
    const auto sentBefore = w.toA.bytes;
    w.pos = 4 * R; w.playing = true; w.rec = true;
    w.run(12);
    auto st = w.a->stats();
    CHECK(st.pass == Pass::Take, "second pass is a take, singer %.0f ms ahead", st.leadMs);
    std::printf("       vocal upload %.2f Mbit/s, arrives at least %.0f ms early, %u packets resent\n", (double) (w.toA.bytes - sentBefore) * 8 / 12e6, st.marginMs, w.s->stats().resent);
    const auto firstVocal = 4 * R + (int64_t) (st.leadMs * R / 1000) + 2048;
    auto [good, bad] = w.score(firstVocal, 1 << 30);
    CHECK(bad == 0 && good > 9 * R, "track: %lld samples in exact position, %lld wrong, %u late", (long long) good, (long long) bad, st.lateSamples);
    w.playing = false; w.rec = false; w.run(5);

    const auto fa = w.a->stats().lastTake, fsn = w.s->stats().lastTake;
    int64_t start = 0, len = 0;
    auto [fg, fb] = scoreFile(fa, start, len);
    CHECK(w.a->stats().lastTakeComplete && fb == 0, "take file: %.1f s from song time %.2f s, %lld wrong samples", (double) len / R, (double) start / R, (long long) fb);
    (void) fg;
    CHECK(slurp(fa) == slurp(fsn), "producer's and singer's files are byte-identical");

    // Cycle recording over 6 s..10 s.
    w.recorded.clear(); w.looping = true; w.ls = 6 * R; w.le = 10 * R; w.pos = 4 * R; w.playing = true; w.rec = true;
    w.run(2 + 4 * 4 + 0.5);
    const double cycleLead = w.a->stats().leadMs;
    w.playing = false; w.rec = false; w.looping = false;
    // The singer joins after their head start, on a bad connection a little into the first pass.
    const auto joins = std::max<int64_t>(6 * R, 4 * R + (int64_t) (cycleLead * R / 1000) + 2048);
    int64_t lg = 0, lb2 = 0;
    for (size_t p = 0; p < 4; ++p) { auto [g, b] = w.score(p ? 6 * R : joins, 10 * R, p); lg += g; lb2 += b; }
    CHECK(lb2 == 0 && lg >= 16 * R - 512 - (joins - 6 * R), "cycle: 4 passes, %lld samples exact, %lld wrong", (long long) lg, (long long) lb2);
    w.run(4);

    // The connection dies for 2 s in the middle of a take: the live track has a hole, the file must not.
    w.recorded.clear(); w.pos = 4 * R; w.playing = true; w.rec = true;
    w.run(4);
    w.toA.outFrom = w.toS.outFrom = w.now; w.toA.outTo = w.toS.outTo = w.now + 2000000;
    w.run(8);
    const auto late = w.a->stats().lateSamples;
    w.playing = false; w.rec = false; w.run(6);
    auto [g3, b3] = scoreFile(w.a->stats().lastTake, start, len);
    (void) g3;
    CHECK(late > 0 && w.a->stats().lastTakeComplete && b3 == 0, "2 s outage: live track missed %.2f s, repaired file has %lld wrong samples", (double) late / R, (long long) b3);

    // Changing the mix updates the singer on the following pass.
    w.ver = 1; w.pos = 4 * R; w.playing = true; w.run(10); w.playing = false; w.run(4);
    w.recorded.clear(); w.pos = 4 * R; w.playing = true; w.rec = true; w.run(9);
    // The head start follows the network, so this take has its own first vocal sample.
    auto [g4, b4] = w.score(4 * R + (int64_t) (w.a->stats().leadMs * R / 1000) + 2048, 13 * R);
    CHECK(b4 == 0 && g4 > 6 * R, "changed mix reaches the singer on the next pass (%lld wrong)", (long long) b4);
    w.playing = false; w.rec = false;

    // Talkback while stopped, both directions.
    w.talk = true; w.run(3);
    CHECK(!w.stoppedOut.empty() && std::abs(w.stoppedOut[0]) > 0.2f, "talkback runs both ways while stopped");
}

static void calibration() {
    std::puts("Interface delay measurement");
    for (int lb : {300, 1111, 5000}) {
        World w(100, 5, 0, 128, 128, lb, 0, 900);
        w.s->setLoopback(0); w.s->setMonitor(1);   // own voice on must not disturb it
        w.run(1); w.s->startCalibration(); w.run(7);
        CHECK(w.s->loopback() == lb, "true %d samples, measured %d", lb, w.s->loopback());
    }
    World w(100, 5, 0, 128, 128, 500, 0, 901);
    w.sing = false; w.run(1); w.s->startCalibration(); w.run(7);
    CHECK(w.s->stats().calibrationFailed && w.s->loopback() == 500, "silence is reported as a failure and keeps the old value");
}

// Input monitoring alone must be enough to hear yourself, and measuring must not howl.
static void ownVoice() {
    std::puts("Hearing yourself");
    constexpr int R = 48000, B = 128;
    Engine s(Engine::Role::Singer, R, "");
    s.setMonitor(1);
    std::vector<float> in((size_t) B, 0.25f), l((size_t) B), r((size_t) B);
    int64_t now = 0;
    auto run = [&](double sec) { for (int k = 0; k < (int) (sec * R / B); ++k) { s.process(in.data(), in.data(), l.data(), r.data(), B, {}); s.tick(now += 2667); } };
    run(1);
    CHECK(l[0] == 0.25f && r[0] == 0.25f, "heard in both ears at full level, not connected");
    s.startCalibration(); run(1);
    CHECK(l[0] == 0, "muted while the headphones are held to the microphone");
    run(5.5);
    CHECK(!s.stats().calibrating && l[0] == 0, "still muted just after measuring");
    run(5);
    CHECK(l[0] == 0.25f, "back by itself");
    s.setMonitor(0); run(0.1);
    CHECK(l[0] == 0, "off when the slider is at 0");
}

static void bounce() {
    std::puts("Loading the track with an offline bounce");
    Engine a(Engine::Role::Producer, 48000, ""), s(Engine::Role::Singer, 48000, "");
    Net n1, n2; for (auto* n : {&n1, &n2}) { n->oneWayMs = 125; n->jitterMs = 5; n->loss = 0.01; }
    int64_t now = 0;
    a.send = [&](const uint8_t* d, size_t n) { n1.send(now, d, n); };
    s.send = [&](const uint8_t* d, size_t n) { n2.send(now, d, n); };
    float l[512], r[512], ol[512], orr[512]; int64_t pos = 0;
    double took = 0;
    for (; now < 60000000; now += 1000) {
        while (!n1.q.empty() && n1.q.top().at <= now) { s.receive(n1.q.top().d.data(), n1.q.top().d.size()); n1.q.pop(); }
        while (!n2.q.empty() && n2.q.top().at <= now) { a.receive(n2.q.top().d.data(), n2.q.top().d.size()); n2.q.pop(); }
        if (now > 1000000 && pos < 60 * 48000) {
            for (int i = 0; i < 512; ++i) { l[i] = backing(pos + i); r[i] = -l[i]; }
            a.process(l, r, ol, orr, 512, {true, pos, false, 0, 0, true}); pos += 512;
        }
        a.tick(now); s.tick(now);
        if (s.stats().loadedSeconds >= 59.9f) { took = (double) now / 1e6 - 1; break; }
    }
    CHECK(took > 0, "60 s of music loaded in %.0f s", took);
}

// Nothing is kept unless Record is on: the two just hear each other.
static void notRecording() {
    std::puts("Not recording");
    World w(30, 30, 0.01, 256, 128, 700, 40, 20);
    constexpr int R = World::R;
    w.talk = true; w.run(3);
    CHECK(!w.stoppedOut.empty() && std::abs(w.stoppedOut[0]) > 0.2f, "stopped: talk passes both ways");
    w.pos = 4 * R; w.playing = true; w.rec = true; w.run(12); w.playing = false; w.rec = false; w.run(5);
    int64_t heard = 0, silent = 0;
    for (auto it = w.recorded.lower_bound(6 * R); it != w.recorded.end(); ++it) (it->second[0] != 0 ? heard : silent)++;
    CHECK(heard > 9 * R && silent < R / 20, "playing: the producer hears the singer live (%lld samples, %lld missing)", (long long) heard, (long long) silent);
    CHECK(w.files() == 0, "no files on either computer (%d)", w.files());
    CHECK(w.a->takes().empty() && w.a->stats().keptId == 0 && !w.s->stats().recording, "no recording kept in the plugin");
}

// Something said into the bus on one pass must not come back on the next.
static void talkInBus() {
    std::puts("Producer talks into the bus");
    World w(30, 30, 0.01, 256, 128, 700, 0, 21);
    constexpr int R = World::R;
    w.run(2);
    w.talkInMix = 0.125f; w.pos = 4 * R; w.playing = true; w.run(10); w.playing = false; w.run(2);
    w.talkInMix = 0; w.a->setRecord(true); w.recorded.clear(); w.pos = 4 * R; w.playing = true; w.run(10);
    CHECK(w.a->stats().pass == Pass::Learning, "the second pass still plays the song as it is now");
    w.playing = false; w.run(4);
    // The singer returns exactly what was in the headphones, so the recording shows it.
    const auto t = w.a->takes();
    const auto audio = t.empty() ? nullptr : w.a->takeAudio(t.back().id);
    int64_t clean = 0, talk = 0;
    if (audio) for (auto p = 4 * R + 1000; p < t.back().to - 1000; ++p) { float v = 0, x; audio->get(p, v, x); (v == backing(p) ? clean : talk)++; }
    CHECK(clean > 8 * R && talk == 0, "%lld samples of the new mix heard, %lld from the pass with talk", (long long) clean, (long long) talk);
}

// Counts samples of a held recording that differ from the song.
static std::pair<int64_t, int64_t> scoreTake(World& w, const TakeInfo& t) {
    int64_t good = 0, bad = 0;
    const auto audio = w.a->takeAudio(t.id);
    for (auto p = t.from + 512 + 480; audio && p < t.to; ++p) { float v = 2, x; audio->get(p, v, x); (v == backing(p) ? good : bad)++; }
    return {good, bad};
}

// Record is on, the singer sings once, and the recording is put on the track by playing it.
static void recording(const char* name, double ow, double jit, double loss, unsigned seed) {
    std::printf("One recording: %s\n", name);
    World w(ow, jit, loss, 256, 128, 700, 40, seed);
    constexpr int R = World::R;
    w.run(3);
    w.a->setRecord(true); w.run(0.5);
    CHECK(w.a->stats().armed && !w.a->stats().recording && !w.s->stats().recording, "armed, and nothing is recorded until the song plays");
    w.pos = 4 * R; w.playing = true; w.run(20);
    CHECK(w.a->stats().recording && w.s->stats().recording && std::abs(w.a->stats().recordedSeconds - 20) < 0.1f, "both sides show it: %.1f s so far, heard %.0f ms late", w.a->stats().recordedSeconds, w.a->stats().delayMs);
    w.playing = false; w.run(6);
    CHECK(!w.a->stats().armed && !w.a->stats().recording && !w.s->stats().recording, "stopping the song switches Record off");
    const auto fa = w.a->stats().lastTake, fsn = w.s->stats().lastTake;
    int64_t start = 0, len = 0;
    const auto t = w.a->takes();
    CHECK(t.size() == 1 && t[0].complete && t[0].from >= 4 * R && t[0].from <= 4 * R + 512 && w.a->stats().keptId == t[0].id, "one recording, complete, from where the song started");
    if (t.size() != 1) return;
    auto [tg, tb] = scoreTake(w, t[0]);
    CHECK(tb == 0 && tg > 17 * R, "held in the plugin: %lld samples in exact position, %lld wrong", (long long) tg, (long long) tb);
    auto [fg, fb] = scoreFile(fa, start, len); (void) fg;
    CHECK(w.a->stats().lastTakeComplete && start == t[0].from && fb <= 512, "file: %.1f s, %lld wrong samples after the first moment", (double) len / R, (long long) std::max<int64_t>(0, fb - 512));
    CHECK(slurp(fa) == slurp(fsn), "both computers' files are byte-identical");
    const auto peaks = w.a->peaks(t[0].id, 200);
    CHECK(peaks.size() == 200 && *std::min_element(peaks.begin() + 2, peaks.end() - 1) > 0.3f, "the waveform has sound all the way through");

    w.run(1); w.pos = 4 * R; w.playing = true; w.run(3); w.playing = false; w.run(4);
    CHECK(w.a->takes().size() == 1, "playing again without Record adds nothing");
    w.a->setReplay(true); w.run(0.2);
    w.recorded.clear(); w.pos = 2 * R; w.playing = true; w.rec = true; w.run(23); w.playing = false; w.rec = false; w.run(1);
    auto [good, bad] = w.score(4 * R + 512 + 480, t[0].to);
    CHECK(bad == 0 && good == t[0].to - 4 * R - 512 - 480, "played onto the track: %lld samples in exact position, %lld wrong, ends %.2f s before the song stopped", (long long) good, (long long) bad, 20 - (double) (t[0].to - 4 * R) / R);
    w.a->setReplay(false);
}

// Record is pressed and released while the song plays.
static void partOfTheSong() {
    std::puts("Record pressed and released mid-song");
    World w(30, 30, 0.01, 256, 128, 700, 40, 22);
    constexpr int R = World::R;
    w.run(3); w.pos = 4 * R; w.playing = true; w.rec = true; w.run(5);
    w.recorded.clear();
    const auto from = w.pos; w.a->setRecord(true); w.run(6);
    const auto to = w.pos; w.a->setRecord(false); w.run(5);
    int64_t holes = 0; float before = 1; for (auto& [p, v] : w.recorded) { if (p < w.pos - 1000) holes += v[0] == 0 && before == 0; before = v[0]; }   // the test song has a few lone zeros
    CHECK(holes == 0, "what the producer hears doesn't skip when Record goes on or off (%lld)", (long long) holes);
    auto t = w.a->takes();
    CHECK(t.size() == 1 && t[0].complete, "one recording, complete while the song still plays");
    if (t.size() != 1) return;
    CHECK(std::abs(t[0].from - from) <= 512 && std::abs(t[0].to - to) <= 512, "only that stretch: %.3f to %.3f s, pressed at %.3f and %.3f", (double) t[0].from / R, (double) t[0].to / R, (double) from / R, (double) to / R);
    auto [good, bad] = scoreTake(w, t[0]);
    CHECK(bad == 0 && good > 5 * R, "%lld samples in exact position, %lld wrong", (long long) good, (long long) bad);
    w.playing = false; w.run(5);
    CHECK(w.files() == 2 && slurp(w.a->stats().lastTake) == slurp(w.s->stats().lastTake), "one file on each computer, byte-identical");
}

static void severalTakes() {
    std::puts("Several recordings");
    World w(30, 30, 0.01, 256, 128, 700, 40, 23);
    constexpr int R = World::R;
    w.run(3);
    for (int k = 0; k < 3; ++k) { w.a->setRecord(true); w.pos = (4 + 2 * k) * R; w.playing = true; w.run(4); w.playing = false; w.run(1.5); }
    auto t = w.a->takes();
    CHECK(t.size() == 3 && t[0].number == 1 && t[2].number == 3 && w.a->stats().keptId == t[2].id, "a new recording is added and selected, none is overwritten");
    if (t.size() != 3) return;
    bool exact = true;
    for (auto& k : t) exact = exact && scoreTake(w, k).second == 0 && k.complete;
    CHECK(exact, "all three are exact");
    w.a->selectTake(t[0].id); w.a->setReplay(true); w.run(0.1);
    CHECK(w.a->stats().keptId == t[0].id && w.a->stats().keptNumber == 1, "going back to the first one");
    w.recorded.clear(); w.pos = 3 * R; w.playing = true; w.rec = true; w.run(6); w.playing = false; w.rec = false;
    auto [good, bad] = w.score(4 * R + 1000, t[0].to);
    CHECK(bad == 0 && good > 2 * R, "it's the one that plays (%lld wrong)", (long long) bad);
    w.a->setReplay(false); w.run(1);
    for (int k = 0; k < 9; ++k) { w.a->setRecord(true); w.pos = 4 * R; w.playing = true; w.run(1.5); w.playing = false; w.run(0.7); }
    CHECK(w.a->takes().size() == 10 && w.a->takes().back().number == 12, "the last 10 are held");
    w.sing = false; w.a->setRecord(true); w.pos = 4 * R; w.playing = true; w.run(3); w.playing = false; w.run(1.5);
    CHECK(w.a->stats().keptNumber == 13 && w.a->stats().keptFrom < 0, "a silent recording is marked as silent");
}

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    const auto want = [&](const char* name) { return only.empty() || only == name; };
    if (want("distance")) session("Typical Canada-India", 125, 15, 0.005, 128, 128, 700, 40, 1);
    if (want("wifi")) session("Bad Wi-Fi", 160, 60, 0.03, 256, 64, 1500, -80, 2);
    if (want("city")) session("Same city", 10, 2, 0, 1024, 32, 300, 10, 3);
    if (want("live")) { notRecording(); talkInBus(); }
    if (want("record")) { recording("hotspot through a relay", 30, 30, 0.01, 4); recording("bad Wi-Fi", 160, 60, 0.03, 5); }
    if (want("takes")) { partOfTheSong(); severalTakes(); }
    if (want("singer")) { calibration(); ownVoice(); }
    if (want("bounce")) bounce();
    std::printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures != 0;
}
