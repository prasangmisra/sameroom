#include "Processor.h"
#include "TakeView.h"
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

class RecordButton : public Button {
public:
    RecordButton() : Button("Record singer") {}
    void set(bool armed, bool recording, bool suggested) { armed_ = armed; recording_ = recording; suggested_ = suggested; repaint(); }
    void paintButton(Graphics& g, bool over, bool) override {
        const auto r = getLocalBounds().toFloat().reduced(1);
        const bool on = armed_ || recording_;
        g.setColour((on ? kRec : Colour(0xff3b444d)).brighter(over && isEnabled() ? 0.1f : 0.0f).withAlpha(isEnabled() ? 1.0f : 0.5f));
        g.fillRoundedRectangle(r, 6.0f);
        if (suggested_ && isEnabled() && !on) { g.setColour(kRec); g.drawRoundedRectangle(r, 6.0f, 2.0f); }
        const auto dot = Rectangle<float>(14, 14).withCentre({r.getX() + 20, r.getCentreY()});
        g.setColour((on ? Colours::white : kRec).withAlpha(isEnabled() ? 1.0f : 0.4f));
        if (recording_) g.fillRect(dot.reduced(1)); else g.fillEllipse(dot);
        g.setColour(on ? Colours::white : isEnabled() ? kText : kDim);
        g.setFont(FontOptions(16.0f, Font::bold));
        g.drawText(getButtonText(), r.withTrimmedLeft(36).toNearestInt(), Justification::centredLeft);
    }
private:
    bool armed_ = false, recording_ = false, suggested_ = false;
};

class Editor : public AudioProcessorEditor, private Timer {
public:
    explicit Editor(Processor& p) : AudioProcessorEditor(p), p_(p), takeView_(p), relayPage_(p.relay()) {
        for (auto* b : {&producer_, &singer_, &buttonA_, &buttonB_, &measure_, &takes_, &back_, &help_, &relay_, &replay_, &file_, &older_, &later_}) {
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
            else if (mode_ == Mode::Meeting) copy("Code copied. Send it to your singer, or just read it out.", p_.meeting().code());
            else if (mode_ == Mode::Swapping) copy("Invite copied. Send it to your singer.", p_.link().code());
            else if (hasService()) { message_ = {}; whenRelayReady([this] { p_.meeting().host(p_.link().servers); }); }
            else { message_ = {}; whenRelayReady([this] { p_.link().createInvite(); }); }
        };
        buttonB_.onClick = [this] {
            if (p_.choice() == Processor::Choice::Singer) copy("Reply copied. Send it back to your producer.", p_.link().code());
            else acceptReply();
        };
        boxA_.onReturnKey = [this] { if (!boxA_.isReadOnly()) acceptInvite(); };
        boxB_.onReturnKey = [this] { if (!boxB_.isReadOnly()) acceptReply(); };
        clear_.onClick = [this] { message_ = {}; p_.meeting().cancel(); p_.link().disconnect(); refresh(); };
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

        replay_.onClick = [this] { p_.setReplay(!stats_.replaying); refresh(); };
        addAndMakeVisible(record_);
        record_.onClick = [this] { p_.setRecord(!stats_.armed); refresh(); };
        addChildComponent(takeView_);
        takeView_.onDropped = [this] { dropped_ = stats_.keptId; refresh(); };
        file_.onClick = [this] { if (const auto e = p_.exportTake(stats_.keptId); e.file.existsAsFile()) e.file.revealToUser(); };
        file_.setTooltip("Shows the same file in Finder, to drag it from there");
        older_.onClick = [this] { step(-1); };
        later_.onClick = [this] { step(1); };
        relay_.onClick = [this] { relayPage_.show(); };
        addChildComponent(relayPage_);
        addChildComponent(page_);
        newer_ = installedVersion();
        setSize(520, 710);
        refresh();
        startTimerHz(20);
    }

