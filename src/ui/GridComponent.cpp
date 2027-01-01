#include "GridComponent.h"
#include "ScrollReveal.h"
#include "LoopMindLookAndFeel.h"
#include "VolumeSlider.h"
#include "../model/MidiTakes.h"
#include "../model/SceneMerge.h"
#include "../model/SceneState.h"

namespace lm
{
namespace
{
    juce::Colour stateColour (ClipState s)
    {
        switch (s)
        {
            case ClipState::Empty:       return Palette::cellEmpty;
            case ClipState::ArmedRecord: return Palette::recording;
            case ClipState::Recording:   return Palette::recording;
            case ClipState::Playing:     return Palette::playing;
            case ClipState::Overdubbing: return Palette::overdubbing;
            case ClipState::Stopped:     return Palette::stopped;
        }
        return Palette::cellEmpty;
    }

    juce::String stateLabel (ClipState s, Pending p, const SlotStatus& st, bool muted, uint8_t mutePending)
    {
        if (st.waitingForBuffers.load()) return "NO BUFFER YET";
        if (st.undoPending.load())       return "UNDO...";
        if (p == Pending::Play)      return "QUEUED";
        if (p == Pending::Stop)      return "STOPPING";
        if (p == Pending::EndRecord) return "CLOSING";
        switch (s)
        {
            case ClipState::Empty:       return "";
            case ClipState::ArmedRecord: return "ARMED";
            case ClipState::Recording:   return "REC";
            case ClipState::Playing:
                if (mutePending == 1) return "MUTING...";
                if (mutePending == 2) return "UNMUTING...";
                return muted ? "MUTED" : "PLAY";
            case ClipState::Overdubbing: return "DUB";
            case ClipState::Stopped:     return "STOP";
        }
        return "";
    }
}

/** One member of an expanded loop stack, under its cell: its source track, volume, pan and mute
    (the SONG stack's member controls). */
struct GridComponent::StackStrip : juce::Component
{
    StackStrip (GridComponent& g, int t, int s, int i) : grid (g), track (t), scene (s), index (i)
    {
        configureTrackVolumeSlider (volume);
        volume.setPopupDisplayEnabled (true, false, nullptr);
        volume.setTooltip ("This loop's volume in the stack (double-click for 0 dB)");
        volume.onValueChange = [this] { edit(); };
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
        pan.onValueChange = [this] { edit(); };
        addAndMakeVisible (pan);

        mute.setClickingTogglesState (true);
        mute.setColour (juce::TextButton::buttonOnColourId, Palette::muted);
        mute.setColour (juce::TextButton::textColourOnId, Palette::background);
        mute.setTooltip ("Mute this loop of the stack");
        mute.onClick = [this] { edit(); };
        addAndMakeVisible (mute);

        for (auto* c : getChildren())
            c->setWantsKeyboardFocus (false);
    }

    ~StackStrip() override { pan.setLookAndFeel (nullptr); }

    void edit()
    {
        if (! updating)
            grid.memberEdited (track, scene, index, VolumeLaw::faderToGain (volume.getValue()),
                               (float) (pan.getValue() / 100.0), mute.getToggleState());
    }

    void refresh (const LoopStackMember& m)
    {
        const juce::ScopedValueSetter<bool> quiet (updating, true);
        name = m.name.isNotEmpty() ? m.name : "Loop " + juce::String (index + 1);
        colour = m.sourceTrack >= 0 ? Palette::track (m.sourceTrack) : Palette::textDim;
        if (! volume.isMouseButtonDown())
            volume.setValue (VolumeLaw::gainToFader (m.volume), juce::dontSendNotification);
        if (! pan.isMouseButtonDown())
            pan.setValue ((double) m.pan * 100.0, juce::dontSendNotification);
        mute.setToggleState (m.muted, juce::dontSendNotification);
        setTitle (name);
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (Palette::line);
        g.drawHorizontalLine (getHeight() - 1, 6.0f, (float) getWidth() - 6.0f);
        g.setColour (colour);
        g.fillRoundedRectangle (juce::Rectangle<float> (6.0f, 6.0f, 3.0f, (float) getHeight() - 12.0f), 1.5f);
        g.setColour (mute.getToggleState() ? Palette::textQuiet : Palette::text);
        g.setFont (uiFont (Type::caption, true));
        drawFitted (g, name, nameArea, juce::Justification::centredLeft, 1);
    }

    void resized() override
    {
        // one row, as a SONG stack member: name, volume, pan, M
        auto r = getLocalBounds().withTrimmedLeft (14).withTrimmedRight (6);
        nameArea = r.removeFromLeft (juce::jlimit (60, 120, r.getWidth() * 2 / 5));
        mute.setBounds (r.removeFromRight (22).withSizeKeepingCentre (22, 20));
        r.removeFromRight (4);
        pan.setBounds (r.removeFromRight (24).withSizeKeepingCentre (24, 24));
        r.removeFromRight (4);
        volume.setBounds (r.withSizeKeepingCentre (r.getWidth(), 22));
    }

    GridComponent& grid;
    const int track, scene, index;
    bool updating = false;
    juce::String name;
    juce::Colour colour { Palette::textDim };
    juce::Rectangle<int> nameArea;
    juce::Slider volume { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Slider pan { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::TextButton mute { "M" };
};

GridComponent::GridComponent (Engine& e, ProjectInfo& info) : engine (e), project (info)
{
    for (int t = 0; t < kMaxTracks; ++t)
    {
        headers[(size_t) t] = std::make_unique<TrackHeader> (engine, project, t);
        headers[(size_t) t]->onEdited = [this] { if (onProjectEdited) onProjectEdited(); };
        headers[(size_t) t]->onEditFx = [this, t] { if (onEditTrackFx) onEditTrackFx (t); };
        headers[(size_t) t]->onEditVocals = [this, t] { if (onEditTrackVocals) onEditTrackVocals (t); };
        headers[(size_t) t]->onVocalsChanged = [this, t] { if (onTrackVocalsChanged) onTrackVocalsChanged (t); };
        headers[(size_t) t]->onDuplicate = [this, t] { if (onDuplicateTrack) onDuplicateTrack (t); };
        headers[(size_t) t]->onDelete = [this, t] { if (onDeleteTrack) onDeleteTrack (t); };
        headers[(size_t) t]->onInputChosen = [this] (int channel, bool stereo)
        {
            if (onTrackInputChosen) onTrackInputChosen (channel, stereo);
        };
        headers[(size_t) t]->onDragRow = [this, t] (juce::Point<int> position, bool ended) { dragRow (t, position, ended); };
        addChildComponent (*headers[(size_t) t]);
    }

    // the same new live track as the board's FUNCTION 1 (Engine::addTrack): selected, monitored,
    // with the live input track's sound
    addAudio.onClick = [this] { engine.postAction (Action::AddTrack); };
    addInstrument.onClick = [this] { headers[(size_t) slots.nearest (0)]->addInstrumentTrack(); };
    addClick.onClick = [this]
    {
        engine.addClickTrack();
        refresh();
        if (onProjectEdited) onProjectEdited();
    };
    addAndMakeVisible (addClick);
    clickRow.onEdited = [this] { if (onProjectEdited) onProjectEdited(); };
    clickRow.onDelete = [this]
    {
        engine.removeClickTrack();
        refresh();
        if (onProjectEdited) onProjectEdited();
    };
    addChildComponent (clickRow);
    addScene.onClick = [this] { setGridSize (numTracks, numScenes + 1); };
    removeScene.onClick = [this]
    {
        if (numScenes > 1 && columnIsEmpty (numScenes - 1)) setGridSize (numTracks, numScenes - 1);
        else if (onError) onError ("Clear the last scene's clips before removing it.");
    };
    // Of these only + Scene is visible. The menus act on the clicked row or scene.
    for (auto* b : { &addScene, &removeScene })
    {
        b->setWantsKeyboardFocus (false);
        b->setComponentID ("compact-control");
        addChildComponent (b);
    }
    addAndMakeVisible (addAudio);
    addAndMakeVisible (addInstrument);
    addScene.setVisible (true);
    sceneSwitchButton.setWantsKeyboardFocus (false);
    sceneSwitchButton.setComponentID ("compact-control");
    sceneSwitchButton.setTooltip ("Scene switch: when a launched scene takes over - at the end of the playing scene's loop, or immediately");
    sceneSwitchButton.onClick = [this] { showSceneSwitchMenu(); };
    addAndMakeVisible (sceneSwitchButton);
    refreshSceneSwitch();
    addScene.setTooltip ("Add a scene (right-click a scene: remove the last one)");
    removeScene.setTooltip ("Remove last scene");
}

GridComponent::~GridComponent()
{
    importPool.removeAllJobs (true, 10000);
    strips.clear();
}

GridComponent::Occupancy GridComponent::occupancy (int t, int s) const
{
    const auto& st = engine.slotStatus (t, s);
    switch (st.getState())
    {
        case ClipState::Empty:       return Occupancy::Empty;
        case ClipState::ArmedRecord:
        case ClipState::Recording:
        case ClipState::Overdubbing: return Occupancy::Busy;
        case ClipState::Playing:
        case ClipState::Stopped:     return st.capturing.load() ? Occupancy::Busy : Occupancy::Occupied;
    }
    return Occupancy::Busy;
}

void GridComponent::confirmReplace (const juce::String& question, std::function<void()> onReplace)
{
    juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                      .withIconType (juce::MessageBoxIconType::QuestionIcon)
                                      .withTitle ("Replace clip?")
                                      .withMessage (question)
                                      .withButton ("Replace")
                                      .withButton ("Cancel")
                                      .withAssociatedComponent (this),
                                  [onReplace] (int result) { if (result == 1 && onReplace) onReplace(); });
}

void GridComponent::dropClip (Cell from, Cell to, bool copy)
{
    if (occupancy (to.track, to.scene) == Occupancy::Busy)
    {
        if (onError) onError ("That slot is recording or overdubbing - not replaced.");
        return;
    }

    juce::String error, note;
    if (! LoopStacks::dropLoop (engine, project, from.track, from.scene, to.track, to.scene, copy, error, &note))
    {
        if (onError) onError (error);
        return;
    }
    if (note.isNotEmpty() && onError)
        onError (note);   // a move that became a copy
    post (Command::Type::Select, to.track, to.scene);
    if (onProjectEdited) onProjectEdited();
}

void GridComponent::importInBackground (Cell target, const juce::File& file)
{
    const auto rate = engine.clipRate();
    const auto maxLen = (int64_t) (engine.getMaxClipSeconds() * rate);
    juce::Component::SafePointer<GridComponent> safe (this);

    ++importsInFlight;
    importPool.addJob ([safe, target, file, rate, maxLen]
    {
        auto data = std::make_shared<std::vector<std::vector<float>>>();
        juce::String err;
        bool truncated = false;
        ProjectIO::ReadOptions opt;
        opt.maxLength = maxLen;
        opt.truncated = &truncated;
        const bool ok = ProjectIO::readAudio (file, rate, *data, err, opt);

        juce::MessageManager::callAsync ([safe, target, file, data, err, ok, truncated, rate]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            --self->importsInFlight;
            if (! ok)
            {
                if (self->onError) self->onError (err);
                return;
            }
            if (std::abs (self->engine.clipRate() - rate) > 0.5)
            {
                if (self->onError) self->onError ("Sample rate changed during import - import " + file.getFileName() + " again.");
                return;
            }
            if (self->occupancy (target.track, target.scene) == Occupancy::Busy)
            {
                if (self->onError) self->onError (file.getFileName() + ": the slot started recording - not imported.");
                return;
            }

            const float* ptrs[2] = { (*data)[0].data(), (*data)[std::min<size_t> (1, data->size() - 1)].data() };
            if (! self->engine.installClip (target.track, target.scene, ptrs, (int) data->size(), (int64_t) (*data)[0].size()))
            {
                if (self->onError) self->onError ("Not enough memory (or the engine is busy) - " + file.getFileName() + " not imported.");
                return;
            }
            self->project.clipNames[(size_t) target.track][(size_t) target.scene] = file.getFileNameWithoutExtension();
            self->project.loopStacks[(size_t) target.track][(size_t) target.scene] = nullptr;   // replaced
            if (truncated && self->onError)
                self->onError (file.getFileName() + " was longer than the max loop length and was cut to "
                               + juce::String ((double) (*data)[0].size() / rate, 0) + " s.");
            if (self->onProjectEdited) self->onProjectEdited();
            self->repaint();
        });
    });
}

void GridComponent::post (Command::Type type, int t, int s)
{
    Command c;
    c.type = type;
    c.track = t;
    c.scene = s;
    engine.post (c);
}

void GridComponent::setGridSize (int tracks, int scenes)
{
    SceneStates::setGridSize (engine, project, tracks, scenes);
}

bool GridComponent::rowIsEmpty (int t) const
{
    for (int s = 0; s < kMaxScenes; ++s)
        if (engine.slotStatus (t, s).getState() != ClipState::Empty)
            return false;
    return true;
}

bool GridComponent::columnIsEmpty (int s) const
{
    for (int t = 0; t < kMaxTracks; ++t)
        if (engine.slotStatus (t, s).getState() != ClipState::Empty)
            return false;
    return true;
}

void GridComponent::setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                                     const juce::BigInteger& activeInputs)
{
    for (auto& h : headers)
        h->setChannelNames (inputs, outputs, activeInputs);
}

