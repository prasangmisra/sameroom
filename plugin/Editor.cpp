#include "Processor.h"
#include "Visuals.h"

using namespace juce;
using State = sameroom::PeerLink::State;
using sameroom::Pass;

namespace {
const Colour kBack = look::back, kPanel = look::panel, kText = look::text, kDim = look::dim,
             kGood = look::good, kWarn = look::warn, kRec = look::rec;

class ClearButton : public Button {
public:
    ClearButton() : Button("Clear the connection") {}
    void paintButton(Graphics& g, bool over, bool) override {
        g.setColour(over && isEnabled() ? kRec : kDim.withAlpha(isEnabled() ? 1.0f : 0.35f));
        const auto r = getLocalBounds().toFloat().withSizeKeepingCentre(11, 11);
        g.drawLine({r.getTopLeft(), r.getBottomRight()}, 2.0f);
        g.drawLine({r.getBottomLeft(), r.getTopRight()}, 2.0f);
    }
};

class Editor : public AudioProcessorEditor, private Timer {
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), p_(p), relayPage_(p.relay()) {
        for (auto* b : {&producer_, &singer_, &buttonA_, &buttonB_, &measure_, &takes_, &back_, &help_, &relay_}) {
            addAndMakeVisible(b);
            b->setColour(TextButton::buttonColourId, Colour(0xff3b444d));
            b->setColour(TextButton::textColourOffId, kText);
        }
        for (auto* t : {&boxA_, &boxB_}) {
            addChildComponent(t);
            t->setFont(FontOptions(15.0f));
            t->setIndents(10, 0);
            t->setJustification(Justification::centredLeft);
            t->setSelectAllWhenFocused(true);
            t->setColour(TextEditor::backgroundColourId, Colour(0xff171b20));
            t->setColour(TextEditor::outlineColourId, Colour(0xff56616b));
            t->setColour(TextEditor::focusedOutlineColourId, kGood);
        }
        addAndMakeVisible(picture_);
        help_.onClick = [this] { page_.show(p_.choice() != Processor::Choice::Singer); };
        addChildComponent(clear_);
        clear_.setTooltip("Clear the connection");
        for (auto* l : {&note_, &title_, &trimLabel_, &voiceLabel_}) addAndMakeVisible(l);
        title_.setText("SameRoom", dontSendNotification);
        title_.setFont(FontOptions(22.0f, Font::bold));
        note_.setColour(Label::textColourId, kDim);
        note_.setFont(FontOptions(14.0f));
        note_.setJustificationType(Justification::topLeft);
        note_.setMinimumHorizontalScale(1.0f);
        for (auto* l : {&trimLabel_, &voiceLabel_}) { l->setFont(FontOptions(14.0f)); l->setColour(Label::textColourId, kDim); }
        trimLabel_.setText("Move vocal earlier (samples)", dontSendNotification);
        voiceLabel_.setText("My voice in headphones", dontSendNotification);

        producer_.onClick = [this] { p_.choose(Processor::Choice::Producer); refresh(); };
        singer_.onClick = [this] { p_.choose(Processor::Choice::Singer); refresh(); };
        back_.onClick = [this] { message_ = {}; p_.choose(Processor::Choice::None); refresh(); };
        buttonA_.onClick = [this] {
            if (p_.choice() == Processor::Choice::Singer) acceptInvite();
            else if (mode_ == Mode::Swapping) copy("Invite copied. Send it to your singer.");
            else { message_ = {}; whenRelayReady([this] { p_.link().createInvite(); }); }
        };
        buttonB_.onClick = [this] {
            if (p_.choice() == Processor::Choice::Singer) copy("Reply copied. Send it back to your producer.");
            else acceptReply();
        };
        boxA_.onReturnKey = [this] { if (!boxA_.isReadOnly()) acceptInvite(); };
        boxB_.onReturnKey = [this] { if (!boxB_.isReadOnly()) acceptReply(); };
        clear_.onClick = [this] { message_ = {}; p_.link().disconnect(); refresh(); };
        measure_.onClick = [this] { measured_ = false; measuring_ = p_.calibrate(); refresh(); };
        takes_.onClick = [] { Processor::takeFolder().createDirectory(); Processor::takeFolder().revealToUser(); };

        for (auto* s : {&trim_, &voice_}) {
            addAndMakeVisible(s);
            s->setSliderStyle(Slider::LinearHorizontal);
            s->setTextBoxStyle(Slider::TextBoxRight, false, 60, 22);
            s->setColour(Slider::thumbColourId, kGood);
            s->setColour(Slider::trackColourId, Colour(0xff56616b));
        }
        trim_.setRange(-4096, 4096, 1);
        trim_.setValue(p_.trim(), dontSendNotification);
        trim_.onValueChange = [this] { p_.setTrim((int) trim_.getValue()); };
        voice_.setRange(0, 1, 0.01);
        voice_.setValue(p_.monitor(), dontSendNotification);
        voice_.onValueChange = [this] { p_.setMonitor((float) voice_.getValue()); };
        addAndMakeVisible(click_);
        click_.setButtonText("Send test click instead of vocal");
        click_.setColour(ToggleButton::textColourId, kDim);
        click_.onClick = [this] { p_.setTestClick(click_.getToggleState()); };

        relay_.onClick = [this] { relayPage_.show(); };
        addChildComponent(relayPage_);
        addChildComponent(page_);
        setSize(520, 560);
        refresh();
        startTimerHz(20);
    }

