#include "MidiEditor.h"
#include "LoopMindLookAndFeel.h"
#include "../engine/Engine.h"
#include "../model/MidiTakes.h"
#include "../model/SongModel.h"

#include <cmath>

namespace lm
{
namespace
{
constexpr int kKeysWidth = 44;
constexpr int kVelocityHeight = 76;
constexpr float kEdgePixels = 6.0f;
constexpr double kRenderDelayMs = 120.0;

bool isBlack (int pitch)
{
    const auto n = pitch % 12;
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

juce::String noteName (int pitch)
{
    static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return juce::String (names[pitch % 12]) + juce::String (pitch / 12 - 1);
}

uint64_t mix (uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ull; }

juce::String lengthText (int64_t samples, double rate, const MidiGrid& grid)
{
    const auto bar = grid.beat * std::max (1, grid.beatsPerBar);
    if (bar > 0.0)
    {
        const auto bars = (double) samples / bar;
        if (std::abs (bars - std::round (bars)) < 0.01)
            return juce::String ((int) std::round (bars)) + (std::round (bars) == 1.0 ? " bar" : " bars");
    }
    return juce::String ((double) samples / std::max (1.0, rate), 2) + " s";
}
} // namespace

//==============================================================================
std::unique_ptr<MidiEditTarget> MidiEditTarget::forLoop (Engine& engine, ProjectInfo& info, int t, int s, juce::String& error)
{
    error = MidiTakes::loopEditBlocked (engine, info, t, s);
    if (error.isNotEmpty() || MidiTakes::loopClip (engine, info, t, s) == nullptr)
    {
        if (error.isEmpty()) error = "This loop has no MIDI: only takes recorded on an instrument track keep it.";
        return nullptr;
    }
    auto target = std::make_unique<MidiEditTarget>();
    target->title = info.trackNames[(size_t) t] + " / " + info.sceneNames[(size_t) s];
    target->rate = engine.clipRate();
    const auto& ts = engine.transport();
    const auto bpm = ts.sceneBpm[(size_t) s].load() > 0.0 ? ts.sceneBpm[(size_t) s].load() : ts.bpm.load();
    const auto den = std::max (1, ts.denominator.load());
    target->grid.beat = target->rate * 60.0 / std::max (1.0, bpm) * 4.0 / den;
    target->grid.beatsPerBar = std::max (1, ts.numerator.load());
    auto* e = &engine;
    auto* p = &info;
    target->load = [e, p, t, s] { return MidiTakes::loopClip (*e, *p, t, s); };
    target->blocked = [e, p, t, s] { return MidiTakes::loopEditBlocked (*e, *p, t, s); };
    target->revision = [e, p, t, s]
    {
        const auto& cell = p->loopMidi[(size_t) t][(size_t) s];
        uint64_t h = 0xcbf29ce484222325ull;
        h = mix (h, (uint64_t) reinterpret_cast<uintptr_t> (cell.get()));
        if (cell != nullptr)
        {
            h = mix (h, cell->tag);
            h = mix (h, (uint64_t) cell->lengthSeen);
            h = mix (h, (uint64_t) cell->layers);
        }
        h = mix (h, (uint64_t) e->slotStatus (t, s).layerCount.load());
        return h;
    };
    target->applying = [p, t, s]
    {
        const auto& cell = p->loopMidi[(size_t) t][(size_t) s];
        return cell != nullptr && cell->pendingTag != 0;
    };
    target->apply = [e, p, t, s] (std::shared_ptr<const MidiClip> clip, std::vector<float>& l, std::vector<float>& r, juce::String& err)
    {
        return MidiTakes::installLoop (*e, *p, t, s, std::move (clip), l, r, err);
    };
    target->playhead = [e, t, s]() -> int64_t
    {
        const auto& st = e->slotStatus (t, s);
        const auto& transport = e->transport();
        const auto len = st.length.load();
        if (st.getState() != ClipState::Playing || ! transport.running.load() || len <= 0)
            return -1;
        auto i = (transport.position.load() - st.anchor.load()) % len;
        return i < 0 ? i + len : i;
    };
    return target;
}

std::unique_ptr<MidiEditTarget> MidiEditTarget::forSongItem (Engine& engine, SongModel& song, int id, juce::String& error)
{
    error = song.midiEditBlocked (id);
    const auto* item = song.find (id);
    if (error.isNotEmpty() || item == nullptr)
        return nullptr;
    auto target = std::make_unique<MidiEditTarget>();
    const auto name = item->name.isNotEmpty() ? item->name : song.trackName (item->track);
    target->title = name;
    target->rate = engine.clipRate();
    target->grid.beat = (double) std::max<int64_t> (1, song.beatSamples());
    target->grid.beatsPerBar = (int) std::max<int64_t> (1, song.barSamples() / std::max<int64_t> (1, song.beatSamples()));
    target->grid.origin = -(double) (item->start - item->offset);   // the timeline's beats, on the take's axis
    auto* e = &engine;
    auto* model = &song;
    target->load = [model, id]() -> std::shared_ptr<MidiClip>
    {
        const auto* it = model->find (id);
        if (it == nullptr || it->midi == nullptr)
            return nullptr;
        return std::make_shared<MidiClip> (*it->midi);
    };
    target->blocked = [model, id] { return model->midiEditBlocked (id); };
    target->revision = [model, id]
    {
        const auto* it = model->find (id);
        uint64_t h = 0xcbf29ce484222325ull;
        if (it != nullptr)
        {
            h = mix (h, (uint64_t) reinterpret_cast<uintptr_t> (it->midi.get()));
            h = mix (h, (uint64_t) reinterpret_cast<uintptr_t> (it->take.get()));
            h = mix (h, it->reverse ? 1u : 0u);
        }
        return h;
    };
    target->apply = [model, id] (std::shared_ptr<const MidiClip> clip, std::vector<float>& l, std::vector<float>& r, juce::String& err)
    {
        auto take = std::make_shared<SongTake>();
        take->channels.push_back (std::move (l));
        take->channels.push_back (std::move (r));
        if (! model->replaceMidi (id, std::move (clip), std::move (take)))
        {
            err = "The item changed: the edit was not applied.";
            return false;
        }
        return true;
    };
    target->playhead = [e, model, id]() -> int64_t
    {
        const auto* it = model->find (id);
        const auto pos = e->song().position();
        if (it == nullptr || pos < it->start || pos >= it->end())
            return -1;
        return it->sourceIndex (pos - it->start);
    };
    return target;
}

//==============================================================================
MidiEditor::MidiEditor (std::unique_ptr<MidiEditTarget> t) : target (std::move (t))
{
    jassert (target != nullptr);
    title.setText ("Edit MIDI", juce::dontSendNotification);
    title.setFont (uiFont (Type::title, true));
    subtitle.setFont (uiFont (Type::body));
    subtitle.setColour (juce::Label::textColourId, Palette::textDim);
    gridLabel.setText ("Grid", juce::dontSendNotification);
    gridLabel.setFont (uiFont (Type::small));
    gridLabel.setColour (juce::Label::textColourId, Palette::textDim);
    gridLabel.setJustificationType (juce::Justification::centredRight);

    gridChoice.addItem ("1/4", 1);
    gridChoice.addItem ("1/8", 2);
    gridChoice.addItem ("1/16", 4);
    gridChoice.addItem ("1/32", 8);
    gridChoice.addItem ("1/8 triplet", 3);
    gridChoice.addItem ("1/16 triplet", 6);
    if (gridChoice.indexOfItemId (target->grid.division) < 0)
        target->grid.division = 4;
    gridChoice.setSelectedId (target->grid.division, juce::dontSendNotification);
    gridChoice.onChange = [this] { target->grid.division = std::max (1, gridChoice.getSelectedId()); repaint(); };
    gridChoice.setTooltip ("The grid notes snap to (hold Alt while dragging to place freely)");

    for (auto* c : std::initializer_list<juce::Component*> { &title, &subtitle, &gridLabel, &gridChoice, &undoButton, &redoButton,
                                                              &quantizeButton, &quantizeEnds, &zoomOut, &zoomIn, &fitButton,
                                                              &deleteButton, &closeButton })
        addAndMakeVisible (c);
    for (auto* b : { &undoButton, &redoButton, &quantizeButton, &zoomOut, &zoomIn, &fitButton, &deleteButton, &closeButton })
    {
        b->setComponentID ("compact-control");
        b->setWantsKeyboardFocus (false);
    }
    quantizeEnds.setWantsKeyboardFocus (false);
    gridChoice.setWantsKeyboardFocus (false);

    undoButton.onClick = [this] { undo(); };
    redoButton.onClick = [this] { redo(); };
    quantizeButton.onClick = [this] { quantizeSelected(); };
    deleteButton.onClick = [this] { removeSelected(); };
    closeButton.onClick = [this] { requestClose(); };
    zoomIn.onClick = [this]
    {
        const auto mid = viewStart + viewLength / 2.0;
        viewLength = std::max (target->grid.step(), viewLength / 2.0);
        viewStart = std::max (0.0, mid - viewLength / 2.0);
        repaint();
    };
    zoomOut.onClick = [this]
    {
        const auto mid = viewStart + viewLength / 2.0;
        viewLength = std::min ((double) std::max<int64_t> (1, current.length), viewLength * 2.0);
        viewStart = std::clamp (mid - viewLength / 2.0, 0.0, std::max (0.0, (double) current.length - viewLength));
        repaint();
    };
    fitButton.onClick = [this] { fitView(); repaint(); };
    undoButton.setTooltip ("Undo the last note edit (Ctrl/Cmd+Z)");
    redoButton.setTooltip ("Redo (Shift+Ctrl/Cmd+Z)");
    quantizeButton.setTooltip ("Move the selected notes (all when none is selected) onto the grid (Q)");
    quantizeEnds.setTooltip ("Quantize also rounds lengths to whole grid steps");
    deleteButton.setTooltip ("Remove the selected notes (Delete)");
    zoomIn.setTooltip ("Zoom in (Ctrl/Cmd+wheel)");
    zoomOut.setTooltip ("Zoom out");
    fitButton.setTooltip ("Show the whole take");

    setWantsKeyboardFocus (true);
    reload ({});
    setSize (1100, 680);
    startTimerHz (30);
}

MidiEditor::~MidiEditor()
{
    alive->store (false);
}

void MidiEditor::reload (const juce::String& why)
{
    auto loaded = target->load ? target->load() : nullptr;
    history.clear();
    selected.clear();
    ready.reset();
    appliedVersion = renderedVersion = version;
    renderDue = 0.0;
    awaitingBind = false;
    baseline = target->revision ? target->revision() : 0;
    if (loaded == nullptr)
    {
        current = {};
        editable = false;
        setStatus (why.isNotEmpty() ? why : juce::String ("This take has no MIDI any more."), Palette::recording);
    }
    else
    {
        current = *loaded;
        editable = current.renderable();
        if (! editable)
            setStatus ("Played on " + (current.instrumentName.isNotEmpty() ? current.instrumentName : juce::String ("a plugin"))
                           + ": only takes on one built-in instrument can be re-rendered, so the notes are read-only.",
                       Palette::overdubbing);
        else
            setStatus (why, Palette::overdubbing);
    }
    const auto instrument = current.instrumentName.isNotEmpty() ? current.instrumentName : current.instrument;
    subtitle.setText (target->title + juce::String::fromUTF8 ("  \xc2\xb7  ") + instrument + juce::String::fromUTF8 ("  \xc2\xb7  ")
                          + lengthText (current.length, target->rate, target->grid) + juce::String::fromUTF8 ("  \xc2\xb7  ")
                          + juce::String ((int) current.notes.size()) + (current.notes.size() == 1 ? " note" : " notes"),
                      juce::dontSendNotification);
    fitView();
    updateControls();
    repaint();
}

void MidiEditor::fitView()
{
    viewStart = 0.0;
    viewLength = (double) std::max<int64_t> (1, current.length);
    int lo = 127, hi = 0;
    for (const auto& n : current.notes)
    {
        lo = std::min (lo, (int) n.pitch);
        hi = std::max (hi, (int) n.pitch);
    }
    if (lo > hi) { lo = 60; hi = 60; }
    lo -= 4;
    hi += 4;
    while (hi - lo < 24) { --lo; ++hi; }
    lowPitch = std::clamp (lo, 0, 127);
    highPitch = std::clamp (hi, lowPitch + 1, 127);
}

void MidiEditor::select (const std::vector<uint32_t>& ids)
{
    selected = ids;
    updateControls();
    repaint();
}

std::vector<uint32_t> MidiEditor::selection() const
{
    std::vector<uint32_t> ids;
    for (auto id : selected)
        if (current.find (id) != nullptr)
            ids.push_back (id);
    return ids;
}

std::vector<uint32_t> MidiEditor::targetIds() const
{
    auto ids = selection();
    return ids.empty() ? MidiEdit::allIds (current) : ids;
}

void MidiEditor::setStatus (const juce::String& text, juce::Colour colour)
{
    if (status == text && statusColour == colour)
        return;
    status = text;
    statusColour = colour;
    repaint();
}

void MidiEditor::updateControls()
{
    const bool any = ! selection().empty();
    undoButton.setEnabled (editable && history.canUndo());
    redoButton.setEnabled (editable && history.canRedo());
    quantizeButton.setEnabled (editable && ! current.notes.empty());
    quantizeEnds.setEnabled (editable);
    deleteButton.setEnabled (editable && any);
}

//==============================================================================
void MidiEditor::edited (const MidiClip& before)
{
    history.push (before);
    ++version;
    renderDue = juce::Time::getMillisecondCounterHiRes() + kRenderDelayMs;
    updateControls();
    repaint();
}

void MidiEditor::undo()
{
    if (! editable || ! history.undo (current))
        return;
    ++version;
    renderDue = juce::Time::getMillisecondCounterHiRes() + kRenderDelayMs;
    updateControls();
    repaint();
}

void MidiEditor::redo()
{
    if (! editable || ! history.redo (current))
        return;
    ++version;
    renderDue = juce::Time::getMillisecondCounterHiRes() + kRenderDelayMs;
    updateControls();
    repaint();
}

void MidiEditor::removeSelected()
{
    const auto before = current;
    if (editable && MidiEdit::remove (current, selection()))
    {
        selected.clear();
        edited (before);
    }
}

void MidiEditor::quantizeSelected()
{
    const auto before = current;
    if (editable && MidiEdit::quantize (current, targetIds(), target->grid, quantizeEnds.getToggleState()))
        edited (before);
}

void MidiEditor::transposeSelected (int semitones)
{
    const auto before = current;
    if (editable && MidiEdit::move (current, selection(), 0, semitones))
        edited (before);
}

void MidiEditor::nudgeSelected (int steps)
{
    const auto before = current;
    if (editable && MidiEdit::move (current, selection(), steps * stepSamples(), 0))
        edited (before);
}

int64_t MidiEditor::stepSamples() const
{
    return std::max<int64_t> (1, (int64_t) std::llround (target->grid.step()));
}

int64_t MidiEditor::snapTime (double t, bool free) const
{
    return free ? (int64_t) std::llround (t) : target->grid.snap (t);
}

//==============================================================================
void MidiEditor::startRender()
{
    rendering = true;
    auto job = std::make_shared<Render>();
    job->clip = current;
    job->version = version;
    const auto rate = target->rate;
    auto flag = alive;
    juce::Component::SafePointer<MidiEditor> safe (this);
    const bool started = juce::Thread::launch ([job, rate, flag, safe]
    {
        job->ok = MidiRender::render (job->clip, rate, job->left, job->right, job->error);
        if (! flag->load())
            return;
        juce::MessageManager::callAsync ([job, safe]
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            self->rendering = false;
            self->renderedVersion = job->version;
            if (! job->ok)
                self->setStatus (job->error, Palette::recording);
            else if (job->version == self->version)
                self->ready = job;   // an older one is dropped: the newer version renders next
        });
    });
    if (! started)
    {
        rendering = false;
        setStatus ("Could not start rendering the edit.", Palette::recording);
    }
}

void MidiEditor::timerCallback()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();

