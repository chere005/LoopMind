#include "MidiEditSession.h"

#include "MidiTakes.h"
#include "SongModel.h"
#include "../engine/Engine.h"

#include <cmath>
#include <utility>

namespace lm
{
namespace
{
uint64_t mix (uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ull; }

const juce::String kEllipsis = juce::String::fromUTF8 ("\xe2\x80\xa6");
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
    auto* e = &engine;
    auto* p = &info;
    target->measure = [e, s] (MidiEditTarget& m)
    {
        m.rate = e->clipRate();
        const auto& ts = e->transport();
        const auto bpm = ts.sceneBpm[(size_t) s].load() > 0.0 ? ts.sceneBpm[(size_t) s].load() : ts.bpm.load();
        const auto den = std::max (1, ts.denominator.load());
        m.grid.beat = m.rate * 60.0 / std::max (1.0, bpm) * 4.0 / den;
        m.grid.beatsPerBar = std::max (1, ts.numerator.load());
    };
    target->measure (*target);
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
            h = mix (h, cell->changes);
        }
        h = mix (h, (uint64_t) e->slotStatus (t, s).layerCount.load());
        h = mix (h, (uint64_t) e->slotStatus (t, s).contentVersion.load());
        return h;
    };
    target->applying = [p, t, s]
    {
        const auto& cell = p->loopMidi[(size_t) t][(size_t) s];
        return cell != nullptr && cell->pendingTag != 0;
    };
    const auto tag = std::make_shared<uint32_t> (0u);   // the last apply's clip
    target->apply = [e, p, t, s, tag] (std::shared_ptr<const MidiAudio> edited, juce::String& err)
    {
        return MidiTakes::installLoop (*e, *p, t, s, *edited, err, tag.get());
    };
    target->landed = [p, t, s, tag]
    {
        const auto& cell = p->loopMidi[(size_t) t][(size_t) s];
        if (cell == nullptr || cell->tag != *tag)
            return Landing::Refused;
        return cell->changes == 0 ? Landing::Landed : Landing::Changed;
    };
    target->sound = [e, p, t, s] (const std::shared_ptr<MidiRender::Sound>& previous, juce::String& err)
    {
        return MidiTakes::soundNow (*e, *p, t, s, err, previous);
    };
    target->soundProblem = [e, p, t, s] { return MidiTakes::soundProblem (*e, *p, t, s); };
    target->audio = [e, p, t, s] { return MidiTakes::loopAudio (*e, *p, t, s); };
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
    auto* e = &engine;
    auto* model = &song;
    target->measure = [e, model, id] (MidiEditTarget& m)
    {
        m.rate = e->clipRate();
        m.grid.beat = (double) std::max<int64_t> (1, model->beatSamples());
        m.grid.beatsPerBar = (int) std::max<int64_t> (1, model->barSamples() / std::max<int64_t> (1, model->beatSamples()));
        if (const auto* it = model->find (id))
            m.grid.origin = -(double) (it->start - it->offset);   // the timeline's beats, on the take's axis
    };
    target->measure (*target);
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
    target->apply = [model, id] (std::shared_ptr<const MidiAudio> edited, juce::String& err)
    {
        auto take = std::make_shared<SongTake>();
        take->channels = edited->channels;
        if (! model->replaceMidi (id, std::make_shared<const MidiClip> (edited->clip), std::move (take)))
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

juce::String midiGapQuestion (uint8_t gaps)
{
    const bool unsure = (gaps & (MidiGap::kOtherAudio | MidiGap::kFadedLayers)) == 0;
    return juce::String (unsure ? "This loop may also hold audio its notes do not describe." : "This loop also holds audio its notes do not describe.")
         + " An edit replaces the whole loop, and that audio will not be in it. Undo brings it back."
         + ((gaps & MidiGap::kFadedLayers) != 0 ? " Notes that overdubbing had faded come back at full level." : "");
}

//==============================================================================
MidiEditSession::MidiEditSession (std::unique_ptr<MidiEditTarget> target, uint8_t acceptedGaps, size_t maxAudioBytes)
    : take (std::move (target)), accepted (acceptedGaps), history (maxAudioBytes)
{
    jassert (take != nullptr);
    reload ({});
}

MidiEditSession::~MidiEditSession()
{
    dropJob();   // (its plugins go here, on the message thread)
}

void MidiEditSession::dropJob()
{
    if (job == nullptr)
        return;
    job->stop.store (true);
    if (job->thread.joinable())
        job->thread.join();   // (it looks at `stop` between two blocks)
    job = nullptr;
}

void MidiEditSession::reload (const juce::String& why)
{
    dropJob();
    if (take->measure)
        take->measure (*take);   // (another device rate: the take was converted to it)
    const auto now = take->load ? take->load() : nullptr;
    history.clear();
    first = applied = history.present();
    failed = pendingId = readyId = heldBack = 0;
    pending = ready = nullptr;
    binding = stuck = moved = busy = gapBlocked = originalKept = waitsForUndo = false;
    left = 0;
    refusals = 0;
    due = retryAt = 0.0;
    baseline = take->revision ? take->revision() : 0;
    readOnly = idle = present = {};
    loaded = now != nullptr;
    clip = loaded ? *now : MidiClip();
    if (! loaded)
        idle = why.isNotEmpty() ? why : juce::String ("This take has no MIDI any more.");
    else if (! take->isLoop())
    {
        if (! clip.renderable())
            readOnly = "Played on " + (clip.instrumentName.isNotEmpty() ? clip.instrumentName : juce::String ("a plugin"))
                     + ": only takes on one built-in instrument can be re-rendered, so the notes are read-only.";
    }
    else if (gapBlocked = (clip.gaps & ~accepted) != 0; gapBlocked)
        readOnly = "This loop holds audio its notes do not describe, so the notes are read-only here. Close, then choose Edit MIDI again to edit them.";
    else
    {
        soundWas = take->soundProblem ? take->soundProblem() : juce::String();
        sound = take->sound (sound, readOnly);
        if (sound != nullptr)
        {
            readOnly = {};
            if (sound->id != clip.instrument || sound->name != clip.instrumentName)
                present = "Played on " + (clip.instrumentName.isNotEmpty() ? clip.instrumentName : juce::String ("another instrument"))
                     + ". An edit plays all notes on this track's present instrument, " + sound->name + ".";
        }
    }
    if (loaded)
        idle = present;
    if (why.isNotEmpty() && loaded)
        idle = idle.isEmpty() ? why : why + " " + idle;
    sayIdle();
    if (onReload)
        onReload();
}

void MidiEditSession::sayIdle()
{
    if (! loaded)
        say (idle, Tone::Error);
    else
        say (readOnly.isNotEmpty() ? readOnly : idle, Tone::Warning);
}

void MidiEditSession::say (const juce::String& what, Tone how)
{
    text = what;
    tone = how;
    busy = false;
}

//==============================================================================
void MidiEditSession::changed()
{
    moved = true;
    stuck = false;
    refusals = 0;
    retryAt = 0.0;
    closeRequested = closeRequested && closeByPlayer;   // (the player goes on in this take)
}

void MidiEditSession::edited (const MidiClip& before)
{
    history.push (before);
    changed();
}

bool MidiEditSession::canUndo() const noexcept
{
    return loaded && (editable() ? history.canUndo() : history.undoHasAudio());
}

bool MidiEditSession::canRedo() const noexcept
{
    return loaded && (editable() ? history.canRedo() : history.redoHasAudio());
}

void MidiEditSession::undo()
{
    if (! canUndo() || ! history.undo (clip))
        return;
    changed();
}

void MidiEditSession::redo()
{
    if (! canRedo() || ! history.redo (clip))
        return;
    changed();
}

//==============================================================================
bool MidiEditSession::editPending() const noexcept
{
    return loaded && ! finished && (binding || history.present() != applied) && history.present() != left;
}

void MidiEditSession::leaveOut()
{
    left = editPending() ? history.present() : left;
}

void MidiEditSession::requestClose()
{
    if (waitsForUndo && heldBack == history.present())
    {
        finished = true;   // (told that it waits, and asked again)
        return;
    }
    closeRequested = closeByPlayer = true;
    if (canApply())
    {
        say ("Applying the last edit" + kEllipsis, Tone::Quiet);
        busy = true;
    }
}

void MidiEditSession::requestCloseWhenIn()
{
    closeRequested = true;
    closeByPlayer = false;
    if (canApply() && ! busy)   // (busy: the status says what it waits for)
    {
        say ("Applying the last edit" + kEllipsis, Tone::Quiet);
        busy = true;
    }
}

/** An edit is not in the take yet and can still get there. */
bool MidiEditSession::canApply() const
{
    if (! loaded || stuck || history.present() == applied)
        return false;
    return history.audio() != nullptr || (readOnly.isEmpty() && failed != history.present());
}

void MidiEditSession::tick (double now, bool dragging)
{
    if (finished)
        return;
    if (moved)
    {
        moved = false;
        due = now + kRenderDelayMs;
    }
    collect();
    if (binding)
        settle (now);
    // something else changed the take (a project undo, an overdub, a cleared loop): start again from it
    if (! finished && ! binding && take->revision && take->revision() != baseline && ! dragging)
    {
        if (mayClose())
            finished = true;
        else
        {
            closeRequested = false;   // (the player sees what became of the edit)
            accepted = 0;             // (agreed to for the audio as it was: what came in since is asked about)
            reload ("The take changed outside the editor: reloaded (unapplied edits are gone).");
        }
        return;
    }
    if (! dragging)
    {
        checkSound (now);
        if (canApply())
            advance (now);
        else if (busy && ! binding && history.present() == applied)
            sayIdle();   // an undo came back to what plays before the edit was in
    }
    if (! binding && mayClose())
        finished = true;
}

void MidiEditSession::collect()
{
    if (job == nullptr || ! job->done.load())
        return;
    job->thread.join();
    const auto finishedJob = std::move (job);
    if (finishedJob->id != history.present())
        return;   // an older one: the newer notes render next
    if (! finishedJob->ok)
    {
        failed = finishedJob->id;
        closeRequested = false;
        say (finishedJob->error, Tone::Error);
        return;
    }
    auto audio = std::make_shared<MidiAudio>();
    audio->clip = std::move (finishedJob->clip);
    audio->channels.push_back (std::move (finishedJob->left));
    audio->channels.push_back (std::move (finishedJob->right));
    ready = std::move (audio);
    readyId = finishedJob->id;
}

void MidiEditSession::settle (double now)
{
    if (take->applying && take->applying())
    {
        // a stopped device takes it when it starts again: only this edit, no later one
        if (closeRequested && now - bindingSince > 3000.0)
        {
            const auto id = history.present();
            finished = closeByPlayer && (id == pendingId || id == heldBack);
            if (! closeByPlayer)
                say ("The audio device is not running, so the latest changes are not in the loop. They go in when it runs again.",
                     Tone::Warning);
            else if (! finished)
            {
                heldBack = id;
                closeRequested = false;
                say ("The audio device is not running, so the latest changes are not in the loop. They go in when it runs again. Close again to leave them out.",
                     Tone::Warning);
            }
        }
        return;
    }
    binding = false;
    heldBack = 0;
    switch (take->landed ? take->landed() : MidiEditTarget::Landing::Landed)
    {
        case MidiEditTarget::Landing::Landed: inPlace(); break;
        case MidiEditTarget::Landing::Changed: applied = pendingId; break;   // (the revision says so: reload)
        case MidiEditTarget::Landing::Refused: refused (take->blocked ? take->blocked() : juce::String(), now); break;
    }
}

void MidiEditSession::checkSound (double now)
{
    if (! loaded || ! take->isLoop() || ! take->soundProblem || now < soundAt || job != nullptr || gapBlocked)
        return;
    soundAt = now + 500.0;
    const auto problem = take->soundProblem();
    if (problem == soundWas)
        return;
    soundWas = problem;
    readOnly = problem;
    if (problem.isEmpty())
        if (auto next = take->sound (sound, readOnly); next != nullptr)
        {
            sound = std::move (next);
            readOnly = {};
            failed = 0;
        }
    sayIdle();
}

void MidiEditSession::advance (double now)
{
    if (binding || (now < due && ! closeRequested) || now < retryAt)
        return;
    const auto id = history.present();
    auto audio = history.audio();
    if (audio == nullptr && readyId == id)
        audio = ready;
    if (audio == nullptr)
    {
        if (job == nullptr)
            startRender (id);
        return;
    }
    if (const auto why = take->blocked ? take->blocked() : juce::String(); why.isNotEmpty())
    {
        say ("Waiting: " + why, Tone::Warning);
        busy = true;
        return;
    }
    install (std::move (audio), id, now);
}

void MidiEditSession::startRender (uint64_t id)
{
    auto next = std::make_unique<Job>();
    next->clip = clip;
    next->rate = take->rate;
    next->id = id;
    if (take->isLoop())
    {
        auto now = take->sound (sound, readOnly);
        if (now == nullptr)
        {
            soundWas = take->soundProblem ? take->soundProblem() : juce::String();
            closeRequested = false;
            say (readOnly + " The last edit is not in the loop.", Tone::Warning);
            return;
        }
        readOnly = {};
        sound = next->sound = std::move (now);
        next->rate = sound->rate;
        next->sound->describe (next->clip);
    }
    auto* work = next.get();
    try
    {
        next->thread = std::thread ([work]
        {
            try
            {
                work->ok = work->sound != nullptr
                               ? MidiRender::render (work->clip, *work->sound, work->rate, work->left, work->right, work->error, &work->stop)
                               : MidiRender::render (work->clip, work->rate, work->left, work->right, work->error, 4.0, &work->stop);
            }
            catch (const std::exception&)
            {
                work->error = "There is not enough memory to render the edit.";
            }
            work->done.store (true);
        });
    }
    catch (const std::exception&)
    {
        failed = id;
        closeRequested = false;
        say ("Could not start rendering the edit.", Tone::Error);
        return;
    }
    job = std::move (next);
    say ("Rendering the edit" + kEllipsis, Tone::Quiet);
    busy = true;
}

void MidiEditSession::install (std::shared_ptr<const MidiAudio> audio, uint64_t id, double now)
{
    if (! originalKept && keepOriginal && ! keepOriginal())
    {
        // Undo in this window has the recording, the project's undo would not once it is closed
        retryAt = now + 200.0;
        waitsForUndo = true;
        if (closeRequested && closeByPlayer)
        {
            heldBack = id;
            closeRequested = false;
        }
        say (heldBack == id ? "Another loop is still recording, and Undo cannot keep this one until that is over. The edit goes in then. Close again to leave it out."
                            : "Waiting: Undo cannot keep this loop as it was while another one is recording.",
             Tone::Warning);
        busy = true;
        return;
    }
    originalKept = true;
    if (std::exchange (waitsForUndo, false))
        heldBack = 0;
    if (take->audio && ! history.hasAudio (applied))
    {
        // what the edit replaces, for its undo: without it nothing is replaced
        auto before = take->audio();
        if (before == nullptr)
            return refused ("Its audio could not be kept for Undo.", now);
        history.sounded (applied, std::move (before));
    }
    juce::String error;
    if (! take->apply (audio, error))
        return refused (error, now);
    pending = std::move (audio);
    pendingId = id;
    if (onApplied)
        onApplied();
    if (! take->applying)
        return inPlace();
    binding = true;
    bindingSince = now;
}

void MidiEditSession::inPlace()
{
    applied = pendingId;
    baseline = take->revision ? take->revision() : 0;
    if (take->audio)
        history.sounded (applied, pending);
    if (take->isLoop())
        accepted = pending->clip.gaps;   // (the player agreed to lose those of the first recording, no later ones)
    if (history.present() == applied)
    {
        // what the take is played on now
        clip.instrument = pending->clip.instrument;
        clip.instrumentName = pending->clip.instrumentName;
        clip.macros = pending->clip.macros;
        clip.trim = pending->clip.trim;
        clip.early = pending->clip.early;
        clip.gaps = pending->clip.gaps;
        idle = applied == first ? present : juce::String();
        if (applied == first && take->isLoop())
            say ("Playing the recording as it was.", Tone::Good);
        else
            say ("Playing the edit.", Tone::Good);
    }
    pending = nullptr;
    ready = nullptr;
    readyId = 0;
    refusals = 0;
}

void MidiEditSession::refused (const juce::String& why, double now)
{
    retryAt = now + 200.0;
    if (++refusals < kMaxRefusals)
        return;
    stuck = true;
    closeRequested = false;
    say ("The take did not accept the edit" + (why.isNotEmpty() ? " (" + why.trimCharactersAtEnd (".") + ")" : juce::String())
             + ". It plays as it was. Change a note to try again, or close.", Tone::Error);
}
} // namespace lm
