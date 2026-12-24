// Walks a producer through one vocal and checks what the plugin tells them at each point.
#include "../plugin/Guide.h"
#include <iostream>

static int failed = 0;
static void check(const Guide& g, int step, const char* head, const char* inSub, bool button = false) {
    const bool ok = g.step == step && g.head == head && g.sub.contains(inSub) && g.pressButton == button && g.sub.length() <= 200;
    std::cout << (ok ? "ok   " : "FAIL ") << g.step << " | " << g.head << " | " << g.sub.replace("\n", " / ") << "\n";
    failed += !ok;
}

int main() {
    using sameroom::Pass;
    constexpr int64_t R = 48000;
    const auto bars = [](int64_t p) { return 1 + (int) (p / (2 * R)); };   // 4/4 at 120: a bar is 2 s
    const auto none = [](int64_t) { return 0; };
    sameroom::Stats s; s.rate = R; s.linked = true;
    Guide::Transport t;
    auto now = [&](bool used = false) { return Guide::forProducer(s, t, used, bars); };

    check(now(), 1, "Let your singer sing it first", "not Record");
    s.pass = Pass::Learning; s.delayMs = 1200; t = {true, 10 * R, 8 * R};
    check(now(), 1, "Waiting for the first line", "Don't record yet");
    s.heardFrom = 16 * R; s.heardTo = 40 * R; s.heardEnd = 41 * R;
    check(now(), 1, "Saving the vocal from bar 9", "1.2 s late");
    s.heardEnd = 45 * R;
    check(now(), 1, "Quiet since bar 21", "press Stop");
    s.pass = Pass::Take; s.heardEnd = 41 * R;
    check(now(), 1, "Saving the vocal from bar 9", "in time right now");
    s.pastLoadedTrack = true;
    check(now(), 1, "The singer has no song here yet", "Press Stop");
    s.pastLoadedTrack = false;

    s.pass = Pass::Stopped; t.playing = false; s.keptSeconds = 40; s.keptId = 5; s.keptComplete = true;
    check(now(), 1, "No singing was heard", "microphone");
    s.keptFrom = 16 * R; s.keptTo = 40 * R;
    check(now(), 2, "Vocal saved: bar 9 to bar 21", "Play back last vocal", true);
    s.keptCut = true;
    check(now(), 2, "Vocal saved: bar 9 to bar 21", "end is missing", true);
    s.keptCut = false;

    s.replaying = true; t = {};
    check(now(), 3, "Record it in Logic", "playhead to bar 7");
    s.keptComplete = false;
    check(now(), 3, "Wait a moment", "still arriving");
    s.keptComplete = true;
    s.pass = Pass::Take;
    t = {true, 13 * R, 12 * R};
    check(now(), 3, "The vocal starts in 0:03", "should be red");
    t.pos = 28 * R;
    check(now(), 3, "Keep recording: 0:12 left", "until bar 21");
    failed += std::abs(now().progress - 0.5f) > 0.001f;
    t.pos = 40 * R;
    check(now(), 3, "Press Stop now", "nothing more to record");
    s.pass = Pass::Stopped; t.playing = false;
    check(now(), 3, "Done", "Back to live singer", true);
    t = {true, 28 * R, 20 * R};
    check(now(), 3, "Started too late", "move the playhead to bar 7");
    t.playing = false;
    check(now(), 3, "Record it in Logic", "vocal ends at bar 21");   // stopped early: the same step again
    s.replaying = false;
    check(now(true), 1, "Let your singer sing it first", "4 bars before");
    check(Guide::forProducer(s, t, false, none), 2, "Vocal saved: 0:16 to 0:40", "Happy", true);   // bars unknown
    std::cout << (failed ? "FAILED\n" : "PASSED\n");
    return failed != 0;
}