    // something else changed the take (a project undo, an overdub, a cleared loop): start again from it
    if (! awaitingBind && target->revision && target->revision() != baseline && drag == Drag::None)
    {
        if (closeRequested && version == appliedVersion)
        {
            if (onClose) onClose();
            return;
        }
        reload ("The take changed outside the editor: reloaded (unapplied edits are gone).");
        return;
    }
    const auto blocked = target->blocked ? target->blocked() : juce::String();
    if (awaitingBind && ! (target->applying && target->applying()))
    {
        awaitingBind = false;
        const auto now = target->revision ? target->revision() : 0;
        if (now == baseline && version == appliedVersion)
        {
            // the engine refused it (the loop changed as it arrived): render and apply again
            appliedVersion = renderedVersion = 0;
            renderDue = 0.0;
        }
        baseline = now;
    }

    if (editable && ! rendering && version != appliedVersion && version != renderedVersion
        && (now >= renderDue || closeRequested) && drag == Drag::None)
    {
        setStatus ("Rendering the edit" + juce::String::fromUTF8 ("\xe2\x80\xa6"), Palette::textDim);
        startRender();
    }
    if (ready != nullptr && ready->version != version)
        ready.reset();
    if (ready != nullptr && ! awaitingBind)
    {
        if (blocked.isNotEmpty())
            setStatus ("Waiting: " + blocked, Palette::overdubbing);
        else
        {
            juce::String error;
            auto job = std::move (ready);
            auto clip = std::make_shared<const MidiClip> (job->clip);
            if (target->apply (clip, job->left, job->right, error))
            {
                appliedVersion = job->version;
                appliedOnce = true;
                awaitingBind = true;
                setStatus ("Playing the edit.", Palette::playing);
                if (onEdited) onEdited();
            }
            else
            {
                setStatus (error, Palette::recording);
                renderedVersion = 0;   // try again on the next tick
                renderDue = now + 500.0;
            }
        }
    }
    if (closeRequested && ! awaitingBind && (version == appliedVersion || ! editable))
    {
        if (onClose) onClose();
        return;
    }

