#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "../model/SongLayout.h"
#include "../model/SongModel.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace lm
{
/** The big waveform of the EDIT view: one song item drawn from its take (offset, reverse and
    repeats applied), the parts of the take the item does not play greyed, the item's envelope
    over it and handles to drag: trims at both ends, fades in the top corners, the gain line.
    Alt-drag the waveform to slip the content under the item. Every drag is one undo step
    through SongModel. Message thread only. */
class StemWave : public juce::Component, private juce::ScrollBar::Listener
{
public:
    StemWave (Engine&, SongModel&);
    ~StemWave() override;

    /** The snap setting to follow (the SONG view's); bars when unset. */
    std::function<SongLayout::Snap()> snapMode;
    /** The user clicked / scrubbed the waveform: move the song's playhead there. */
    std::function<void (int64_t sample)> onLocate;

    /** Show item `id` (<= 0: none); `fit` zooms to it. */
    void setItem (int id, bool fit);
    int itemId() const noexcept { return item; }
    void setPlayhead (int64_t sample, bool follow);
    /** The song changed: forget stale peaks, repaint. */
    void songChanged();
    void fitItem();
    void zoomBy (double factor);

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseMagnify (const juce::MouseEvent&, float scaleFactor) override;

private:
    enum class Part { None, Ruler, Outside, Body, EdgeLeft, EdgeRight, FadeIn, FadeOut, Gain };
    struct Drag
    {
        Part part = Part::None;
        bool moved = false, gesture = false, slip = false;
        juce::Point<int> start;
        SongItem orig;
    };
    struct PeakEntry { std::weak_ptr<const SongTake> take; std::vector<SongLayout::Peaks> channels; };

    void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;

    // geometry
    double xOf (int64_t sample) const noexcept { return (double) timeLeft + (double) (sample - viewStart) * pps; }
    int64_t sampleAt (double x) const noexcept;
    int64_t viewSamples() const noexcept { return (int64_t) ((double) std::max (1, timeRight - timeLeft) / std::max (1e-9, pps)); }
    int64_t totalSamples() const;
    float dbToY (float db) const noexcept;
    float yToDb (float y) const noexcept;
    float gainY (const SongItem&) const noexcept;
    juce::Rectangle<float> fadeHandle (const SongItem&, bool fadeIn) const noexcept;
    Part partAt (juce::Point<float>) const;
    void setZoom (double newPps, double anchorX);
    void scrollTo (int64_t start);
    void updateScrollBar();
    int64_t snapped (int64_t sample, bool shift) const;
    void applyDrag (const juce::MouseEvent&);

    // painting
    void paintRuler (juce::Graphics&);
    void paintScale (juce::Graphics&);
    void paintWave (juce::Graphics&, const SongItem&);
    void paintEnvelope (juce::Graphics&, const SongItem&);
    void paintPlayhead (juce::Graphics&);
    const std::vector<SongLayout::Peaks>& peaksFor (const std::shared_ptr<const SongTake>&);
    void channelPeak (const SongItem&, int channel, int64_t l0, int64_t l1, float& lo, float& hi);
    juce::String readoutText() const;

    Engine& engine;
    SongModel& song;
    int item = -1;

    juce::ScrollBar hbar { false };
    juce::Rectangle<int> rulerArea, waveArea;
    int timeLeft = 0, timeRight = 0;
    static constexpr int kGutter = 42, kRuler = 20, kScroll = 10;

    double pps = 0.0;        // pixels per sample
    int64_t viewStart = 0;   // the timeline sample at timeLeft
    bool fitPending = false;
    int64_t playhead = 0;
    int shownPlayX = -1000;

    Drag drag;
    Part hover = Part::None;
    juce::Point<int> mousePos;
    std::map<const SongTake*, PeakEntry> peakCache;
};
} // namespace lm
