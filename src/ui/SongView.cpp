#include "SongView.h"
#include "LoopMindLookAndFeel.h"
#include "../engine/Resampler.h"
#include "VolumeSlider.h"
#include "InstrumentPanel.h"
#include "../model/InstrumentTracks.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <cmath>
#include <thread>

namespace lm
{
namespace
{
constexpr int kBandHeight = 16;   // the title band at the top of an item
constexpr int kEdgeGrab = 6;      // trim zone at each end of an item, in pixels
constexpr float kHandle = 9.0f;   // fade handle size

juce::String clock (int64_t sample, double rate)
{
    const auto t = std::max (0.0, (double) sample / std::max (1.0, rate));
    const auto tenths = (int) std::floor (t * 10.0);
    return juce::String (tenths / 600) + ":" + juce::String ((tenths / 10) % 60).paddedLeft ('0', 2) + "." + juce::String (tenths % 10);
}

void styleToggle (juce::TextButton& b)
{
    b.setClickingTogglesState (true);
    b.setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.35f));
    b.setColour (juce::TextButton::textColourOnId, Palette::text);
}
} // namespace

/** One sub-row's controls in the name column: the member's source track, its volume, pan and mute. */
struct SongView::MemberStrip : juce::Component
{
    MemberStrip (SongModel& m, ProjectInfo& p, int itemId) : song (m), project (p), id (itemId)
    {
        configureTrackVolumeSlider (volume);
        volume.setPopupDisplayEnabled (true, false, nullptr);
        volume.setTooltip ("This loop's volume in the stack (double-click for 0 dB)");
        volume.onDragStart = [this] { song.beginGesture(); };
        volume.onDragEnd = [this] { song.endGesture(); };
        volume.onValueChange = [this] { edit ([this] (SongItem& i) { i.gain = VolumeLaw::faderToGain (volume.getValue()); }); };
        addAndMakeVisible (volume);

        pan.setLookAndFeel (&sharedPanKnobLookAndFeel());
        pan.setRange (-100.0, 100.0, 1.0);
        pan.setDoubleClickReturnValue (true, 0.0);
        pan.setPopupDisplayEnabled (true, false, nullptr);
        pan.textFromValueFunction = [] (double v)
        {
            const auto n = (int) std::lround (v);
            return n == 0 ? juce::String ("C") : (n < 0 ? "L " : "R ") + juce::String (std::abs (n));
        };
        pan.setTitle ("Pan");
        pan.setTooltip ("This loop's pan in the stack. Double-click to centre.");
        pan.onDragStart = [this] { song.beginGesture(); };
        pan.onDragEnd = [this] { song.endGesture(); };
        pan.onValueChange = [this] { edit ([this] (SongItem& i) { i.pan = (float) (pan.getValue() / 100.0); }); };
        addAndMakeVisible (pan);

        mute.setClickingTogglesState (true);
        mute.setColour (juce::TextButton::buttonOnColourId, Palette::muted);
        mute.setColour (juce::TextButton::textColourOnId, Palette::background);
        mute.setTooltip ("Mute this loop of the stack");
        mute.onClick = [this] { edit ([this] (SongItem& i) { i.muted = mute.getToggleState(); }); };
        addAndMakeVisible (mute);

        for (auto* c : getChildren())
            c->setWantsKeyboardFocus (false);
    }

    ~MemberStrip() override { pan.setLookAndFeel (nullptr); }

    template <typename Fn>
    void edit (Fn&& fn)
    {
        if (const auto* it = song.find (id))
        {
            auto copy = *it;
            fn (copy);
            song.update (copy);
        }
    }

    void refresh()
    {
        const auto* it = song.find (id);
        if (it == nullptr)
            return;
        // a stack member shows the LOOPER track it was copied from (its colour and name)
        const auto source = it->sourceColour >= 0 ? it->sourceColour : it->sourceTrack >= 0 ? it->sourceTrack : it->track;
        name = it->name.isNotEmpty() ? it->name
             : it->sourceName.isNotEmpty() ? it->sourceName
             : it->sourceTrack >= 0 ? SongNames::track (project, source) : SongNames::songTrack (project, it->track);
        colour = it->sourceTrack >= 0 ? Palette::track (source) : songTrackColour (project, it->track);
        if (! volume.isMouseButtonDown())
            volume.setValue (VolumeLaw::gainToFader (it->gain), juce::dontSendNotification);
        if (! pan.isMouseButtonDown())
            pan.setValue ((double) it->pan * 100.0, juce::dontSendNotification);
        mute.setToggleState (it->muted, juce::dontSendNotification);
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (Palette::panel);
        g.fillRect (getLocalBounds());
        g.setColour (Palette::line);
        g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());
        g.setColour (colour);
        g.fillRoundedRectangle (juce::Rectangle<float> (7.0f, 7.0f, 3.0f, (float) getHeight() - 15.0f), 1.5f);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::caption, true));
        g.drawText (name, 14, 0, 56, getHeight(), juce::Justification::centredLeft, true);
    }

    void resized() override
    {
        auto r = getLocalBounds().withTrimmedLeft (72).withTrimmedRight (4);
        mute.setBounds (r.removeFromRight (22).withSizeKeepingCentre (22, 20));
        r.removeFromRight (2);
        pan.setBounds (r.removeFromRight (24).withSizeKeepingCentre (24, 24));
        r.removeFromRight (2);
        volume.setBounds (r.withSizeKeepingCentre (r.getWidth(), 22));
    }

    SongModel& song;
    ProjectInfo& project;
    int id;
    juce::String name;
    juce::Colour colour { Palette::textDim };
    juce::Slider volume { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Slider pan { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::TextButton mute { "M" };
};

/** The progress panel at the top right of the lanes: what the stem work is doing, a bar and Cancel. */
struct SongView::StemPanel : juce::Component
{
    StemPanel()
    {
        cancel.setWantsKeyboardFocus (false);
        cancel.onClick = [this] { if (onCancel) onCancel(); };
        addAndMakeVisible (cancel);
    }

    void set (const juce::String& phaseText, float f)
    {
        phase = phaseText;
        fraction = juce::jlimit (0.0f, 1.0f, f);
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (Palette::panel.brighter (0.1f));
        g.fillRoundedRectangle (r, 8.0f);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (r, 8.0f, 1.0f);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::small, true));
        drawFitted (g, phase + "  " + juce::String ((int) std::lround (fraction * 100.0f)) + "%",
                    juce::Rectangle<int> (12, 6, getWidth() - 100, 24), juce::Justification::centredLeft);
        const auto bar = juce::Rectangle<float> (12.0f, (float) getHeight() - 18.0f, (float) getWidth() - 24.0f, 8.0f);
        g.setColour (Palette::line);
        g.fillRoundedRectangle (bar, 4.0f);
        g.setColour (Palette::accent);
        g.fillRoundedRectangle (bar.withWidth (std::max (8.0f, bar.getWidth() * fraction)), 4.0f);
    }

    void resized() override
    {
        cancel.setBounds (getWidth() - 82, 6, 70, 24);
    }

    std::function<void()> onCancel;
    juce::TextButton cancel { "Cancel" };
    juce::String phase;
    float fraction = 0.0f;
};

/** Decodes dropped audio files on its own thread (any rate to the engine's, mono or stereo). */
struct SongView::DropLoader : juce::Thread
{
    struct Loaded { juce::String name; std::shared_ptr<SongTake> take; };

    static constexpr double kMaxSeconds = 20.0 * 60.0;

    DropLoader (juce::StringArray f, double rate, int laneTrack, int64_t at, std::function<void()> whenDone)
        : juce::Thread ("Load dropped audio"), files (std::move (f)), engineRate (rate), track (laneTrack), start (at),
          done (std::move (whenDone)) {}

    ~DropLoader() override { stopThread (-1); }

    void run() override
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        for (const auto& path : files)
        {
            if (threadShouldExit())
                return;
            const juce::File file (path);
            const auto name = file.getFileNameWithoutExtension();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
            if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
            {
                problems.add (file.getFileName() + " is not an audio file LoopMind can read");
                continue;
            }
            if ((double) reader->lengthInSamples > kMaxSeconds * reader->sampleRate)
            {
                problems.add (file.getFileName() + " is longer than 20 minutes");
                continue;
            }
            const auto n = reader->lengthInSamples;
            const auto channels = (int) std::clamp<unsigned int> (reader->numChannels, 1, 2);
            std::vector<std::vector<float>> data ((size_t) channels, std::vector<float> ((size_t) n));
            juce::AudioBuffer<float> chunk (channels, 65536);
            bool failed = false;
            for (int64_t pos = 0; pos < n && ! failed; pos += chunk.getNumSamples())
            {
                if (threadShouldExit())
                    return;
                const auto count = (int) std::min<int64_t> (chunk.getNumSamples(), n - pos);
                if (! reader->read (&chunk, 0, count, pos, true, true))
                {
                    failed = true;
                    break;
                }
                for (int c = 0; c < channels; ++c)
                    std::copy (chunk.getReadPointer (c), chunk.getReadPointer (c) + count, data[(size_t) c].begin() + pos);
            }
            if (failed)
            {
                problems.add (file.getFileName() + " could not be read to the end");
                continue;
            }
            if (std::abs (reader->sampleRate - engineRate) > 1.0e-6 && engineRate > 0.0)
            {
                const auto m = std::max<int64_t> (1, (int64_t) std::llround ((double) n * engineRate / reader->sampleRate));
                for (auto& ch : data)
                {
                    if (threadShouldExit())
                        return;
                    std::vector<float> out ((size_t) m);
                    Resampler::process (ch.data(), n, out.data(), m, reader->sampleRate / engineRate, false);
                    ch = std::move (out);
                }
            }
            auto take = std::make_shared<SongTake>();
            take->channels = std::move (data);
            loaded.push_back ({ name, std::move (take) });
        }
        if (! threadShouldExit())
            juce::MessageManager::callAsync (done);
    }

    juce::StringArray files, problems;
    double engineRate;
    int track;
    int64_t start;
    std::function<void()> done;
    std::vector<Loaded> loaded;
};

SongView::SongView (Engine& e, ProjectInfo& p, SongModel& s) : engine (e), project (p), song (s)
{
    setTitle ("Multitrack");
    setWantsKeyboardFocus (true);

    for (auto* b : { &snapBar, &snapBeat, &snapOff, &zoomOut, &zoomIn, &stopAtEnd, &loopButton, &stemsButton })
    {
        b->setWantsKeyboardFocus (false);   // the space bar and Delete stay with the timeline
        addAndMakeVisible (*b);
    }
    for (auto* b : { &snapBar, &snapBeat, &snapOff })
    {
        styleToggle (*b);
        b->setRadioGroupId (4711);
        b->setConnectedEdges (juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight);
    }
    snapBar.setConnectedEdges (juce::Button::ConnectedOnRight);
    snapOff.setConnectedEdges (juce::Button::ConnectedOnLeft);
    snapBar.setToggleState (true, juce::dontSendNotification);
    styleToggle (stopAtEnd);
    styleToggle (loopButton);
#if JUCE_MAC
    const juce::String loopShortcut = "Control+Option+L";
#else
    const juce::String loopShortcut = "Ctrl+Alt+L";
#endif
    loopButton.setTooltip ("Loop (" + loopShortcut + ", Oxygen Loop button). Shift-drag the ruler to set the range. "
                           "Recording while looping keeps every pass as its own take in a stack. "
                           "the range is locked while recording.");
    loopButton.onClick = [this] { toggleLoop(); };
    styleToggle (stemsButton);
    stemsButton.setTooltip ("On: each Save also writes one WAV per track to the project's Stems folder, all the same length from bar 1. "
                            "Put them at bar 1 in another DAW and they line up.");
    stemsButton.onClick = [this]
    {
        project.equalStems = ! project.equalStems;
        refreshStemsButton();
        repaint (rulerArea);   // the mark where they end
        if (onProjectEdited) onProjectEdited();
        if (onMessage) onMessage (project.equalStems ? "Stems on: written at each Save, all the same length" : "Stems off");
    };
    stopAtEnd.setToggleState (true, juce::dontSendNotification);

    snapBar.setTooltip ("Snap moves and trims to bar lines");
    snapBeat.setTooltip ("Snap moves and trims to beats");
    snapOff.setTooltip ("No snapping");
    zoomOut.setTooltip ("Zoom out (Cmd + scroll, or pinch)");
    zoomIn.setTooltip ("Zoom in (Cmd + scroll, or pinch)");
    stopAtEnd.setTooltip ("On: the song stops at the end of its last item. Off: it keeps running past it.");

    snapBar.onClick = [this] { snap = SongLayout::Snap::Bar; };
    snapBeat.onClick = [this] { snap = SongLayout::Snap::Beat; };
    snapOff.onClick = [this] { snap = SongLayout::Snap::Off; };
    zoomOut.onClick = [this] { setZoom (pps / 1.5, 0.5 * (timeLeft + timeRight)); };
    zoomIn.onClick = [this] { setZoom (pps * 1.5, 0.5 * (timeLeft + timeRight)); };
    stopAtEnd.onClick = [this] { engine.song().setStopAtEnd (stopAtEnd.getToggleState()); };
    engine.song().setStopAtEnd (true);

    headerHost.setInterceptsMouseClicks (false, true);
    addAndMakeVisible (headerHost);
    for (int t = 0; t < kMaxSongTracks; ++t)
    {
        auto h = std::make_unique<TrackHeader> (engine, project, t, true);
        h->onEdited = [this] { if (onProjectEdited) onProjectEdited(); };
        h->onVocalsChanged = [this] { if (onSongTrackVocalsChanged) onSongTrackVocalsChanged(); };
        h->onEditFx = [this, t] { song.selectTrack (t); if (onEditSongTrackFx) onEditSongTrackFx (t); };
        h->onRename = [this, t] (const juce::String& newName) { song.renameTrack (t, newName); };
        h->onSelect = [this, t] { song.selectTrack (t); repaintHeaders(); if (onWorking) onWorking (WorkFocus::SongTrackSelect); };
        h->onDelete = [this, t] { deleteTrack (t); };
        h->isSelected = [this, t] { return song.selectedTrack() == t; };
        h->isArmed = [this, t] { return song.isArmed (t); };
        h->onToggleArm = [this, t]
        {
            if (song.toggleArm (t))
            {
                if (onWorking) onWorking (WorkFocus::SongTrackSelect);
                repaintHeaders();
            }
        };
        h->songInstrumentName = [this, t]
        {
            const auto* sound = engine.getSongInstrument (t);
            return sound != nullptr ? juce::String::fromUTF8 (sound->displayName()) : juce::String();
        };
        h->onSongInstrument = [this, t] (int preset)
        {
            if (! song.setInstrumentPreset (t, preset))
                return;
            song.selectTrack (t);
            if (preset >= 0 && InstrumentUi::presetChosen)
                InstrumentUi::presetChosen (preset);
            if (onWorking) onWorking (WorkFocus::SongTrackSelect);
            repaintHeaders();
        };
        h->onInputChosen = [this, t] (int, bool)
        {
            song.inputChanged (t);
            repaintHeaders();
        };
        h->onDragRow = [this, t] (juce::Point<int> position, bool ended) { dragLane (t, position, ended); };
        headerHost.addChildComponent (*h);
        headers[(size_t) t] = std::move (h);
    }
    addAudio.onClick = [this] { song.addTrack(); };
    addInstrument.onClick = [this] { song.addInstrumentTrack (keysSound()); };
    headerHost.addChildComponent (addAudio);
    headerHost.addChildComponent (addInstrument);
    clickRow.setHeaderWidth (kNameWidth - 1);
    clickRow.onEdited = [this]
    {
        if (onProjectEdited) onProjectEdited();
        repaint (clickArea);
    };
    addAndMakeVisible (clickRow);
    armFirst.setComponentID ("compact-control");
    armFirst.setTitle ("Create and arm the first Multitrack lane");
    armFirst.setTooltip (armFirst.getTitle());
    armFirst.setWantsKeyboardFocus (false);
    armFirst.setColour (juce::TextButton::textColourOffId, Palette::recording);
    armFirst.setColour (juce::TextButton::buttonColourId, Palette::recording.withAlpha (0.10f));
    armFirst.onClick = [this]
    {
        if (song.numTracks() == 0 && song.addTrack() == 0)   // it comes armed
        {
            if (onWorking) onWorking (WorkFocus::SongTrackSelect);
            headers[0]->refresh();
        }
    };
    headerHost.addChildComponent (armFirst);

    hbar.setAutoHide (false);
    vbar.setAutoHide (false);
    hbar.addListener (this);
    vbar.addListener (this);
    addChildComponent (hbar);
    addChildComponent (vbar);
    stemPanel = std::make_unique<StemPanel>();
    stemPanel->onCancel = [this] { cancelStemWork(); };
    addChildComponent (*stemPanel);
    startTimerHz (30);
}