    if (target->playhead && target->playhead() >= 0)
        repaint (rollArea().toNearestInt());
}

void MidiEditor::requestClose()
{
    closeRequested = true;
    if (version != appliedVersion && editable)
        setStatus ("Applying the last edit" + juce::String::fromUTF8 ("\xe2\x80\xa6"), Palette::textDim);
    timerCallback();
}

//==============================================================================
juce::Rectangle<float> MidiEditor::rollArea() const
{
    auto r = getLocalBounds().reduced (16).toFloat();
    r.removeFromTop (60 + 44);      // header, toolbar
    r.removeFromBottom (36);        // footer
    r.removeFromBottom (kVelocityHeight + 8);
    r.removeFromLeft ((float) kKeysWidth);
    return r;
}

juce::Rectangle<float> MidiEditor::velocityArea() const
{
    auto r = getLocalBounds().reduced (16).toFloat();
    r.removeFromBottom (36);
    r = r.removeFromBottom ((float) kVelocityHeight);
    r.removeFromLeft ((float) kKeysWidth);
    return r;
}

float MidiEditor::rowHeight() const
{
    return rollArea().getHeight() / (float) (highPitch - lowPitch + 1);
}

float MidiEditor::xOf (double t) const
{
    const auto r = rollArea();
    return r.getX() + (float) ((t - viewStart) / std::max (1.0, viewLength)) * r.getWidth();
}