void GridComponent::refresh()
{
    const auto& ts = engine.transport();
    const auto nt = ts.numTracks.load();
    const auto ns = ts.numScenes.load();
    if (nt != numTracks || ns != numScenes || ! (engine.trackSlots() == slots))
    {
        slots = engine.trackSlots();
        addAudio.setEnabled (! slots.full());
        addInstrument.setEnabled (! slots.full());
        numTracks = nt;
        numScenes = ns;
        resized();
    }

    for (int t = 0; t < numTracks; ++t)
        headers[(size_t) t]->refresh();
    if (const bool click = engine.clickTrack().exists.load(); click != clickRow.isVisible())
    {
        clickRow.setVisible (click);
        addClick.setEnabled (! click);
        resized();
        if (onLayoutChanged) onLayoutChanged();
    }
    if (clickRow.isVisible())
        clickRow.refresh();

    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
            updateWave (t, s);

    serviceStacks();
    repaint();
}

void GridComponent::updateWave (int t, int s)
{
    auto& wave = waves[(size_t) t][(size_t) s];
    const auto& slot = engine.slotStatus (t, s);
    const auto version = slot.contentVersion.load();
    if (version == wave.version)
        return;
    if (slot.getState() == ClipState::Empty)
    {
        wave.peaks.fill (0.0f);
        wave.version = version;
        return;
    }

    const auto sequence = slot.waveformSequence.load();
    if ((sequence & 1u) != 0 || slot.waveformVersion.load() != version)
        return;

    decltype (wave.peaks) next;
    for (size_t i = 0; i < next.size(); ++i)
        next[i] = slot.waveform[i].load();
    if (slot.waveformSequence.load() != sequence)
        return;

    const auto maximum = *std::max_element (next.begin(), next.end());
    const auto scale = maximum > 1.0f ? 1.0f / maximum : juce::jmax (1.0f, 0.30f / juce::jmax (0.004f, maximum));
    for (size_t i = 0; i < next.size(); ++i)
        wave.peaks[i] = juce::jmin (1.0f, next[i] * scale);
    wave.version = version;
}

float GridComponent::rowTop (int t) const
{
    auto y = (float) sceneRowHeight;
    for (int i = 0; i < t && i < kMaxTracks; ++i)
        if (slots.used (i))
            y += cellH + (float) rowExtra[(size_t) i];
    return y;
}

juce::Rectangle<float> GridComponent::cellBounds (int t, int s) const
{
    return { (float) headerWidth + (float) s * cellW, rowTop (t), cellW, cellH };
}

juce::Rectangle<float> GridComponent::stackMarkBounds (int t, int s) const
{
    // beside the state word; in a narrow cell (compact) on the name line under it, so the state stays whole
    auto r = cellBounds (t, s).reduced (4.0f).reduced (10.0f, 8.0f);
    auto top = r.removeFromTop (21.0f);
    if (top.getWidth() < 80.0f)
        return r.removeFromTop (18.0f).removeFromRight (36.0f);
    return top.removeFromRight (juce::jmin (54.0f, top.getWidth() * 0.55f));
}

juce::Rectangle<float> GridComponent::drawerBounds (int t, int s) const
{
    // under the cell, at least kDrawerWidth wide (over the empty band of the cells beside it)
    const auto c = cellBounds (t, s).reduced (4.0f, 0.0f);
    const auto width = juce::jmin ((float) getWidth() - 8.0f, juce::jmax (c.getWidth(), (float) kDrawerWidth));
    auto x = c.getX();
    if (x + width > (float) getWidth() - 4.0f)
        x = juce::jmax ((float) headerWidth, (float) getWidth() - 4.0f - width);
    return { x, c.getBottom() - 2.0f, width, (float) rowExtra[(size_t) t] - 2.0f };
}

int GridComponent::expandedHeight() const noexcept
{
    int h = 0;
    for (int t = 0; t < numTracks; ++t)
        h += rowExtra[(size_t) t];
    return h + (clickRow.isVisible() ? ClickRow::kHeight : 0);
}

juce::Rectangle<float> GridComponent::sceneBounds (int s) const
{
    return { (float) headerWidth + (float) s * cellW, 0.0f, cellW, (float) sceneRowHeight };
}

GridComponent::Cell GridComponent::cellAt (juce::Point<int> p) const
{
    if (p.x < headerWidth || p.y < sceneRowHeight)
        return {};
    const auto s = (int) ((float) (p.x - headerWidth) / cellW);
    if (s < 0 || s >= numScenes)
        return {};
    for (int t = 0; t < numTracks; ++t)
    {
        if (! slots.used (t))
            continue;
        const auto top = rowTop (t);
        if ((float) p.y >= top && (float) p.y < top + cellH)
            return { t, s };   // (the members under an expanded stack are not a cell)
    }
    return {};
}

int GridComponent::sceneHeaderAt (juce::Point<int> p) const
{
    if (p.y >= sceneRowHeight || p.x < headerWidth)
        return -1;
    const auto s = (int) ((float) (p.x - headerWidth) / cellW);
    return s >= 0 && s < numScenes ? s : -1;
}

juce::Point<int> GridComponent::minimumContentSize (int tracks, int scenes)
{
    return { minHeaderWidth + minCellWidth * scenes, sceneRowHeight + minCellHeight * tracks };
}