SongView::~SongView()
{
    stopTimer();
    stemJob.reset();
    modelDownload.reset();
    dropLoader.reset();
    hbar.removeListener (this);
    vbar.removeListener (this);
}

//==============================================================================
int SongView::numTracks() const noexcept
{
    return song.numTracks();
}

void SongView::repaintHeaders()
{
    for (int t = 0; t < shownTracks; ++t)
        headers[(size_t) t]->repaint();
}

void SongView::deleteTrack (int lane)
{
    if (lane < 0 || lane >= numTracks())
        return;
    const juce::Component::SafePointer<SongView> safe (this);
    const auto name = song.trackName (lane);
    const auto count = song.itemCount (lane);   // with the items of takes that could not be read
    if (count == 0)
    {
        song.removeTrack (lane);   // nothing on it: no question
        return;
    }
    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Delete " + name + "?",
        "This removes the track and its " + juce::String (count) + (count == 1 ? " item" : " items") + " from the song. Undo (Ctrl+Z) brings them back.",
        "Delete", "Cancel", this, juce::ModalCallbackFunction::create ([safe, lane] (int result)
        {
            if (safe != nullptr && result == 1)
                safe->song.removeTrack (lane);
        }));
}

int SongView::keysSound() const
{
    if (const auto* sound = engine.getTrackInstrument (InstrumentTracks::keysTrack (engine));
        sound != nullptr && juce::String (sound->displayName()) == sound->preset().name)   // (else a plugin: a lane cannot play it)
        return sound->getPresetIndex();
    return InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex();
}

void SongView::dragLane (int lane, juce::Point<int> position, bool ended)
{
    const auto y = position.y + nameArea.getY();   // (the headers' host fills the name column)
    if (const auto range = contentHeight() - laneArea.getHeight(); range > 0 && ! ended)
        if (const auto step = y < laneArea.getY() + 24 ? -12 : y > laneArea.getBottom() - 24 ? 12 : 0; step != 0)
        {
            scrollY = std::clamp (scrollY + step, 0, range);
            updateScrollBars();
            layoutTrackHeaders();
        }
    laneDragFrom = lane;
    laneDragTo = laneAtY (y, true);
    if (ended)
    {
        const auto to = laneDragTo;
        laneDragFrom = laneDragTo = -1;
        clickLane = -1;   // (a paste goes to its own lane again)
        if (song.moveTrack (lane, to) && dropLoader != nullptr)
            dropLoader->track = movedLane (dropLoader->track, lane, to);
    }
    repaint();
}

void SongView::renameTrack (int lane)
{
    if (lane >= 0 && lane < shownTracks)
        headers[(size_t) lane]->beginRename();
}

int64_t SongView::sampleAt (double x) const noexcept
{
    return viewStart + (int64_t) std::llround ((x - (double) timeLeft) / std::max (1e-9, pps));
}

int SongView::laneTopOf (int lane) const noexcept
{
    const auto n = (int) laneTops.size() - 1;
    const auto rel = n >= 0 && lane <= n ? (lane >= 0 ? laneTops[(size_t) lane] : lane * laneHeight)
                                         : (n >= 0 ? laneTops[(size_t) n] + (lane - n) * laneHeight : lane * laneHeight);
    return laneArea.getY() + rel - scrollY;
}

int SongView::contentHeight() const noexcept
{
    return (laneTops.size() == (size_t) numTracks() + 1 ? laneTops.back() : numTracks() * laneHeight) + kAddRow;
}

int SongView::laneAtY (int y, bool clampIt) const noexcept
{
    const auto n = numTracks();
    const auto rel = y - laneArea.getY() + scrollY;
    int lane = rel < 0 ? -1 : n;
    if (laneTops.size() == (size_t) n + 1)
    {
        for (int i = 0; i < n && rel >= 0; ++i)
            if (rel < laneTops[(size_t) i + 1])
            {
                lane = i;
                break;
            }
    }
    else if (rel >= 0)
        lane = (int) std::floor ((double) rel / (double) laneHeight);
    if (clampIt)
        return std::clamp (lane, 0, std::max (0, n - 1));
    return y >= laneArea.getY() && y < laneArea.getBottom() && lane >= 0 && lane < n ? lane : -1;
}

void SongView::rebuildRows()
{
    const auto n = numTracks();
    stacks.clear();
    stackIndex.clear();
    memberSlot.clear();
    laneMembers.assign ((size_t) n, {});
    for (const auto& item : song.items())
        if (item.stack != 0 && item.track >= 0 && item.track < n)
        {
            const auto [it, fresh] = stackIndex.try_emplace (item.stack, stacks.size());
            if (fresh)
            {
                StackInfo info;
                info.stack = item.stack;
                info.track = item.track;
                info.start = item.start;
                info.end = item.end();
                stacks.push_back (info);
            }
            auto& st = stacks[it->second];
            st.ids.push_back (item.id);
            st.start = std::min (st.start, item.start);
            st.end = std::max (st.end, item.end());
        }
    std::erase_if (expanded, [this] (int stack) { return stackIndex.count (stack) == 0; });
    for (const auto& st : stacks)
        if (expanded.count (st.stack) != 0)
            for (const auto id : st.ids)
            {
                auto& list = laneMembers[(size_t) st.track];
                memberSlot[id] = { st.track, (int) list.size() };
                list.push_back (id);
            }
    laneTops.assign ((size_t) n + 1, 0);
    int y = 0;
    for (int lane = 0; lane < n; ++lane)
    {
        laneTops[(size_t) lane] = y;
        y += laneHeight + (int) laneMembers[(size_t) lane].size() * kSubRow;
    }
    laneTops[(size_t) n] = y;
}

const SongView::StackInfo* SongView::stackOf (int stack) const noexcept
{
    const auto it = stackIndex.find (stack);
    return it != stackIndex.end() && it->second < stacks.size() ? &stacks[it->second] : nullptr;
}

void SongView::setStackExpanded (int stack, bool expand)
{
    if (expand == (expanded.count (stack) != 0))
        return;
    if (expand)
        expanded.insert (stack);
    else
        expanded.erase (stack);
    rebuildRows();
    resized();
    repaint();
}

void SongView::toggleStack (int stack)
{
    setStackExpanded (stack, expanded.count (stack) == 0);
}

void SongView::syncStrips()
{
    std::erase_if (strips, [this] (const auto& entry) { return memberSlot.count (entry.first) == 0; });
    for (const auto& [id, slot] : memberSlot)
    {
        auto& strip = strips[id];
        if (strip == nullptr)
        {
            strip = std::make_unique<MemberStrip> (song, project, id);
            headerHost.addAndMakeVisible (*strip);
        }
        strip->setBounds (0, laneTopOf (slot.first) - nameArea.getY() + laneHeight + slot.second * kSubRow, kNameWidth - 1, kSubRow);
        strip->refresh();
    }
}

juce::Rectangle<float> SongView::stackRect (const StackInfo& st) const noexcept
{
    const auto x0 = xOf (st.start), x1 = xOf (st.end);
    return { (float) x0, (float) laneTopOf (st.track) + 4.0f, (float) std::max (2.0, x1 - x0), (float) laneHeight - 8.0f };
}

juce::Rectangle<float> SongView::memberRect (const SongItem& i, int lane, int row) const noexcept
{
    const auto x0 = xOf (i.start), x1 = xOf (i.end());
    return { (float) x0, (float) (laneTopOf (lane) + laneHeight + row * kSubRow) + 2.0f, (float) std::max (2.0, x1 - x0), (float) kSubRow - 4.0f };
}

juce::Rectangle<float> SongView::toggleRect (juce::Rectangle<float> block) noexcept
{
    return { block.getX() + 2.0f, block.getY() + 1.0f, 16.0f, (float) kBandHeight - 2.0f };
}

juce::String SongView::stackLabel (const StackInfo& st) const
{
    juce::String scene = "Stack";
    if (const auto* first = song.find (st.ids.front()); first != nullptr && first->sourceScene >= 0 && first->sourceScene < kMaxScenes)
    {
        scene = project.sceneNames[(size_t) first->sourceScene];
        if (scene.isEmpty())
            scene = "Scene " + juce::String (first->sourceScene + 1);
    }
    const auto count = (int) st.ids.size();
    if (song.isTakeStack (st.ids))
        return "Takes" + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (count);
    const bool stems = std::any_of (st.ids.begin(), st.ids.end(), [this] (int id) { const auto* m = song.find (id); return m != nullptr && m->name.isNotEmpty(); });
    if (stems && scene == "Stack")
        return "Stems" + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (count) + " items";
    return scene + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (count) + (count == 1 ? " loop" : " loops");
}

juce::Rectangle<float> SongView::itemRect (const SongItem& i) const noexcept
{
    const auto x0 = xOf (i.start), x1 = xOf (i.end());
    return { (float) x0, (float) laneTopOf (i.track) + 4.0f, (float) std::max (2.0, x1 - x0), (float) laneHeight - 8.0f };
}

juce::Rectangle<float> SongView::fadeHandle (const SongItem& i, bool fadeIn) const noexcept
{
    const auto r = itemRect (i);
    if (r.getWidth() < 46.0f)
        return {};
    const auto px = (float) std::min ((double) (fadeIn ? i.fadeIn : i.fadeOut) * pps, (double) r.getWidth() - 24.0);
    const auto cx = fadeIn ? r.getX() + px + 9.0f : r.getRight() - px - 9.0f;
    return { cx - kHandle * 0.5f, r.getY() + (float) kBandHeight + 3.0f, kHandle, kHandle };   // in the body, below the name bar
}

