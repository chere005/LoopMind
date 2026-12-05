#include "GridComponent.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
    juce::Colour stateColour (ClipState s)
    {
        switch (s)
        {
            case ClipState::Empty:       return Palette::cellEmpty;
            case ClipState::ArmedRecord: return Palette::cellEmpty;
            case ClipState::Recording:   return Palette::recording;
            case ClipState::Playing:     return Palette::playing;
            case ClipState::Overdubbing: return Palette::overdubbing;
            case ClipState::Stopped:     return Palette::stopped;
        }
        return Palette::cellEmpty;
    }

    juce::String stateLabel (ClipState s, Pending p, const SlotStatus& st)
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
            case ClipState::Playing:     return "PLAY";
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
    for (auto* b : { &addTrack, &addScene, &removeTrack, &removeScene })
    {
        b->setWantsKeyboardFocus (false);
        addAndMakeVisible (b);
    }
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

void GridComponent::setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs)
{
    for (auto& h : headers)
        h->setChannelNames (inputs, outputs);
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

    const auto now = juce::Time::getMillisecondCounterHiRes() * 0.001;
    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
            updateWave (t, s, now);

    repaint();
}

void GridComponent::updateWave (int t, int s, double now)
{
    auto& w = waves[(size_t) t][(size_t) s];
    const auto& st = engine.slotStatus (t, s);
    const auto version = st.contentVersion.load();
    const auto* buf = st.audio.load();
    const auto len = st.length.load();
    const auto state = st.getState();

    const bool changed = version != w.version || buf != w.buffer || len != w.length;
    const bool live = state == ClipState::Overdubbing && now - w.lastUpdate > 0.25;
    if (! changed && ! live)
        return;

    w.version = version;
    w.buffer = buf;
    w.length = len;
    w.lastUpdate = now;
    w.peaks.fill (0.0f);

    if (buf == nullptr || len <= 0 || len > buf->capacity)
        return;

    const auto ch = juce::jmin (st.channels.load(), buf->numChannels);
    const auto bins = (int64_t) w.peaks.size();
    float maxPeak = 1.0e-6f;
    for (int64_t b = 0; b < bins; ++b)
    {
        const auto from = b * len / bins;
        const auto to = juce::jmax (from + 1, (b + 1) * len / bins);
        const auto stride = juce::jmax<int64_t> (1, (to - from) / 256);
        float peak = 0.0f;
        for (int c = 0; c < ch; ++c)
        {
            const auto* d = buf->channel (c);
            for (auto i = from; i < to; i += stride)
                peak = juce::jmax (peak, std::abs (d[i]));
        }
        w.peaks[(size_t) b] = peak;
        maxPeak = juce::jmax (maxPeak, peak);
    }
    // normalise for display so quiet guitar DI still shows a shape
    const auto scale = maxPeak > 1.0f ? 1.0f / maxPeak : (maxPeak < 0.05f ? 0.05f / maxPeak : 1.0f);
    for (auto& p : w.peaks)
        p = juce::jmin (1.0f, p * scale);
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

void GridComponent::resized()
{
    if (numTracks == 0)
    {
        numTracks = engine.transport().numTracks.load();
        numScenes = engine.transport().numScenes.load();
    }

    headerWidth = juce::jlimit (240, 320, getWidth() / 5);
    cellW = juce::jmax (90.0f, (float) (getWidth() - headerWidth) / (float) juce::jmax (1, numScenes));
    cellH = juce::jlimit (96.0f, 190.0f, (float) (getHeight() - sceneRowHeight) / (float) juce::jmax (1, numTracks));

    for (int t = 0; t < kMaxTracks; ++t)
    {
        auto& h = *headers[(size_t) t];
        h.setVisible (t < numTracks);
        h.setBounds (0, sceneRowHeight + (int) ((float) t * cellH), headerWidth, (int) cellH);
    }

    auto corner = juce::Rectangle<int> (0, 0, headerWidth, sceneRowHeight).reduced (6, 10);
    const auto w = corner.getWidth() / 4;
    addTrack.setBounds (corner.removeFromLeft (w).reduced (2, 0));
    removeTrack.setBounds (corner.removeFromLeft (w).reduced (2, 0));
    addScene.setBounds (corner.removeFromLeft (w).reduced (2, 0));
    removeScene.setBounds (corner.removeFromLeft (w).reduced (2, 0));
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
        g.setColour (s == selScene ? Palette::panelLight.brighter (0.15f) : Palette::panel);
        g.fillRoundedRectangle (r, 6.0f);
        if (s == selScene)
        {
            g.setColour (Palette::selected);
            g.drawRoundedRectangle (r, 6.0f, 2.0f);
        }

        juce::Path tri;
        const auto c = r.withWidth (r.getHeight()).reduced (r.getHeight() * 0.28f);
        tri.addTriangle (c.getX(), c.getY(), c.getX(), c.getBottom(), c.getRight(), c.getCentreY());
        g.setColour (Palette::playing);
        g.fillPath (tri);

        g.setColour (Palette::text);
        g.setFont (juce::FontOptions (17.0f, juce::Font::bold));
        g.drawFittedText (project.sceneNames[(size_t) s], r.withTrimmedLeft (r.getHeight()).toNearestInt().reduced (2, 0),
                          juce::Justification::centredLeft, 1);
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
    auto colour = stateColour (state);
    if (state == ClipState::ArmedRecord || pending != Pending::None)
        colour = blinkOn ? colour.brighter (0.35f) : colour;
    g.setColour (colour);
    g.fillRoundedRectangle (r, 8.0f);

    if (state == ClipState::ArmedRecord)
    {
        g.setColour (Palette::recording.withAlpha (blinkOn ? 1.0f : 0.35f));
        g.drawRoundedRectangle (r.reduced (2.0f), 8.0f, 4.0f);
    }

    // mini waveform
    const auto& w = waves[(size_t) t][(size_t) s];
    if (len > 0 && state != ClipState::Recording)
    {
        auto wr = r.reduced (10.0f, r.getHeight() * 0.28f).withTrimmedTop (r.getHeight() * 0.06f);
        const auto bins = (int) w.peaks.size();
        const auto bw = wr.getWidth() / (float) bins;
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        for (int b = 0; b < bins; ++b)
        {
            const auto h = juce::jmax (1.0f, w.peaks[(size_t) b] * wr.getHeight());
            g.fillRect (wr.getX() + (float) b * bw, wr.getCentreY() - h * 0.5f, juce::jmax (1.0f, bw - 1.0f), h);
        }
    }

    // progress (playhead) bar
    auto bar = r.reduced (10.0f, 0.0f).removeFromBottom (14.0f).withTrimmedBottom (6.0f);
    if ((state == ClipState::Playing || state == ClipState::Overdubbing) && len > 0 && ts.running.load())
    {
        auto phase = (double) ((pos - anchor) % len);
        if (phase < 0) phase += (double) len;
        const auto frac = (float) (phase / (double) len);
        g.setColour (juce::Colours::black.withAlpha (0.3f));
        g.fillRoundedRectangle (bar, 3.0f);
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.fillRoundedRectangle (bar.withWidth (juce::jmax (3.0f, bar.getWidth() * frac)), 3.0f);

        const auto x = r.getX() + 10.0f + (r.getWidth() - 20.0f) * frac;
        g.setColour (juce::Colours::white.withAlpha (0.6f));
        g.drawLine (x, r.getY() + 6.0f, x, bar.getY() - 2.0f, 1.5f);
    }
    else if (state == ClipState::Recording && pos >= anchor)
    {
        // grows against the master loop (or wraps every 4 s in the first free-mode take)
        const auto master = ts.masterLength.load();
        const auto unit = master > 0 ? (double) master : 4.0 * sr;
        const auto frac = (float) std::fmod ((double) (pos - anchor) / unit, 1.0);
        g.setColour (juce::Colours::black.withAlpha (0.3f));
        g.fillRoundedRectangle (bar, 3.0f);
        g.setColour (juce::Colours::white);
        g.fillRoundedRectangle (bar.withWidth (juce::jmax (3.0f, bar.getWidth() * frac)), 3.0f);
    }

    // text: state, name, length
    auto textArea = r.reduced (10.0f, 6.0f);
    g.setColour (state == ClipState::Empty ? Palette::textDim : Palette::text);
    const auto label = stateLabel (state, pending, st);
    g.setFont (juce::FontOptions (juce::jlimit (16.0f, 26.0f, cellH * 0.2f), juce::Font::bold));
    if (st.waitingForBuffers.load())
        g.setColour (blinkOn ? Palette::recording : Palette::text);
    if (state == ClipState::Empty)
        g.drawText ("+", textArea, juce::Justification::centred);
    else
        g.drawText (label, textArea.removeFromTop (cellH * 0.24f), juce::Justification::topLeft);

    if (state != ClipState::Empty && sr > 0)
    {
        juce::String info;
        const auto name = project.clipNames[(size_t) t][(size_t) s];
        if (state == ClipState::Recording)
            info = juce::String ((double) juce::jmax<int64_t> (0, pos - anchor) / sr, 1) + " s";
        else if (len > 0)
        {
            const auto beatLen = sr * 60.0 / ts.bpm.load() * 4.0 / (double) ts.denominator.load();
            const auto bars = (double) len / (beatLen * ts.numerator.load());
            info = (std::abs (bars - std::round (bars)) < 0.02 ? juce::String ((int) std::round (bars)) + (std::round (bars) == 1.0 ? " bar" : " bars")
                                                               : juce::String ((double) len / sr, 1) + " s");
        }
        if (name.isNotEmpty())
            info = name + "  " + info;
        g.setFont (juce::FontOptions (juce::jlimit (13.0f, 17.0f, cellH * 0.14f)));
        g.drawText (info, r.reduced (10.0f, 6.0f).withTrimmedBottom (14.0f), juce::Justification::bottomLeft);
        if (st.canUndo.load() || st.canRedo.load())
            g.drawText (st.canUndo.load() ? "undo" : "redo", r.reduced (10.0f, 6.0f).withTrimmedBottom (14.0f),
                        juce::Justification::bottomRight);
    }

    // selected slot: what the feet target
    if (t == ts.selectedTrack.load() && s == ts.selectedScene.load())
    {
        g.setColour (Palette::selected);
        g.drawRoundedRectangle (r.expanded (1.0f), 9.0f, 4.0f);
    }
}

void GridComponent::mouseDown (const juce::MouseEvent& e)
{
    dragging = false;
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
        {
            post (Command::Type::Select, engine.transport().selectedTrack.load(), scene);
            post (Command::Type::LaunchScene, 0, scene);
        }
    }
}