void GridComponent::resized()
{
    if (numTracks == 0)
    {
        slots = engine.trackSlots();
        numTracks = slots.count;
        numScenes = engine.transport().numScenes.load();
    }

    headerWidth = juce::jlimit (minHeaderWidth, 242, juce::jmin (getWidth() / 5, getWidth() - minCellWidth * numScenes));
    cellW = juce::jmax ((float) minCellWidth, (float) (getWidth() - headerWidth) / (float) juce::jmax (1, numScenes));
    cellH = juce::jlimit ((float) minCellHeight, 190.0f,
                          (float) (getHeight() - sceneRowHeight - expandedHeight()) / (float) slots.number());

    for (int t = 0; t < kMaxTracks; ++t)
    {
        auto& h = *headers[(size_t) t];
        h.setVisible (slots.used (t));
        h.setBounds (0, (int) rowTop (t), headerWidth, (int) cellH);
    }
    layoutStackStrips();
    clickRow.setHeaderWidth (juce::jmax (headerWidth, 320));   // no cells beside it: room for the level
    clickRow.setBounds (0, (int) rowTop (numTracks), getWidth(), ClickRow::kHeight);

    // Two rows beside the scene headers: what adds tracks, then the scenes' own controls.
    auto corner = juce::Rectangle<int> (0, 0, headerWidth, sceneRowHeight).reduced (4, 5);
    constexpr int gap = 2;
    const auto row = [] (juce::Rectangle<int> area, std::initializer_list<juce::Component*> buttons)
    {
        const auto width = (area.getWidth() - gap * ((int) buttons.size() - 1)) / (int) buttons.size();
        for (auto* b : buttons)
        {
            b->setBounds (b == *(buttons.end() - 1) ? area : area.removeFromLeft (width));
            area.removeFromLeft (gap);
        }
    };
    row (corner.removeFromTop ((corner.getHeight() - gap) / 2), { &addAudio, &addInstrument, &addClick });
    corner.removeFromTop (gap);
    row (corner, { &addScene, &sceneSwitchButton });
}

int GridComponent::rowAt (int y) const
{
    auto found = slots.nearest (0);
    for (int t = found; t >= 0 && (float) y >= rowTop (t); t = slots.next (t))
        found = t;
    return found;
}

void GridComponent::dragRow (int track, juce::Point<int> position, bool ended)
{
    if (auto* viewport = findParentComponentOfClass<juce::Viewport>(); viewport != nullptr && ! ended)
    {
        const auto at = viewport->getLocalPoint (this, position);
        viewport->autoScroll (at.x, at.y, 24, 12);
    }
    rowDragFrom = track;
    rowDragTo = rowAt (position.y);
    if (ended)
    {
        const auto from = rowDragFrom, to = rowDragTo;
        rowDragFrom = rowDragTo = -1;
        if (from != to && onMoveTrack)
        {
            expanded.clear();   // the stacks' rows close: their cells move
            onMoveTrack (from, to);
        }
    }
    repaint();
}

void GridComponent::paintOverChildren (juce::Graphics& g)
{
    if (rowDragFrom < 0 || ! slots.used (rowDragFrom) || ! slots.used (rowDragTo))
        return;
    const auto row = [this] (int t) { return juce::Rectangle<float> (0.0f, rowTop (t), (float) getWidth(), cellH); };
    g.setColour (Palette::accent.withAlpha (0.12f));
    g.fillRoundedRectangle (row (rowDragFrom).reduced (3.0f), 8.0f);
    if (rowDragFrom == rowDragTo)
        return;
    const auto target = row (rowDragTo);
    const auto y = rowDragTo > rowDragFrom ? target.getBottom() + (float) rowExtra[(size_t) rowDragTo] : target.getY();
    g.setColour (Palette::accent);
    g.fillRoundedRectangle (3.0f, juce::jlimit (0.0f, (float) getHeight() - 3.0f, y - 1.5f), (float) getWidth() - 6.0f, 3.0f, 1.5f);
}

void GridComponent::removeEmptyTrack (int track)
{
    if (! engine.trackUsed (track))
        return;
    if (engine.trackSlots().number() > 1 && rowIsEmpty (track))
    {
        if (onRemoveTrack) onRemoveTrack (track);
    }
    else if (onError) onError ("Clear the track's loops before removing it.");
}

void GridComponent::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    const auto& ts = engine.transport();
    const auto selScene = ts.selectedScene.load();
    const auto now = juce::Time::getMillisecondCounterHiRes() * 0.001;

    // scene launch row
    for (int s = 0; s < numScenes; ++s)
    {
        auto r = sceneBounds (s).reduced (4.0f, 6.0f);
        const bool active = s == selScene;
        g.setColour (active ? Palette::playing : Palette::panel);
        g.fillRoundedRectangle (r, 6.0f);
        if (! active)
        {
            g.setColour (Palette::line);
            g.drawRoundedRectangle (r, 6.0f, 1.0f);
        }

        juce::Path tri;
        const auto c = r.withWidth (30.0f).withSizeKeepingCentre (9.0f, 10.0f);
        tri.addTriangle (c.getX(), c.getY(), c.getX(), c.getBottom(), c.getRight(), c.getCentreY());
        g.setColour (active ? Palette::background : Palette::textDim);
        g.fillPath (tri);
        auto text = r.withTrimmedLeft (26.0f).toNearestInt().reduced (3, 0);
        if (ts.mode.load() == (int) LoopMode::Free)
        {
            // the scene's own loop: "4.25 s · 113 BPM", or free until its first loop
            const auto info = text.removeFromBottom (text.getHeight() * 2 / 5);
            const auto length = ts.sceneLength[(size_t) s].load();
            const auto sr = engine.clipRate();
            g.setFont (uiFont (Type::caption));
            g.setColour (active ? Palette::background.withAlpha (0.8f) : Palette::textDim);
            juce::String loop ("free");
            if (length > 0 && sr > 0)
            {
                loop = juce::String ((double) length / sr, 2) + " s";
                const auto withTempo = loop + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (juce::roundToInt (ts.sceneBpm[(size_t) s].load())) + " BPM";
                if (juce::GlyphArrangement::getStringWidth (uiFont (Type::caption), withTempo) <= (float) info.getWidth())
                    loop = withTempo;   // a narrow tile keeps the length: the tempo is in the transport bar
            }
            drawFitted (g, loop, info, juce::Justification::centredLeft, 1);
            g.setColour (active ? Palette::background : Palette::textDim);
        }
        g.setFont (uiFont (Type::body, active));
        drawFitted (g, project.sceneNames[(size_t) s], text, juce::Justification::centredLeft, 1);
    }

    // under a row with expanded stacks: the members' drawer below each open stack
    for (int t = 0; t < numTracks; ++t)
    {
        if (rowExtra[(size_t) t] <= 0)
            continue;
        const auto band = juce::Rectangle<float> (0.0f, rowTop (t) + cellH, (float) getWidth(), (float) rowExtra[(size_t) t]);
        g.setColour (Palette::panel);
        g.fillRect (band);
        for (const auto& [t2, s2] : expanded)
        {
            if (t2 != t)
                continue;
            const auto drawer = drawerBounds (t, s2);
            g.setColour (Palette::cellEmpty.brighter (0.06f));
            g.fillRoundedRectangle (drawer, 8.0f);
            g.setColour (Palette::line.brighter (0.25f));
            g.drawRoundedRectangle (drawer, 8.0f, 1.0f);
        }
    }

    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes && slots.used (t); ++s)
            paintCell (g, t, s, now);

    if (sceneDrag && dragTarget.valid())
    {
        g.setColour (Palette::accent);
        g.drawRoundedRectangle (cellBounds (dragTarget.track, dragTarget.scene).reduced (4.0f), 8.0f, 4.0f);
        if (pressScene >= 0)
        {
            g.setColour (Palette::accent.withAlpha (0.5f));
            g.drawRoundedRectangle (sceneBounds (pressScene).reduced (4.0f, 6.0f), 6.0f, 2.0f);
        }
    }

    if (dragging && pressCell.valid() && dragTarget.valid())
    {
        g.setColour (Palette::accent);
        g.drawRoundedRectangle (cellBounds (dragTarget.track, dragTarget.scene).reduced (4.0f), 8.0f, 4.0f);
    }
    if (fileDropTarget.valid())
    {
        g.setColour (Palette::accent);
        g.drawRoundedRectangle (cellBounds (fileDropTarget.track, fileDropTarget.scene).reduced (4.0f), 8.0f, 4.0f);
    }
}