SongView::Hit SongView::hitTest (juce::Point<int> p) const
{
    if (! laneArea.contains (p))
        return {};
    const auto lane = laneAtY (p.y, false);
    if (lane < 0)
        return {};
    const auto& items = song.items();
    const auto trim = [&p] (int id, juce::Rectangle<float> r, bool block) -> Hit
    {
        const auto grab = r.getWidth() > 24.0f ? (float) kEdgeGrab : 3.0f;
        Hit h { id, Part::Body, block, ! block };
        if ((float) p.x < r.getX() + grab)
            h.part = Part::EdgeLeft;
        else if ((float) p.x > r.getRight() - grab)
            h.part = Part::EdgeRight;
        return h;
    };
    if (const auto subY = p.y - (laneTopOf (lane) + laneHeight); subY >= 0)
    {
        // a sub-row of an expanded stack: that member alone
        const auto row = subY / kSubRow;
        if ((size_t) lane < laneMembers.size() && (size_t) row < laneMembers[(size_t) lane].size())
            if (const auto* member = song.find (laneMembers[(size_t) lane][(size_t) row]))
                if (const auto r = memberRect (*member, lane, row); r.expanded (2.0f, 0.0f).contains (p.toFloat()))
                    return trim (member->id, r, false);
        return {};
    }
    for (auto it = items.rbegin(); it != items.rend(); ++it)
    {
        if (it->stack != 0)
        {
            const auto* st = stackOf (it->stack);
            if (st == nullptr || st->ids.front() != it->id || st->track != lane)
                continue;
            const auto r = stackRect (*st);
            if (! r.expanded (2.0f, 0.0f).contains (p.toFloat()))
                continue;
            if (r.getWidth() >= 34.0f && toggleRect (r).expanded (2.0f).contains (p.toFloat()))
                return { it->id, Part::Toggle, true, false };
            return trim (it->id, r, true);
        }
        if (it->track != lane)
            continue;
        const auto r = itemRect (*it);
        if (! r.expanded (2.0f, 0.0f).contains (p.toFloat()))
            continue;
        if (fadeHandle (*it, true).expanded (3.0f).contains (p.toFloat()))
            return { it->id, Part::FadeIn };
        if (fadeHandle (*it, false).expanded (3.0f).contains (p.toFloat()))
            return { it->id, Part::FadeOut };
        const auto grab = r.getWidth() > 24.0f ? (float) kEdgeGrab : 3.0f;
        if ((float) p.x < r.getX() + grab)
            return { it->id, Part::EdgeLeft };
        if ((float) p.x > r.getRight() - grab)
            return { it->id, Part::EdgeRight };
        return { it->id, Part::Body };
    }
    return {};
}

int64_t SongView::totalSamples() const
{
    return std::max (song.end() + 4 * song.barSamples(), 16 * song.barSamples());
}

void SongView::updateScrollBars()
{
    const auto total = (double) std::max (totalSamples(), viewStart + viewSamples());
    hbar.setRangeLimits (0.0, total);
    hbar.setCurrentRange ((double) viewStart, (double) viewSamples(), juce::dontSendNotification);
    const auto content = contentHeight();
    scrollY = std::clamp (scrollY, 0, std::max (0, content - laneArea.getHeight()));
    vbar.setRangeLimits (0.0, (double) std::max (content, laneArea.getHeight()));
    vbar.setCurrentRange ((double) scrollY, (double) laneArea.getHeight(), juce::dontSendNotification);
    layoutTrackHeaders();
}

void SongView::setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                                const juce::BigInteger& activeInputs)
{
    for (auto& h : headers)
        h->setChannelNames (inputs, outputs, activeInputs);
}

void SongView::layoutTrackHeaders()
{
    const auto n = std::min (numTracks(), (int) kMaxSongTracks);
    headerHost.setBounds (nameArea);
    for (int t = 0; t < kMaxSongTracks; ++t)
    {
        headers[(size_t) t]->setVisible (t < n);
        if (t < n)
            headers[(size_t) t]->setBounds (0, laneTopOf (t) - laneArea.getY(), kNameWidth - 1, laneHeight);
    }
    // the add buttons sit under the last lane, until every lane is used
    addAudio.setVisible (n < kMaxSongTracks);
    addInstrument.setVisible (n < kMaxSongTracks);
    auto addRow = juce::Rectangle<int> (10, laneTopOf (n) - laneArea.getY() + 6, kNameWidth - 22, kAddRow - 12);
    armFirst.setVisible (n == 0);
    if (n == 0)
        armFirst.setBounds (addRow.removeFromRight (TrackHeader::kToggleWidth + 6).withTrimmedLeft (6)
                                  .withSizeKeepingCentre (TrackHeader::kToggleWidth, TrackHeader::kToggleHeight));
    addAudio.setBounds (addRow.removeFromLeft ((addRow.getWidth() - 2) / 2));
    addInstrument.setBounds (addRow.withTrimmedLeft (2));
    shownTracks = n;
    syncStrips();
}

void SongView::scrollBarMoved (juce::ScrollBar* bar, double start)
{
    if (bar == &hbar)
        viewStart = std::max<int64_t> (0, (int64_t) start);
    else
    {
        scrollY = (int) start;
        layoutTrackHeaders();
    }
    repaint();
}

void SongView::setZoom (double newPps, double anchorX)
{
    const auto bar = (double) song.barSamples();
    newPps = std::clamp (newPps, (double) kBar / bar, 0.05);
    const auto anchor = (double) sampleAt (anchorX);
    pps = newPps;
    viewStart = std::max<int64_t> (0, (int64_t) std::llround (anchor - (anchorX - (double) timeLeft) / pps));
    updateScrollBars();
    repaint();
}

void SongView::scrollTo (int64_t startSample)
{
    viewStart = std::max<int64_t> (0, startSample);
    updateScrollBars();
    repaint();
}

void SongView::followPlayhead (int64_t pos)
{
    const auto margin = viewSamples() / 10;
    if (pos > viewStart + viewSamples() - margin / 2 || pos < viewStart)
        scrollTo (std::max<int64_t> (0, pos - margin));
}

//==============================================================================
void SongView::layoutHeader (juce::Rectangle<int> inner)
{
    // one row: snap, stop-at-end, loop and stems on the left, zoom on the right (Play, Start and the
    // position live in the top bar). A narrow pane drops the Snap caption.
    const int rowH = kToolbarRow;
    auto row = inner.removeFromTop (rowH);
    zoomIn.setBounds (row.removeFromRight (30));
    row.removeFromRight (4);
    zoomOut.setBounds (row.removeFromRight (30));

    const bool narrow = row.getWidth() < 446;
    const int gap = narrow ? 4 : 8;
    snapLabelArea = row.removeFromLeft (narrow ? 0 : 40);
    snapBar.setBounds (row.removeFromLeft (44));
    snapBeat.setBounds (row.removeFromLeft (48));
    snapOff.setBounds (row.removeFromLeft (44));
    row.removeFromLeft (narrow ? 8 : 14);
    stopAtEnd.setBounds (row.removeFromLeft (104));
    row.removeFromLeft (gap);
    loopButton.setBounds (row.removeFromLeft (narrow ? 56 : 64));
    row.removeFromLeft (gap);
    stemsButton.setBounds (row.removeFromLeft (narrow ? 60 : 68));
}

void SongView::setTitleRow (int left, int right)
{
    if (left == titleLeft && right == titleRight)
        return;
    titleLeft = left;
    titleRight = right;
    resized();
    repaint();
}

void SongView::resized()
{
    if (titleLeft > 0)
    {
        auto area = getLocalBounds();
        layoutHeader (area.removeFromTop (kTitleRow).withTrimmedLeft (titleLeft).withTrimmedRight (titleRight + 8).reduced (0, (kTitleRow - kToolbarRow) / 2));
        panel = area.reduced (6).withTop (area.getY() + 2);
        headerHeight = 2;
    }
    else
    {
        panel = getLocalBounds().reduced (6);
        layoutHeader (panel.reduced (10, 6).withTrimmedRight (titleRight));
        headerHeight = kToolbarRow + 6 + 4;
    }

    const auto top = panel.getY() + headerHeight;
    rulerArea = { panel.getX() + kNameWidth, top, 0, kRulerHeight };
    clickRow.refresh();
    const auto lanesTop = top + kRulerHeight + ClickRow::kHeight;
    const auto lanesBottom = panel.getBottom() - 14;
    const auto h = std::max (0, lanesBottom - lanesTop);
    const auto n = numTracks();

    laneHeight = std::clamp ((h - kAddRow) / std::max (1, n), kMinLane, 124);
    bool needV = n * laneHeight + kAddRow > h;
    if (needV)
        laneHeight = kMinLane;
    rebuildRows();
    needV = needV || contentHeight() > h;
    timeLeft = panel.getX() + kNameWidth;
    timeRight = panel.getRight() - 8 - (needV ? 10 : 0);
    laneArea = { timeLeft, lanesTop, std::max (0, timeRight - timeLeft), h };
    nameArea = { panel.getX(), lanesTop, kNameWidth, h };
    rulerArea.setWidth (laneArea.getWidth());
    clickArea = { panel.getX(), rulerArea.getBottom(), timeRight - panel.getX(), ClickRow::kHeight };
    clickRow.setBounds (clickArea.withWidth (kNameWidth - 1));
    scrollY = std::clamp (scrollY, 0, std::max (0, contentHeight() - h));

    hbar.setBounds (timeLeft, lanesBottom + 2, laneArea.getWidth(), 10);
    vbar.setBounds (timeRight, lanesTop, 10, h);
    vbar.setVisible (needV);
    hbar.setVisible (true);

    if (! zoomSet && laneArea.getWidth() > 0)
    {
        zoomSet = true;
        pps = (double) laneArea.getWidth() / (6.0 * (double) song.barSamples());
    }
    updateScrollBars();
    for (int t = 0; t < shownTracks; ++t)
        headers[(size_t) t]->refresh();
    if (stemPanel != nullptr)
        stemPanel->setBounds (std::max (timeLeft, timeRight - 300), rulerArea.getY() + 4, std::min (292, std::max (0, timeRight - timeLeft)), 58);
}

//==============================================================================
juce::String SongView::trackName (int track) const
{
    return SongNames::songTrack (project, track);
}

juce::String SongView::itemName (const SongItem& i) const
{
    return SongNames::item (project, i);
}

const SongLayout::Peaks& SongView::peaksFor (const std::shared_ptr<const SongTake>& take)
{
    auto& entry = peakCache[take.get()];
    if (entry.take.expired() || entry.take.lock() != take)   // new, or the address was reused
    {
        entry.take = take;
        entry.peaks = SongLayout::computePeaks (*take);
    }
    return entry.peaks;
}

//==============================================================================
void SongView::paint (juce::Graphics& g)
{
    const auto r = panel.toFloat();
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (r, 10.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (r.reduced (0.5f), 10.0f, 1.0f);

    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::caption, true));
    g.drawText ("Snap", snapLabelArea, juce::Justification::centredLeft, false);

    paintRuler (g);
    paintClickLane (g);
    paintLanes (g);
    paintTrackColumn (g);
    paintPlayhead (g);
}

void SongView::paintRuler (juce::Graphics& g)
{
    {
        // in the title-row layout the ruler reaches the panel's rounded corners
        const juce::Graphics::ScopedSaveState state (g);
        juce::Path inside;
        inside.addRoundedRectangle (panel.toFloat().reduced (1.0f), 9.0f);
        g.reduceClipRegion (inside);
        g.setColour (Palette::panelLight);
        g.fillRect (juce::Rectangle<int> (panel.getX() + 1, rulerArea.getY(), panel.getWidth() - 2, kRulerHeight));
    }
    g.setColour (Palette::line);
    g.drawHorizontalLine (rulerArea.getBottom() - 1, (float) panel.getX() + 1.0f, (float) panel.getRight() - 1.0f);

    g.saveState();
    g.reduceClipRegion (rulerArea);
    if (rangeFirst != rangeLast)
    {
        const float a = (float) xOf (std::min (rangeFirst, rangeLast));
        const float b = (float) xOf (std::max (rangeFirst, rangeLast));
        g.setColour (Palette::stopped.withAlpha (engine.song().looping() ? 0.18f : 0.08f));
        g.fillRect (a, (float) rulerArea.getY(), b - a, (float) rulerArea.getHeight());
    }
    const auto bar = song.barSamples(), beat = song.beatSamples();
    const auto barPx = (double) bar * pps, beatPx = (double) beat * pps;
    int step = 1;
    while ((double) step * barPx < 46.0 && step < 4096)
        step *= 2;
    const auto first = std::max<int64_t> (0, viewStart / bar);
    const auto last = (viewStart + viewSamples()) / bar + 1;
    g.setFont (monoFont (Type::caption));
    for (auto b = first; b <= last; ++b)
    {
        const auto x = (float) xOf (b * bar);
        const bool labelled = b % step == 0;
        if (barPx >= 5.0 || labelled)
        {
            g.setColour (labelled ? Palette::textDim : Palette::stopped.withAlpha (0.5f));
            g.fillRect (x, (float) rulerArea.getBottom() - (labelled ? 12.0f : 7.0f), 1.0f, labelled ? 11.0f : 6.0f);
        }
        if (labelled)
        {
            g.setColour (Palette::textDim);
            g.drawText (juce::String (b + 1), juce::Rectangle<float> (x + 4.0f, (float) rulerArea.getY(), 40.0f, 14.0f), juce::Justification::centredLeft, false);
        }
        if (beatPx >= 12.0 && step == 1)
            for (int k = 1; k < std::max (1, (int) (bar / beat)); ++k)
            {
                g.setColour (Palette::stopped.withAlpha (0.45f));
                g.fillRect ((float) xOf (b * bar + k * beat), (float) rulerArea.getBottom() - 6.0f, 1.0f, 5.0f);
            }
    }
    if (project.equalStems)
        if (const auto end = song.stemsEnd(); end > 0)
        {
            g.setColour (Palette::textDim);   // where every stem ends
            g.fillRect ((float) xOf (end), (float) rulerArea.getY(), 2.0f, (float) rulerArea.getHeight());
        }
    if (rangeFirst != rangeLast)
    {
        const float a = (float) xOf (std::min (rangeFirst, rangeLast));
        const float b = (float) xOf (std::max (rangeFirst, rangeLast));
        g.setColour (Palette::stopped.withAlpha (engine.song().looping() ? 0.8f : 0.4f));
        g.fillRect (a, (float) rulerArea.getBottom() - 3.0f, b - a, 3.0f);
        g.fillRect (a, (float) rulerArea.getY(), 2.0f, (float) rulerArea.getHeight());
        g.fillRect (b - 2.0f, (float) rulerArea.getY(), 2.0f, (float) rulerArea.getHeight());
    }
    g.restoreState();
}