double MidiEditor::tOf (float x) const
{
    const auto r = rollArea();
    return viewStart + (double) ((x - r.getX()) / std::max (1.0f, r.getWidth())) * viewLength;
}

float MidiEditor::yOf (int pitch) const
{
    return rollArea().getY() + (float) (highPitch - pitch) * rowHeight();
}

int MidiEditor::pitchOf (float y) const
{
    return std::clamp (highPitch - (int) std::floor ((y - rollArea().getY()) / std::max (1.0f, rowHeight())), 0, 127);
}

std::vector<juce::Rectangle<float>> MidiEditor::noteRects (const MidiNote& n) const
{
    // a loop's note held past its end goes on over the loop start
    std::vector<juce::Rectangle<float>> rects;
    const auto len = std::max<int64_t> (n.length, 1);
    const auto y = yOf (n.pitch), h = std::max (2.0f, rowHeight() - 1.0f);
    const auto add = [&] (double from, double to)
    {
        const auto x0 = xOf (from), x1 = std::max (xOf (to), x0 + 3.0f);
        rects.push_back ({ x0, y, x1 - x0, h });
    };
    if (current.cyclic && current.length > 0 && n.start + len > current.length)
    {
        add ((double) n.start, (double) current.length);
        add (0.0, (double) std::min<int64_t> (n.start + len - current.length, current.length));
    }
    else
        add ((double) n.start, (double) std::min<int64_t> (n.start + len, std::max<int64_t> (current.length, n.start + len)));
    return rects;
}