void GridComponent::paintCell (juce::Graphics& g, int t, int s, double now)
{
    const auto& st = engine.slotStatus (t, s);
    const auto& ts = engine.transport();
    const auto state = st.getState();
    const auto pending = st.getPending();
    const auto len = st.length.load();
    const auto anchor = st.anchor.load();
    const auto pos = ts.position.load();
    const auto sr = engine.clipRate();
    const bool blinkOn = std::fmod (now, 0.5) < 0.25;

    auto r = cellBounds (t, s).reduced (4.0f);
    const bool empty = state == ClipState::Empty;
    const bool selected = t == ts.selectedTrack.load() && s == ts.selectedScene.load();
    // a playing loop on a muted track (M, a press) runs on silently: MUTED
    const bool muted = engine.trackParams (t).mute.load();
    const auto colour = state == ClipState::Playing && muted ? Palette::muted : stateColour (state);
    g.setColour (empty ? Palette::cellEmpty : Palette::cellEmpty.interpolatedWith (colour, 0.12f));
    g.fillRoundedRectangle (r, 8.0f);
    g.setColour (empty ? Palette::line : colour.withAlpha (pending != Pending::None && blinkOn ? 0.9f : 0.48f));
    g.drawRoundedRectangle (r, 8.0f, 1.0f);

    auto contents = r.reduced (10.0f, 8.0f);
    if (empty)
    {
        g.setColour (Palette::textQuiet);
        g.setFont (uiFont (Type::title));
        g.drawText ("+", contents, juce::Justification::centred);
    }
    else
    {
        auto status = contents.removeFromTop (21.0f);
        const auto* stack = LoopStacks::find (project, t, s);
        if (stack != nullptr && stack->tag == 0)
            stack = nullptr;   // not bound to this clip yet
        if (stack != nullptr)
        {
            // the stack mark: three offset tiles, the member count, open / closed (the SONG stack's triangle)
            const auto mark = stackMarkBounds (t, s);
            if (mark.getY() < status.getBottom())
                status.removeFromRight (mark.getWidth() + 2.0f);
            const bool open = isStackExpanded (t, s);
            g.setColour (open ? Palette::accent.withAlpha (0.28f) : Palette::line.brighter (0.15f));
            g.fillRoundedRectangle (mark, 5.0f);
            auto m = mark.reduced (5.0f, mark.getHeight() > 19.0f ? 3.0f : 2.0f);
            const auto icon = m.removeFromLeft (14.0f).withSizeKeepingCentre (14.0f, 13.0f);
            g.setColour (Palette::text);
            for (int i = 2; i >= 0; --i)
            {
                const auto tile = juce::Rectangle<float> (icon.getX() + (float) i * 2.0f, icon.getY() + (float) (2 - i) * 3.0f, 10.0f, 6.5f);
                g.setColour (Palette::cellEmpty);
                g.fillRoundedRectangle (tile.expanded (0.8f), 1.5f);
                g.setColour (Palette::text);
                g.drawRoundedRectangle (tile, 1.5f, 1.1f);
            }
            if (m.getWidth() >= 24.0f)   // a narrow cell keeps the icon and the count
            {
                const auto tri = m.removeFromRight (9.0f);
                juce::Path p;
                const auto c = tri.getCentre();
                if (open)
                    p.addTriangle (c.x - 4.0f, c.y - 2.0f, c.x + 4.0f, c.y - 2.0f, c.x, c.y + 3.0f);
                else
                    p.addTriangle (c.x - 2.0f, c.y - 4.0f, c.x - 2.0f, c.y + 4.0f, c.x + 3.0f, c.y);
                g.fillPath (p);
            }
            g.setFont (monoFont (Type::caption));
            drawFitted (g, juce::String ((int) stack->members.size()), m.toNearestInt(), juce::Justification::centred, 1);
        }
        g.setColour (colour.brighter (0.15f));
        g.setFont (uiFont (Type::body, true));
        drawFitted (g, stateLabel (state, pending, st, muted, ts.mutePending[(size_t) t].load()), status.toNearestInt(), juce::Justification::centredLeft, 1);

        auto details = contents.removeFromBottom (32.0f);
        const auto ring = details.removeFromRight (20.0f).withSizeKeepingCentre (16.0f, 16.0f);
        double progress = 0.0;
        if ((state == ClipState::Playing || state == ClipState::Overdubbing) && len > 0 && ts.running.load())
        {
            auto phase = (pos - anchor) % len;
            if (phase < 0) phase += len;
            progress = (double) phase / (double) len;
        }
        else if (state == ClipState::Recording && pos >= anchor && sr > 0)
        {
            const auto sceneLoop = ts.mode.load() == (int) LoopMode::Free ? ts.sceneLength[(size_t) s].load() : ts.masterLength.load();
            const auto unit = sceneLoop > 0 ? (double) sceneLoop : 4.0 * sr;
            progress = std::fmod ((double) (pos - anchor) / unit, 1.0);
        }

        g.setColour (colour.withAlpha (0.28f));
        g.drawEllipse (ring, 1.6f);
        if (progress > 0.0)
        {
            juce::Path arc;
            arc.addCentredArc (ring.getCentreX(), ring.getCentreY(), ring.getWidth() * 0.5f,
                               ring.getHeight() * 0.5f, 0.0f, 0.0f,
                               (float) progress * juce::MathConstants<float>::twoPi, true);
            g.setColour (colour);
            g.strokePath (arc, juce::PathStrokeType (1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }

        juce::String length;
        if (state == ClipState::Recording && sr > 0)
            length = juce::String ((double) juce::jmax<int64_t> (0, pos - anchor) / sr, 1) + " s";
        else if (len > 0 && sr > 0)
        {
            const TempoGrid tempo { sr, ts.bpm.load(), ts.numerator.load(), ts.denominator.load(), ts.origin.load() };
            const double bars = (double) len / tempo.barLength();
            const bool whole = std::abs (bars - std::round (bars)) < 0.02;
            length = juce::String (bars, whole ? 0 : 1) + (whole && (int) std::round (bars) == 1 ? " bar" : " bars");
        }
        g.setColour (Palette::textDim);
        const auto layers = st.layerCount.load();
        if (layers > 0 && stack == nullptr)
        {
            g.setFont (uiFont (Type::small));
            drawFitted (g, juce::String (layers) + (layers == 1 ? " layer" : " layers"), details.removeFromTop (14.0f).toNearestInt(), juce::Justification::centredLeft, 1);
        }
        // a stack's members take the room a layer count has (a stack is one layer), down to the length
        const auto stackWaves = stack != nullptr ? details.removeFromTop (details.getHeight() - 15.0f) : juce::Rectangle<float>();
        g.setFont (monoFont (Type::small));
        drawFitted (g, length, details.toNearestInt(), juce::Justification::centredLeft, 1);

        const auto& name = project.clipNames[(size_t) t][(size_t) s];
        if (name.isNotEmpty())
        {
            g.setColour (Palette::text);
            g.setFont (uiFont (Type::small, true));
            auto line = contents.removeFromTop (18.0f);
            if (stack != nullptr && stackMarkBounds (t, s).getY() >= line.getY())
                line.removeFromRight (stackMarkBounds (t, s).getWidth() + 2.0f);   // the mark sits on this line
            drawFitted (g, name, line.toNearestInt(), juce::Justification::centredLeft, 1);
        }
        if (stack != nullptr && len > 0)
        {
            paintStackMembers (g, *stack, contents.withRight (stackWaves.getRight()).withBottom (stackWaves.getBottom()).reduced (0.0f, 2.0f));
        }
        else if (len > 0 && state != ClipState::Recording)
        {
            const auto waveform = contents.reduced (0.0f, 5.0f);
            const auto& peaks = waves[(size_t) t][(size_t) s].peaks;
            const auto width = waveform.getWidth() / (float) peaks.size();
            g.setColour (Palette::track (t).withAlpha (0.88f));
            for (size_t b = 0; b < peaks.size(); ++b)
            {
                const auto height = juce::jmax (1.0f, peaks[b] * waveform.getHeight());
                g.fillRect (waveform.getX() + (float) b * width, waveform.getCentreY() - height * 0.5f,
                            juce::jmax (0.5f, width * 0.65f), height);
            }
        }
    }

    if (selected)
    {
        g.setColour (Palette::selected.withAlpha (0.16f));
        g.drawRoundedRectangle (r.expanded (2.0f), 9.0f, 3.0f);
        g.setColour (Palette::selected);
        g.drawRoundedRectangle (r, 8.0f, 1.6f);
    }
}

void GridComponent::paintStackMembers (juce::Graphics& g, const LoopStack& stack, juce::Rectangle<float> area)
{
    // each member's waveform as a thin strip in its source track's colour, dimmed when muted (as in SONG)
    auto& peaks = memberPeaks[&stack];
    if (peaks.size() != stack.members.size())
    {
        peaks.assign (stack.members.size(), {});
        for (size_t i = 0; i < stack.members.size(); ++i)
        {
            const auto& m = stack.members[i];
            if (m.audio == nullptr || m.audio->empty() || m.length <= 0)
                continue;
            auto& bins = peaks[i];
            const auto n = std::min<int64_t> (m.length, (int64_t) (*m.audio)[0].size());
            for (int64_t k = 0; k < n; ++k)
            {
                auto& b = bins[(size_t) (k * (int64_t) bins.size() / std::max<int64_t> (1, n))];
                for (const auto& ch : *m.audio)
                    b = std::max (b, std::abs (ch[(size_t) k]));
            }
            const auto top = *std::max_element (bins.begin(), bins.end());
            const auto scale = top > 1.0f ? 1.0f / top : juce::jmax (1.0f, 0.30f / juce::jmax (0.004f, top));
            for (auto& b : bins)
                b = juce::jmin (1.0f, b * scale);
        }
    }
    const auto count = (int) stack.members.size();
    if (count == 0 || area.getHeight() < 2.0f)
        return;
    const auto rowH = area.getHeight() / (float) count;
    for (int i = 0; i < count; ++i)
    {
        const auto& m = stack.members[(size_t) i];
        const auto strip = juce::Rectangle<float> (area.getX(), area.getY() + (float) i * rowH, area.getWidth(), rowH).reduced (0.0f, 0.5f);
        // a member shorter than the stack repeats on its own period: draw it at its share of the width
        const auto share = stack.length > 0 ? juce::jlimit (0.05f, 1.0f, (float) m.length / (float) stack.length) : 1.0f;
        const auto& bins = peaks[(size_t) i];
        const auto width = strip.getWidth() * share / (float) bins.size();
        g.setColour (Palette::track (m.sourceTrack >= 0 ? m.sourceTrack : i).withAlpha (m.muted ? 0.3f : 0.9f));
        for (float x0 = 0.0f; x0 < strip.getWidth() - 0.5f; x0 += strip.getWidth() * share)
            for (size_t b = 0; b < bins.size(); ++b)
            {
                const auto x = strip.getX() + x0 + (float) b * width;
                if (x >= strip.getRight())
                    break;
                const auto h = juce::jmax (1.0f, bins[b] * strip.getHeight());
                g.fillRect (x, strip.getCentreY() - h * 0.5f, juce::jmax (0.5f, width * 0.65f), h);
            }
        if (i > 0)
        {
            g.setColour (juce::Colours::black.withAlpha (0.25f));
            g.fillRect (strip.getX(), strip.getY() - 0.5f, strip.getWidth(), 1.0f);
        }
    }
}

bool GridComponent::leftViewport (const juce::MouseEvent& e) const
{
    if (auto* vp = findParentComponentOfClass<juce::Viewport>())
        return ! vp->getLocalBounds().contains (vp->getLocalPoint (this, e.getPosition()));
    return ! getLocalBounds().contains (e.getPosition());
}

void GridComponent::startExternalDrag (int track, int scene, juce::Rectangle<float> source)
{
    if (externalDrag || ! onLoopDragMove)
        return;
    auto* object = new juce::DynamicObject();
    object->setProperty ("kind", track >= 0 ? "clip" : "scene");
    object->setProperty ("track", track);
    object->setProperty ("scene", scene);
    externalWhat = juce::var (object);
    const auto scale = juce::Component::getApproximateScaleFactorForComponent (this);
    auto image = createComponentSnapshot (source.reduced (3.0f).toNearestInt(), true, scale);
    image.multiplyAllAlphas (0.75f);
    externalDrag = true;
    dragging = false;
    dragTarget = {};
    if (onLoopDragBegin)
        onLoopDragBegin (image);
    setWantsKeyboardFocus (true);
    grabKeyboardFocus();
    repaint();
}

void GridComponent::endExternalDrag (juce::Point<int> screenPos, bool drop)
{
    const auto what = externalWhat;
    externalDrag = false;
    dragging = false;
    pressCell = {};
    pressScene = -1;
    dragTarget = {};
    externalWhat = juce::var();
    setMouseCursor (juce::MouseCursor::NormalCursor);
    if (onLoopDragEnd)
        onLoopDragEnd (what, screenPos, drop);
    repaint();
}

bool GridComponent::keyPressed (const juce::KeyPress& key)
{
    if (externalDrag && key == juce::KeyPress::escapeKey)
    {
        endExternalDrag (externalPos, false);
        return true;
    }
    return false;
}

void GridComponent::mouseDown (const juce::MouseEvent& e)
{
    dragging = false;
    externalDrag = false;
    sceneDrag = false;
    pressScene = -1;
    pressCell = cellAt (e.getPosition());
    dragTarget = {};
    pressOnStackMark = pressCell.valid() && ! e.mods.isPopupMenu()
                       && LoopStacks::find (project, pressCell.track, pressCell.scene) != nullptr
                       && stackMarkBounds (pressCell.track, pressCell.scene).contains (e.position);

    if (pressCell.valid())
    {
        post (Command::Type::Select, pressCell.track, pressCell.scene);
        if (e.mods.isPopupMenu())
        {
            showCellMenu (pressCell);
            pressCell = {};
        }
        return;
    }

    const auto scene = sceneHeaderAt (e.getPosition());
    if (scene >= 0)
    {
        if (e.mods.isPopupMenu())
            showSceneMenu (scene);
        else
            pressScene = scene;   // launches on release, so the header can also be dragged to the SONG
    }
}

void GridComponent::mouseDrag (const juce::MouseEvent& e)
{
    if (externalDrag)
    {
        externalPos = e.getScreenPosition();
        const auto over = onLoopDragMove ? onLoopDragMove (externalWhat, externalPos) : false;
        setMouseCursor (over ? juce::MouseCursor::CopyingCursor : juce::MouseCursor::NormalCursor);
        return;
    }
    if (pressScene >= 0)
    {
        if (e.getDistanceFromDragStart() <= 8 || columnIsEmpty (pressScene))
            return;   // an empty scene is not dragged anywhere
        if (leftViewport (e))
        {
            sceneDrag = false;
            dragTarget = {};
            startExternalDrag (-1, pressScene, sceneBounds (pressScene));
            if (externalDrag)
                mouseDrag (e);
            return;
        }
        // over the grid: a cell takes the scene as a loop stack
        sceneDrag = true;
        dragTarget = cellAt (e.getPosition());
        setMouseCursor (dragTarget.valid() ? juce::MouseCursor::CopyingCursor : juce::MouseCursor::NormalCursor);
        repaint();
        return;
    }
    if (! pressCell.valid())
        return;
    const auto st = engine.slotStatus (pressCell.track, pressCell.scene).getState();
    if (st != ClipState::Playing && st != ClipState::Stopped)
        return;   // a clip being recorded or overdubbed is never moved (its layer would be torn)

    if (e.getDistanceFromDragStart() > 8)
        dragging = true;
    if (dragging)
    {
        if (leftViewport (e))
        {
            startExternalDrag (pressCell.track, pressCell.scene, cellBounds (pressCell.track, pressCell.scene));
            if (externalDrag)
                mouseDrag (e);
            return;
        }
        dragTarget = cellAt (e.getPosition());
        repaint();
    }
}

void GridComponent::mouseUp (const juce::MouseEvent& e)
{
    if (externalDrag)
    {
        endExternalDrag (e.getScreenPosition(), true);
        return;
    }
    if (pressScene >= 0)
    {
        const auto scene = pressScene;
        pressScene = -1;
        if (sceneDrag)
        {
            sceneDrag = false;
            dragTarget = {};
            setMouseCursor (juce::MouseCursor::NormalCursor);
            if (const auto target = cellAt (e.getPosition()); target.valid())
                dropSceneOnCell (scene, target);
            repaint();
            return;
        }
        if (sceneHeaderAt (e.getPosition()) == scene)
        {
            post (Command::Type::Select, engine.transport().selectedTrack.load(), scene);
            post (Command::Type::LaunchScene, 0, scene);
        }
        return;
    }
    if (! pressCell.valid())
        return;

    if (dragging)
    {
        const auto target = cellAt (e.getPosition());
        if (target.valid() && (target.track != pressCell.track || target.scene != pressCell.scene))
        {
            const bool copy = e.mods.isAltDown();
            const auto from = pressCell;
            switch (occupancy (target.track, target.scene))
            {
                case Occupancy::Empty: dropClip (from, target, copy); break;
                case Occupancy::Busy:
                    if (onError) onError ("That slot is recording or overdubbing - drop it somewhere else.");
                    break;
                case Occupancy::Occupied:
                {
                    juce::Component::SafePointer<GridComponent> safe (this);
                    confirmReplace ("Replace the clip in " + project.trackNames[(size_t) target.track] + " / "
                                        + project.sceneNames[(size_t) target.scene] + "?",
                                    [safe, from, target, copy] { if (auto* self = safe.getComponent()) self->dropClip (from, target, copy); });
                    break;
                }
            }
        }
    }
    else if (pressOnStackMark)
    {
        setStackExpanded (pressCell.track, pressCell.scene, ! isStackExpanded (pressCell.track, pressCell.scene));
    }
    else
    {
        post (Command::Type::Cycle, pressCell.track, pressCell.scene);   // the one-switch cycle
    }

    dragging = false;
    pressCell = {};
    dragTarget = {};
    repaint();
}

void GridComponent::mouseDoubleClick (const juce::MouseEvent&) {}

void GridComponent::renameDialog (const juce::String& title, const juce::String& current, std::function<void (juce::String)> apply)
{
    auto* w = new juce::AlertWindow (title, {}, juce::MessageBoxIconType::NoIcon);
    w->addTextEditor ("name", current);
    w->addButton ("OK", 1, juce::KeyPress (juce::KeyPress::returnKey));
    w->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    w->enterModalState (true, juce::ModalCallbackFunction::create ([w, apply] (int result)
    {
        if (result == 1)
            apply (w->getTextEditorContents ("name").trim());
    }), true);
}

void GridComponent::showCellMenu (Cell c)
{
    const auto state = engine.slotStatus (c.track, c.scene).getState();
    const bool hasClip = state == ClipState::Playing || state == ClipState::Stopped || state == ClipState::Overdubbing;

    juce::PopupMenu m;
    m.addSectionHeader (project.trackNames[(size_t) c.track] + " / " + project.sceneNames[(size_t) c.scene]);
    // a press mutes the loop (press mode MUTE): another layer is recorded from here
    if (state == ClipState::Overdubbing)
        m.addItem (9, "Finish overdub");
    else
        m.addItem (9, "Overdub (record another layer)...", state == ClipState::Playing);
    m.addSeparator();
    m.addItem (1, "Clear", state != ClipState::Empty);
    m.addItem (2, "Duplicate", hasClip);
    m.addItem (3, "Halve length", hasClip && state != ClipState::Overdubbing);
    m.addItem (4, "Double length", hasClip && state != ClipState::Overdubbing);
    m.addItem (5, "Rename...", state != ClipState::Empty);
    m.addItem (8, "Fix loop region...", state == ClipState::Playing || state == ClipState::Stopped);
    if (project.loopMidi[(size_t) c.track][(size_t) c.scene] != nullptr)
        m.addItem (13, "Edit MIDI...", state == ClipState::Playing || state == ClipState::Stopped);
    m.addSeparator();
    {
        juce::PopupMenu::Item copy ("Copy loop"), paste ("Paste loop");
        copy.itemID = 10;
        copy.isEnabled = state == ClipState::Playing || state == ClipState::Stopped;
        copy.shortcutKeyDescription = juce::KeyPress ('c', juce::ModifierKeys::commandModifier, 0).getTextDescriptionWithIcons();
        paste.itemID = 11;
        paste.isEnabled = ! clipboard.empty() && occupancy (c.track, c.scene) != Occupancy::Busy;
        paste.shortcutKeyDescription = juce::KeyPress ('v', juce::ModifierKeys::commandModifier, 0).getTextDescriptionWithIcons();
        m.addItem (copy);
        m.addItem (paste);
    }
    if (LoopStacks::find (project, c.track, c.scene) != nullptr)
        m.addItem (12, isStackExpanded (c.track, c.scene) ? "Collapse stack" : "Expand stack");
    m.addSeparator();
    m.addItem (6, "Export WAV...", hasClip);
    m.addItem (7, "Import audio file...", state == ClipState::Empty || state == ClipState::Stopped);

    m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (localAreaToGlobal (cellBounds (c.track, c.scene).toNearestInt())),
                     [this, c] (int result)
    {
        switch (result)
        {
            case 1:
                post (Command::Type::Clear, c.track, c.scene);
                project.clipNames[(size_t) c.track][(size_t) c.scene] = {};
                break;
            case 2:
            {
                juce::String error;
                if (LoopStacks::duplicateLoop (engine, project, c.track, c.scene, error) < 0 && onError)
                    onError (error);
                break;
            }
            case 3: post (Command::Type::Halve, c.track, c.scene); break;
            case 4: engine.doubleClipLength (c.track, c.scene); break;
            case 5:
                renameDialog ("Rename clip", project.clipNames[(size_t) c.track][(size_t) c.scene], [this, c] (juce::String n)
                {
                    if (project.clipNames[(size_t) c.track][(size_t) c.scene] == n) return;
                    project.clipNames[(size_t) c.track][(size_t) c.scene] = n;
                    if (onProjectEdited) onProjectEdited();
                });
                return;
            case 6:
            {
                chooser = std::make_unique<juce::FileChooser> ("Export clip as WAV",
                                                               juce::File::getSpecialLocation (juce::File::userMusicDirectory)
                                                                   .getChildFile (project.trackNames[(size_t) c.track] + " - "
                                                                                  + project.sceneNames[(size_t) c.scene] + ".wav"),
                                                               "*.wav");
                chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
                                      [this, c] (const juce::FileChooser& fc)
                {
                    const auto f = fc.getResult();
                    if (f == juce::File())
                        return;
                    juce::String err;
                    if (! ProjectIO::exportClip (engine, c.track, c.scene, f.withFileExtension ("wav"), err) && onError)
                        onError (err);
                });
                return;
            }
            case 7:
            {
                chooser = std::make_unique<juce::FileChooser> ("Import audio", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.ogg");
                chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                      [this, c] (const juce::FileChooser& fc)
                {
                    const auto f = fc.getResult();
                    if (! f.existsAsFile())
                        return;
                    switch (occupancy (c.track, c.scene))
                    {
                        case Occupancy::Empty: importInBackground (c, f); break;
                        case Occupancy::Busy:  if (onError) onError ("That slot is recording or overdubbing - not replaced."); break;
                        case Occupancy::Occupied:
                        {
                            juce::Component::SafePointer<GridComponent> safe (this);
                            confirmReplace ("Replace the clip in " + project.trackNames[(size_t) c.track] + " / "
                                                + project.sceneNames[(size_t) c.scene] + " with " + f.getFileName() + "?",
                                            [safe, c, f] { if (auto* self = safe.getComponent()) self->importInBackground (c, f); });
                            break;
                        }
                    }
                });
                return;
            }
            case 8: openRegionEditor (c); return;   // marks the project edited once it changes the loop
            case 9: post (Command::Type::Overdub, c.track, c.scene); break;
            case 10: copyLoop (c); return;
            case 11: pasteLoop (c); return;   // marks the project edited once it pasted
            case 12: setStackExpanded (c.track, c.scene, ! isStackExpanded (c.track, c.scene)); return;
            case 13: openMidiEditor (c); return;   // marks the project edited once an edit plays
            default: break;
        }
        if (result != 0 && onProjectEdited)
            onProjectEdited();
    });
}