void SongView::paintClickLane (juce::Graphics& g)
{
    const auto area = clickArea.withLeft (timeLeft);
    g.saveState();
    g.reduceClipRegion (clickArea);
    g.setColour (Palette::panel);
    g.fillRect (clickArea);
    g.setColour (Palette::line);
    g.drawHorizontalLine (clickArea.getBottom() - 1, (float) clickArea.getX(), (float) clickArea.getRight());
    g.drawVerticalLine (timeLeft - 1, (float) clickArea.getY(), (float) clickArea.getBottom());
    if (! engine.songClickEnabled())   // off: no beats to show
    {
        g.restoreState();
        return;
    }
    g.reduceClipRegion (area);
    const auto bar = song.barSamples(), beat = song.beatSamples();
    const auto barPx = (double) bar * pps, beatPx = (double) beat * pps;
    int step = 1;
    while ((double) step * barPx < 5.0 && step < 4096)
        step *= 2;
    const auto beats = beatPx >= 5.0 ? (int) (bar / beat) : 1;
    const bool on = engine.songClickOn();
    const auto tick = [&] (int64_t at, float height, float alpha)
    {
        g.setColour ((on ? Palette::text : Palette::textQuiet).withMultipliedAlpha (on ? alpha : alpha * 0.6f));
        g.fillRect ((float) xOf (at), (float) area.getCentreY() - height * 0.5f, 1.5f, height);
    };
    for (auto b = std::max<int64_t> (0, viewStart / bar / step * step); b <= (viewStart + viewSamples()) / bar + 1; b += step)
    {
        tick (b * bar, 18.0f, 0.9f);
        for (int k = 1; k < beats; ++k)
            tick (b * bar + k * beat, 8.0f, 0.55f);
    }
    g.restoreState();
}

void SongView::paintLanes (juce::Graphics& g)
{
    g.saveState();
    g.reduceClipRegion (laneArea);
    const auto n = numTracks();
    for (int t = 0; t < n; ++t)
    {
        const auto y = laneTopOf (t);
        const auto total = laneTopOf (t + 1) - y;
        g.setColour (t % 2 == 0 ? Palette::cellEmpty : Palette::panel);
        g.fillRect (laneArea.getX(), y, laneArea.getWidth(), total);
        if (t == song.selectedTrack())
        {
            g.setColour (songTrackColour (project, t).withAlpha (0.09f));
            g.fillRect (laneArea.getX(), y, laneArea.getWidth(), laneHeight);
        }
        g.setColour (Palette::line);
        g.drawHorizontalLine (y + laneHeight - 1, (float) laneArea.getX(), (float) laneArea.getRight());
        if (total > laneHeight)
        {
            g.setColour (Palette::background.withAlpha (0.35f));
            g.fillRect (laneArea.getX(), y + laneHeight, laneArea.getWidth(), total - laneHeight);
            g.setColour (Palette::line);
            for (int row = 1; row * kSubRow < total - laneHeight; ++row)
                g.drawHorizontalLine (y + laneHeight + row * kSubRow - 1, (float) laneArea.getX(), (float) laneArea.getRight());
            g.drawHorizontalLine (y + total - 1, (float) laneArea.getX(), (float) laneArea.getRight());
        }
    }

    // bar lines (beat lines when zoomed in) under the items
    const auto bar = song.barSamples(), beat = song.beatSamples();
    const auto barPx = (double) bar * pps;
    int step = 1;
    while ((double) step * barPx < 12.0 && step < 4096)
        step *= 2;
    const auto lanesBottom = std::min (laneArea.getBottom(), laneTopOf (n));
    for (auto b = std::max<int64_t> (0, viewStart / bar); b <= (viewStart + viewSamples()) / bar + 1; ++b)
    {
        if (b % step != 0)
            continue;
        g.setColour (Palette::line.brighter (0.25f));
        g.fillRect ((float) xOf (b * bar), (float) laneArea.getY(), 1.0f, (float) (lanesBottom - laneArea.getY()));
        if ((double) beat * pps >= 24.0 && step == 1)
            for (int k = 1; k < std::max (1, (int) (bar / beat)); ++k)
            {
                g.setColour (Palette::line.withAlpha (0.55f));
                g.fillRect ((float) xOf (b * bar + k * beat), (float) laneArea.getY(), 1.0f, (float) (lanesBottom - laneArea.getY()));
            }
    }

    for (const auto& item : song.items())
        if (item.track < n)
        {
            if (item.stack == 0)
                paintItem (g, item, isSelected (item.id));
            else if (const auto* st = stackOf (item.stack); st != nullptr && st->ids.front() == item.id)
                paintStack (g, *st, isSelected (item.id));
        }
    for (const auto& [id, slot] : memberSlot)
        if (const auto* member = song.find (id))
        {
            const auto r = memberRect (*member, slot.first, slot.second);
            paintItem (g, *member, isSelected (id), &r);
        }

    paintGhosts (g);
    if (const auto status = engine.songRecordStatus(); status.active || status.requested)
        for (int t = 0; t < numTracks(); ++t)
            paintRecording (g, t);
    paintCaptureSpans (g);

    if (song.items().empty() && ghosts.empty() && ! engine.songRecordStatus().active)
    {
        g.setColour (Palette::textDim);
        g.setFont (uiFont (Type::body));
        drawFitted (g, n == 0 ? "Click R to arm your first track or drag a loop here."
                              : "Click R on each track you want to record, then press Record.",
                    laneArea.reduced (20, 0).withTrimmedTop (n == 0 ? 0 : n * laneHeight / 2), juce::Justification::centred, 2);
    }
    g.restoreState();
}

void SongView::paintCaptureSpans (juce::Graphics& g)
{
    const auto status = engine.songRecordStatus();
    if (! status.active)
        return;
    const auto& spans = engine.songRecordLoops();
    if (spans.empty())
        return;
    const auto& peaks = engine.songRecordPeaks();
    const auto bin = std::max (1, engine.songRecordPeakBinSamples());
    auto now = status.start + std::max<int64_t> (status.length, (int64_t) peaks.size() * bin);
    if (status.loopLast > status.loopFirst && status.start < status.loopLast)
        now = std::min (now, status.loopLast);   // loops are captured during the first pass only
    g.saveState();
    g.reduceClipRegion (laneArea);
    for (const auto& span : spans)
    {
        int lane = -1;   // a scene's lane exists once an earlier take captured it
        for (int i = 0; i < numTracks(); ++i)
            if (project.songTracks[(size_t) i].captureScene == span.scene)
                lane = i;
        if (lane < 0)
            continue;
        const auto x0 = xOf (span.start), x1 = xOf (span.end >= 0 ? span.end : now);
        const juce::Rectangle<float> r ((float) x0, (float) laneTopOf (lane) + 4.0f, (float) std::max (3.0, x1 - x0), (float) laneHeight - 8.0f);
        g.setColour (Palette::recording.withAlpha (0.12f));
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (Palette::recording.withAlpha (0.8f));
        g.drawRoundedRectangle (r.reduced (0.7f), 5.0f, 1.2f);
    }
    g.restoreState();
}

void SongView::paintRecording (juce::Graphics& g, int track)
{
    const auto status = engine.songRecordStatus (track);
    if (! (status.active || status.requested))
        return;
    const auto& peaks = engine.songRecordPeaks (track);
    const auto bin = (double) std::max (1, engine.songRecordPeakBinSamples());
    const auto total = std::max<int64_t> (status.length, (int64_t) ((double) peaks.size() * bin));
    // A loop-region take shows the pass being recorded, inside the region.
    const auto pass = songCurrentPass (status.start, status.loopFirst, status.loopLast, total);
    const auto length = pass.length;
    const auto peakBase = (double) pass.offset;   // the pass's first sample in the take's peaks
    const auto x0 = xOf (pass.at);
    const auto x1 = std::max (x0 + 6.0, xOf (pass.at + length));
    const juce::Rectangle<float> r ((float) x0, (float) laneTopOf (status.songTrack) + 4.0f, (float) (x1 - x0), (float) laneHeight - 8.0f);
    g.saveState();
    g.reduceClipRegion (laneArea);
    juce::Path shape;
    shape.addRoundedRectangle (r, 5.0f);
    g.setColour (Palette::recording.withAlpha (0.22f));
    g.fillPath (shape);
    g.setColour (Palette::recording);
    g.strokePath (shape, juce::PathStrokeType (1.4f));
    g.reduceClipRegion (shape);
    const auto mid = r.getCentreY() + (float) kBandHeight * 0.5f, half = (r.getHeight() - (float) kBandHeight) * 0.5f;
    const auto first = std::max (0, (int) std::floor (x0)), last = (int) std::ceil (x1);
    for (int x = std::max (first, timeLeft); x < std::min (last, timeRight); ++x)
    {
        const auto s0 = peakBase + ((double) x - x0) / pps, s1 = peakBase + ((double) x + 1.0 - x0) / pps;
        const auto b0 = (size_t) std::max (0.0, std::floor (s0 / bin)), b1 = (size_t) std::max (0.0, std::floor (s1 / bin));
        float peak = 0.0f;
        for (auto b = b0; b <= b1 && b < peaks.size(); ++b)
            peak = std::max (peak, peaks[b]);
        const auto h = std::max (1.0f, std::min (1.0f, peak) * half);
        g.fillRect ((float) x, mid - h, 1.0f, h * 2.0f);
    }
    g.setColour (Palette::text);
    g.setFont (uiFont (Type::caption, true));
    g.drawText (status.active ? "REC" : "REC...", r.reduced (6.0f, 0.0f).withHeight ((float) kBandHeight), juce::Justification::centredLeft, false);
    g.restoreState();
}

void SongView::paintTrackColumn (juce::Graphics& g)
{
    g.saveState();
    g.reduceClipRegion (nameArea);
    g.setColour (Palette::panelLight);
    g.fillRect (nameArea);
    for (int t = 0; t < numTracks(); ++t)
    {
        const auto y = laneTopOf (t);
        g.setColour (Palette::line);
        g.drawHorizontalLine (y + laneHeight - 1, (float) nameArea.getX(), (float) nameArea.getRight());
        g.drawHorizontalLine (laneTopOf (t + 1) - 1, (float) nameArea.getX(), (float) nameArea.getRight());
    }
    g.setColour (Palette::line);
    g.drawVerticalLine (nameArea.getRight() - 1, (float) nameArea.getY(), (float) nameArea.getBottom());
    g.restoreState();
}

void SongView::drawWave (juce::Graphics& g, const SongItem& item, juce::Rectangle<float> wave, juce::Colour colour)
{
    const auto n = item.take != nullptr ? item.take->length() : 0;
    if (n <= 0 || wave.getHeight() <= 1.5f)
        return;
    const auto& peaks = peaksFor (item.take);
    const auto origin = xOf (item.start);
    const auto mid = wave.getCentreY(), half = wave.getHeight() * 0.5f;
    const auto x0 = (int) std::max (origin, (double) timeLeft);
    const auto x1 = (int) std::min (xOf (item.end()), (double) timeRight) + 1;
    g.setColour (colour);
    const auto perPixel = 1.0 / pps;
    for (int x = x0; x < x1; ++x)
    {
        const auto l0 = (int64_t) std::floor (((double) x - origin) * perPixel);
        const auto l1 = std::max<int64_t> (l0 + 1, (int64_t) std::floor (((double) x + 1.0 - origin) * perPixel));
        if (l1 <= 0 || l0 >= item.length)
            continue;
        float lo = 0.0f, hi = 0.0f;
        SongLayout::itemPeaks (peaks, n, item.offset, item.reverse, std::max<int64_t> (0, l0), std::min (l1, item.length), lo, hi);
        lo = std::clamp (lo * item.gain, -1.0f, 1.0f);
        hi = std::clamp (hi * item.gain, -1.0f, 1.0f);
        const auto top = mid - hi * half, bottom = mid - lo * half;
        g.fillRect ((float) x, top, 1.0f, std::max (1.0f, bottom - top));
    }
    g.setColour (colour.withMultipliedAlpha (0.37f));
    g.fillRect ((float) x0, mid, (float) std::max (0, x1 - x0), 1.0f);
}