void GridComponent::mouseDrag (const juce::MouseEvent& e)
{
    if (! pressCell.valid())
        return;
    const auto st = engine.slotStatus (pressCell.track, pressCell.scene).getState();
    if (st != ClipState::Playing && st != ClipState::Stopped)
        return;   // a clip being recorded or overdubbed is never moved (its layer would be torn)

    if (e.getDistanceFromDragStart() > 8)
        dragging = true;
    if (dragging)
    {
        dragTarget = cellAt (e.getPosition());
        repaint();
    }
}

void GridComponent::mouseUp (const juce::MouseEvent& e)
{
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
    m.addItem (1, "Clear", state != ClipState::Empty);
    m.addItem (2, "Duplicate", hasClip);
    m.addItem (3, "Halve length", hasClip && state != ClipState::Overdubbing);
    m.addItem (4, "Double length", hasClip && state != ClipState::Overdubbing);
    m.addItem (5, "Rename...", state != ClipState::Empty);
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
            default: break;
        }
        if (result != 0 && onProjectEdited)
            onProjectEdited();
    });
}

void GridComponent::showSceneMenu (int scene)
{
    juce::PopupMenu m;
    m.addItem (1, "Launch scene");
    m.addItem (2, "Rename scene...");
    m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (localAreaToGlobal (sceneBounds (scene).toNearestInt())),
                     [this, scene] (int result)
    {
        if (result == 1)
            post (Command::Type::LaunchScene, 0, scene);
        else if (result == 2)
            renameDialog ("Rename scene", project.sceneNames[(size_t) scene], [this, scene] (juce::String n)
            {
                if (n.isNotEmpty()) project.sceneNames[(size_t) scene] = n;
                if (onProjectEdited) onProjectEdited();
            });
    });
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
