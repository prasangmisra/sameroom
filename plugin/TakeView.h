#pragma once
#include "Processor.h"
#include "Visuals.h"

// The waveform of the selected recording. Dragging it hands Logic an audio file.
class TakeView : public juce::Component, public juce::SettableTooltipClient {
public:
    explicit TakeView(Processor& p) : p_(p) {}
    std::function<void()> onDropped;

    void update(const sameroom::TakeInfo& t, bool playing, float progress) {
        const bool other = t.id != take_.id || t.to != take_.to || t.complete != take_.complete;
        take_ = t; progress_ = progress;
        // While recording it grows, which needn't be redrawn at full speed.
        const auto now = juce::Time::getMillisecondCounter();
        if (other && (t.complete || now - drawn_ > 200)) { peaks_ = p_.peaks(t.id, juce::jmax(1, getWidth() / 2)); drawn_ = now; }
        canDrag_ = t.complete && t.soundFrom >= 0 && !playing;
        setMouseCursor(canDrag_ ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
        repaint();
    }
    void resized() override { take_ = {}; }

    void paint(juce::Graphics& g) override {
        using namespace juce;
        g.setColour(look::field);
        g.fillRoundedRectangle(getLocalBounds().toFloat(), 4.0f);
        if (peaks_.empty()) return;
        const auto r = getLocalBounds().reduced(4, 4).toFloat();
        const float step = r.getWidth() / (float) peaks_.size();
        const double span = (double) jmax<int64>(1, take_.to - take_.from);
        const auto done = progress_ < 0 ? -1.0 : ((double) (take_.soundFrom - take_.from) + progress_ * (double) (take_.soundTo - take_.soundFrom)) / span;
        const bool silent = take_.soundFrom < 0;
        for (size_t i = 0; i < peaks_.size(); ++i) {
            // Taller than strictly to scale, so that a quiet voice still shows.
            const float h = jmax(1.0f, r.getHeight() * std::sqrt(jmin(1.0f, peaks_[i])));
            const bool played = done >= 0 && (double) i / (double) peaks_.size() <= done;
            g.setColour(silent ? look::dim : played ? look::rec : look::voice);
            g.fillRect(r.getX() + (float) i * step, r.getCentreY() - h / 2, jmax(1.0f, step * 0.7f), h);
        }
        if (silent) {
            g.setColour(look::dim);
            g.setFont(FontOptions(14.0f));
            g.drawText("Silent", getLocalBounds(), Justification::centred);
        }
    }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (!canDrag_ || dragging_ || e.getDistanceFromDragStart() < 6) return;
        const auto file = p_.exportTake(take_.id);
        if (!file.file.existsAsFile()) return;
        dragging_ = true;
        juce::Component::SafePointer<TakeView> self(this);
        juce::DragAndDropContainer::performExternalDragDropOfFiles({file.file.getFullPathName()}, false, this, [self] {
            if (self == nullptr) return;
            self->dragging_ = false;
            if (self->onDropped) self->onDropped();
        });
    }
    void mouseUp(const juce::MouseEvent&) override { dragging_ = false; }

private:
    Processor& p_;
    sameroom::TakeInfo take_;
    std::vector<float> peaks_;
    float progress_ = -1;
    bool canDrag_ = false, dragging_ = false;
    juce::uint32 drawn_ = 0;
};