void SongView::paintStack (juce::Graphics& g, const StackInfo& st, bool isSel)
{
    const auto r = stackRect (st);
    if (r.getRight() < (float) timeLeft || r.getX() > (float) timeRight)
        return;
    const auto base = songTrackColour (project, st.track);
    const bool open = expanded.count (st.stack) != 0;

    g.saveState();
    juce::Path shape;
    shape.addRoundedRectangle (r, 5.0f);
    g.reduceClipRegion (laneArea);
    g.setColour (base.darker (0.62));
    g.fillPath (shape);
    g.reduceClipRegion (shape);

    const auto band = r.withHeight ((float) kBandHeight);
    g.setColour (base.darker (0.15));
    g.fillRect (band);

    // the members' waveforms as thin strips, each in its source track's colour
    const auto wave = r.withTrimmedTop ((float) kBandHeight + 2.0f).reduced (0.0f, 3.0f);
    const auto count = (int) st.ids.size();
    const auto rowH = wave.getHeight() / (float) std::max (1, count);
    for (int i = 0; i < count; ++i)
        if (const auto* member = song.find (st.ids[(size_t) i]))
        {
            const auto strip = juce::Rectangle<float> (wave.getX(), wave.getY() + (float) i * rowH, wave.getWidth(), rowH);
            const auto source = member->sourceColour >= 0 ? member->sourceColour
                              : member->sourceTrack >= 0 ? member->sourceTrack : member->track;
            drawWave (g, *member, strip.reduced (0.0f, 0.5f), Palette::track (source).brighter (0.6f).withAlpha (member->muted ? 0.4f : 0.95f));
            if (i > 0)
            {
                g.setColour (juce::Colours::black.withAlpha (0.25f));
                g.fillRect (strip.getX(), strip.getY(), strip.getWidth(), 1.0f);
            }
        }

    auto text = band.withTrimmedLeft (6.0f).withTrimmedRight (6.0f);
    if (r.getWidth() >= 34.0f)
    {
        const auto t = toggleRect (r);
        juce::Path tri;
        const auto c = t.getCentre();
        if (open)
            tri.addTriangle (c.x - 4.5f, c.y - 2.5f, c.x + 4.5f, c.y - 2.5f, c.x, c.y + 3.5f);
        else
            tri.addTriangle (c.x - 2.5f, c.y - 4.5f, c.x - 2.5f, c.y + 4.5f, c.x + 3.5f, c.y);
        g.setColour (Palette::text);
        g.fillPath (tri);
        text.removeFromLeft (14.0f);
    }
    if (text.getWidth() > 12.0f)
    {
        g.setColour (Palette::text.withAlpha (1.0f));
        g.setFont (uiFont (Type::caption, true));
        g.drawText (stackLabel (st), text, juce::Justification::centredLeft, true);
    }
    g.restoreState();

    g.saveState();
    g.reduceClipRegion (laneArea);
    if (isSel)
    {
        g.setColour (Palette::selected.withAlpha (0.2f));
        g.drawRoundedRectangle (r.expanded (1.5f), 6.0f, 3.0f);
        g.setColour (Palette::selected);
        g.drawRoundedRectangle (r, 5.0f, 1.8f);
    }
    else
    {
        g.setColour (base.brighter (0.2f).withAlpha (0.75f));
        g.drawRoundedRectangle (r.reduced (0.5f), 5.0f, 1.0f);
    }
    g.restoreState();
}

void SongView::paintItem (juce::Graphics& g, const SongItem& item, bool isSel, const juce::Rectangle<float>* where)
{
    const bool compact = where != nullptr;
    auto r = compact ? *where : itemRect (item);
    if (r.getRight() < (float) timeLeft || r.getX() > (float) timeRight)
        return;
    const auto base = compact && item.sourceTrack >= 0 ? Palette::track (item.sourceColour >= 0 ? item.sourceColour : item.sourceTrack) : songTrackColour (project, item.track);
    const auto alpha = item.muted ? 0.42f : 1.0f;
    const auto n = item.take != nullptr ? item.take->length() : 0;

    g.saveState();
    juce::Path shape;
    shape.addRoundedRectangle (r, 5.0f);
    g.reduceClipRegion (laneArea);
    g.setColour (base.darker (0.62f).withAlpha (alpha));
    g.fillPath (shape);
    g.reduceClipRegion (shape);   // the rounded item shape

    const auto band = r.withHeight (compact ? 0.0f : (float) kBandHeight);
    if (! compact)
    {
        g.setColour (base.darker (0.15f).withAlpha (alpha));
        g.fillRect (band);
    }

    // waveform
    const auto wave = compact ? r.reduced (0.0f, 2.0f) : r.withTrimmedTop ((float) kBandHeight + 2.0f).reduced (0.0f, 3.0f);
    drawWave (g, item, wave, base.brighter (0.6f).withAlpha (alpha * 0.95f));

    // the take starting again (a stretched loop): dashed markers
    if (n > 0 && (double) n * pps >= 6.0)
    {
        g.setColour (Palette::text.withAlpha (0.55f * alpha));
        for (const auto at : SongLayout::repeatPoints (item.length, item.offset, n))
        {
            const auto x = (float) xOf (item.start + at);
            if (x < (float) timeLeft - 1.0f || x > (float) timeRight)
                continue;
            for (float y = band.getBottom() + 1.0f; y < r.getBottom() - 2.0f; y += 7.0f)
                g.fillRect (x, y, 1.0f, 3.5f);
        }
    }

    // fades: the dimmed corner above the curve
    const auto fade = [&] (int64_t length, bool fadeIn)
    {
        const auto w = (float) std::min ((double) length * pps, (double) r.getWidth());
        if (length <= 0 || w < 2.0f)
            return;
        juce::Path dim, line;
        const auto bottom = wave.getBottom(), top = wave.getY();
        const auto steps = std::max (2, (int) (w / 3.0f));
        for (int i = 0; i <= steps; ++i)
        {
            const auto t = (float) i / (float) steps;   // 0..1 along the fade
            const auto gain = SongItem::curve (fadeIn ? t : 1.0f - t);
            const auto x = fadeIn ? r.getX() + t * w : r.getRight() - w + t * w;
            const auto y = bottom - gain * (bottom - top);
            if (i == 0) line.startNewSubPath (x, y); else line.lineTo (x, y);
        }
        dim = line;
        dim.lineTo (fadeIn ? r.getX() + w : r.getRight() - w, top);
        dim.lineTo (fadeIn ? r.getX() : r.getRight(), top);
        dim.closeSubPath();
        g.setColour (juce::Colours::black.withAlpha (0.38f));
        g.fillPath (dim);
        g.setColour (Palette::text.withAlpha (0.7f * alpha));
        g.strokePath (line, juce::PathStrokeType (1.2f));
    };
    fade (item.fadeIn, true);
    fade (item.fadeOut, false);

    // title
    const bool showHandles = ! compact && (isSel || item.id == hoverId) && r.getWidth() >= 46.0f;   // fade handles: the item under the mouse
    auto text = band.withTrimmedLeft (6.0f).withTrimmedRight (6.0f);
    if (item.reverse && ! compact)
    {
        const auto badge = juce::Rectangle<float> (text.getRight() - 14.0f, band.getY() + 2.0f, 14.0f, 12.0f);
        if (badge.getWidth() > 0.0f && text.getWidth() > 40.0f)
        {
            g.setColour (Palette::overdubbing.withAlpha (alpha));
            g.fillRoundedRectangle (badge, 3.0f);
            g.setColour (Palette::background);
            g.setFont (uiFont (Type::caption, true));
            g.drawText ("R", badge, juce::Justification::centred, false);
            text.removeFromRight (18.0f);
        }
    }
    if (! compact && text.getWidth() > 12.0f)
    {
        g.setColour (Palette::text.withAlpha (alpha + 0.1f));
        g.setFont (uiFont (Type::caption, true));
        g.drawText (itemName (item), text, juce::Justification::centredLeft, true);
    }
    // fade handles inside the item, under the name bar
    for (const auto isIn : { true, false })
    {
        const auto h = showHandles ? fadeHandle (item, isIn) : juce::Rectangle<float>();
        if (h.isEmpty())
            continue;
        g.setColour ((isSel ? Palette::selected : Palette::text).withAlpha (0.8f * alpha));
        g.fillEllipse (h.reduced (1.5f));
    }
    g.restoreState();

    g.saveState();
    g.reduceClipRegion (laneArea);
    if (isSel)
    {
        g.setColour (Palette::selected.withAlpha (0.2f));
        g.drawRoundedRectangle (r.expanded (1.5f), 6.0f, 3.0f);
        g.setColour (Palette::selected);
        g.drawRoundedRectangle (r, 5.0f, 1.8f);
    }
    else
    {
        g.setColour (base.brighter (0.2f).withAlpha (0.75f * alpha));
        g.drawRoundedRectangle (r.reduced (0.5f), 5.0f, 1.0f);
    }
    g.restoreState();
}

void SongView::paintGhosts (juce::Graphics& g)
{
    for (const auto& gh : ghosts)
    {
        const auto x0 = (float) xOf (gh.start), x1 = (float) xOf (gh.start + gh.length);
        const juce::Rectangle<float> r (x0, (float) laneTopOf (gh.track) + 4.0f, std::max (3.0f, x1 - x0), (float) laneHeight - 8.0f);
        const auto c = songTrackColour (project, gh.track);
        g.setColour (c.withAlpha (0.28f));
        g.fillRoundedRectangle (r, 5.0f);
        juce::Path outline, dashed;
        outline.addRoundedRectangle (r, 5.0f);
        const float dashes[] { 5.0f, 4.0f };
        juce::PathStrokeType (1.6f).createDashedStroke (dashed, outline, dashes, 2);
        g.setColour (Palette::selected.withAlpha (0.9f));
        g.fillPath (dashed);
        if (r.getWidth() > 50.0f)
        {
            g.setFont (uiFont (Type::caption, true));
            g.drawText (gh.label, r.reduced (6.0f, 0.0f).withHeight ((float) kBandHeight), juce::Justification::centredLeft, true);
        }
    }
}

void SongView::paintPlayhead (juce::Graphics& g)
{
    const auto x = (int) std::lround (xOf (shownPosition));
    shownPlayX = x;
    if (x < timeLeft || x > timeRight)
        return;
    g.setColour (Palette::overdubbing);
    g.fillRect (x, rulerArea.getY(), 2, laneArea.getBottom() - rulerArea.getY());
    juce::Path flag;
    flag.addTriangle ((float) x - 5.0f, (float) rulerArea.getY(), (float) x + 7.0f, (float) rulerArea.getY(), (float) x + 1.0f, (float) rulerArea.getY() + 8.0f);
    g.fillPath (flag);
}

//==============================================================================
int SongView::edgeScroll (int x) const noexcept
{
    constexpr int zone = 30, fastest = 22;
    if (x < timeLeft + zone)
        return -std::clamp ((timeLeft + zone - x) * fastest / zone + 2, 2, fastest * 2);
    if (x > timeRight - zone)
        return std::clamp ((x - (timeRight - zone)) * fastest / zone + 2, 2, fastest * 2);
    return 0;
}

void SongView::timerCallback()
{
    homeHeld = homeHeld && juce::KeyPress::isKeyCurrentlyDown (juce::KeyPress::homeKey);
    const auto rate = engine.getSampleRate();
    if (loopSampleRate > 0.0 && rate != loopSampleRate)
        resetLoop();
    loopSampleRate = rate;
    // The engine's region is the one truth (the Oxygen Loop button and Ctrl+Alt+L land here too).
    const auto loop = engine.song().loop();
    if (! drag.range && (loopButton.getToggleState() != loop.enabled
                        || rangeFirst != loop.first || rangeLast != loop.last))
    {
        rangeFirst = loop.first;
        rangeLast = loop.last;
        loopButton.setToggleState (loop.enabled, juce::dontSendNotification);
        repaint();
    }
    engine.song().collectGarbage();
    if (numTracks() != shownTracks)
    {
        resized();
        repaint();
    }
    if (const auto status = engine.songRecordStatus(); status.active || status.requested || recordingShown)
    {
        recordingShown = status.active || status.requested;
        addAudio.setEnabled (! recordingShown);
        addInstrument.setEnabled (! recordingShown);
        repaint (laneArea);   // the take grows
        repaintHeaders();     // the armed tracks
    }
    if (++headerTick >= 3)
    {
        headerTick = 0;
        refreshStemsButton();   // a project opened, undo
        clickRow.refresh();
        if (const std::pair now { engine.songClickEnabled(), engine.songClickOn() }; std::exchange (clickShown, now) != now)
            repaint (clickArea);   // its row included
        for (int t = 0; t < shownTracks; ++t)
            headers[(size_t) t]->refresh();
    }
    // autoscroll while an item or a dropped loop is held near the left / right edge
    if (drag.moved && drag.part != Part::None && ! drag.scrub)
    {
        if (const auto step = edgeScroll (drag.last.x); step != 0 && pps > 0.0)
        {
            const auto before = viewStart;
            scrollTo (viewStart + (int64_t) ((double) step / pps));
            if (viewStart != before)
                applyDrag (drag.last.x, drag.last.y);
        }
    }
    else if (dropActive && ! ghosts.empty() && pps > 0.0)
    {
        if (const auto step = edgeScroll (dropPosition.x); step != 0)
        {
            const auto before = viewStart;
            scrollTo (viewStart + (int64_t) ((double) step / pps));
            if (viewStart != before)
            {
                computeGhosts (dropPosition, dropDescription);
                repaint();
            }
        }
    }
    const auto playing = engine.song().isPlaying();
    auto pos = engine.song().position();
    if (pendingLocate >= 0)
    {
        if (! engine.song().returning() && (playing || pos == pendingLocate))
            pendingLocate = -1;
        else
            pos = pendingLocate;   // the audio thread has not taken the locate yet, or a stop is fading out
    }
    if (pos == shownPosition)
        return;
    shownPosition = pos;
    if (playing && pendingLocate < 0 && ! drag.scrub)
        followPlayhead (pos);
    const auto x = (int) std::lround (xOf (pos));
    repaint (juce::Rectangle<int> (std::min (x, shownPlayX) - 8, rulerArea.getY(), std::abs (x - shownPlayX) + 18, laneArea.getBottom() - rulerArea.getY()));
}

void SongView::locate (int64_t sample)
{
    sample = std::max<int64_t> (0, sample);
    engine.song().locate (sample);
    pendingLocate = sample;
    shownPosition = sample;
    repaint();
}

void SongView::locateAt (double x)
{
    locate (snapped (sampleAt (x)));
}