    void paint(Graphics& g) override {
        g.fillAll(kBack);
        const bool waiting = newer_.isNotEmpty() && newer_ != SAMEROOM_VERSION;
        g.setColour(waiting ? kWarn : kDim);
        g.setFont(FontOptions(12.5f));
        g.drawText("Version " SAMEROOM_VERSION + (waiting ? ". Version " + newer_ + " is installed: quit and reopen Logic to use it." : String()),
                   20, 684, 480, 18, Justification::centredLeft);
        const bool chosen = p_.choice() != Processor::Choice::None;
        if (!chosen) {
            g.setColour(kDim);
            g.setFont(FontOptions(14.0f));
            g.drawFittedText("The producer runs the session in Logic: play, record, punch in. The singer listens and sings, and the vocal "
                             "records onto the producer's track in time.", 20, 280, 480, 60, Justification::topLeft, 3, 1.0f);
            return;
        }
        auto panel = Rectangle<int>(20, 274, 480, 294);
        g.setColour(kPanel);
        g.fillRoundedRectangle(panel.toFloat(), 6.0f);
        panel.reduce(16, 12);

        const bool prod = p_.choice() == Processor::Choice::Producer;
        if (prod) steps(g, panel.removeFromTop(24), guiding_ ? guide_.step : 0);
        if (prod) panel.removeFromTop(8 + 36 + 6);   // the Record button is here

        String head, sub;
        Colour c = kText;
        describe(head, sub, c);
        g.setColour(c);
        g.setFont(FontOptions(24.0f, Font::bold));
        g.drawFittedText(head, panel.removeFromTop(30), Justification::centredLeft, 1, 0.8f);
        g.setColour(guiding_ ? kText : kDim);
        g.setFont(FontOptions(14.0f));
        g.drawFittedText(sub, panel.removeFromTop(54), Justification::topLeft, 3, 1.0f);

        if (!prod) {
            g.setColour(kDim);
            g.drawFittedText("Turn on I to hear yourself, and wear headphones, not speakers. Hear yourself twice? Set My voice in headphones to 0.\n"
                             "Just sing. You never press play or record.", panel.removeFromTop(66), Justification::topLeft, 3, 1.0f);
        }
        if (prod) {
            if (takeText_.isNotEmpty()) {
                g.setColour(kDim);
                g.setFont(FontOptions(13.0f));
                g.drawText(takeText_, 36, 428, 370, 22, Justification::centredLeft);
            }
            return;
        }
        panel = panel.removeFromBottom(44);

        const std::pair<String, String> cells[] = {
            {"Round trip", stats_.linked ? String(roundToInt(stats_.rttMs)) + " ms" : "-"},
            {"Song received", String(roundToInt(stats_.loadedSeconds)) + " s"},
            {"Your interface delay", stats_.loopbackMs > 0 ? String(stats_.loopbackMs, 1) + " ms" : "not measured"}};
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
        trimLabel_.setBounds(16, 574, 200, 28);  trim_.setBounds(216, 574, 284, 28);
        voiceLabel_.setBounds(16, 574, 200, 28); voice_.setBounds(216, 574, 284, 28);
        click_.setBounds(16, 604, 300, 28);
        record_.setBounds(36, 318, 210, 36);
        older_.setBounds(420, 428, 30, 22);
        later_.setBounds(454, 428, 30, 22);
        takeView_.setBounds(36, 454, 448, 62);
        replay_.setBounds(36, 524, 210, 32);
        file_.setBounds(254, 524, 130, 32);
        measure_.setBounds(20, 603, 235, 32);
        relayPage_.setBounds(getLocalBounds());
        const int w = hasService() ? 235 : 153;
        takes_.setBounds(20, 642, w, 34);
        relay_.setBounds(183, 642, 154, 34);
        back_.setBounds(500 - w, 642, w, 34);
    }

private:
    bool hasService() const { return p_.meeting().service.isNotEmpty(); }