void GridComponent::openRegionEditor (Cell c)
{
    if (regionWindow != nullptr)
    {
        auto* open = regionWindow->getEditor();
        if (open != nullptr && open->getTrack() == c.track && open->getScene() == c.scene)
        {
            regionWindow->toFront (true);
            return;
        }
        auto previous = std::move (regionWindow);   // another loop: keep that edit and close it
        if (open != nullptr)
            open->finish();
    }

    auto editor = std::make_unique<LoopRegionEditor> (engine, project, c.track, c.scene);
    if (! editor->isOpen())
    {
        if (onError) onError ("Only a playing or stopped loop can be fixed (not while it records or overdubs).");
        return;
    }
    editor->onError = onError;
    editor->onEdited = [this] { if (onProjectEdited) onProjectEdited(); };

    auto* editorPtr = editor.get();
    auto window = std::make_unique<LoopRegionWindow> ("LoopMind - Fix loop region", editor.release());
    auto* windowPtr = window.get();
    juce::Component::SafePointer<GridComponent> safe (this);
    editorPtr->onClose = [safe, windowPtr]
    {
        // never delete the window from inside its own callbacks
        juce::MessageManager::callAsync ([safe, windowPtr]
        {
            if (auto* self = safe.getComponent())
                if (self->regionWindow.get() == windowPtr)
                    self->regionWindow.reset();
        });
    };
    regionWindow = std::move (window);
    regionWindow->centreAroundComponent (getTopLevelComponent(), regionWindow->getWidth(), regionWindow->getHeight());
    regionWindow->setVisible (true);
    regionWindow->toFront (true);
}