void SongView::togglePlay()
{
    auto& sp = engine.song();
    if (sp.isPlaying())
        sp.stop();
    else
    {
        if (SongPlayer::playsFromTop (shownPosition, song.end(), stopAtEnd.getToggleState(), sp.loop()))
            locate (0);   // at the end: play again from the top
        sp.play();
    }
}

void SongView::stopAndReturn()
{
    auto& sp = engine.song();
    int64_t start = -1;
    for (const auto id : selected)
        if (const auto* item = song.find (id); item != nullptr && (start < 0 || item->start < start))
            start = item->start;
    const bool resting = sp.returning() || ! sp.isPlaying();
    const auto target = SongPlayer::returnTarget (pendingLocate >= 0 ? pendingLocate : sp.position(), resting, start, sp.loop());

    if (const auto status = engine.songRecordStatus(); status.active || status.requested)
        engine.stopSongRecord();   // the take keeps its last samples: the song stops right after them
    else
        sp.stop();
    sp.returnTo (target);
    pendingLocate = shownPosition = target;
    followPlayhead (target);
    repaint();
}

void SongView::homePressed()
{
    if (std::exchange (homeHeld, true))
        return;
    stopAndReturn();
}

void SongView::refreshStemsButton()
{
    if (stemsButton.getToggleState() == project.equalStems)
        return;
    stemsButton.setToggleState (project.equalStems, juce::dontSendNotification);
    repaint (rulerArea);
}

void SongView::songChanged()
{
    refreshStemsButton();
    if (numTracks() != shownTracks)
    {
        rebuildRows();
        resized();   // a track came or went
    }
    for (int t = 0; t < shownTracks; ++t)
        headers[(size_t) t]->refresh();
    std::erase_if (selected, [this] (int id) { return song.find (id) == nullptr; });
    for (auto it = peakCache.begin(); it != peakCache.end();)
        it = it->second.take.expired() ? peakCache.erase (it) : std::next (it);
    rebuildRows();
    if (zoomSet)
    {
        if ((contentHeight() > laneArea.getHeight()) != vbar.isVisible())
            resized();   // the scroll bar comes or goes
        else
            updateScrollBars();
    }
    repaint();
}

void SongView::setSelection (std::vector<int> ids)
{
    selected = std::move (ids);
    repaint();
}

bool SongView::isSelected (int id) const noexcept
{
    return std::find (selected.begin(), selected.end(), id) != selected.end();
}

void SongView::select (int id, bool add)
{
    if (! add)
        selected.clear();
    if (const auto it = std::find (selected.begin(), selected.end(), id); it == selected.end())
        selected.push_back (id);
    else if (add)
        selected.erase (it);
    repaint();
}

void SongView::selectGroup (const std::vector<int>& ids, bool add)
{
    if (! add)
        selected.clear();
    const bool all = std::all_of (ids.begin(), ids.end(), [this] (int id) { return isSelected (id); });
    if (add && all)
        std::erase_if (selected, [&ids] (int id) { return std::find (ids.begin(), ids.end(), id) != ids.end(); });
    else
        for (const auto id : ids)
            if (! isSelected (id))
                selected.push_back (id);
    repaint();
}

int64_t SongView::snapped (int64_t sample, bool force) const
{
    return SongLayout::snapSample (sample, song.barSamples(), song.beatSamples(), force ? SongLayout::Snap::Beat : snap);
}

//==============================================================================
void SongView::mouseDown (const juce::MouseEvent& e)
{
    grabKeyboardFocus();
    drag = {};
    hoverId = hitTest (e.getPosition()).id;
    drag.start = drag.last = e.getPosition();
    drag.viewStart = viewStart;

    if (rulerArea.contains (e.getPosition()) && e.mods.isShiftDown())
    {
        const auto recording = engine.songRecordStatus();
        if (recording.active || recording.requested)
        {
            if (onMessage) onMessage ("Stop recording before changing the loop range");
            return;
        }
        drag.range = true;
        rangeFirst = rangeLast = snapped (sampleAt ((double) e.x));
        engine.song().setLoop (rangeFirst, rangeLast, false);
        loopButton.setToggleState (false, juce::dontSendNotification);
        repaint();
        return;
    }
    if (rulerArea.contains (e.getPosition()))
    {
        drag.scrub = true;
        locateAt ((double) e.x);
        return;
    }

    if (clickArea.contains (e.getPosition()))
        return;   // the click's row is no lane

    const auto hit = hitTest (e.getPosition());
    if (laneArea.contains (e.getPosition()))
    {
        clickLane = laneAtY (e.y, false);
        clickSample = snapped (sampleAt ((double) e.x), e.mods.isShiftDown());
        if (clickLane >= 0 && clickLane != song.selectedTrack())
        {
            song.selectTrack (clickLane);   // fallback for Record when no tracks are armed
            repaintHeaders();
            repaint (laneArea);
        }
    }
    if (hit.part == Part::Toggle && ! e.mods.isPopupMenu())
    {
        if (e.getNumberOfClicks() == 1)
            if (const auto* first = song.find (hit.id))
                toggleStack (first->stack);
        return;
    }
    // a stack block stands for all its members
    const auto group = [&]
    {
        if (hit.block)
            if (const auto* first = song.find (hit.id))
                return song.stackMembers (first->stack);
        return std::vector<int> { hit.id };
    }();
    const bool groupSelected = std::all_of (group.begin(), group.end(), [this] (int id) { return isSelected (id); });
    if (e.mods.isPopupMenu())
    {
        if (hit.id != 0)
        {
            if (! groupSelected)
                selectGroup (group, false);
            showItemMenu (hit.id, hit.block);
        }
        else if (clickLane >= 0 && laneArea.contains (e.getPosition()))
            showLaneMenu (clickLane, clickSample);
        return;
    }
    if (hit.id == 0)
    {
        if (laneArea.contains (e.getPosition()) && ! e.mods.isShiftDown() && ! e.mods.isCommandDown())
        {
            selected.clear();
            repaint();
        }
        return;
    }

    if (e.mods.isShiftDown() || e.mods.isCommandDown())
    {
        selectGroup (group, true);
        if (! isSelected (hit.id))
            return;   // toggled off
        drag.addedToSelection = true;
    }
    else if (! groupSelected)
        selectGroup (group, false);

    drag.part = hit.part;
    drag.block = hit.block;
    drag.member = hit.member;
    drag.anchor = hit.id;
    drag.pressLane = laneAtY (e.y, true);
    if (hit.part == Part::Body)
    {
        for (const auto id : selected)
            if (const auto* item = song.find (id))
                drag.orig.push_back (*item);
    }
    else if (hit.block)
    {
        for (const auto id : group)   // trimming a block trims every member
            if (const auto* item = song.find (id))
                drag.orig.push_back (*item);
    }
    else if (const auto* item = song.find (hit.id))
        drag.orig.push_back (*item);
}

void SongView::applyDrag (int mx, int my)
{
    const auto it = std::find_if (drag.orig.begin(), drag.orig.end(), [this] (const SongItem& i) { return i.id == drag.anchor; });
    if (it == drag.orig.end())
        return;
    const auto& anchor = *it;
    const auto dx = (int64_t) std::llround ((double) (mx - drag.start.x) / pps) + (viewStart - drag.viewStart);   // scrolling during the drag counts
    const auto minLen = std::max<int64_t> (1, (int64_t) (4.0 / pps));

    switch (drag.part)
    {
        case Part::Body:
        {
            auto delta = snapped (anchor.start + dx) - anchor.start;
            int64_t earliest = anchor.start;
            int minTrack = anchor.track, maxTrack = anchor.track;
            for (const auto& o : drag.orig)
            {
                earliest = std::min (earliest, o.start);
                minTrack = std::min (minTrack, o.track);
                maxTrack = std::max (maxTrack, o.track);
            }
            delta = std::max (delta, -earliest);
            const auto laneDelta = drag.member ? 0   // a member stays on its stack's lane
                                               : std::clamp (laneAtY (my, true) - drag.pressLane, -minTrack, numTracks() - 1 - maxTrack);
            for (const auto& o : drag.orig)
            {
                auto moved = o;
                moved.start = o.start + delta;
                moved.track = o.track + laneDelta;
                song.update (moved);
            }
            break;
        }
        case Part::EdgeLeft:
        {
            if (drag.block)
            {
                int64_t blockStart = anchor.start, blockEnd = anchor.end();
                for (const auto& o : drag.orig)
                {
                    blockStart = std::min (blockStart, o.start);
                    blockEnd = std::max (blockEnd, o.end());
                }
                const auto target = std::clamp<int64_t> (snapped (blockStart + dx), 0, blockEnd - minLen);
                for (const auto& o : drag.orig)
                {
                    auto moved = o;
                    const bool trims = target > o.start && target <= o.end() - minLen;
                    if (trims || (target <= o.start && o.start == blockStart))
                    {
                        moved.offset = o.offset + (target - o.start);
                        moved.length = o.length - (target - o.start);
                        moved.start = target;
                    }
                    song.update (moved);
                }
                break;
            }
            auto moved = anchor;
            const auto newStart = std::clamp<int64_t> (snapped (anchor.start + dx), 0, anchor.end() - minLen);
            const auto delta = newStart - anchor.start;
            moved.start = newStart;
            moved.offset = anchor.offset + delta;
            moved.length = anchor.length - delta;
            song.update (moved);
            break;
        }
        case Part::EdgeRight:
        {
            if (drag.block)
            {
                int64_t blockStart = anchor.start, blockEnd = anchor.end();
                for (const auto& o : drag.orig)
                {
                    blockStart = std::min (blockStart, o.start);
                    blockEnd = std::max (blockEnd, o.end());
                }
                const auto target = std::max (blockStart + minLen, snapped (blockEnd + dx));
                for (const auto& o : drag.orig)
                {
                    auto moved = o;
                    if ((target < o.end() && target >= o.start + minLen) || (target >= o.end() && o.end() == blockEnd))
                        moved.length = target - o.start;
                    song.update (moved);
                }
                break;
            }
            auto moved = anchor;
            moved.length = std::max (minLen, snapped (anchor.end() + dx) - anchor.start);
            song.update (moved);
            break;
        }
        case Part::FadeIn:
        {
            auto moved = anchor;
            moved.fadeIn = std::clamp<int64_t> (anchor.fadeIn + dx, 0, anchor.length - anchor.fadeOut);
            song.update (moved);
            break;
        }
        case Part::FadeOut:
        {
            auto moved = anchor;
            moved.fadeOut = std::clamp<int64_t> (anchor.fadeOut - dx, 0, anchor.length - anchor.fadeIn);
            song.update (moved);
            break;
        }
        case Part::Toggle:
        case Part::None: break;
    }
}

void SongView::mouseDrag (const juce::MouseEvent& e)
{
    if (drag.range)
    {
        rangeLast = snapped (sampleAt ((double) e.x));
        repaint();
        return;
    }
    if (drag.scrub)
    {
        locateAt ((double) e.x);
        return;
    }
    if (drag.part == Part::None)
        return;
    drag.last = e.getPosition();
    if (! drag.moved)
    {
        if (e.getDistanceFromDragStart() < 3)
            return;
        drag.moved = true;
        drag.gesture = true;
        song.beginGesture();
        if (drag.part == Part::Body && e.mods.isAltDown())   // Option-drag: move copies, the originals stay
        {
            std::vector<SongItem> copies;
            std::vector<int> ids;
            std::map<int, int> freshStack;   // a copied stack is a new stack
            for (const auto& o : drag.orig)
                if (const auto id = song.duplicate (o.id, o.start, o.track,
                                                     o.stack != 0 && ! drag.member
                                                         ? (freshStack.try_emplace (o.stack, song.newStackId()).first->second) : -1);
                    id != 0)
                {
                    if (const auto* made = song.find (id))
                        copies.push_back (*made);
                    ids.push_back (id);
                    if (o.id == drag.anchor)
                        drag.anchor = id;
                }
            if (! copies.empty())
            {
                drag.orig = copies;
                selected = ids;
            }
        }
    }
    applyDrag (e.x, e.y);
}

void SongView::mouseUp (const juce::MouseEvent& e)
{
    if (drag.range)
    {
        setLoopRange (rangeFirst, rangeLast, true);
        drag = {};
        repaint();
        return;
    }
    if (drag.gesture)
        song.endGesture();
    if (! drag.moved && drag.part == Part::Body && ! drag.addedToSelection && ! e.mods.isPopupMenu()
        && ! e.mods.isShiftDown() && ! e.mods.isCommandDown())
    {
        if (const auto* first = song.find (drag.anchor); drag.block && first != nullptr)
            selectGroup (song.stackMembers (first->stack), false);
        else
            select (drag.anchor, false);   // a plain click inside a group picks just that item
    }
    drag = {};
    repaint();
}

void SongView::mouseExit (const juce::MouseEvent&)
{
    if (hoverId != 0)
    {
        hoverId = 0;
        repaint();
    }
}

void SongView::mouseMove (const juce::MouseEvent& e)
{
    const auto hit = hitTest (e.getPosition());
    if (hit.id != hoverId)
    {
        hoverId = hit.id;
        repaint();
    }
    switch (hit.part)
    {
        case Part::EdgeLeft:
        case Part::EdgeRight: setMouseCursor (juce::MouseCursor::LeftRightResizeCursor); break;
        case Part::Toggle:
        case Part::FadeIn:
        case Part::FadeOut:   setMouseCursor (juce::MouseCursor::PointingHandCursor); break;
        default:              setMouseCursor (juce::MouseCursor::NormalCursor); break;
    }
}

void SongView::mouseDoubleClick (const juce::MouseEvent& e)
{
    const auto hit = hitTest (e.getPosition());
    if (hit.id == 0 || hit.part == Part::Toggle)
        return;
    if (hit.block)
    {
        if (const auto* first = song.find (hit.id))
            toggleStack (first->stack);   // a stack opens into its members; edit one of those
    }
    else if (onEditItem)
        onEditItem (hit.id);
}

