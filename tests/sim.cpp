// Runs both ends of a session against a simulated long-distance link, in virtual
// time, and checks the recorded vocal sample by sample.
#include "../core/Engine.h"
#include <cstdio>
#include <filesystem>
#include <queue>
#include <random>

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
        dirA = fs::temp_directory_path() / ("sr_a_" + std::to_string(seed)); dirS = fs::temp_directory_path() / ("sr_s_" + std::to_string(seed));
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
                        l[(size_t) i] = playing ? backing(pos + i, ver) : (talk ? 0.25f : 0.0f);
                        r[(size_t) i] = playing ? -l[(size_t) i] : l[(size_t) i];
                    }
                    a->process(l.data(), r.data(), ol.data(), orr.data(), n, {playing, pos, looping, ls, le, false});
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
    w.playing = false; w.rec = false; w.looping = false;
    int64_t lg = 0, lb2 = 0;
    for (size_t p = 0; p < 4; ++p) { auto [g, b] = w.score(6 * R, 10 * R, p); lg += g; lb2 += b; }
    CHECK(lb2 == 0 && lg >= 16 * R - 512, "cycle: 4 passes, %lld samples exact, %lld wrong", (long long) lg, (long long) lb2);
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

// The singer sings once, on the very first pass. Played back by song position, it must record in time.
static void firstPass(const char* name, double ow, double jit, double loss, unsigned seed) {
    std::printf("One pass, then play back the vocal: %s\n", name);
    World w(ow, jit, loss, 256, 128, 700, 40, seed);
    constexpr int R = World::R;
    w.run(3); w.pos = 4 * R; w.playing = true; w.run(20);
    CHECK(w.a->stats().pass == Pass::Learning, "sung on a loading pass, heard %.0f ms late", w.a->stats().delayMs);
    w.playing = false; w.run(4);
    w.sing = false; w.pos = 4 * R; w.playing = true; w.run(6); w.playing = false; w.run(4);
    CHECK(w.a->stats().keptComplete && w.a->stats().keptSeconds > 18, "%.1f s kept whole, a silent pass afterwards doesn't replace it", w.a->stats().keptSeconds);
    const auto kept = (int64_t) std::llround((double) w.a->stats().keptSeconds * R);
    w.a->setReplay(true); w.run(0.2);
    w.recorded.clear(); w.pos = 2 * R; w.playing = true; w.rec = true; w.run(23); w.playing = false; w.rec = false; w.run(1);
    // Everything that was sung, and nothing after it: the singer runs behind on this pass, so
    // what they had not reached when the song stopped is missing.
    int64_t end = 24 * R;
    while (end > 4 * R && w.recorded[end - 1].back() == 0) --end;
    auto [good, bad] = w.score(4 * R + 512 + 480, end);
    CHECK(bad == 0 && good == end - 4 * R - 512 - 480 && std::abs(end - 4 * R - kept) <= 512,
          "recorded from an earlier start: %lld samples in exact position, %lld wrong, ends %.2f s before the song stopped", (long long) good, (long long) bad, 20 - (double) (end - 4 * R) / R);
    w.a->setReplay(false); w.sing = true; w.run(1);
    w.recorded.clear(); w.pos = 6 * R; w.playing = true; w.rec = true; w.run(8);
    const auto from = 6 * R + (int64_t) (w.a->stats().leadMs * R / 1000) + 2048;
    auto [g2, b2] = w.score(from, 13 * R);
    CHECK(w.a->stats().pass == Pass::Take && b2 == 0 && g2 > 3 * R, "back to the live singer, the next pass is an exact Take (%lld wrong)", (long long) b2);
}

int main() {
    session("Typical Canada-India", 125, 15, 0.005, 128, 128, 700, 40, 1);
    session("Bad Wi-Fi", 160, 60, 0.03, 256, 64, 1500, -80, 2);
    session("Same city", 10, 2, 0, 1024, 32, 300, 10, 3);
    firstPass("hotspot through a relay", 30, 30, 0.01, 4);
    firstPass("bad Wi-Fi", 160, 60, 0.03, 5);
    calibration();
    ownVoice();
    bounce();
    std::printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures != 0;
}