const MidiNote* MidiEditor::noteAt (juce::Point<float> p, bool& onEdge) const
{
    onEdge = false;
    for (auto it = current.notes.rbegin(); it != current.notes.rend(); ++it)
    {
        const auto rects = noteRects (*it);
        for (size_t i = 0; i < rects.size(); ++i)
            if (rects[i].expanded (0.0f, 0.5f).contains (p))
            {
                onEdge = i + 1 == rects.size() && p.x >= rects[i].getRight() - std::min (kEdgePixels, rects[i].getWidth() / 3.0f);
                return &*it;
            }
    }
    return nullptr;
}

//==============================================================================
void MidiEditor::resized()
{
    auto r = getLocalBounds().reduced (16);
    auto header = r.removeFromTop (60);
    title.setBounds (header.removeFromTop (30));
    subtitle.setBounds (header.removeFromTop (24));

    auto bar = r.removeFromTop (44).withTrimmedBottom (8);
    const auto place = [&bar] (juce::Component& c, int w, int gap = 6)
    {
        c.setBounds (bar.removeFromLeft (w));
        bar.removeFromLeft (gap);
    };
    place (undoButton, 72);
    place (redoButton, 72, 18);
    place (gridLabel, 40);
    place (gridChoice, 132);
    place (quantizeButton, 96);
    place (quantizeEnds, 120, 18);
    place (deleteButton, 80);
    fitButton.setBounds (bar.removeFromRight (56));
    bar.removeFromRight (6);
    zoomIn.setBounds (bar.removeFromRight (36));
    bar.removeFromRight (6);
    zoomOut.setBounds (bar.removeFromRight (36));

    auto footer = r.removeFromBottom (36).withTrimmedTop (4);
    closeButton.setBounds (footer.removeFromRight (96));
}

juce::String MidiEditor::layoutProblem() const
{
    const juce::Component* row[] = { &undoButton, &redoButton, &gridLabel, &gridChoice, &quantizeButton, &quantizeEnds,
                                     &deleteButton, &zoomOut, &zoomIn, &fitButton };
    for (size_t i = 0; i < std::size (row); ++i)
    {
        if (! getLocalBounds().contains (row[i]->getBounds()))
            return "toolbar control " + juce::String ((int) i) + " is outside the editor";
        for (size_t j = i + 1; j < std::size (row); ++j)
            if (row[i]->getBounds().intersects (row[j]->getBounds()))
                return "toolbar controls " + juce::String ((int) i) + " and " + juce::String ((int) j) + " overlap";
    }
    if (rollArea().getHeight() < 120.0f || rollArea().getWidth() < 300.0f)
        return "the piano roll is too small: " + rollArea().toString();
    if (rowHeight() < 4.0f)
        return "note rows are too thin";
    return {};
}