void SongView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (e.mods.isCommandDown() || e.mods.isCtrlDown())
    {
        setZoom (pps * std::exp ((double) (w.deltaY != 0.0f ? w.deltaY : w.deltaX) * 1.2), (double) e.x);
        return;
    }
    const bool canScrollV = contentHeight() > laneArea.getHeight();
    auto dx = w.deltaX, dy = w.deltaY;
    if (e.mods.isShiftDown() && dx == 0.0f)
    {
        dx = dy;
        dy = 0.0f;
    }
    else if (! canScrollV && dx == 0.0f)
    {
        dx = dy;
        dy = 0.0f;
    }
    if (dx != 0.0f)
        scrollTo (viewStart - (int64_t) ((double) dx * 600.0 / pps));
    if (dy != 0.0f && canScrollV)
    {
        scrollY = std::clamp (scrollY - (int) (dy * 400.0f), 0, std::max (0, contentHeight() - laneArea.getHeight()));
        updateScrollBars();
        repaint();
    }
}

void SongView::mouseMagnify (const juce::MouseEvent& e, float scaleFactor)
{
    if (scaleFactor > 0.0f)
        setZoom (pps * (double) scaleFactor, (double) e.x);
}

//==============================================================================
void SongView::splitAtPlayhead()
{
    const auto at = shownPosition;
    std::vector<int> ids;
    std::map<int, int> freshStack;   // the right halves of a whole stack are a new stack
    song.beginGesture();
    for (const auto id : std::vector<int> (selected))
        if (const auto* item = song.find (id); item != nullptr && at > item->start && at < item->end())
        {
            const auto stack = item->stack;
            const auto members = song.stackMembers (stack);
            const bool whole = stack != 0 && std::all_of (members.begin(), members.end(), [this] (int m) { return isSelected (m); });
            ids.push_back (id);
            if (const auto right = song.split (id, at); right != 0)
            {
                ids.push_back (right);
                if (whole)
                {
                    auto half = *song.find (right);
                    half.stack = freshStack.try_emplace (stack, song.newStackId()).first->second;
                    song.update (half);
                }
            }
        }
    song.endGesture();
    if (! ids.empty())
        setSelection (ids);
}

void SongView::duplicateSelection()
{
    std::vector<int> ids;
    std::set<int> doneStacks;
    song.beginGesture();
    for (const auto id : std::vector<int> (selected))
        if (const auto* item = song.find (id))
        {
            const auto members = song.stackMembers (item->stack);
            if (item->stack != 0 && std::all_of (members.begin(), members.end(), [this] (int m) { return isSelected (m); }))
            {
                // a whole stack: one copy of it, after its end
                if (! doneStacks.insert (item->stack).second)
                    continue;
                int64_t blockEnd = item->end();
                for (const auto m : members)
                    blockEnd = std::max (blockEnd, song.find (m)->end());
                const auto made = song.duplicateStack (item->stack, blockEnd);
                ids.insert (ids.end(), made.begin(), made.end());
            }
            else if (const auto made = song.duplicate (id, item->end(), -1); made != 0)
                ids.push_back (made);
        }
    song.endGesture();
    if (! ids.empty())
        setSelection (ids);
}

void SongView::copySelection()
{
    std::vector<SongItem> copies;
    for (const auto& item : song.items())   // song order, not click order
        if (isSelected (item.id))
            copies.push_back (item);
    if (copies.empty())
        return;
    clipboard = { std::move (copies), engine.clipRate() };
    clickLane = -1;   // a later click picks the paste lane
}

void SongView::cutSelection()
{
    if (selected.empty())
        return;
    copySelection();
    deleteSelection();
}

void SongView::paste (int lane, int64_t at)
{
    if (clipboard.empty())
        return;
    const auto& copies = clipboard.at (engine.clipRate());
    const auto earliest = *std::min_element (copies.begin(), copies.end(),
                                             [] (const SongItem& a, const SongItem& b) { return a.start < b.start; });
    int minTrack = earliest.track, maxTrack = earliest.track;
    for (const auto& c : copies)
    {
        minTrack = std::min (minTrack, c.track);
        maxTrack = std::max (maxTrack, c.track);
    }
    const auto target = lane >= 0 ? lane : clickLane >= 0 ? clickLane : earliest.track;
    const auto laneDelta = std::clamp (target - earliest.track, -minTrack, numTracks() - 1 - maxTrack);
    const auto delta = std::max<int64_t> (0, at) - earliest.start;
    std::vector<int> ids;
    std::map<int, int> freshStack;   // pasted stacks are new stacks
    song.beginGesture();
    for (auto c : copies)
    {
        c.start = std::max<int64_t> (0, c.start + delta);
        c.track += laneDelta;
        if (c.stack != 0)
            c.stack = freshStack.try_emplace (c.stack, song.newStackId()).first->second;
        if (const auto id = song.insert (c); id != 0)
            ids.push_back (id);
    }
    song.endGesture();
    if (! ids.empty())
        setSelection (ids);
}

void SongView::showLaneMenu (int lane, int64_t at)
{
    juce::PopupMenu m;
    m.addItem (1, "Paste item", ! clipboard.empty());
    m.addSeparator();
    m.addItem (2, juce::String::fromUTF8 ("Rename track\xe2\x80\xa6"));
    m.addItem (3, "Delete track");
    juce::Component::SafePointer<SongView> safe (this);
    m.showMenuAsync (juce::PopupMenu::Options(), [safe, lane, at] (int result)
    {
        auto* self = safe.getComponent();
        if (self == nullptr)
            return;
        if (result == 1)
            self->paste (lane, at);
        else if (result == 2)
            self->renameTrack (lane);
        else if (result == 3)
            self->deleteTrack (lane);
    });
}

void SongView::deleteSelection()
{
    song.beginGesture();
    for (const auto id : std::vector<int> (selected))
        song.remove (id);
    song.endGesture();
    selected.clear();
    repaint();
}

void SongView::toggleSelected (bool toggleReverse)
{
    if (! toggleReverse)
        return song.toggleMuted (selected);
    // all selected items follow the first one's new state
    bool state = false;
    bool first = true;
    song.beginGesture();
    for (const auto id : std::vector<int> (selected))
        if (const auto* item = song.find (id))
        {
            auto copy = *item;
            if (first)
            {
                state = ! item->reverse;
                first = false;
            }
            copy.reverse = state;
            song.update (copy);
        }
    song.endGesture();
}

void SongView::showItemMenu (int id, bool block)
{
    const auto* item = song.find (id);
    if (item == nullptr)
        return;
    const bool canSplit = shownPosition > item->start && shownPosition < item->end();
    const bool many = selected.size() > 1;
    juce::PopupMenu m;
    m.addItem (1, "Split at playhead", canSplit);
    m.addItem (2, "Duplicate");
    m.addItem (3, song.selectionMuted (selected) ? "Unmute" : "Mute");
    m.addItem (4, "Reverse", true, item->reverse);
    if (block)
        m.addItem (5, isStackExpanded (item->stack) ? "Collapse stack" : "Expand stack");
    else
        m.addItem (5, "Edit...", ! many);
    if (item->midi != nullptr)
        m.addItem (11, "Edit MIDI...", ! many && ! block);
    m.addSeparator();
   #if LOOPMIND_STEMS
    m.addItem (10, "Split stems", ! many && ! block && item->take != nullptr && item->take->length() > 0 && ! stemWorkRunning());
   #else
    m.addItem (10, "Split stems (not in this build)", false);
   #endif
    m.addSeparator();
    m.addItem (7, "Copy");
    m.addItem (8, "Cut");
    m.addItem (9, "Paste", ! clipboard.empty());
    m.addSeparator();
    m.addItem (6, many ? "Delete " + juce::String (selected.size()) + " items" : juce::String ("Delete"));
    juce::Component::SafePointer<SongView> safe (this);
    const auto stack = item->stack;
    m.showMenuAsync (juce::PopupMenu::Options(), [safe, id, block, stack] (int result)
    {
        auto* self = safe.getComponent();
        if (self == nullptr || result == 0)
            return;
        switch (result)
        {
            case 1: self->splitAtPlayhead(); break;
            case 2: self->duplicateSelection(); break;
            case 3: self->toggleSelected (false); break;
            case 4: self->toggleSelected (true); break;
            case 5:
                if (block)
                    self->toggleStack (stack);
                else if (self->onEditItem)
                    self->onEditItem (id);
                break;
            case 6: self->deleteSelection(); break;
            case 7: self->copySelection(); break;
            case 8: self->cutSelection(); break;
            case 9: self->paste (-1, self->snapped (self->shownPosition)); break;
            case 10: self->splitStems (id); break;
            case 11: self->openMidiEditor (id); break;
            default: break;
        }
    });
}

MidiEditSession* SongView::midiEdit() const
{
    auto* editor = midiWindow != nullptr ? midiWindow->getEditor() : nullptr;
    return editor != nullptr ? &editor->edit() : nullptr;
}

void SongView::openMidiEditor (int id)
{
    if (midiWindow != nullptr && midiItem == id)
    {
        midiWindow->toFront (true);
        return;
    }
    if (midiWindow != nullptr)
    {
        if (auto* open = midiWindow->getEditor())
            open->requestCloseWhenIn();   // another item: that one closes once its last edit plays, then this one opens
        juce::Component::SafePointer<SongView> safe (this);
        juce::Timer::callAfterDelay (250, [safe, id]
        {
            if (auto* self = safe.getComponent())
            {
                if (self->midiWindow == nullptr)
                    return self->openMidiEditor (id);
                self->midiWindow->toFront (true);   // it says what it waits for, and keeps the edit
                if (const auto* edit = self->midiEdit(); edit != nullptr && self->onMessage)
                    self->onMessage (edit->waitingNote());
            }
        });
        return;
    }
    juce::String error;
    auto target = MidiEditTarget::forSongItem (engine, song, id, error);
    if (target == nullptr)
    {
        if (onMessage) onMessage (error);
        return;
    }
    auto editor = std::make_unique<MidiEditor> (std::move (target));
    editor->onEdited = [this] { if (onProjectEdited) onProjectEdited(); };
    editor->edit().keepOriginal = [this, id] { return ! onKeepItem || onKeepItem (id); };
    auto* editorPtr = editor.get();
    auto window = std::make_unique<MidiEditWindow> ("LoopMind - Edit MIDI", editor.release());
    auto* windowPtr = window.get();
    juce::Component::SafePointer<SongView> safe (this);
    editorPtr->onClose = [safe, windowPtr]
    {
        juce::MessageManager::callAsync ([safe, windowPtr]
        {
            if (auto* self = safe.getComponent())
                if (self->midiWindow.get() == windowPtr)
                {
                    self->midiWindow.reset();
                    self->midiItem = 0;
                }
        });
    };
    midiWindow = std::move (window);
    midiItem = id;
    midiWindow->centreAroundComponent (getTopLevelComponent(), midiWindow->getWidth(), midiWindow->getHeight());
    midiWindow->setVisible (true);
    midiWindow->toFront (true);
    editorPtr->grabKeyboardFocus();
}

bool SongView::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const auto code = key.getKeyCode();
    if (mods.isCommandDown())
    {
        if (code == 'Z' || code == 'Y') return false;   // MainComponent owns project history
        if (code == 'D') { duplicateSelection(); return true; }
        if (code == 'C') { copySelection(); return true; }
        if (code == 'X') { cutSelection(); return true; }
        if (code == 'V') { paste (-1, snapped (shownPosition)); return true; }
        return false;
    }
    if (mods.isAnyModifierKeyDown() && ! mods.isShiftDown())
        return false;
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) { deleteSelection(); return true; }
    if (code == juce::KeyPress::spaceKey) { togglePlay(); return true; }
    if (code == juce::KeyPress::homeKey) { homePressed(); return true; }
    if (code == 'S' && ! mods.isShiftDown()) { splitAtPlayhead(); return true; }
    return false;
}

//==============================================================================
bool SongView::parse (const juce::var& d, juce::String& kind, int& track, int& scene)
{
    if (! d.isObject())
        return false;
    kind = d.getProperty ("kind", {}).toString();
    track = (int) d.getProperty ("track", -1);
    scene = (int) d.getProperty ("scene", -1);
    if (kind == "clip")
        return track >= 0 && track < kMaxTracks && scene >= 0 && scene < kMaxScenes;
    return kind == "scene" && scene >= 0 && scene < kMaxScenes;
}

bool SongView::computeGhosts (juce::Point<int> p, const juce::var& description)
{
    ghosts.clear();
    if (clickArea.contains (p))
        return false;   // the click's row takes no loops
    juce::String kind;
    int track = 0, scene = 0;
    if (! parse (description, kind, track, scene))
        return false;
    const auto lane = laneArea.contains (p) ? laneAtY (p.y, false) : -1;
    const auto mouse = p.x < timeLeft ? viewStart : sampleAt ((double) p.x);
    const auto at = SongLayout::placeDrop (lane, song.selectedTrack(), numTracks(), mouse, song.barSamples(), song.beatSamples(), snap);
    const auto label = [this, scene] (int t) { return song.sourceTitle (t, scene); };   // as the dropped item reads
    if (kind == "clip")
    {
        if (const auto len = song.clipLength (track, scene); len > 0)
            ghosts.push_back ({ at.track, at.start, len, label (track) });
    }
    else if (const auto longest = song.sceneLength (scene); longest > 0)
    {
        int loops = 0;
        for (int t = 0; t < engine.transport().numTracks.load(); ++t)
            if (song.clipLength (t, scene) > 0)
                ++loops;
        if (lane >= 0)
        {
            // a scene dropped on a lane: all its loops as one stack on that lane
            auto name = project.sceneNames[(size_t) scene];
            if (name.isEmpty())
                name = "Scene " + juce::String (scene + 1);
            ghosts.push_back ({ at.track, at.start, longest, name + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (loops) + (loops == 1 ? " loop" : " loops"), true });
        }
        else
        {
            const auto lanes = song.sceneLanes (scene);
            for (int t = 0; t < kMaxTracks; ++t)
                if (lanes[(size_t) t] >= 0)
                    ghosts.push_back ({ lanes[(size_t) t], at.start, longest, label (t) });
        }
    }
    return ! ghosts.empty();
}