MidiEditSession* GridComponent::midiEdit() const
{
    auto* editor = midiWindow != nullptr ? midiWindow->getEditor() : nullptr;
    return editor != nullptr ? &editor->edit() : nullptr;
}

void GridComponent::openMidiEditor (Cell c, uint8_t acceptedGaps, uint64_t askedAt)
{
    if (midiWindow != nullptr)
    {
        if (midiCell == std::make_pair (c.track, c.scene))
        {
            midiWindow->toFront (true);
            return;
        }
        if (auto* open = midiWindow->getEditor())
        {
            // another loop: that one closes once its last edit plays, then this one opens
            open->requestCloseWhenIn();
            juce::Component::SafePointer<GridComponent> safe (this);
            juce::Timer::callAfterDelay (250, [safe, c, acceptedGaps, askedAt]
            {
                if (auto* self = safe.getComponent())
                {
                    if (self->midiWindow == nullptr)
                        return self->openMidiEditor (c, acceptedGaps, askedAt);
                    self->midiWindow->toFront (true);   // it says what it waits for, and keeps the edit
                    if (const auto* edit = self->midiEdit(); edit != nullptr && self->onError)
                        self->onError (edit->waitingNote());
                }
            });
            return;
        }
    }
    juce::String error;
    auto target = MidiEditTarget::forLoop (engine, project, c.track, c.scene, error);
    if (target == nullptr)
    {
        if (onError) onError (error);
        return;
    }
    const auto revision = target->revision();
    if (revision != askedAt)
        acceptedGaps = 0;   // (an overdub while the question was open: ask about that one too)
    if (const auto loop = MidiTakes::loopClip (engine, project, c.track, c.scene); loop != nullptr && (loop->gaps & ~acceptedGaps) != 0)
    {
        const auto gaps = loop->gaps;
        juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                          .withIconType (juce::MessageBoxIconType::QuestionIcon)
                                          .withTitle ("Edit the notes of this loop?")
                                          .withMessage (midiGapQuestion (gaps))
                                          .withButton ("Edit the notes")
                                          .withButton ("Cancel")
                                          .withAssociatedComponent (this),
                                      [safe = juce::Component::SafePointer<GridComponent> (this), c, gaps, revision] (int result)
        {
            if (result == 1 && safe != nullptr)
                safe->openMidiEditor (c, gaps, revision);
        });
        return;
    }
    auto editor = std::make_unique<MidiEditor> (std::move (target), acceptedGaps);
    editor->onEdited = [this] { if (onProjectEdited) onProjectEdited(); };
    editor->edit().keepOriginal = [this, c] { return ! onKeepLoop || onKeepLoop (c.track, c.scene); };
    auto* editorPtr = editor.get();
    auto window = std::make_unique<MidiEditWindow> ("LoopMind - Edit MIDI", editor.release());
    auto* windowPtr = window.get();
    juce::Component::SafePointer<GridComponent> safe (this);
    editorPtr->onClose = [safe, windowPtr]
    {
        juce::MessageManager::callAsync ([safe, windowPtr]
        {
            if (auto* self = safe.getComponent())
                if (self->midiWindow.get() == windowPtr)
                {
                    self->midiWindow.reset();
                    self->midiCell = { -1, -1 };
                }
        });
    };
    midiWindow = std::move (window);
    midiCell = { c.track, c.scene };
    midiWindow->centreAroundComponent (getTopLevelComponent(), midiWindow->getWidth(), midiWindow->getHeight());
    midiWindow->setVisible (true);
    midiWindow->toFront (true);
    editorPtr->grabKeyboardFocus();
}

