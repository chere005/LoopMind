#include "GridComponent.h"
#include "LoopMindLookAndFeel.h"
#include "../model/SceneMerge.h"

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

GridComponent::GridComponent (Engine& e, ProjectInfo& info) : engine (e), project (info)
{
    for (int t = 0; t < kMaxTracks; ++t)
    {
        headers[(size_t) t] = std::make_unique<TrackHeader> (engine, project, t);
        headers[(size_t) t]->onEdited = [this] { if (onProjectEdited) onProjectEdited(); };
        headers[(size_t) t]->onEditFx = [this, t] { if (onEditTrackFx) onEditTrackFx (t); };
        headers[(size_t) t]->onDuplicate = [this, t] { if (onDuplicateTrack) onDuplicateTrack (t); };
        headers[(size_t) t]->onRemoveLast = [this] { removeTrack.triggerClick(); };
        headers[(size_t) t]->onInputChosen = [this] (int channel, bool stereo)
        {
            if (onTrackInputChosen) onTrackInputChosen (channel, stereo);
        };
        addChildComponent (*headers[(size_t) t]);
    }

    addTrack.onClick = [this] { setGridSize (numTracks + 1, numScenes); };
    addScene.onClick = [this] { setGridSize (numTracks, numScenes + 1); };
    removeTrack.onClick = [this]
    {
        if (numTracks > 1 && rowIsEmpty (numTracks - 1)) setGridSize (numTracks - 1, numScenes);
        else if (onError) onError ("Clear the last track's clips before removing it.");
    };
    removeScene.onClick = [this]
    {
        if (numScenes > 1 && columnIsEmpty (numScenes - 1)) setGridSize (numTracks, numScenes - 1);
        else if (onError) onError ("Clear the last scene's clips before removing it.");
    };
    // + Track and + Scene on screen; removing the last one is in the track's and the scene's
    // menus (right-click), which use these hidden buttons
    for (auto* b : { &addTrack, &addScene, &removeTrack, &removeScene })
    {
        b->setWantsKeyboardFocus (false);
        addChildComponent (b);
    }
    addTrack.setVisible (true);
    addScene.setVisible (true);
    sceneSwitchButton.setWantsKeyboardFocus (false);
    sceneSwitchButton.setTooltip ("Scene switch: when a launched scene takes over - at the end of the playing scene's loop, or immediately");
    sceneSwitchButton.onClick = [this] { showSceneSwitchMenu(); };
    addAndMakeVisible (sceneSwitchButton);
    oneLoopButton.setWantsKeyboardFocus (false);
    oneLoopButton.setTooltip ("Duplicate the selected scene as one loop: every track mixed down into the next empty scene, "
                              "the scene itself untouched (right-click a scene header for more)");
    oneLoopButton.onClick = [this] { mergeScene (engine.transport().selectedScene.load(), true); };
    addAndMakeVisible (oneLoopButton);
    refreshSceneSwitch();
    addTrack.setTooltip ("Add a track (right-click a track: remove the last one)");
    addScene.setTooltip ("Add a scene (right-click a scene: remove the last one)");
    removeTrack.setTooltip ("Remove last track");
    removeScene.setTooltip ("Remove last scene");
}

GridComponent::~GridComponent()
{
    importPool.removeAllJobs (true, 10000);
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

    const bool ok = copy ? engine.copyClip (from.track, from.scene, to.track, to.scene)
                         : engine.moveClip (from.track, from.scene, to.track, to.scene);
    if (! ok)
    {
        if (onError) onError ("Only a playing or stopped clip can be moved or copied.");
        return;
    }

    auto& names = project.clipNames;
    names[(size_t) to.track][(size_t) to.scene] = names[(size_t) from.track][(size_t) from.scene];
    if (! copy)
        names[(size_t) from.track][(size_t) from.scene] = {};
    post (Command::Type::Select, to.track, to.scene);
    if (onProjectEdited) onProjectEdited();
}