void MidiEditor::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    const auto roll = rollArea();
    const auto vel = velocityArea();
    const auto keys = roll.withX (roll.getX() - (float) kKeysWidth).withWidth ((float) kKeysWidth - 2.0f);

    // panels
    for (auto panel : { roll.withLeft (keys.getX()), vel.withLeft (keys.getX()) })
    {
        g.setColour (Palette::panel);
        g.fillRoundedRectangle (panel.expanded (4.0f), 6.0f);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (panel.expanded (4.0f), 6.0f, 1.0f);
    }

    // rows and keys
    const auto rh = rowHeight();
    {
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (roll.getUnion (keys).toNearestInt());
        for (int p = lowPitch; p <= highPitch; ++p)
        {
            const auto y = yOf (p);
            if (isBlack (p))
            {
                g.setColour (Palette::cellEmpty);
                g.fillRect (roll.getX(), y, roll.getWidth(), rh);
            }
            g.setColour (isBlack (p) ? Palette::background : Palette::textQuiet.withAlpha (0.55f));
            g.fillRect (keys.getX(), y, keys.getWidth(), rh - 1.0f);
            if (p % 12 == 0)
            {
                g.setColour (Palette::line);
                g.drawHorizontalLine ((int) (y + rh), roll.getX(), roll.getRight());
                if (rh >= 9.0f)
                {
                    g.setColour (Palette::background);
                    g.setFont (monoFont (Type::caption));
                    drawFitted (g, noteName (p), keys.withY (y).withHeight (juce::jmax (rh, 12.0f)).toNearestInt().reduced (3, 0),
                                juce::Justification::centredRight);
                }
            }
        }
    }

    // beats and bars
    const auto& grid = target->grid;
    const auto step = grid.step();
    if (step > 0.0 && viewLength / step < 2000.0)
    {
        const auto first = std::ceil ((viewStart - grid.origin) / step);
        for (auto k = first; ; k += 1.0)
        {
            const auto t = grid.origin + k * step;
            if (t > viewStart + viewLength) break;
            const auto beats = k / std::max (1, grid.division);
            const bool isBeat = std::abs (beats - std::round (beats)) < 1e-6;
            const bool isBar = isBeat && ((long long) std::llround (beats)) % std::max (1, grid.beatsPerBar) == 0;
            g.setColour (isBar ? Palette::textQuiet.withAlpha (0.55f) : isBeat ? Palette::line.brighter (0.3f) : Palette::line.withAlpha (0.6f));
            const auto x = xOf (t);
            g.drawVerticalLine ((int) x, roll.getY(), roll.getBottom());
            g.drawVerticalLine ((int) x, vel.getY(), vel.getBottom());
        }
    }
    // the take's end
    if (current.length > 0)
    {
        const auto x = xOf ((double) current.length);
        if (x < roll.getRight())
        {
            g.setColour (Palette::background.withAlpha (0.7f));
            g.fillRect (juce::Rectangle<float> (x, roll.getY(), roll.getRight() - x, roll.getHeight()));
        }
    }

    // notes
    {
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (roll.toNearestInt());
        const auto sel = selection();
        for (const auto& n : current.notes)
        {
            const bool on = std::find (sel.begin(), sel.end(), n.id) != sel.end();
            const auto base = on ? Palette::selected : Palette::accent;
            const auto fill = base.withMultipliedAlpha (0.45f + 0.55f * (float) n.velocity / 127.0f);
            for (const auto& rect : noteRects (n))
            {
                g.setColour (fill);
                g.fillRoundedRectangle (rect, 2.0f);
                g.setColour (on ? Palette::selected : Palette::accent.brighter (0.4f));
                g.drawRoundedRectangle (rect, 2.0f, 1.0f);
            }
        }
        if (drag == Drag::Marquee)
        {
            g.setColour (Palette::selected.withAlpha (0.12f));
            g.fillRect (marquee);
            g.setColour (Palette::selected.withAlpha (0.6f));
            g.drawRect (marquee, 1.0f);
        }
        if (target->playhead)
            if (const auto at = target->playhead(); at >= 0)
            {
                g.setColour (Palette::playing);
                g.drawVerticalLine ((int) xOf ((double) at), roll.getY(), roll.getBottom());
            }
    }

    // velocities
    {
        juce::Graphics::ScopedSaveState clip (g);
        g.reduceClipRegion (vel.toNearestInt());
        const auto sel = selection();
        for (const auto& n : current.notes)
        {
            const bool on = std::find (sel.begin(), sel.end(), n.id) != sel.end();
            const auto x = xOf ((double) n.start);
            const auto top = vel.getBottom() - (vel.getHeight() - 6.0f) * (float) n.velocity / 127.0f;
            g.setColour (on ? Palette::selected : Palette::accent);
            g.fillRect (juce::Rectangle<float> (x, top, 2.0f, vel.getBottom() - top));
            g.fillEllipse (x - 3.0f, top - 3.0f, 8.0f, 6.0f);
        }
    }
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::caption, true));
    drawFitted (g, "VEL", vel.withX (keys.getX()).withWidth (keys.getWidth()).toNearestInt(), juce::Justification::centred);

    // footer: the status, else the hints
    auto footer = getLocalBounds().reduced (16).removeFromBottom (36).withTrimmedTop (4);
    footer.removeFromRight (108);
    g.setFont (uiFont (Type::small));
    if (status.isNotEmpty())
    {
        g.setColour (statusColour);
        drawFitted (g, status, footer, juce::Justification::centredLeft, 2);
    }
    else if (editable)
    {
        g.setColour (Palette::textQuiet);
        drawFitted (g, juce::String::fromUTF8 ("Double-click: add  \xc2\xb7  drag: move (Alt: off the grid)  \xc2\xb7  right edge: length  \xc2\xb7  "
                                               "Delete: remove  \xc2\xb7  arrows: move / transpose  \xc2\xb7  lane below: velocity"),
                    footer, juce::Justification::centredLeft, 2);
    }
}