void GridComponent::showSceneMenu (int scene)
{
    juce::PopupMenu m;
    m.addItem (1, "Launch scene");
    m.addItem (2, "Rename scene...");
    m.addItem (4, "Duplicate scene", ! columnIsEmpty (scene));
    m.addItem (5, "Clear scene...", ! columnIsEmpty (scene));
    m.addItem (8, "Merge scene to one loop...", ! merging && SceneMerge::loopCount (engine, scene) >= 2);
    m.addItem (9, "Duplicate scene as one loop", ! merging && ! columnIsEmpty (scene));
    m.addSeparator();
    {
        juce::PopupMenu timing;
        const auto now = engine.sceneSwitch();
        timing.addItem (6, "At the end of the loop", true, now == SceneSwitch::LoopEnd);
        timing.addItem (7, "Immediately", true, now == SceneSwitch::Immediate);
        m.addSubMenu ("Scene switch", timing);
    }
    m.addSeparator();
    m.addItem (3, "Remove the last scene (when empty)", numScenes > 1);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (localAreaToGlobal (sceneBounds (scene).toNearestInt())),
                     [this, scene] (int result)
    {
        if (result == 1)
            post (Command::Type::LaunchScene, 0, scene);
        else if (result == 3)
            removeScene.triggerClick();
        else if (result == 4)
            duplicateScene (scene);
        else if (result == 5)
            clearScene (scene);
        else if (result == 8)
            mergeScene (scene, false);
        else if (result == 9)
            mergeScene (scene, true);
        else if (result == 6 || result == 7)
        {
            setSceneSwitch (result == 7 ? SceneSwitch::Immediate : SceneSwitch::LoopEnd);
        }
        else if (result == 2)
            renameDialog ("Rename scene", project.sceneNames[(size_t) scene], [this, scene] (juce::String n)
            {
                if (n.isNotEmpty()) project.sceneNames[(size_t) scene] = n;
                if (onProjectEdited) onProjectEdited();
            });
    });
}

void GridComponent::refreshSceneSwitch()
{
    const bool immediate = engine.sceneSwitch() == SceneSwitch::Immediate;
    sceneSwitchButton.setButtonText (immediate ? "Instant" : "At end");
}

void GridComponent::setSceneSwitch (SceneSwitch value)
{
    engine.setSceneSwitch (value);
    refreshSceneSwitch();
    if (onSceneSwitchChanged) onSceneSwitchChanged (value);
}

void GridComponent::showSceneSwitchMenu()
{
    juce::PopupMenu m;
    m.addSectionHeader ("Scene switch");
    const auto now = engine.sceneSwitch();
    m.addItem (1, "At the end of the loop", true, now == SceneSwitch::LoopEnd);
    m.addItem (2, "Immediately", true, now == SceneSwitch::Immediate);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&sceneSwitchButton),
                     [safe = juce::Component::SafePointer<GridComponent> (this)] (int result)
    {
        if (safe != nullptr && result > 0)
            safe->setSceneSwitch (result == 2 ? SceneSwitch::Immediate : SceneSwitch::LoopEnd);
    });
}

void GridComponent::clearScene (int scene)
{
    juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                      .withIconType (juce::MessageBoxIconType::QuestionIcon)
                                      .withTitle ("Clear scene?")
                                      .withMessage ("Clear every loop in " + project.sceneNames[(size_t) scene] + "? Recordings in it are stopped and dropped.")
                                      .withButton ("Clear")
                                      .withButton ("Cancel")
                                      .withAssociatedComponent (this),
                                  [safe = juce::Component::SafePointer<GridComponent> (this), scene] (int result)
    {
        if (result != 1 || safe == nullptr)
            return;
        for (int t = 0; t < safe->numTracks; ++t)
        {
            safe->post (Command::Type::Clear, t, scene);
            safe->project.clipNames[(size_t) t][(size_t) scene] = {};
        }
        if (safe->onProjectEdited) safe->onProjectEdited();
    });
}

void GridComponent::mergeScene (int scene, bool asNewScene)
{
    if (merging)
    {
        if (onError) onError ("A merge is still rendering.");
        return;
    }
    if (asNewScene)
    {
        runMerge (scene, true);
        return;
    }
    juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                      .withIconType (juce::MessageBoxIconType::QuestionIcon)
                                      .withTitle ("Merge scene to one loop?")
                                      .withMessage ("Mix every loop in " + project.sceneNames[(size_t) scene]
                                                    + " down to one loop on its first track, as the scene sounds now (levels, pan, mutes and "
                                                      "playback effects), and remove the other tracks' loops from the scene? "
                                                      "This cannot be undone. \"Duplicate scene as one loop\" keeps the original.")
                                      .withButton ("Merge")
                                      .withButton ("Cancel")
                                      .withAssociatedComponent (this),
                                  [safe = juce::Component::SafePointer<GridComponent> (this), scene] (int result)
    {
        if (result == 1 && safe != nullptr)
            safe->runMerge (scene, false);
    });
}

void GridComponent::runMerge (int scene, bool asNewScene)
{
    juce::String error;
    auto prepared = SceneMerge::prepare (engine, project, scene, ! asNewScene, error);
    if (prepared == nullptr)
    {
        if (onError) onError (error);
        return;
    }
    const std::shared_ptr<SceneMerge::Prepared> job (std::move (prepared));
    merging = true;
    repaint();
    juce::Component::SafePointer<GridComponent> safe (this);
    importPool.addJob ([safe, job, asNewScene]
    {
        SceneMerge::render (*job);
        juce::MessageManager::callAsync ([safe, job, asNewScene]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            self->merging = false;
            juce::String err;
            int landed = -1;
            if (! SceneMerge::commit (self->engine, self->project, *job, asNewScene, landed, err))
            {
                if (self->onError) self->onError (err);
                return;
            }
            auto note = juce::String (asNewScene ? "Duplicated " : "Merged ") + self->project.sceneNames[(size_t) job->scene]
                        + " as one loop on " + self->project.trackNames[(size_t) job->targetTrack]
                        + (asNewScene ? " in " + self->project.sceneNames[(size_t) landed] : juce::String())
                        + (job->targetResets ? "; its fader and pan went back to 0 dB, centre" : "")
                        + (job->targetMuted && asNewScene ? "; that track is muted, so the loop is silent until it is unmuted" : "") + ".";
            if (self->onError) self->onError (note);
            if (self->onProjectEdited) self->onProjectEdited();
            self->repaint();
        });
    });
}

void GridComponent::duplicateScene (int scene)
{
    int copied = 0;
    if (ProjectIO::duplicateScene (engine, project, scene, copied) < 0)
    {
        if (onError) onError ("No room for another scene: clear one first.");
        return;
    }
    if (copied == 0 && onError)
        onError ("Nothing to copy: the scene's loops are still recording.");
    if (onProjectEdited) onProjectEdited();
}

//==============================================================================
// Loop stacks and Copy loop (docs/DESIGN.md "Loop stacks")
//==============================================================================
void GridComponent::dropSceneOnCell (int scene, Cell target)
{
    if (merging)
    {
        if (onError) onError ("A merge is still rendering.");
        return;
    }
    if (target.scene == scene)
    {
        // its own column: the scene collapses into this one cell (its loops become the stack's members)
        juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                          .withIconType (juce::MessageBoxIconType::QuestionIcon)
                                          .withTitle ("Stack scene in one loop?")
                                          .withMessage ("Put every loop of " + project.sceneNames[(size_t) scene] + " into one stack on "
                                                        + project.trackNames[(size_t) target.track]
                                                        + "? The other tracks' loops leave the scene; each stays in the stack with its level.")
                                          .withButton ("Stack")
                                          .withButton ("Cancel")
                                          .withAssociatedComponent (this),
                                      [safe = juce::Component::SafePointer<GridComponent> (this), scene, target] (int result)
        {
            if (result == 1 && safe != nullptr)
                safe->runSceneDrop (scene, target);
        });
        return;
    }
    switch (occupancy (target.track, target.scene))
    {
        case Occupancy::Empty: runSceneDrop (scene, target); break;
        case Occupancy::Busy:
            if (onError) onError ("That slot is recording or overdubbing - drop it somewhere else.");
            break;
        case Occupancy::Occupied:
        {
            juce::Component::SafePointer<GridComponent> safe (this);
            confirmReplace ("Replace the clip in " + project.trackNames[(size_t) target.track] + " / "
                                + project.sceneNames[(size_t) target.scene] + " with a stack of " + project.sceneNames[(size_t) scene] + "?",
                            [safe, scene, target] { if (auto* self = safe.getComponent()) self->runSceneDrop (scene, target); });
            break;
        }
    }
}

void GridComponent::runSceneDrop (int scene, Cell target)
{
    juce::String error;
    auto prepared = LoopStacks::prepareDrop (engine, project, scene, target.track, target.scene, error);
    if (prepared == nullptr)
    {
        if (onError) onError (error);
        return;
    }
    const std::shared_ptr<LoopStacks::SceneDrop> job (std::move (prepared));
    merging = true;
    repaint();
    juce::Component::SafePointer<GridComponent> safe (this);
    importPool.addJob ([safe, job]
    {
        LoopStacks::renderDrop (*job);
        juce::MessageManager::callAsync ([safe, job]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            self->merging = false;
            juce::String err;
            if (! LoopStacks::commitDrop (self->engine, self->project, *job, err))
            {
                if (self->onError) self->onError (err);
                return;
            }
            const auto& p = *job->prepared;
            const auto count = (int) job->stack->members.size();
            auto note = juce::String (count) + (count == 1 ? " loop" : " loops") + " of " + job->name + " stacked on "
                        + self->project.trackNames[(size_t) job->track]
                        + (job->inPlace ? juce::String() : " in " + self->project.sceneNames[(size_t) job->scene])
                        + (p.targetResets && job->inPlace ? "; its fader and pan went back to 0 dB, centre" : "")
                        + (p.targetMuted && ! job->inPlace ? "; that track is muted" : "") + ".";
            if (self->onError) self->onError (note);
            if (self->onProjectEdited) self->onProjectEdited();
            self->repaint();
        });
    });
}

void GridComponent::copyLoop (Cell c)
{
    juce::String error;
    if (! LoopStacks::copyLoop (engine, project, c.track, c.scene, clipboard, error))
    {
        if (onError) onError (error);
        return;
    }
    if (onError) onError ("Copied " + project.trackNames[(size_t) c.track] + " / " + project.sceneNames[(size_t) c.scene] + ".");
}