    // The version now on disk, which differs from this one until Logic is reopened.
    static String installedVersion() {
        const auto info = File::getSpecialLocation(File::currentExecutableFile).getParentDirectory().getSiblingFile("Info.plist");
        const auto xml = parseXML(info);
        if (xml == nullptr) return {};
        if (const auto* dict = xml->getChildByName("dict"))
            for (const auto* e : dict->getChildIterator())
                if (e->getAllSubText() == "CFBundleShortVersionString")
                    if (const auto* v = e->getNextElement()) return v->getAllSubText().trim();
        return {};
    }

    static void steps(Graphics& g, Rectangle<int> r, int now) {
        const char* const names[] = {"1  Record the singer", "2  Check it", "3  Put it on the track"};
        const int w = r.getWidth() / 3;
        for (int i = 0; i < 3; ++i) {
            const auto box = r.removeFromLeft(w).reduced(2, 0);
            const bool on = now == i + 1, past = now > i + 1;
            g.setColour(on ? kGood : Colour(0xff3b444d));
            g.fillRoundedRectangle(box.toFloat(), 4.0f);
            g.setColour(on ? kBack : past ? kGood : kDim);
            g.setFont(FontOptions(13.0f, on ? Font::bold : Font::plain));
            g.drawText(names[i], box, Justification::centred);
        }
    }

    // The three steps are shown unless something else has to be sorted out first.
    bool canGuide() const {
        return p_.choice() == Processor::Choice::Producer && !stats_.rateMismatch && running_
            && (stats_.linked || stats_.replaying);   // a loaded vocal can be recorded even if the connection drops
    }

