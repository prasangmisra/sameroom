#pragma once
#include "Relay.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace look {
const juce::Colour back(0xff20252b), panel(0xff2b3239), field(0xff171b20), line(0xff56616b), button(0xff3b444d),
                   text(0xffeef0ee), dim(0xffa3adb3), good(0xff7fc8a0), warn(0xffe8b55c), rec(0xffe5675c),
                   song(0xff79aee0), voice(0xffe9a27c);
}

// The two computers, with the song going one way and the voice the other. Dots
// move only while there is really sound, so a silent microphone shows at once.
class SessionPicture : public juce::Component {
public:
    void update(bool producer, bool chosen, bool linked, float song, float voice, int roundTripMs) {
        producer_ = producer; chosen_ = chosen; linked_ = linked; song_ = song; voice_ = voice; ms_ = roundTripMs;
        phase_ = std::fmod(phase_ + 0.035f, 1.0f);
        repaint();
    }
    void paint(juce::Graphics& g) override {
        using namespace juce;
        const int w = 132;
        auto r = getLocalBounds();
        node(g, r.removeFromLeft(w), !chosen_ ? "Producer" : producer_ ? "You" : "Your producer", "Logic session");
        node(g, r.removeFromRight(w), !chosen_ ? "Singer" : producer_ ? "Your singer" : "You", "Microphone, headphones");
        r.reduce(10, 0);
        stream(g, r.removeFromTop(r.getHeight() / 2), "Song", look::song, true, song_);
        stream(g, r, "Voice", look::voice, false, voice_);
        if (linked_ && ms_ > 0) {
            g.setColour(look::dim);
            g.setFont(FontOptions(12.0f));
            g.drawText(String(ms_) + " ms round trip", getLocalBounds().withSizeKeepingCentre(180, 16), Justification::centred);
        }
    }

private:
    static bool audible(float v) { return v > 0.001f; }   // -60 dB
    void node(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& who, const juce::String& what) const {
        using namespace juce;
        g.setColour(look::panel);
        g.fillRoundedRectangle(r.toFloat(), 6.0f);
        if (linked_) { g.setColour(look::good); g.drawRoundedRectangle(r.toFloat().reduced(0.75f), 6.0f, 1.5f); }
        r = r.withSizeKeepingCentre(r.getWidth() - 12, 40);
        g.setColour(look::text);
        g.setFont(FontOptions(15.0f, Font::bold));
        g.drawText(who, r.removeFromTop(21), Justification::centred);
        g.setColour(look::dim);
        g.setFont(FontOptions(11.5f));
        g.drawText(what, r, Justification::centred);
    }
    void stream(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& name, juce::Colour c, bool right, float level) const {
        using namespace juce;
        const bool flowing = linked_ && audible(level);
        const float y = (float) (right ? r.getY() + 28 : r.getBottom() - 28), x0 = (float) r.getX(), x1 = (float) r.getRight();
        g.setColour(audible(level) ? c : look::dim);
        g.setFont(FontOptions(13.0f));
        String label = name;
        if (chosen_ && !audible(level)) label << ": silent";
        else if (chosen_ && !linked_) label << ": heard here, not sent yet";
        g.drawText(label, Rectangle<float>(x0, right ? y - 22 : y + 6, x1 - x0, 16), Justification::centred);

        const Line<float> path(right ? Point<float>(x0, y) : Point<float>(x1, y), right ? Point<float>(x1, y) : Point<float>(x0, y));
        g.setColour(linked_ ? c.withAlpha(flowing ? 0.55f : 0.3f) : look::line);
        if (linked_) g.drawArrow(path, 2.0f, 9.0f, 9.0f);
        else { const float dashes[] = {4.0f, 5.0f}; g.drawDashedLine(path, dashes, 2, 1.5f); }
        if (flowing) {
            g.setColour(c);
            const float size = 4.0f + 5.0f * jlimit(0.0f, 1.0f, std::sqrt(level));
            for (int i = 0; i < 4; ++i) {
                const auto p = path.getPointAlongLineProportionally(std::fmod(phase_ + (float) i / 4.0f, 1.0f) * 0.94f);
                g.fillEllipse(Rectangle<float>(size, size).withCentre(p));
            }
        }
    }
    bool producer_ = true, chosen_ = false, linked_ = false;
    float song_ = 0, voice_ = 0, phase_ = 0;
    int ms_ = 0;
};

