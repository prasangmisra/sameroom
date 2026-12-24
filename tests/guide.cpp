// Walks a producer through one recording and checks what the plugin tells them at each point.
#include "../plugin/Guide.h"
#include <iostream>

static int failed = 0;
enum Press { Nothing, Record, Place };
static void check(const Guide& g, int step, const char* head, const char* inSub, Press press = Nothing) {
    const bool ok = g.step == step && g.head == head && g.sub.contains(inSub) && g.pressRecord == (press == Record) && g.pressPlace == (press == Place) && g.sub.length() <= 200;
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
    auto now = [&](bool placed = false) { return Guide::forProducer(s, t, placed, bars); };

    check(now(), 1, "Nothing is being recorded", "nothing is saved", Record);
    t.playing = true; s.pass = Pass::Learning;
    check(now(), 1, "Live, not recording", "nothing is saved", Record);
    t.playing = false; s.pass = Pass::Stopped; s.armed = true;
    check(now(), 1, "Ready to record", "Mute your talk mic");
    s.pass = Pass::Learning; s.recording = true; s.recordedSeconds = 12.4f; s.delayMs = 1200; t = {true, 20 * R, 8 * R};
    check(now(), 1, "Recording 0:12", "Waiting for the first line");
    s.heardFrom = 16 * R; s.heardTo = 40 * R; s.heardEnd = 41 * R;
    check(now(), 1, "Recording 0:12", "Singing since bar 9. You hear it 1.2 s late");
    s.recordedSeconds = 75; s.heardEnd = 45 * R;
    check(now(), 1, "Recording 1:15, quiet since bar 21", "Press Stop in Logic");

    s.pass = Pass::Stopped; s.armed = s.recording = false; t.playing = false; s.keptId = 5; s.keptNumber = 3;
    check(now(), 2, "Take 3 is arriving", "last pieces");
    s.keptComplete = true;
    check(now(), 2, "Take 3 is silent", "microphone", Record);
    s.keptFrom = 16 * R; s.keptTo = 40 * R;
    check(now(), 2, "Take 3: bar 9 to bar 21", "Drag the picture", Place);
    s.keptCut = true;
    check(now(), 2, "Take 3: bar 9 to bar 21", "may be missing", Place);
    s.keptCut = false;

    s.replaying = true; t = {};
    check(now(), 3, "Record take 3 in Logic", "playhead to bar 7");
    s.pass = Pass::Learning;
    t = {true, 13 * R, 12 * R};
    check(now(), 3, "The vocal starts in 0:03", "should be red");
    t.pos = 28 * R;
    check(now(), 3, "Keep recording: 0:12 left", "until bar 21");
    failed += std::abs(now().progress - 0.5f) > 0.001f;
    t.pos = 40 * R;
    check(now(), 3, "Press Stop now", "nothing more to record");
    s.pass = Pass::Stopped; t.playing = false;
    check(now(), 3, "Done", "Back to live singer", Place);
    t = {true, 28 * R, 20 * R};
    check(now(), 3, "Started too late", "move the playhead to bar 7");
    t.playing = false;
    check(now(), 3, "Record take 3 in Logic", "vocal ends at bar 21");   // stopped early: the same step again
    s.replaying = false;
    check(now(true), 1, "Nothing is being recorded", "press Record singer", Record);
    check(Guide::forProducer(s, t, false, none), 2, "Take 3: 0:16 to 0:40", "Drag", Place);   // bars unknown
    std::cout << (failed ? "FAILED\n" : "PASSED\n");
    return failed != 0;
}
