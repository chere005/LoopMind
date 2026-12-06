#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "../model/SongLayout.h"
#include "../model/SongModel.h"
#include "StemWave.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <vector>

namespace lm
{
/** The EDIT pane: one song item (a stem) at full size. Header (name, step through the track's
    items, play / loop the item, zoom), the big waveform with handles (StemWave), and a strip
    of numeric controls for live use. Every edit is non-destructive (SongModel::update, a drag
    or a slider drag being one undo step) except "Bounce item", which renders the item into a
    new take (one undo step too). Message thread only. */
class StemEditor : public juce::Component, private juce::Timer
{
public:
    StemEditor (Engine&, ProjectInfo&, SongModel&);
    ~StemEditor() override;

    /** Edit the song item with this id (double-click an item in SONG). */
    void showItem (int itemId);
    int currentItem() const noexcept { return item; }
    /** Move the song's playhead (also shown at once while stopped). */
    void locate (int64_t sample);

    /** The snap setting to follow (the SONG view's). */
    std::function<SongLayout::Snap()> snapMode;
    /** Does the SONG view want the song to stop at its end? (restored when Loop item goes off) */
    std::function<bool()> stopAtEndWanted;
    /** Hide the EDIT pane. */
    std::function<void()> onClose;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    struct Cell
    {
        juce::Component* comp = nullptr;
        juce::String caption;
        int captionW = 0, compW = 0, trailW = 0;
        int trail = 0;   // 1: start text, 2: length text, 0: none
        bool newRow = false;
    };
    struct Placed { juce::Rectangle<int> caption, trail; juce::String text; int kind = 0; };

    void timerCallback() override;
    void songChanged();
    void refresh();
    void setControlsVisible (bool);
    void layoutControls (juce::Rectangle<int> area, bool measureOnly, int& rows);
    std::vector<int> trackItems() const;
    void step (int by);
    void togglePlay();
    void playItem();
    void setLoop (bool on);
    void normalize();
    void resetItem();
    void splitAtPlayhead();
    void duplicateAfter();
    void deleteItem();
    void bounce();
    void editItem (const std::function<void (SongItem&)>&);
    juce::String startText (const SongItem&) const;
    juce::String lengthText (const SongItem&) const;
    juce::String secondsText (int64_t samples) const;
    bool parseTime (const juce::String&, bool isStart, int64_t& out) const;
    double rate() const noexcept { return engine.getSampleRate() > 0.0 ? engine.getSampleRate() : 48000.0; }

    Engine& engine;
    ProjectInfo& project;
    SongModel& song;
    int item = -1;
    int listener = 0;

    StemWave wave;
    juce::TextButton prev { juce::String::fromUTF8 ("\xe2\x97\x80") }, next { juce::String::fromUTF8 ("\xe2\x96\xb6") },
        playItemButton { "Play item" }, loopItem { "Loop item" }, zoomOut { "-" }, zoomIn { "+" }, fit { "Fit" },
        closeButton { "Close" };
    juce::Slider gain, fadeIn, fadeOut;
    juce::Label startLabel, lengthLabel;
    juce::TextButton reverse { "Reverse" }, mute { "Mute" }, normalizeButton { "Normalize" }, reset { "Reset" },
        split { "Split" }, duplicate { "Duplicate" }, remove { "Delete" }, bounceButton { "Bounce item" };

    juce::Rectangle<int> panel, titleArea, counterArea, stripArea;
    std::vector<Placed> placed;
    bool refreshing = false;
    int64_t shownPosition = 0, pendingLocate = -1;
    bool wasPlaying = false;
};
} // namespace lm