    void paint(Graphics& g) override {
        g.fillAll(kBack);
        const bool chosen = p_.choice() != Processor::Choice::None;
        if (!chosen) {
            g.setColour(kDim);
            g.setFont(FontOptions(14.0f));
            g.drawFittedText("The producer runs the session in Logic: play, record, punch in. The singer listens and sings, and the vocal "
                             "records onto the producer's track in time.", 20, 280, 480, 60, Justification::topLeft, 3, 1.0f);
            return;
        }
        auto panel = Rectangle<int>(20, 274, 480, 142);
        g.setColour(kPanel);
        g.fillRoundedRectangle(panel.toFloat(), 6.0f);
        panel.reduce(16, 12);

        String head, sub;
        Colour c = kText;
        describe(head, sub, c);
        g.setColour(c);
        g.setFont(FontOptions(24.0f, Font::bold));
        g.drawText(head, panel.removeFromTop(30), Justification::left);
        g.setColour(kDim);
        g.setFont(FontOptions(14.0f));
        g.drawFittedText(sub, panel.removeFromTop(38), Justification::topLeft, 2, 1.0f);

        const bool take = stats_.pass == Pass::Take;
        const std::pair<String, String> cells[] = {
            {"Round trip", stats_.linked ? String(roundToInt(stats_.rttMs)) + " ms" : "-"},
            {"Track loaded", String(roundToInt(stats_.loadedSeconds)) + " s"},
            p_.choice() == Processor::Choice::Producer
                ? std::pair<String, String>{"Vocal arrives early by", take && stats_.marginMs > 0 ? String(roundToInt(stats_.marginMs)) + " ms" : "-"}
                : std::pair<String, String>{"Your interface delay", stats_.loopbackMs > 0 ? String(stats_.loopbackMs, 1) + " ms" : "not measured"}};
        const int w = panel.getWidth() / 3;
        for (auto& cell : cells) {
            auto box = panel.removeFromLeft(w);
            g.setColour(kDim);
            g.setFont(FontOptions(13.0f));
            g.drawText(cell.first, box.removeFromTop(20), Justification::left);
            g.setColour(kText);
            g.setFont(FontOptions(17.0f));
            g.drawText(cell.second, box.removeFromTop(24), Justification::left);
        }
    }