void GridComponent::pasteLoop (Cell c)
{
    if (clipboard.empty())
    {
        if (onError) onError ("Copy a loop first.");
        return;
    }
    const auto paste = [safe = juce::Component::SafePointer<GridComponent> (this), c]
    {
        auto* self = safe.getComponent();
        if (self == nullptr)
            return;
        juce::String error;
        if (! LoopStacks::pasteLoop (self->engine, self->project, self->clipboard, c.track, c.scene, error))
        {
            if (self->onError) self->onError (error);
            return;
        }
        self->post (Command::Type::Select, c.track, c.scene);
        if (self->onProjectEdited) self->onProjectEdited();
        self->repaint();
    };
    switch (occupancy (c.track, c.scene))
    {
        case Occupancy::Empty: paste(); break;
        case Occupancy::Busy:
            if (onError) onError ("That slot is recording or overdubbing - not replaced.");
            break;
        case Occupancy::Occupied:
            confirmReplace ("Replace the clip in " + project.trackNames[(size_t) c.track] + " / "
                                + project.sceneNames[(size_t) c.scene] + " with the copied loop?", paste);
            break;
    }
}

void GridComponent::copySelectedLoop()
{
    const auto& ts = engine.transport();
    copyLoop ({ ts.selectedTrack.load(), ts.selectedScene.load() });
}

void GridComponent::pasteToSelectedLoop()
{
    const auto& ts = engine.transport();
    pasteLoop ({ ts.selectedTrack.load(), ts.selectedScene.load() });
}

void GridComponent::setStackExpanded (int track, int scene, bool expand)
{
    if (expand && LoopStacks::find (project, track, scene) != nullptr)
        expanded.insert ({ track, scene });
    else
        expanded.erase ({ track, scene });
    serviceStacks();   // lays the grid out again (onLayoutChanged) when the rows' heights change
    if (expand)
        revealStack (track, scene);
    repaint();
}

juce::Rectangle<int> GridComponent::stackDrawerArea (int track, int scene) const
{
    if (! isStackExpanded (track, scene) || track < 0 || track >= numTracks || scene < 0 || scene >= numScenes)
        return {};
    return drawerBounds (track, scene).getSmallestIntegerContainer();
}

void GridComponent::revealStack (int t, int s)
{
    // a stack low in the grid (or on a small window: --compact) opens its drawer under the visible
    // rows; scroll it into view, with its cell when both fit
    auto* viewport = findParentComponentOfClass<juce::Viewport>();
    const auto drawer = stackDrawerArea (t, s);
    if (viewport == nullptr || drawer.isEmpty())
        return;
    const auto cell = cellBounds (t, s).getSmallestIntegerContainer();
    const auto view = viewport->getViewArea();
    const auto rows = drawerRevealRange (cell.getY(), drawer.getY(), drawer.getBottom(), view.getHeight());
    const auto columns = drawerRevealRange (juce::jmin (cell.getX(), drawer.getX()), drawer.getX(),
                                            juce::jmax (cell.getRight(), drawer.getRight()), view.getWidth());
    viewport->setViewPosition (scrollToShow (view.getX(), view.getWidth(), columns.start, columns.end),
                               scrollToShow (view.getY(), view.getHeight(), rows.start, rows.end));
}

void GridComponent::memberEdited (int t, int s, int index, float volume, float pan, bool muted)
{
    if (LoopStacks::setMember (project, t, s, index, volume, pan, muted))
    {
        startRemix (t, s);
        if (onProjectEdited) onProjectEdited();
        repaint();
    }
}

void GridComponent::startRemix (int t, int s)
{
    const auto stack = project.loopStacks[(size_t) t][(size_t) s];
    if (stack == nullptr || ! stack->needsRemix())
        return;   // one at a time per stack: the next tick picks up what changed meanwhile
    stack->rendering = true;
    const auto revision = stack->revision;
    auto settings = std::make_shared<LoopStack> (*stack);   // the members' audio is shared, never changed
    juce::Component::SafePointer<GridComponent> safe (this);
    importPool.addJob ([safe, stack, settings, revision, t, s]
    {
        auto left = std::make_shared<std::vector<float>>(), right = std::make_shared<std::vector<float>>();
        LoopStacks::renderMix (*settings, *left, *right);
        juce::MessageManager::callAsync ([safe, stack, revision, t, s, left, right]
        {
            stack->rendering = false;
            if (auto* self = safe.getComponent())
                LoopStacks::installRemix (self->engine, self->project, t, s, stack, revision, *left, *right);
        });
    });
}

void GridComponent::serviceStacks()
{
    std::vector<std::pair<int, int>> flattened, keptMoves;
    LoopStacks::service (engine, project, &flattened, &keptMoves);
    for (const auto& [t, s] : flattened)
        if (onError)
            onError (project.trackNames[(size_t) t] + " / " + project.sceneNames[(size_t) s]
                     + ": its audio was edited, so the stack is one loop now.");
    for (const auto& [t, s] : keptMoves)
        if (onError)
            onError (project.trackNames[(size_t) t] + " / " + project.sceneNames[(size_t) s]
                     + " was copied, not moved: it changed (an overdub, an undo or a remix) before the move"
                       " reached it, so it stays here too.");

    std::set<const LoopStack*> live;
    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
            if (const auto* st = LoopStacks::find (project, t, s))
            {
                live.insert (st);
                if (st->needsRemix())
                    startRemix (t, s);
            }
    std::erase_if (memberPeaks, [&live] (const auto& entry) { return live.count (entry.first) == 0; });
    std::erase_if (expanded, [this] (const auto& cell)
    {
        const auto* st = LoopStacks::find (project, cell.first, cell.second);
        return st == nullptr || st->tag == 0 || cell.first >= numTracks || cell.second >= numScenes;
    });

    std::array<int, kMaxTracks> extra {};
    for (const auto& [t, s] : expanded)
        extra[(size_t) t] = std::max (extra[(size_t) t], (int) LoopStacks::find (project, t, s)->members.size() * kSubRow + 10);
    if (extra != rowExtra)
    {
        rowExtra = extra;
        resized();
        if (onLayoutChanged) onLayoutChanged();
    }
    else
    {
        layoutStackStrips();
    }
}

void GridComponent::layoutStackStrips()
{
    std::erase_if (strips, [this] (const auto& entry) { return expanded.count (entry.first) == 0; });
    for (const auto& cell : expanded)
    {
        const auto* st = LoopStacks::find (project, cell.first, cell.second);
        if (st == nullptr)
            continue;
        auto& list = strips[cell];
        if (list.size() != st->members.size())
        {
            list.clear();
            for (int i = 0; i < (int) st->members.size(); ++i)
            {
                list.push_back (std::make_unique<StackStrip> (*this, cell.first, cell.second, i));
                addAndMakeVisible (*list.back());
            }
        }
        const auto d = drawerBounds (cell.first, cell.second);
        for (int i = 0; i < (int) list.size(); ++i)
        {
            list[(size_t) i]->setBounds (juce::Rectangle<float> (d.getX() + 2.0f, d.getY() + 3.0f + (float) (i * kSubRow),
                                                                 d.getWidth() - 4.0f, (float) kSubRow).toNearestInt());
            list[(size_t) i]->refresh (st->members[(size_t) i]);
        }
    }
}

bool GridComponent::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
        if (ProjectIO::isSupportedAudioFile (juce::File (f)))
            return true;
    return false;
}

void GridComponent::fileDragMove (const juce::StringArray&, int x, int y)
{
    fileDropTarget = cellAt ({ x, y });
    repaint();
}

void GridComponent::fileDragExit (const juce::StringArray&)
{
    fileDropTarget = {};
    repaint();
}

void GridComponent::filesDropped (const juce::StringArray& files, int x, int y)
{
    fileDropTarget = {};
    auto c = cellAt ({ x, y });
    if (! c.valid())
        return;

    // several files fill consecutive scenes on the same track
    struct Job { Cell cell; juce::File file; };
    std::vector<Job> empties, occupied;
    int busy = 0;
    for (const auto& path : files)
    {
        const juce::File f (path);
        if (! ProjectIO::isSupportedAudioFile (f) || c.scene >= numScenes)
            continue;
        switch (occupancy (c.track, c.scene))
        {
            case Occupancy::Empty:    empties.push_back ({ c, f }); break;
            case Occupancy::Occupied: occupied.push_back ({ c, f }); break;
            case Occupancy::Busy:     ++busy; break;
        }
        ++c.scene;
    }

    if (busy > 0 && onError)
        onError (juce::String (busy) + (busy == 1 ? " slot is" : " slots are") + " recording or overdubbing - skipped.");

    for (auto& j : empties)
        importInBackground (j.cell, j.file);

    if (! occupied.empty())
    {
        juce::Component::SafePointer<GridComponent> safe (this);
        const auto n = (int) occupied.size();
        juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                          .withIconType (juce::MessageBoxIconType::QuestionIcon)
                                          .withTitle ("Replace clips?")
                                          .withMessage (juce::String (n) + (n == 1 ? " target slot already holds a clip."
                                                                                   : " target slots already hold clips.")
                                                        + " Replace " + (n == 1 ? "it" : "them") + "?")
                                          .withButton ("Replace")
                                          .withButton ("Skip occupied")
                                          .withAssociatedComponent (this),
                                      [safe, occupied] (int result)
        {
            if (auto* self = safe.getComponent())
                if (result == 1)
                    for (auto& j : occupied)
                        self->importInBackground (j.cell, j.file);
        });
    }
    repaint();
}
} // namespace lm
