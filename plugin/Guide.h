#pragma once
#include <Engine.h>
#include <juce_core/juce_core.h>
#include <functional>

// What the producer should do right now, in three steps: the singer sings, the
// vocal is loaded, the vocal is recorded. It names the bars, and says when to stop.
struct Guide {
    enum class Tone { Plain, Good, Warn, Rec };
    int step = 1;
    juce::String head, sub;
    Tone tone = Tone::Plain;
    float progress = -1;       // how much of the vocal has played in step 3
    bool pressButton = false;  // the button in the panel is what to press next

    struct Transport {
        bool playing = false;
        int64_t pos = 0;                       // where the song is, or was when it stopped
        int64_t from = notPlayed;              // where this playback began
        static constexpr int64_t notPlayed = INT64_MAX;
    };

    static bool playedAll(const sameroom::Stats& s, const Transport& t) {
        return s.replaying && s.keptFrom >= 0 && t.from <= s.keptFrom && t.pos >= s.keptTo;
    }

    // `bar` gives the bar number at a song position, or 0 when it isn't known.
    static Guide forProducer(const sameroom::Stats& s, const Transport& t, bool alreadyUsed, const std::function<int(int64_t)>& bar) {
        using juce::String;
        const double rate = juce::jmax(1, s.rate);
        auto clock = [&](int64_t samples) {
            const int sec = (int) std::ceil((double) juce::jmax<int64_t>(0, samples) / rate);
            return String(sec / 60) + ":" + String(sec % 60).paddedLeft('0', 2);
        };
        auto at = [&](int64_t p) { const int b = bar(p); return b > 0 ? "bar " + String(b) : clock(p); };
        auto start = [&] {   // two bars before the vocal, so nothing at the front is clipped
            const int b = bar(s.keptFrom);
            return b > 0 ? "bar " + String(juce::jmax(1, b - 2)) : clock(s.keptFrom - (int64_t) (4 * rate));
        };

        Guide g;
        if (s.replaying) {
            g.step = 3;
            if (s.keptFrom < 0) {
                g.head = "This vocal is silent"; g.tone = Tone::Warn; g.pressButton = true;
                g.sub = "Press Back to live singer, then let them sing the part again.";
                return g;
            }
            const double length = (double) juce::jmax<int64_t>(1, s.keptTo - s.keptFrom);
            if (t.playing) {
                g.progress = (float) juce::jlimit(0.0, 1.0, (double) (t.pos - s.keptFrom) / length);
                if (t.pos >= s.keptTo) {
                    g.head = "Press Stop now"; g.tone = Tone::Good;
                    g.sub = t.from <= s.keptFrom ? "The whole vocal has played. There is nothing more to record."
                                                 : "The vocal has ended, but you started after its beginning. Start again from " + start() + ".";
                    if (t.from > s.keptFrom) g.tone = Tone::Warn;
                } else if (t.from > s.keptFrom) {
                    g.head = "Started too late"; g.tone = Tone::Warn;
                    g.sub = "The vocal begins at " + at(s.keptFrom) + ". Press Stop, move the playhead to " + start() + " and record again.";
                } else if (t.pos < s.keptFrom) {
                    g.head = "The vocal starts in " + clock(s.keptFrom - t.pos); g.tone = Tone::Rec;
                    g.sub = "Logic's Record button should be red now. If it isn't, press Stop and start with Record.";
                } else {
                    g.head = "Keep recording: " + clock(s.keptTo - t.pos) + " left"; g.tone = Tone::Rec;
                    g.sub = "Let it run until " + at(s.keptTo) + ". This will say Press Stop now when the vocal is over.";
                }
                return g;
            }
            if (playedAll(s, t)) {
                g.head = "Done"; g.tone = Tone::Good; g.progress = 1; g.pressButton = true;
                g.sub = "Is the vocal on your track? Then press Back to live singer.\nTrack still empty? Click its R button so it's red, and record again from " + start() + ".";
                return g;
            }
            if (!s.keptComplete) {
                g.head = "Wait a moment"; g.tone = Tone::Warn;
                g.sub = "The last pieces of the vocal are still arriving.";
                return g;
            }
            g.head = "Record it in Logic"; g.tone = Tone::Rec;
            g.sub = "1. On your vocal track, click R so it's red.\n2. Move the playhead to " + start() + ".\n3. Press Record (the R key). The vocal ends at " + at(s.keptTo) + ".";
            return g;
        }

        if (s.pass != sameroom::Pass::Stopped) {
            const bool take = s.pass == sameroom::Pass::Take;
            if (take && s.pastLoadedTrack) {
                g.head = "The singer has no song here yet"; g.tone = Tone::Warn;
                g.sub = "This part of the song is new to their computer. Press Stop, then play the part again from the start.";
            } else if (s.heardFrom < 0) {
                g.head = "Waiting for the first line";
                g.sub = "The song is playing for your singer. Don't record yet.";
            } else if (s.heardEnd - s.heardTo > (int64_t) (4 * rate)) {
                g.head = "Quiet since " + at(s.heardTo); g.tone = Tone::Good;
                g.sub = "If the part is finished, press Stop. If more lines are coming, let it play. Everything sung is saved.";
            } else {
                g.head = "Saving the vocal from " + at(s.heardFrom); g.tone = Tone::Good;
                g.sub = (take ? String("It's in time right now, so recording it live works too. ")
                              : "You hear it " + String(s.delayMs / 1000.0, 1) + " s late, but it's saved in time. ")
                      + "Press Stop about 3 seconds after the last line.";
            }
            return g;
        }

        if (s.keptSeconds > 0 && !alreadyUsed) {
            if (s.keptFrom < 0) {
                g.head = "No singing was heard"; g.tone = Tone::Warn;
                g.sub = "Ask your singer to check their microphone and input monitoring (I). Then press Play and let them try again.";
                return g;
            }
            g.step = 2;
            g.head = "Vocal saved: " + at(s.keptFrom) + " to " + at(s.keptTo); g.tone = Tone::Good;
            g.pressButton = true;
            if (s.keptCut) {
                g.tone = Tone::Warn;
                g.sub = "The song stopped while they were still singing, so the end is missing. Press Play and let them sing it again, or press the button to use what's there.";
            } else g.sub = "Happy with it? Press Play back last vocal.\nWant another try? Press Play in Logic and let them sing again.";
            return g;
        }
        g.head = "Let your singer sing it first";
        g.sub = "In Logic, move the playhead about 4 bars before the part you want. Press Play (the space bar), not Record. Your singer sings along.";
        return g;
    }
};