// Where the relay's two keys are entered.
class RelayPage : public juce::Component {
public:
    explicit RelayPage(Relay& r) : relay_(r) {
        for (auto* b : {&done_, &save_, &remove_}) {
            addAndMakeVisible(b);
            b->setColour(juce::TextButton::buttonColourId, look::button);
            b->setColour(juce::TextButton::textColourOffId, look::text);
        }
        for (auto* t : {&id_, &token_}) {
            addAndMakeVisible(t);
            t->setFont(juce::FontOptions(15.0f));
            t->setIndents(10, 0);
            t->setJustification(juce::Justification::centredLeft);
            t->setColour(juce::TextEditor::backgroundColourId, look::field);
            t->setColour(juce::TextEditor::outlineColourId, look::line);
            t->setColour(juce::TextEditor::focusedOutlineColourId, look::good);
            t->onTextChange = [this] { update(); };
        }
        token_.setPasswordCharacter((juce::juce_wchar) 0x2022);
        done_.onClick = [this] { token_.clear(); setVisible(false); };
        save_.onClick = [this] { relay_.save(id_.getText(), token_.getText()); token_.clear(); update(); };
        remove_.onClick = [this] { relay_.save({}, {}); id_.clear(); token_.clear(); update(); };
    }
    void show() { id_.setText(relay_.id(), false); setVisible(true); toFront(false); update(); }
    void update() {
        token_.setTextToShowWhenEmpty(relay_.configured() ? "Saved. Paste a new one to replace it" : "Paste the API token", look::dim);
        id_.setTextToShowWhenEmpty("Paste the TURN key ID", look::dim);
        save_.setEnabled(id_.getText().trim().isNotEmpty() && token_.getText().trim().isNotEmpty());
        remove_.setVisible(relay_.configured());
        repaint();
    }
    void resized() override {
        done_.setBounds(getWidth() - 110, 18, 90, 28);
        id_.setBounds(20, 268, 480, 32);
        token_.setBounds(20, 330, 480, 32);
        save_.setBounds(20, 376, 150, 32);
        remove_.setBounds(180, 376, 150, 32);
    }
    void paint(juce::Graphics& g) override {
        using namespace juce;
        g.fillAll(look::back);
        g.setColour(look::text);
        g.setFont(FontOptions(22.0f, Font::bold));
        g.drawText("Relay", 20, 16, 300, 32, Justification::centredLeft);
        AttributedString s;
        s.setLineSpacing(3.0f);
        s.append("Some networks, such as phone hotspots and VPNs, refuse direct connections. A relay passes the sound along when that "
                 "happens. It can't listen, because the sound is encrypted between your two computers.\n\n"
                 "Only one of you needs this. In the Cloudflare dashboard, open Realtime, then TURN Server, create a key, and paste its "
                 "two parts here. They stay on this computer.", FontOptions(14.0f), look::dim);
        s.draw(g, {20, 64, 480, 170});
        g.setColour(look::text);
        g.setFont(FontOptions(14.0f));
        g.drawText("TURN key ID", 20, 244, 300, 20, Justification::left);
        g.drawText("API token", 20, 306, 300, 20, Justification::left);
        const auto st = relay_.state();
        const bool bad = st == Relay::State::Failed;
        g.setColour(bad ? look::rec : st == Relay::State::Ready ? look::good : look::dim);
        g.drawFittedText(!relay_.configured() ? "No relay set up." : st == Relay::State::Checking ? "Checking with Cloudflare..."
                         : bad ? "Cloudflare didn't accept these keys, or couldn't be reached. Check them and save again."
                         : st == Relay::State::Ready ? "Working. It's used only when a direct connection fails."
                                                     : "Saved. It's checked when you next connect.",
                         20, 422, 480, 40, Justification::topLeft, 2, 1.0f);
    }

private:
    Relay& relay_;
    juce::TextEditor id_, token_;
    juce::TextButton done_{"Done"}, save_{"Save and check"}, remove_{"Remove"};
};