//==============================================================================
void MidiEditor::mouseMove (const juce::MouseEvent& e)
{
    bool edge = false;
    const auto* n = editable ? noteAt (e.position, edge) : nullptr;
    setMouseCursor (n == nullptr ? juce::MouseCursor::NormalCursor
                                 : edge ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::DraggingHandCursor);
}

void MidiEditor::mouseDown (const juce::MouseEvent& e)
{
    grabKeyboardFocus();
    drag = Drag::None;
    dragChanged = false;
    dragFrom = e.position;
    dragBase = current;
    if (! editable)
        return;
    if (velocityArea().contains (e.position))
    {
        drag = Drag::Velocity;
        mouseDrag (e);
        return;
    }
    if (! rollArea().contains (e.position))
        return;
    bool edge = false;
    if (const auto* n = noteAt (e.position, edge))
    {
        dragNote = n->id;
        const bool on = std::find (selected.begin(), selected.end(), n->id) != selected.end();
        if (e.mods.isShiftDown() || e.mods.isCommandDown())
        {
            if (on) selected.erase (std::remove (selected.begin(), selected.end(), n->id), selected.end());
            else selected.push_back (n->id);
            updateControls();
            repaint();
            if (on) return;
        }
        else if (! on)
            selected = { n->id };
        drag = edge ? Drag::Resize : Drag::Move;
    }
    else
    {
        drag = Drag::Marquee;
        marqueeBase = (e.mods.isShiftDown() || e.mods.isCommandDown()) ? selected : std::vector<uint32_t>();
        selected = marqueeBase;
        marquee = { e.position, e.position };
    }
    updateControls();
    repaint();
}

void MidiEditor::mouseDrag (const juce::MouseEvent& e)
{
    const bool free = e.mods.isAltDown();
    switch (drag)
    {
        case Drag::Move:
        case Drag::Resize:
        {
            const auto* anchor = dragBase.find (dragNote);
            if (anchor == nullptr || e.getDistanceFromDragStart() < 3)
                return;
            current = dragBase;
            const auto ids = selection();
            const auto dtRaw = tOf (e.position.x) - tOf (dragFrom.x);
            if (drag == Drag::Move)
            {
                const auto dt = snapTime ((double) anchor->start + dtRaw, free) - anchor->start;
                const auto dp = pitchOf (e.position.y) - pitchOf (dragFrom.y);
                MidiEdit::move (current, ids, dt, dp);
            }
            else
            {
                const auto end = std::max<int64_t> (snapTime ((double) anchor->end() + dtRaw, free), anchor->start + MidiEdit::kMinLength);
                MidiEdit::resize (current, ids, end - anchor->end());
            }
            dragChanged = true;
            repaint();
            break;
        }
        case Drag::Marquee:
        {
            marquee = juce::Rectangle<float> (dragFrom, e.position).getIntersection (rollArea());
            selected = marqueeBase;
            for (const auto& n : current.notes)
                for (const auto& rect : noteRects (n))
                    if (rect.intersects (marquee) && std::find (selected.begin(), selected.end(), n.id) == selected.end())
                        selected.push_back (n.id);
            updateControls();
            repaint();
            break;
        }
        case Drag::Velocity:
        {
            const auto v = velocityArea();
            const auto velocity = juce::jlimit (1, 127, (int) std::lround (127.0f * (v.getBottom() - e.position.y) / std::max (1.0f, v.getHeight() - 6.0f)));
            // the note whose stem is nearest the pointer; a selected one sets the whole selection
            const MidiNote* nearest = nullptr;
            float best = 8.0f;
            for (const auto& n : dragBase.notes)
                if (const auto d = std::abs (xOf ((double) n.start) - dragFrom.x); d <= best)
                {
                    best = d;
                    nearest = &n;
                }
            if (nearest == nullptr)
                return;
            current = dragBase;
            const auto sel = selection();
            const bool inSelection = std::find (sel.begin(), sel.end(), nearest->id) != sel.end();
            dragChanged = MidiEdit::setVelocity (current, inSelection ? sel : std::vector<uint32_t> { nearest->id }, velocity) || dragChanged;
            repaint();
            break;
        }
        case Drag::None:
            break;
    }
}