    void resized() override {
        title_.setBounds(16, 16, 200, 32);
        producer_.setBounds(20, 96, 235, 56);
        singer_.setBounds(265, 96, 235, 56);
        help_.setBounds(385, 18, 115, 28);
        picture_.setBounds(20, 172, 480, 90);
        page_.setBounds(getLocalBounds());
        note_.setBounds(16, 48, 488, 40);
        auto row = [](int y, TextEditor& box, TextButton& button, Component* clear) {
            auto r = Rectangle<int>(20, y, 480, 32);
            if (clear && clear->isVisible()) { clear->setBounds(r.removeFromRight(32)); r.removeFromRight(4); }
            if (button.isVisible()) { button.setBounds(r.removeFromRight(112)); r.removeFromRight(8); }
            box.setBounds(r);
        };
        row(92, boxA_, buttonA_, &clear_);
        row(130, boxB_, buttonB_, nullptr);
        trimLabel_.setBounds(16, 428, 200, 28);  trim_.setBounds(216, 428, 284, 28);
        voiceLabel_.setBounds(16, 428, 200, 28); voice_.setBounds(216, 428, 284, 28);
        click_.setBounds(16, 464, 300, 28);
        measure_.setBounds(20, 464, 235, 34);
        relayPage_.setBounds(getLocalBounds());
        takes_.setBounds(20, 512, 153, 34);
        relay_.setBounds(183, 512, 154, 34);
        back_.setBounds(347, 512, 153, 34);
    }

private:
    void describe(String& head, String& sub, Colour& c) const {
        const bool prod = p_.choice() == Processor::Choice::Producer;
        if (stats_.rateMismatch) {
            head = "Sample rates differ"; c = kRec;
            sub = "Both Logic projects must use the same sample rate. Change one of them.";
        } else if (!running_) {
            head = "No audio reaching SameRoom"; c = kWarn;
            sub = prod ? "Check that the blue power button above is on and that a send feeds this aux, then press play once."
                       : "Check that the blue power button above is on, and that input monitoring (I) is on for this track.";
        } else if (stats_.calibrating) {
            head = "Measuring"; c = kWarn;
            sub = "Hold one headphone cup against the microphone until this finishes.";
        } else if (measured_) {
            head = "Measured: " + String(stats_.loopbackMs, 1) + " ms"; c = kGood;
            sub = "Your vocal will be corrected by this much. Measure again if you change interface or buffer size.";
        } else if (stats_.calibrationFailed && stats_.microphoneSilent) {
            head = "Microphone is silent"; c = kWarn;
            sub = "Check this track's input, and that Logic is allowed to use the microphone in System Settings > Privacy & Security.";
        } else if (stats_.calibrationFailed) {
            head = "Couldn't hear the test sound"; c = kWarn;
            sub = "Turn the headphones up, hold them against the microphone and measure again.";
        } else if (!stats_.linked) {
            head = "Waiting to connect"; c = kDim;
            const auto link = p_.link().state();
            if (link == State::Connected && stats_.versionMismatch) { head = "Different versions"; c = kRec; sub = "You both need the same SameRoom. Install the newest one on both computers and restart Logic."; }
            else if (link == State::Connected) { head = "Reconnecting"; c = kWarn; sub = "Nothing is arriving from the other side. If their computer slept or lost Wi-Fi, this recovers by itself."; }
            else if (mode_ == Mode::Swapping && codeShown_ && !p_.link().foundPublicAddress()) {
                head = "This network is blocking us"; c = kWarn;
                sub = "SameRoom can't find this computer's public address. Turn off any VPN or firewall, press x and swap new codes.";
            } else if (mode_ == Mode::Swapping && prod && replied_ && Time::getMillisecondCounter() - repliedAt_ > 15000) {
                head = "Not getting through"; c = kWarn;
                sub = "Press x on both computers and swap new codes. If that fails, one of you can set up the Relay below.";
            }
            else if (mode_ == Mode::Swapping && !prod) sub = "Send your reply back. If your producer used it and nothing happens, both press x and swap new codes.";
            else if (mode_ == Mode::Swapping) sub = replied_ ? "Trying to reach your singer." : "Send the invite, then paste the reply you get back.";
            else sub = "Use the box above to start.";
        } else if (stats_.pass == Pass::Take) {
            head = "Take"; c = kRec;
            if (stats_.pastLoadedTrack) { c = kWarn; sub = "Playback passed the part of the track the singer has. Play this section once, then record it."; }
            else if (prod && stats_.lateSamples > 0) { c = kWarn; sub = "Some audio came too late for Logic. The complete take will be in the takes folder shortly."; }
            else sub = prod ? "The vocal is landing in time. Record and punch as usual." : "Sing with what you hear.";
        } else if (stats_.pass == Pass::Learning) {
            head = "Loading this section"; c = kWarn;
            sub = prod ? "Don't record yet, the vocal is late on this pass. Play it again to record." : "Have a listen. Recording starts on the next pass.";
        } else {
            head = "Stopped";
            sub = prod ? "Start playback at least " + String(jlimit(1, 4, (int) std::ceil(0.3 + stats_.rttMs * 0.004 + 0.2))) + " s before the singer's first line."
                       : "Your producer can hear you. Wait for them to start the song.";
        }
    }