    void describe(String& head, String& sub, Colour& c) const {
        const bool prod = p_.choice() == Processor::Choice::Producer;
        if (stats_.rateMismatch && stats_.linked) {
            auto kHz = [](int rate) { return String(rate / 1000.0) + " kHz"; };
            head = "Sample rates don't match"; c = kRec;
            sub = "This project is " + kHz(stats_.rate) + ", your " + (prod ? "singer" : "producer") + "'s is " + kHz(stats_.peerRate)
                + ". Recording can't work until both are the same: File > Project Settings > Audio.";
        } else if (!running_ && mode_ != Mode::Swapping && mode_ != Mode::Meeting) {   // while connecting, that matters more
            head = "No audio reaching SameRoom"; c = kWarn;
            sub = prod ? "Check that the blue power button above is on and that a send feeds this aux, then press play once."
                       : "Check that the blue power button above is on, and that input monitoring (I) is on for this track.";
        } else if (guiding_) {
            head = guide_.head; sub = guide_.sub;
            c = guide_.tone == Guide::Tone::Good ? kGood : guide_.tone == Guide::Tone::Warn ? kWarn : guide_.tone == Guide::Tone::Rec ? kRec : kText;
        } else if (stats_.calibrating) {
            head = "Measuring"; c = kWarn;
            sub = "Hold one headphone cup against the microphone now, until this finishes. Your own voice is muted meanwhile.";
        } else if (measured_) {
            head = "Measured: " + String(stats_.loopbackMs, 1) + " ms"; c = kGood;
            sub = "Take the headphones away from the microphone now. Your vocal will be corrected by this much. Measure again if you change interface or buffer size.";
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
            else if (mode_ == Mode::Meeting) {
                using M = ::Meeting::State;
                const auto m = p_.meeting().state();
                if (m == M::Opening) sub = "Getting a code for you.";
                else if (m == M::Waiting) sub = "Send the code to your singer. This connects by itself when they type it in.";
                else if (Time::getMillisecondCounter() - joinedAt_ < 20000) { head = "Connecting"; sub = "The two computers are finding each other."; }
                else { head = "Not getting through"; c = kWarn; sub = "A VPN or firewall may be in the way. Press x on both computers and try a new code."; }
            }
            else if (mode_ == Mode::Swapping && codeShown_ && !p_.link().foundPublicAddress()) {
                head = "This network is blocking us"; c = kWarn;
                sub = "SameRoom can't find this computer's public address. Turn off any VPN or firewall, press x and swap new codes.";
            } else if (mode_ == Mode::Swapping && prod && replied_ && Time::getMillisecondCounter() - repliedAt_ > 15000) {
                head = "Not getting through"; c = kWarn;
                sub = String("Press x on both computers and swap new codes.") + (hasService() ? "" : " If that fails, one of you can set up the Relay below.");
            }
            else if (mode_ == Mode::Swapping && !prod) sub = "Your producer still has to paste this reply and press Connect now. If they have, both press x and try new codes.";
            else if (mode_ == Mode::Swapping) sub = replied_ ? "Trying to reach your singer." : "Send the invite, then paste the reply you get back.";
            else sub = "Use the box above to start.";
        } else if (stats_.recording) {
            head = "Recording " + Guide::clock(std::floor(stats_.recordedSeconds)); c = kRec;
            sub = "Sing with what you hear. Your voice is being saved, in time, on both computers.";
        } else if (stats_.pass != Pass::Stopped) {
            head = "Live, not recording"; c = kText;
            sub = "Your producer hears you, and nothing is being saved. This turns red when they record.";
        } else {
            head = "Connected and ready"; c = kGood;
            sub = p_.monitor() <= 0 ? "Your own voice is turned off. To hear yourself, raise My voice in headphones below."
                : stats_.loopbackMs > 0 ? "Your producer can hear you. Wait for them to start the song."
                                        : "Press Measure my interface delay once, below. Without it your vocal lands slightly late.";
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

    static String explain(::Meeting::Problem problem, bool prod) {
        using P = ::Meeting::Problem;
        switch (problem) {
            case P::NoSuchCode: return prod ? "That code has expired. Create a new one."
                                            : "There's no session with that code. Check it, or ask your producer for a new one.";
            case P::WrongCode:  return prod ? "Someone typed a wrong code, so it was cancelled to be safe. Create a new one."
                                            : "That code wasn't right, and a code allows only one try. Ask your producer for a new one.";
            case P::UsedCode:   return "That code was already used. Ask your producer for a new one.";
            case P::NoAnswer:   return prod ? "Your singer's computer stopped answering. Create a new code."
                                            : "Your producer's computer isn't answering. Ask them for a new code.";
            case P::Busy:       return "Too many tries in a row. Wait a minute, then try again.";
            case P::LinkFailed: return "This computer couldn't open a connection. Check the internet and try again.";
            case P::NoService:  return "Can't reach the code service. Check the internet connection and try again.";
            case P::None:       break;
        }
        return {};
    }
    void followMeeting(bool prod) {
        auto& m = p_.meeting();
        const auto link = p_.link().state();
        if (m.state() == ::Meeting::State::Failed) {
            const auto problem = m.problem();
            m.cancel();
            p_.note("short code failed: " + explain(problem, prod));
            message_ = explain(problem, prod);
            if (prod && problem == ::Meeting::Problem::NoService) {   // the long codes need no service
                message_ = "The code service isn't answering, so here's a long invite to copy instead.";
                p_.link().createInvite();
            }
        } else if (m.state() == ::Meeting::State::Linking && (link == State::Connected || link == State::Failed || link == State::EndedByPeer)) {
            m.cancel();   // its work is done
        }
    }

    void step(int by) {
        for (size_t i = 0; i < takes().size(); ++i)
            if (list_[i].id == stats_.keptId) {
                const auto to = (int) i + by;
                if (to >= 0 && to < (int) list_.size()) p_.selectTake(list_[(size_t) to].id);
                break;
            }
        refresh();
    }
    const std::vector<sameroom::TakeInfo>& takes() { return list_ = p_.takes(); }

    // The Record button, and the selected recording with what can be done with it.
    void showTakes() {
        const bool prod = p_.choice() == Processor::Choice::Producer;
        const bool playing = p_.transport().playing;
        record_.setVisible(prod);
        record_.setEnabled(stats_.armed || (stats_.linked && !stats_.rateMismatch && running_ && !(stats_.replaying && playing)));
        record_.setButtonText(stats_.recording ? "Stop recording" : stats_.armed ? "Armed, press Play" : "Record singer");
        record_.set(stats_.armed, stats_.recording, guiding_ && guide_.pressRecord);

        takes();
        size_t at = 0;
        while (at < list_.size() && list_[at].id != stats_.keptId) ++at;
        const bool any = prod && at < list_.size();
        for (Component* c : {(Component*) &takeView_, (Component*) &replay_, (Component*) &file_}) c->setVisible(any);
        older_.setVisible(any && list_.size() > 1); later_.setVisible(any && list_.size() > 1);
        takeText_ = {};
        if (!any) return;
        const auto& t = list_[at];
        const auto where = p_.plannedExport(t);
        const int from = p_.barAt(t.from), to = p_.barAt(jmax(t.from, t.to - 1));
        takeText_ << "Take " << t.number << (from > 0 && to > 0 ? "   bars " + String(from) + " to " + String(to) : String())
                  << "   " << Guide::clock((double) (t.to - t.from) / jmax(1, stats_.rate));
        const bool usable = t.complete && t.soundFrom >= 0 && !stats_.recording;
        if (usable) takeText_ << "   Drop it at " << (where.bar > 0 ? "bar " + String(where.bar) : String("the start of the song"));
        takeView_.update(t, playing, guiding_ && guide_.step == 3 ? guide_.progress : -1.0f);
        takeView_.setTooltip(usable ? "Drag this onto your vocal track, at " + (where.bar > 0 ? "bar " + String(where.bar) : String("the start of the song")) : String());
        const bool stopped = stats_.pass == Pass::Stopped && !stats_.armed;
        older_.setEnabled(stopped && !stats_.replaying && at > 0);
        later_.setEnabled(stopped && !stats_.replaying && at + 1 < list_.size());
        file_.setEnabled(usable && !playing);
        replay_.setButtonText(stats_.replaying ? "Back to live singer" : "Play it onto the track");
        replay_.setEnabled(stats_.replaying || (usable && stopped));
        const bool press = guiding_ && guide_.pressPlace;
        replay_.setColour(TextButton::buttonColourId, press ? kGood : Colour(0xff3b444d));
        replay_.setColour(TextButton::textColourOffId, press ? kBack : kText);
    }

    void acceptInvite() {
        message_ = {};
        if (const auto code = sameroom::ShortCode::tidy(boxA_.getText().toStdString()); hasService() && !code.empty()) {
            whenRelayReady([this, code] { p_.meeting().join(code, p_.link().servers); });
            return;
        }
        whenRelayReady([this] { useInvite(); });
    }
    void useInvite() {
        using Accepted = sameroom::PeerLink::Accepted;
        const auto r = p_.link().acceptInvite(boxA_.getText().toStdString());
        if (r == Accepted::NotACode) message_ = hasService() ? "That isn't a complete code. It looks like K7QM-4XPT."
                                                               : "That isn't a complete invite. It starts with SR-INVITE.";
        if (r == Accepted::UsedBefore) message_ = "That invite was already used. Ask your producer to press x and create a new one.";
    }
    void acceptReply() {
        message_ = {};
        if (p_.link().acceptReply(boxB_.getText().toStdString())) { replied_ = true; repliedAt_ = Time::getMillisecondCounter(); }
        else message_ = "That isn't the reply to this invite. It starts with SR-REPLY.";
        refresh();
    }
    void copy(const String& done, const String& text) {
        SystemClipboard::copyTextToClipboard(text);
        message_ = done;
        refresh();
    }

    void timerCallback() override { refresh(); }

    // Fills in the connection rows whenever the link moves to another stage.
    void showConnection(bool prod) {
        followMeeting(prod);
        const auto link = p_.link().state();
        const auto mode = p_.choice() == Processor::Choice::None ? Mode::Hidden
            : p_.meeting().active() ? Mode::Meeting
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
                : hasService() ? "The two computers couldn't reach each other. Turn off any VPN and try a new code."
                               : "Your networks refused a direct connection. Setting up the Relay on one computer fixes this.";

            const bool singerBusy = !prod && (mode == Mode::Swapping || mode == Mode::Meeting);
            if (!singerBusy) boxA_.setText(mode == Mode::Connected ? "Connected" : "", false);
            boxB_.setText({}, false);
            const auto colour = mode == Mode::Connected ? kGood : mode == Mode::Swapping ? kDim : kText;
            if (mode == Mode::Meeting && !prod) boxA_.setText(p_.meeting().code(), false);
            boxA_.applyColourToAllText(colour, true);
            boxB_.applyColourToAllText(prod ? kText : kDim, true);
            boxA_.setTextToShowWhenEmpty(hasService() ? (prod ? "Your code will appear here" : "Type the code here, like K7QM-4XPT")
                                                 : prod ? "Your invite will appear here" : "Paste the invite here", kDim);
            boxB_.setTextToShowWhenEmpty(prod ? "Paste the reply here" : "Making your reply...", kDim);
            boxA_.setCaretPosition(0);
        }
        if (mode == Mode::Swapping && !codeShown_ && !p_.link().code().empty()) {
            codeShown_ = true;
            auto& box = prod ? boxA_ : boxB_;
            box.setText(p_.link().code(), false);
            box.setCaretPosition(0);
        }

        const auto meeting = p_.meeting().state();
        const bool joined = mode == Mode::Meeting && (meeting == ::Meeting::State::Joining || meeting == ::Meeting::State::Linking);
        if (joined && joinedAt_ == 0) { joinedAt_ = Time::getMillisecondCounter(); message_ = {}; }
        if (!joined) joinedAt_ = 0;
        if (mode == Mode::Meeting && prod && boxA_.isEmpty() && p_.meeting().code().isNotEmpty()) {
            boxA_.setText(p_.meeting().code(), false);
            boxA_.applyColourToAllText(kText, true);
        }
        if (mode == Mode::Connected) {
            const String text = p_.link().relayed() ? "Connected through the relay" : "Connected";
            if (boxA_.getText() != text) { boxA_.setText(text, false); boxA_.applyColourToAllText(kGood, true); }
        }

        const bool swapping = mode == Mode::Swapping, idle = mode == Mode::Idle;
        boxA_.setVisible(mode != Mode::Hidden);
        boxB_.setVisible(swapping);
        buttonA_.setVisible(idle || mode == Mode::Meeting || (swapping && prod));
        buttonB_.setVisible(swapping);
        clear_.setVisible(swapping || mode == Mode::Meeting || mode == Mode::Connected);
        clear_.setEnabled(stats_.pass == Pass::Stopped || !stats_.linked);   // one stray click must not end a take
        for (auto* box : {&boxA_, &boxB_}) {
            const bool editable = box == &boxA_ ? idle && !prod : swapping && prod && !replied_;
            box->setReadOnly(!editable);
            box->setCaretVisible(editable);
        }
        buttonA_.setButtonText(joined ? "Connecting..." : mode == Mode::Meeting ? "Copy code" : !prod ? "Connect now"
                               : swapping ? "Copy invite" : hasService() ? "Create code" : "Create invite");
        buttonB_.setButtonText(!prod ? "Copy reply" : replied_ ? "Connecting..." : "Connect now");
        buttonA_.setEnabled(mode == Mode::Meeting ? !joined && p_.meeting().code().isNotEmpty() : !next_ && (prod ? !swapping || codeShown_ : boxA_.getText().isNotEmpty()));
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
        guiding_ = canGuide();
        if (guiding_) guide_ = Guide::forProducer(stats_, p_.transport(), p_.placed(stats_), [this](int64_t pos) { return p_.barAt(pos); });
        showTakes();
        const auto c = p_.choice();
        const bool none = c == Processor::Choice::None, prod = c == Processor::Choice::Producer, sing = c == Processor::Choice::Singer;
        continueWhenReady();
        showConnection(prod);
        if (relayPage_.isVisible()) relayPage_.update();
        picture_.update(prod, !none, stats_.linked, running_ ? p_.songLevel() : 0, running_ ? p_.voiceLevel() : 0, roundToInt(stats_.rttMs));
        producer_.setVisible(none); singer_.setVisible(none);
        trim_.setVisible(prod); trimLabel_.setVisible(prod); click_.setVisible(prod);
        voice_.setVisible(sing); voiceLabel_.setVisible(sing); measure_.setVisible(sing);
        takes_.setVisible(!none); relay_.setVisible(!none && !hasService()); back_.setVisible(!none);
        measure_.setButtonText(stats_.calibrating ? "Measuring..." : "Measure my interface delay");
        measure_.setEnabled(!stats_.calibrating && stats_.pass == Pass::Stopped);
        String n;
        const bool justDropped = prod && dropped_ != 0 && dropped_ == stats_.keptId && !stats_.armed && !stats_.replaying && stats_.pass == Pass::Stopped;
        if (none) n = "Which side of the session is this?";
        else if (message_.isNotEmpty()) n = message_;
        else if (mode_ == Mode::Connected) n = justDropped ? "If it isn't in the right place, move it to the bar in its name. Not on the track? Use Show file, or Play it onto the track."
            : prod ? "Follow the steps below. They change as you go."
            : stats_.loopbackMs > 0 ? "Your producer runs the session. You just sing."
                                    : "Measure your interface delay once before recording, so your vocal lands exactly in time.";
        else if (mode_ == Mode::Meeting) n = !prod || joinedAt_ ? "Connecting. This takes a few seconds."
            : "Your singer types this code into their SameRoom. It works once, for an hour.";
        else if (mode_ == Mode::Swapping) n = prod ? "Copy the invite to your singer, then paste the reply they send back."
                                                   : "Nearly there. Copy this reply and send it to your producer.";
        else if (hasService()) n = prod ? "Create a code and give it to your singer." : "Type the code your producer gave you.";
        else n = prod ? "Create an invite and send it to your singer in any chat app." : "Paste the invite your producer sent you.";
        note_.setText(n, dontSendNotification);
        resized();
        repaint();
    }

    Processor& p_;
    sameroom::Stats stats_;
    Guide guide_;
    bool guiding_ = false;
    String newer_;
    Label title_, note_, trimLabel_, voiceLabel_;
    TextButton producer_{"I'm the producer"}, singer_{"I'm the singer"}, buttonA_, buttonB_,
               measure_{"Measure my interface delay"}, takes_{"Takes folder"}, relay_{"Relay"}, replay_, file_{"Show file"}, older_{"<"}, later_{">"}, back_{"Change role"};
    TextEditor boxA_, boxB_;
    ClearButton clear_;
    TextButton help_{"How it works"};
    SessionPicture picture_;
    HowItWorks page_;
    RecordButton record_;
    TakeView takeView_;
    std::vector<sameroom::TakeInfo> list_;
    String takeText_;
    uint32_t dropped_ = 0;
    RelayPage relayPage_;
    std::function<void()> next_;
    TooltipWindow tips_{this};
    Slider trim_, voice_;
    ToggleButton click_;
    String message_;
    enum class Mode { Hidden, Idle, Meeting, Swapping, Connected };
    Mode mode_ = Mode::Hidden;
    bool wasProducer_ = false, replied_ = false, codeShown_ = false;
    uint32 repliedAt_ = 0, joinedAt_ = 0;
    bool running_ = false, measuring_ = false, measured_ = false;
};
} // namespace

AudioProcessorEditor* makeEditor(Processor& p) { return new Editor(p); }