// What to put where in Logic, and why it works.
class HowItWorks : public juce::Component {
public:
    HowItWorks() {
        addAndMakeVisible(done_);
        done_.setColour(juce::TextButton::buttonColourId, look::button);
        done_.setColour(juce::TextButton::textColourOffId, look::text);
        done_.onClick = [this] { setVisible(false); };
        for (auto* b : {&producerTab_, &singerTab_}) {
            addAndMakeVisible(b);
            b->setColour(juce::TextButton::buttonColourId, look::back);
            b->setColour(juce::TextButton::buttonOnColourId, look::button);
            b->setColour(juce::TextButton::textColourOffId, look::dim);
            b->setColour(juce::TextButton::textColourOnId, look::text);
        }
        producerTab_.onClick = [this] { show(true); };
        singerTab_.onClick = [this] { show(false); };
    }
    void show(bool producer) {
        producer_ = producer;
        producerTab_.setToggleState(producer, juce::dontSendNotification);
        singerTab_.setToggleState(!producer, juce::dontSendNotification);
        setVisible(true);
        toFront(false);
        repaint();
    }
    void resized() override {
        done_.setBounds(getWidth() - 110, 18, 90, 28);
        producerTab_.setBounds(20, 62, 240, 30);
        singerTab_.setBounds(260, 62, 240, 30);
    }
    void paint(juce::Graphics& g) override {
        using namespace juce;
        g.fillAll(look::back);
        g.setColour(look::text);
        g.setFont(FontOptions(22.0f, Font::bold));
        g.drawText("How it works", 20, 16, 300, 32, Justification::centredLeft);

        const StringArray chain = producer_
            ? StringArray{"Backing tracks", "Bus 20 aux\nSameRoom here", "Vocal track\ninput Bus 21"}
            : StringArray{"Microphone", "Audio track\nSameRoom here", "Headphones"};
        const StringArray links = producer_ ? StringArray{"send", "output"} : StringArray{"input", "output"};
        for (int i = 0; i < 3; ++i) {
            const Rectangle<int> box(20 + i * 180, 108, 120, 52);
            g.setColour(look::panel);
            g.fillRoundedRectangle(box.toFloat(), 6.0f);
            if (i == 1) { g.setColour(look::good); g.drawRoundedRectangle(box.toFloat(), 6.0f, 1.5f); }
            g.setColour(look::text);
            g.setFont(FontOptions(13.5f));
            g.drawFittedText(chain[i], box.reduced(4), Justification::centred, 2);
            if (i < 2) {
                g.setColour(look::dim);
                g.drawArrow({(float) box.getRight() + 6, 138.0f, (float) box.getRight() + 54, 138.0f}, 1.5f, 8.0f, 8.0f);
                g.setFont(FontOptions(12.0f));
                g.drawText(links[i], box.getRight(), 116, 60, 16, Justification::centred);
            }
        }

        const StringArray steps = producer_ ? StringArray{
            "Put the backing tracks in a Track Stack and add a send to Bus 20 at 0 dB. Leave the vocal track out, or your singer hears themselves twice.",
            "Logic makes an aux for Bus 20. Insert SameRoom on it and set its output to Bus 21.",
            "Make an audio track with input Bus 21 and arm it. The vocal records here.",
            "Talk and rehearse freely, nothing is saved. To keep a vocal, mute your talk mic, press Record singer and play the song.",
            "Stop the song about 3 seconds after the last line. The recording appears as a waveform.",
            "Drag it onto the vocal track at the bar it names, or press Play it onto the track and record it there. It lands in time."}
          : StringArray{
            "Make an audio track with your microphone as its input and insert SameRoom on it.",
            "Turn on input monitoring (I) to hear yourself and be heard. You never press play or record, your producer does.",
            "Wear headphones, not speakers. If your interface also plays your voice (direct monitoring), set My voice in headphones to 0.",
            "Press Measure my interface delay, then hold the headphones to the microphone. Do this once per setup.",
            "Sing with what you hear."};
        AttributedString s;
        s.setWordWrap(AttributedString::byWord);
        s.setLineSpacing(2.0f);
        for (int i = 0; i < steps.size(); ++i) {
            s.append(String(i + 1) + ".  ", FontOptions(14.0f, Font::bold), look::good);
            s.append(steps[i] + "\n", FontOptions(14.0f), look::text);
            s.append("\n", FontOptions(5.0f), look::text);
        }
        s.append("\nWhy it lands in time\n", FontOptions(14.0f, Font::bold), look::text);
        s.append("Live, the producer hears the singer a little late, because the sound crosses the internet twice. But every moment of a "
                 "recording carries the song position the singer heard, so it goes back to exactly that spot. The voice is sent at "
                 "full quality, and both computers keep a file of every recording.", FontOptions(14.0f), look::dim);
        s.draw(g, Rectangle<float>(20, 178, 480, (float) getHeight() - 186));
    }

private:
    bool producer_ = true;
    juce::TextButton done_{"Done"}, producerTab_{"Producer"}, singerTab_{"Singer"};
};