    // A relay password takes a moment to fetch. Connecting still works without one.
    void whenRelayReady(std::function<void()> next) {
        if (next_) return;
        p_.relay().refresh();
        next_ = std::move(next);
        refresh();
    }
    void continueWhenReady() {
        if (!next_ || p_.relay().state() == Relay::State::Checking) return;
        p_.relay().applyTo(p_.link().servers);
        const auto go = std::exchange(next_, nullptr);
        go();
        if (p_.relay().state() == Relay::State::Failed && message_.isEmpty()) message_ = "The relay isn't answering, so this will only try a direct connection.";
    }

    void acceptInvite() {
        message_ = {};
        whenRelayReady([this] { useInvite(); });
    }
    void useInvite() {
        using Accepted = sameroom::PeerLink::Accepted;
        const auto r = p_.link().acceptInvite(boxA_.getText().toStdString());
        if (r == Accepted::NotACode) message_ = "That isn't a complete invite. It starts with SR-INVITE.";
        if (r == Accepted::UsedBefore) message_ = "That invite was already used. Ask your producer to press x and create a new one.";
    }
    void acceptReply() {
        message_ = {};
        if (p_.link().acceptReply(boxB_.getText().toStdString())) { replied_ = true; repliedAt_ = Time::getMillisecondCounter(); }
        else message_ = "That isn't the reply to this invite. It starts with SR-REPLY.";
        refresh();
    }
    void copy(const String& done) {
        SystemClipboard::copyTextToClipboard(p_.link().code());
        message_ = done;
        refresh();
    }

    void timerCallback() override { refresh(); }

    // Fills in the connection rows whenever the link moves to another stage.
    void showConnection(bool prod) {
        const auto link = p_.link().state();
        const auto mode = p_.choice() == Processor::Choice::None ? Mode::Hidden
            : link == State::Connected ? Mode::Connected
            : link == State::Preparing || link == State::WaitingForPeer ? Mode::Swapping : Mode::Idle;
        if (mode != mode_ || prod != wasProducer_) {
            const auto before = mode_;
            mode_ = mode;
            wasProducer_ = prod;
            replied_ = false;
            codeShown_ = false;
            if (mode == Mode::Connected) message_ = {};
            if (mode == Mode::Idle && before == Mode::Connected && link == State::EndedByPeer) message_ = "The other side ended the connection.";
            if (link == State::Failed) message_ = before == Mode::Connected
                ? "The connection was lost. Swap new codes to reconnect."
                : "Your networks refused a direct connection. Setting up the Relay on one computer fixes this.";

            const bool singerSwapping = mode == Mode::Swapping && !prod;
            if (!singerSwapping) boxA_.setText(mode == Mode::Connected ? "Connected" : "", false);
            boxB_.setText({}, false);
            const auto colour = mode == Mode::Connected ? kGood : mode == Mode::Swapping ? kDim : kText;
            boxA_.applyColourToAllText(colour, true);
            boxB_.applyColourToAllText(prod ? kText : kDim, true);
            boxA_.setTextToShowWhenEmpty(prod ? "Your invite will appear here" : "Paste the invite here", kDim);
            boxB_.setTextToShowWhenEmpty(prod ? "Paste the reply here" : "Making your reply...", kDim);
            boxA_.setCaretPosition(0);
        }
        if (mode == Mode::Swapping && !codeShown_ && !p_.link().code().empty()) {
            codeShown_ = true;
            auto& box = prod ? boxA_ : boxB_;
            box.setText(p_.link().code(), false);
            box.setCaretPosition(0);
        }

        if (mode == Mode::Connected) {
            const String text = p_.link().relayed() ? "Connected through the relay" : "Connected";
            if (boxA_.getText() != text) { boxA_.setText(text, false); boxA_.applyColourToAllText(kGood, true); }
        }

        const bool swapping = mode == Mode::Swapping, idle = mode == Mode::Idle;
        boxA_.setVisible(mode != Mode::Hidden);
        boxB_.setVisible(swapping);
        buttonA_.setVisible(idle || (swapping && prod));
        buttonB_.setVisible(swapping);
        clear_.setVisible(swapping || mode == Mode::Connected);
        clear_.setEnabled(stats_.pass == Pass::Stopped || !stats_.linked);   // one stray click must not end a take
        for (auto* box : {&boxA_, &boxB_}) {
            const bool editable = box == &boxA_ ? idle && !prod : swapping && prod && !replied_;
            box->setReadOnly(!editable);
            box->setCaretVisible(editable);
        }
        buttonA_.setButtonText(!prod ? "Connect now" : swapping ? "Copy invite" : "Create invite");
        buttonB_.setButtonText(!prod ? "Copy reply" : replied_ ? "Connecting..." : "Connect now");
        buttonA_.setEnabled(!next_ && (prod ? !swapping || codeShown_ : boxA_.getText().isNotEmpty()));
        if (next_) buttonA_.setButtonText("One moment...");
        buttonB_.setEnabled(prod ? !replied_ && codeShown_ && boxB_.getText().isNotEmpty() : codeShown_);
    }