bool SongView::loopDragOver (const juce::var& what, juce::Point<int> screenPos)
{
    const auto p = getLocalPoint (nullptr, screenPos);
    juce::String kind;
    int t = 0, s = 0;
    if (! isShowing() || ! getLocalBounds().contains (p) || ! parse (what, kind, t, s))
    {
        loopDragExit();
        return false;
    }
    dropActive = true;
    dropDescription = what;
    dropPosition = p;
    computeGhosts (p, what);
    repaint();
    return true;
}

void SongView::loopDragExit()
{
    if (! dropActive && ghosts.empty())
        return;
    dropActive = false;
    ghosts.clear();
    repaint();
}

void SongView::addLoopAtPlayhead (int track, int scene)
{
    const auto at = SongLayout::placeDrop (-1, song.selectedTrack(), numTracks(), engine.song().position(),
                                           song.barSamples(), song.beatSamples(), snap);
    const auto id = song.addClip (track, scene, at.track, at.start);
    if (id == 0)
    {
        if (onMessage) onMessage ("Select a recorded loop to add it to Multitrack");
        return;
    }
    if (onWorking) onWorking (WorkFocus::DropOnSong);
    setSelection ({ id });
    followPlayhead (at.start);
    grabKeyboardFocus();
}

bool SongView::loopDrop (const juce::var& what, juce::Point<int> screenPos)
{
    const auto p = getLocalPoint (nullptr, screenPos);
    juce::String kind;
    int track = 0, scene = 0;
    dropActive = false;
    if (! isShowing() || ! getLocalBounds().contains (p) || ! parse (what, kind, track, scene))
    {
        loopDragExit();
        return false;
    }
    const bool ok = computeGhosts (p, what);
    const auto drop = ghosts;
    ghosts.clear();
    if (ok)
    {
        if (onWorking) onWorking (WorkFocus::DropOnSong);
        std::vector<int> ids;
        if (kind == "clip")
        {
            if (const auto id = song.addClip (track, scene, drop.front().track, drop.front().start); id != 0)
                ids.push_back (id);
        }
        else if (drop.front().stack)
            ids = song.addSceneStack (scene, drop.front().track, drop.front().start);
        else
            ids = song.addScene (scene, drop.front().start);
        if (! ids.empty())
            setSelection (ids);
    }
    repaint();
    return ok;
}
//==============================================================================
// Split stems
namespace
{
/** A job being cancelled finishes on its own thread: stopping it never holds the message thread. */
void retire (std::unique_ptr<StemJob> job)
{
    if (job == nullptr)
        return;
    job->cancel();
    std::thread ([j = std::move (job)] () mutable { j.reset(); }).detach();
}

void retire (std::unique_ptr<StemModelFile::Download> download)
{
    if (download == nullptr)
        return;
    download->cancel();
    std::thread ([d = std::move (download)] () mutable { d.reset(); }).detach();
}
} // namespace

void SongView::splitStems (int id)
{
    if (stemWorkRunning())
        return;
    const auto* item = song.find (id);
    if (item == nullptr || item->take == nullptr || item->take->length() <= 0)
        return;
   #if LOOPMIND_STEMS
    if (StemModelFile::isInstalled())
    {
        beginSplit (id);
        return;
    }
    juce::Component::SafePointer<SongView> safe (this);
    juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                      .withIconType (juce::MessageBoxIconType::QuestionIcon)
                                      .withTitle ("Split stems")
                                      .withMessage ("Stem splitting needs a one-time 84 MB download (the Demucs model). Download now?")
                                      .withButton ("Download")
                                      .withButton ("Cancel")
                                      .withAssociatedComponent (this),
                                  [safe, id] (int result)
                                  {
                                      if (auto* self = safe.getComponent(); self != nullptr && result == 1 && ! self->stemWorkRunning())
                                          self->beginModelDownload (id);
                                  });
   #else
    if (onMessage)
        onMessage ("Split stems is not in this build");
   #endif
}

void SongView::beginModelDownload (int id)
{
    stemPanel->set ("Downloading the Demucs model", 0.0f);
    stemPanel->setVisible (true);
    stemPanel->toFront (false);
    juce::Component::SafePointer<SongView> safe (this);
    modelDownload = std::make_unique<StemModelFile::Download> (
        StemModelFile::Download::Spec(),
        [safe] (double fraction, juce::int64, juce::int64)
        {
            if (auto* self = safe.getComponent())
                self->stemPanel->set ("Downloading the Demucs model", (float) fraction);
        },
        [safe, id] (bool ok, const juce::String& error)
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            retire (std::move (self->modelDownload));
            if (ok && self->song.find (id) != nullptr)
                self->beginSplit (id);
            else
                self->stemFailed (ok ? juce::String ("The item is gone") : "Could not download the stem model: " + error);
        });
    modelDownload->start();
}

void SongView::beginSplit (int id)
{
   #if LOOPMIND_STEMS
    const auto* item = song.find (id);
    if (item == nullptr || item->take == nullptr)
        return;
    stemPanel->set ("Loading model", 0.0f);
    stemPanel->setVisible (true);
    stemPanel->toFront (false);
    juce::Component::SafePointer<SongView> safe (this);
    stemJob = std::make_unique<StemJob> (
        item->take, engine.clipRate(), makeDemucsSeparator (StemModelFile::path()),
        [safe] (float fraction, const juce::String& phase)
        {
            if (auto* self = safe.getComponent())
                self->stemPanel->set (phase, fraction);
        },
        [safe, id, rate = engine.clipRate()] (StemResult result)
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            if (std::abs (self->engine.clipRate() - rate) > 0.5)
                self->stemFailed ("Sample rate changed during the split - split the item again");
            else
                self->finishSplit (id, result);
        },
        [safe] (const juce::String& why)
        {
            if (auto* self = safe.getComponent())
                self->stemFailed (why);
        });
    stemJob->start();
   #else
    juce::ignoreUnused (id);
   #endif
}

void SongView::finishSplit (int id, const StemResult& result)
{
    retire (std::move (stemJob));
    stemPanel->setVisible (false);
    const auto ids = song.addStems (id, result.takes);
    if (ids.empty())
    {
        if (onMessage)
            onMessage ("The item changed while it was split: nothing was added");
        return;
    }
    if (const auto* first = song.find (ids.front()))
        setStackExpanded (first->stack, true);
    setSelection (ids);
    if (onMessage)
        onMessage ("Split into Drums, Bass, Vocals, Other");
}

void SongView::stemFailed (const juce::String& why)
{
    retire (std::move (stemJob));
    retire (std::move (modelDownload));
    stemPanel->setVisible (false);
    if (onMessage)
        onMessage (why);
}

void SongView::cancelStemWork()
{
    retire (std::move (stemJob));
    retire (std::move (modelDownload));
    stemPanel->setVisible (false);
}

//==============================================================================
// Audio files dropped from the desktop
namespace
{
bool isAudioFile (const juce::String& path)
{
    static const char* const extensions[] { "wav", "aif", "aiff", "flac", "ogg", "mp3", "m4a" };
    const auto ext = juce::File (path).getFileExtension().trimCharactersAtStart (".").toLowerCase();
    return std::any_of (std::begin (extensions), std::end (extensions), [&ext] (const char* e) { return ext == e; });
}
} // namespace

bool SongView::isInterestedInFileDrag (const juce::StringArray& files)
{
    return std::any_of (files.begin(), files.end(), [] (const juce::String& f) { return isAudioFile (f); });
}

void SongView::fileDragEnter (const juce::StringArray&, int, int)
{
    filesOver = true;
    repaint();
}

void SongView::fileDragExit (const juce::StringArray&)
{
    filesOver = false;
    repaint();
}

void SongView::filesDropped (const juce::StringArray& dropped, int x, int y)
{
    filesOver = false;
    repaint();
    if (clickArea.contains (x, y))
        return;   // the click's row takes no audio
    if (dropLoader != nullptr)
    {
        if (onMessage)
            onMessage ("Still loading the last files you dropped");
        return;
    }
    juce::StringArray files;
    for (const auto& f : dropped)
        if (isAudioFile (f))
            files.add (f);
    if (files.isEmpty())
        return;
    if (onWorking) onWorking (WorkFocus::FilesOnSong);
    const auto lane = laneArea.contains (x, y) ? laneAtY (y, false) : -1;
    const auto mouse = x < timeLeft ? viewStart : sampleAt ((double) x);
    const auto at = SongLayout::placeDrop (lane, song.selectedTrack(), numTracks(), mouse, song.barSamples(), song.beatSamples(), snap);
    juce::Component::SafePointer<SongView> safe (this);
    dropLoader = std::make_unique<DropLoader> (files, engine.clipRate(), at.track, at.start,
                                               [safe] { if (auto* self = safe.getComponent()) self->finishDrop(); });
    if (onMessage)
        onMessage (files.size() == 1 ? "Loading " + juce::File (files[0]).getFileName() : "Loading " + juce::String (files.size()) + " files");
    dropLoader->startThread();
}

void SongView::finishDrop()
{
    if (dropLoader == nullptr)
        return;
    auto loader = std::move (dropLoader);
    loader->stopThread (-1);   // it has only its last line left to run
    if (std::abs (engine.clipRate() - loader->engineRate) > 0.5)
    {
        if (onMessage)
            onMessage ("Sample rate changed during import - drop the files again");
        return;
    }
    std::vector<int> ids;
    if (! loader->loaded.empty())
    {
        song.beginGesture();
        auto at = loader->start;
        for (const auto& l : loader->loaded)
        {
            SongItem item;
            item.take = l.take;
            item.track = loader->track;
            item.start = at;
            item.length = l.take->length();
            item.name = l.name;
            item.gain = 1.0f;
            if (const auto id = song.insert (item); id != 0)
                ids.push_back (id);
            at += l.take->length();
        }
        song.endGesture();
    }
    if (! ids.empty())
        setSelection (ids);
    if (onMessage)
    {
        if (loader->problems.isEmpty())
            onMessage (ids.size() == 1 ? "Added " + loader->loaded.front().name : "Added " + juce::String ((int) ids.size()) + " files");
        else
            onMessage (loader->problems.joinIntoString ("; "));
    }
}

void SongView::paintOverChildren (juce::Graphics& g)
{
    if (laneDragFrom >= 0 && std::max (laneDragFrom, laneDragTo) < numTracks())
    {
        const auto left = (float) nameArea.getX(), width = (float) (laneArea.getRight() - nameArea.getX());
        const auto top = (float) laneTopOf (laneDragFrom), bottom = (float) laneTopOf (laneDragFrom + 1);
        g.saveState();
        g.reduceClipRegion (nameArea.getUnion (laneArea));
        g.setColour (Palette::accent.withAlpha (0.12f));
        g.fillRect (left, top, width, bottom - top);
        if (laneDragTo != laneDragFrom)
        {
            g.setColour (Palette::accent);
            const auto y = juce::jlimit ((float) laneArea.getY(), (float) laneArea.getBottom() - 3.0f,
                                         (float) laneTopOf (laneDragTo > laneDragFrom ? laneDragTo + 1 : laneDragTo) - 1.5f);
            g.fillRoundedRectangle (left + 3.0f, y, width - 6.0f, 3.0f, 1.5f);
        }
        g.restoreState();
    }
    if (! filesOver)
        return;
    g.setColour (Palette::accent.withAlpha (0.7f));
    g.drawRoundedRectangle (laneArea.toFloat().reduced (1.0f), 6.0f, 2.0f);
}
} // namespace lm

namespace lm
{
void SongView::resetLoop()
{
    rangeFirst = rangeLast = 0;
    engine.song().setLoop (0, 0, false);
    loopButton.setToggleState (false, juce::dontSendNotification);
    repaint();
}

void SongView::toggleLoop()
{
    const auto loop = engine.song().loop();
    if (! loop.enabled && loop.first == loop.last)
    {
        if (onMessage) onMessage ("Shift-drag the ruler to set a loop range");
        loopButton.setToggleState (false, juce::dontSendNotification);
        return;
    }
    setLoopRange (loop.first, loop.last, ! loop.enabled);
}

void SongView::setLoopRange (int64_t first, int64_t last, bool enabled)
{
    const auto recording = engine.songRecordStatus();
    if (recording.active || recording.requested)
    {
        if (onMessage) onMessage ("Stop recording before changing the loop range");
        const auto loop = engine.song().loop();
        rangeFirst = loop.first;
        rangeLast = loop.last;
        loopButton.setToggleState (loop.enabled, juce::dontSendNotification);
        repaint();
        return;
    }
    rangeFirst = std::max<int64_t> (0, std::min (first, last));
    rangeLast = std::max<int64_t> (0, std::max (first, last));
    engine.song().setLoop (rangeFirst, rangeLast, enabled);
    loopButton.setToggleState (engine.song().looping(), juce::dontSendNotification);
    repaint();
}
}