void MidiEditor::mouseUp (const juce::MouseEvent&)
{
    const auto was = drag;
    drag = Drag::None;
    if ((was == Drag::Move || was == Drag::Resize || was == Drag::Velocity) && dragChanged)
        edited (dragBase);   // `current` holds the result
    repaint();
}

void MidiEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (! editable || ! rollArea().contains (e.position))
        return;
    bool edge = false;
    if (const auto* n = noteAt (e.position, edge))
    {
        // double-click a note: remove it
        const auto before = current;
        if (MidiEdit::remove (current, { n->id }))
        {
            selected.clear();
            edited (before);
        }
        return;
    }
    const auto t = tOf (e.position.x);
    const auto stepLen = stepSamples();
    auto start = e.mods.isAltDown() ? (int64_t) std::llround (t)
                                    : (int64_t) (target->grid.origin + std::floor ((t - target->grid.origin) / (double) stepLen) * (double) stepLen);
    start = std::clamp<int64_t> (start, 0, std::max<int64_t> (0, current.length - 1));
    const auto before = current;
    const auto id = MidiEdit::addNote (current, start, stepLen, pitchOf (e.position.y), 100);
    if (id != 0)
    {
        selected = { id };
        edited (before);
    }
}

void MidiEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    const auto length = (double) std::max<int64_t> (1, current.length);
    if (e.mods.isCommandDown() || e.mods.isCtrlDown())
    {
        const auto at = tOf (e.position.x);
        const auto factor = w.deltaY > 0 ? 0.8 : 1.25;
        viewLength = std::clamp (viewLength * factor, target->grid.step(), length);
        viewStart = std::clamp (at - (at - viewStart) * factor, 0.0, std::max (0.0, length - viewLength));
    }
    else if (e.mods.isShiftDown() || std::abs (w.deltaX) > std::abs (w.deltaY))
    {
        const auto d = (std::abs (w.deltaX) > std::abs (w.deltaY) ? w.deltaX : w.deltaY);
        viewStart = std::clamp (viewStart - d * viewLength * 0.5, 0.0, std::max (0.0, length - viewLength));
    }
    else
    {
        const auto rows = w.deltaY > 0 ? 2 : -2;
        const auto span = highPitch - lowPitch;
        lowPitch = std::clamp (lowPitch + rows, 0, 127 - span);
        highPitch = lowPitch + span;
    }
    repaint();
}

bool MidiEditor::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const auto code = key.getKeyCode();
    if (mods.isCommandDown())
    {
        if (code == 'Z' && mods.isShiftDown()) { redo(); return true; }
        if (code == 'Z') { undo(); return true; }
        if (code == 'Y') { redo(); return true; }
        if (code == 'A') { select (MidiEdit::allIds (current)); return true; }
        return false;
    }
    if (code == juce::KeyPress::escapeKey) { requestClose(); return true; }
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) { removeSelected(); return true; }
    if (code == juce::KeyPress::upKey) { transposeSelected (mods.isShiftDown() ? 12 : 1); return true; }
    if (code == juce::KeyPress::downKey) { transposeSelected (mods.isShiftDown() ? -12 : -1); return true; }
    if (code == juce::KeyPress::leftKey) { nudgeSelected (-1); return true; }
    if (code == juce::KeyPress::rightKey) { nudgeSelected (1); return true; }
    if (code == 'Q') { quantizeSelected(); return true; }
    return false;
}

//==============================================================================
MidiEditWindow::MidiEditWindow (const juce::String& name, MidiEditor* editor)
    : juce::DocumentWindow (name, Palette::background, juce::DocumentWindow::closeButton)
{
    setUsingNativeTitleBar (true);
    setContentOwned (editor, true);
    setResizable (true, false);
    setResizeLimits (900, 520, 3200, 2000);
}

void MidiEditWindow::closeButtonPressed()
{
    if (auto* editor = getEditor())
        editor->requestClose();
}

MidiEditor* MidiEditWindow::getEditor() const
{
    return dynamic_cast<MidiEditor*> (getContentComponent());
}
} // namespace lm