    void refresh() {
        stats_ = p_.stats();
        stats_.linked = stats_.linked && p_.link().state() == State::Connected;
        running_ = p_.audioRunning();
        if (measuring_ && !stats_.calibrating) {
            measuring_ = false;
            measured_ = running_ && !stats_.calibrationFailed && stats_.loopbackMs > 0;
        }
        if (stats_.pass != Pass::Stopped) measured_ = false;
        const auto c = p_.choice();
        const bool none = c == Processor::Choice::None, prod = c == Processor::Choice::Producer, sing = c == Processor::Choice::Singer;
        continueWhenReady();
        showConnection(prod);
        if (relayPage_.isVisible()) relayPage_.update();
        picture_.update(prod, !none, stats_.linked, running_ ? p_.songLevel() : 0, running_ ? p_.voiceLevel() : 0, roundToInt(stats_.rttMs));
        producer_.setVisible(none); singer_.setVisible(none);
        trim_.setVisible(prod); trimLabel_.setVisible(prod); click_.setVisible(prod);
        voice_.setVisible(sing); voiceLabel_.setVisible(sing); measure_.setVisible(sing);
        takes_.setVisible(!none); relay_.setVisible(!none); back_.setVisible(!none);
        measure_.setButtonText(stats_.calibrating ? "Measuring..." : "Measure my interface delay");
        measure_.setEnabled(!stats_.calibrating && stats_.pass == Pass::Stopped);
        String n;
        if (none) n = "Which side of the session is this?";
        else if (message_.isNotEmpty()) n = message_;
        else if (mode_ == Mode::Connected) n = prod ? "Your singer hears what reaches this plugin. Their vocal comes out of it."
            : stats_.loopbackMs > 0 ? "Your producer runs the session. Just sing."
                                    : "Measure your interface delay once before recording, so your vocal lands exactly in time.";
        else if (mode_ == Mode::Swapping) n = prod ? "Copy the invite to your singer, then paste the reply they send back."
                                                   : "Nearly there. Copy this reply and send it to your producer.";
        else n = prod ? "Create an invite and send it to your singer in any chat app." : "Paste the invite your producer sent you.";
        note_.setText(n, dontSendNotification);
        resized();
        repaint();
    }

    Processor& p_;
    sameroom::Stats stats_;
    Label title_, note_, trimLabel_, voiceLabel_;
    TextButton producer_{"I'm the producer"}, singer_{"I'm the singer"}, buttonA_, buttonB_,
               measure_{"Measure my interface delay"}, takes_{"Takes folder"}, relay_{"Relay"}, back_{"Change role"};
    TextEditor boxA_, boxB_;
    ClearButton clear_;
    TextButton help_{"How it works"};
    SessionPicture picture_;
    HowItWorks page_;
    RelayPage relayPage_;
    std::function<void()> next_;
    TooltipWindow tips_{this};
    Slider trim_, voice_;
    ToggleButton click_;
    String message_;
    enum class Mode { Hidden, Idle, Swapping, Connected };
    Mode mode_ = Mode::Hidden;
    bool wasProducer_ = false, replied_ = false, codeShown_ = false;
    uint32 repliedAt_ = 0;
    bool running_ = false, measuring_ = false, measured_ = false;
};
} // namespace

AudioProcessorEditor* makeEditor(Processor& p) { return new Editor(p); }