void GridComponent::importInBackground (Cell target, const juce::File& file)
{
    const auto rate = engine.getSampleRate();
    const auto maxLen = engine.getMaxClipSamples();
    juce::Component::SafePointer<GridComponent> safe (this);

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
            if (! ok)
            {
                if (self->onError) self->onError (err);
                return;
            }
            if (std::abs (self->engine.getSampleRate() - rate) > 0.5)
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
    Command c;
    c.type = Command::Type::SetGridSize;
    c.track = juce::jlimit (1, kMaxTracks, tracks);
    c.scene = juce::jlimit (1, kMaxScenes, scenes);
    engine.post (c);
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
    if (nt != numTracks || ns != numScenes)
    {
        numTracks = nt;
        numScenes = ns;
        resized();
    }

    for (int t = 0; t < numTracks; ++t)
        headers[(size_t) t]->refresh();

    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
            updateWave (t, s);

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

juce::Rectangle<float> GridComponent::cellBounds (int t, int s) const
{
    return { (float) headerWidth + (float) s * cellW, (float) sceneRowHeight + (float) t * cellH, cellW, cellH };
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
    const auto t = (int) ((float) (p.y - sceneRowHeight) / cellH);
    if (t < 0 || t >= numTracks || s < 0 || s >= numScenes)
        return {};
    return { t, s };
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
        numTracks = engine.transport().numTracks.load();
        numScenes = engine.transport().numScenes.load();
    }

    headerWidth = juce::jlimit (minHeaderWidth, 242, juce::jmin (getWidth() / 5, getWidth() - minCellWidth * numScenes));
    cellW = juce::jmax ((float) minCellWidth, (float) (getWidth() - headerWidth) / (float) juce::jmax (1, numScenes));
    cellH = juce::jlimit ((float) minCellHeight, 190.0f, (float) (getHeight() - sceneRowHeight) / (float) juce::jmax (1, numTracks));

    for (int t = 0; t < kMaxTracks; ++t)
    {
        auto& h = *headers[(size_t) t];
        h.setVisible (t < numTracks);
        h.setBounds (0, sceneRowHeight + (int) ((float) t * cellH), headerWidth, (int) cellH);
    }

    // the corner keeps its size: two rows hold + Track, + Scene, the scene switch and the one-loop duplicate
    auto corner = juce::Rectangle<int> (0, 0, headerWidth, sceneRowHeight).reduced (4, 4);
    auto top = corner.removeFromTop (corner.getHeight() / 2);
    corner.removeFromTop (2);
    top = top.withTrimmedBottom (1);
    addTrack.setBounds (top.removeFromLeft (top.getWidth() / 2).reduced (2, 0));
    addScene.setBounds (top.reduced (2, 0));
    sceneSwitchButton.setBounds (corner.removeFromLeft (corner.getWidth() / 2).reduced (2, 0));
    oneLoopButton.setBounds (corner.reduced (2, 0));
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
            const auto sr = engine.getSampleRate();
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

    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
            paintCell (g, t, s, now);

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
    const auto sr = engine.getSampleRate();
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
        if (layers > 0)
        {
            g.setFont (uiFont (Type::small));
            drawFitted (g, juce::String (layers) + (layers == 1 ? " layer" : " layers"), details.removeFromTop (14.0f).toNearestInt(), juce::Justification::centredLeft, 1);
        }
        g.setFont (monoFont (Type::small));
        drawFitted (g, length, details.toNearestInt(), juce::Justification::centredLeft, 1);

        const auto& name = project.clipNames[(size_t) t][(size_t) s];
        if (name.isNotEmpty())
        {
            g.setColour (Palette::text);
            g.setFont (uiFont (Type::small, true));
            drawFitted (g, name, contents.removeFromTop (18.0f).toNearestInt(), juce::Justification::centredLeft, 1);
        }
        if (len > 0 && state != ClipState::Recording)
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
    pressScene = -1;
    pressCell = cellAt (e.getPosition());
    dragTarget = {};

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
        if (e.getDistanceFromDragStart() > 8 && leftViewport (e))
        {
            startExternalDrag (-1, pressScene, sceneBounds (pressScene));
            if (externalDrag)
                mouseDrag (e);
        }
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
                const auto s = engine.duplicateClip (c.track, c.scene);
                if (s >= 0) project.clipNames[(size_t) c.track][(size_t) s] = project.clipNames[(size_t) c.track][(size_t) c.scene];
                else if (onError) onError ("No empty slot to the right on this track.");
                break;
            }
            case 3: post (Command::Type::Halve, c.track, c.scene); break;
            case 4: engine.doubleClipLength (c.track, c.scene); break;
            case 5:
                renameDialog ("Rename clip", project.clipNames[(size_t) c.track][(size_t) c.scene], [this, c] (juce::String n)
                {
                    project.clipNames[(size_t) c.track][(size_t) c.scene] = n;
                    if (onProjectEdited) onProjectEdited();
                });
                break;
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
                break;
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
                break;
            }
            case 8: openRegionEditor (c); return;   // marks the project edited once it changes the loop
            case 9: post (Command::Type::Overdub, c.track, c.scene); break;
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
    sceneSwitchButton.setButtonText (juce::String::fromUTF8 (immediate ? "Instant \xe2\x96\xbe" : "At end \xe2\x96\xbe"));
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
                                                      "replay effects), and remove the other tracks' loops from the scene? "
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
                        + (job->targetMuted && asNewScene ? "; that track is muted, so the loop is silent until it is unmuted" : "")
                        + (job->pluginsDry ? "; a track with replay plug-ins came in without them" : "") + ".";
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
