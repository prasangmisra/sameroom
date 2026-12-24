#pragma once
#include <Engine.h>
#include <juce_core/juce_core.h>
#include <functional>

// What the producer should do right now, in three steps: record the singer, check
// the recording, put it on the track. It names the bars, and says when to stop.
struct Guide {
    enum class Tone { Plain, Good, Warn, Rec };
    int step = 1;
    juce::String head, sub;
    Tone tone = Tone::Plain;
    float progress = -1;       // how much of the vocal has been played onto the track
    bool pressRecord = false, pressPlace = false;   // what to press next

    struct Transport {
        bool playing = false;
        int64_t pos = 0;                       // where the song is, or was when it stopped
        int64_t from = notPlayed;              // where this playback began
        static constexpr int64_t notPlayed = INT64_MAX;
    };

    static bool playedAll(const sameroom::Stats& s, const Transport& t) {
        return s.replaying && s.keptFrom >= 0 && t.from <= s.keptFrom && t.pos >= s.keptTo;
    }
    static juce::String clock(double seconds) {
        const int sec = (int) std::ceil(juce::jmax(0.0, seconds) - 1.0e-6);
        return juce::String(sec / 60) + ":" + juce::String(sec % 60).paddedLeft('0', 2);
    }

    // `bar` gives the bar number at a song position, or 0 when it isn't known. `placed` is
    // whether the selected recording has been put on the track already.
    static Guide forProducer(const sameroom::Stats& s, const Transport& t, bool placed, const std::function<int(int64_t)>& bar) {
        using juce::String;
        const double rate = juce::jmax(1, s.rate);
        auto length = [&](int64_t samples) { return clock((double) samples / rate); };
        auto at = [&](int64_t p) { const int b = bar(p); return b > 0 ? "bar " + String(b) : length(p); };
        auto start = [&] {   // two bars before the vocal, so nothing at the front is clipped
            const int b = bar(s.keptFrom);
            return b > 0 ? "bar " + String(juce::jmax(1, b - 2)) : length(s.keptFrom - (int64_t) (4 * rate));
        };
        const String take = "Take " + String(s.keptNumber);

        Guide g;
        if (s.recording) {
            const String so = "Recording " + clock(std::floor(s.recordedSeconds));
            g.tone = Tone::Rec;
            if (s.heardFrom < 0) {
                g.head = so;
                g.sub = "Waiting for the first line. It's being saved on both computers.";
            } else if (s.heardEnd - s.heardTo > (int64_t) (4 * rate)) {
                g.head = so + ", quiet since " + at(s.heardTo);
                g.sub = "Is the part finished? Press Stop in Logic. If more lines are coming, let it play.";
            } else {
                g.head = so;
                g.sub = "Singing since " + at(s.heardFrom) + ". You hear it " + String(s.delayMs / 1000.0, 1)
                      + " s late, but it's saved in time. Press Stop in Logic about 3 seconds after the last line.";
            }
            return g;
        }
        if (s.armed) {
            g.head = "Ready to record"; g.tone = Tone::Rec;
            g.sub = "Mute your talk mic, so it doesn't get into the song.\nIn Logic, move the playhead about 4 bars before the part.\nPress Play (the space bar). Recording starts with the song.";
            return g;
        }

        if (s.replaying) {
            g.step = 3;
            if (s.keptFrom < 0) {
                g.head = take + " is silent"; g.tone = Tone::Warn;
                g.sub = "There is nothing to put on the track. Press Back to live singer.";
                g.pressPlace = true;
                return g;
            }
            if (t.playing) {
                g.progress = (float) juce::jlimit(0.0, 1.0, (double) (t.pos - s.keptFrom) / (double) juce::jmax<int64_t>(1, s.keptTo - s.keptFrom));
                if (t.pos >= s.keptTo && t.from <= s.keptFrom) {
                    g.head = "Press Stop now"; g.tone = Tone::Good;
                    g.sub = "The whole vocal has played. There is nothing more to record.";
                } else if (t.from > s.keptFrom) {
                    g.head = "Started too late"; g.tone = Tone::Warn;
                    g.sub = "The vocal begins at " + at(s.keptFrom) + ". Press Stop, move the playhead to " + start() + " and record again.";
                } else if (t.pos < s.keptFrom) {
                    g.head = "The vocal starts in " + length(s.keptFrom - t.pos); g.tone = Tone::Rec;
                    g.sub = "Logic's own Record button should be red now. If it isn't, press Stop and start with Record.";
                } else {
                    g.head = "Keep recording: " + length(s.keptTo - t.pos) + " left"; g.tone = Tone::Rec;
                    g.sub = "Let it run until " + at(s.keptTo) + ". This will say Press Stop now when the vocal is over.";
                }
                return g;
            }
            if (playedAll(s, t)) {
                g.head = "Done"; g.tone = Tone::Good; g.progress = 1; g.pressPlace = true;
                g.sub = "Is the vocal on your track? Then press Back to live singer.\nTrack still empty? Click its R button so it's red, and record again from " + start() + ".";
                return g;
            }
            g.head = "Record " + take.toLowerCase() + " in Logic"; g.tone = Tone::Rec;
            g.sub = "1. On your vocal track, click R so it's red.\n2. Move the playhead to " + start() + ".\n3. Press Logic's Record (the R key). The vocal ends at " + at(s.keptTo) + ".";
            return g;
        }

        if (t.playing) {
            g.head = "Live, not recording"; g.pressRecord = true;
            g.sub = "You and your singer hear each other, and nothing is saved. Press Record singer to start saving from here.";
            return g;
        }
        if (s.keptId != 0 && !placed) {
            g.step = 2;
            if (!s.keptComplete) {
                g.head = take + " is arriving"; g.tone = Tone::Warn;
                g.sub = "Wait a moment for the last pieces.";
                return g;
            }
            if (s.keptFrom < 0) {
                g.head = take + " is silent"; g.tone = Tone::Warn; g.pressRecord = true;
                g.sub = "No singing was heard. Ask your singer to check their microphone and input monitoring (I), then press Record singer and try again.";
                return g;
            }
            g.head = take + ": " + at(s.keptFrom) + " to " + at(s.keptTo); g.tone = Tone::Good; g.pressPlace = true;
            if (s.keptCut) { g.tone = Tone::Warn; g.sub = "It ended while they were still singing, so the last notes may be missing.\n"; }
            g.sub << "Good? Drag the picture below onto your vocal track, or press Play it onto the track. Not good? Press Record singer again.";
            return g;
        }
        g.head = "Nothing is being recorded"; g.pressRecord = true;
        g.sub = "Talk with your singer and rehearse, nothing is saved. When you want to keep what they sing, press Record singer.";
        return g;
    }
};
