#include "FbvBoard.h"
#include "../model/PedalboardLayout.h"
#include "../midi/BoardKeys.h"
#include "LoopMindLookAndFeel.h"
#include "PerformanceLabels.h"
#include "PedalboardPaint.h"
#include "../model/SongModel.h"
#include <bit>

namespace lm
{
namespace
{
const juce::String dot = juce::String::fromUTF8 (" \xc2\xb7 ");
const juce::String tick = juce::String::fromUTF8 (" \xe2\x9c\x93");

juce::Rectangle<int> place (juce::Rectangle<int> rect, BoardRect relative)
{
    return { rect.getX() + juce::roundToInt (relative.x * (float) rect.getWidth()),
             rect.getY() + juce::roundToInt (relative.y * (float) rect.getHeight()),
             juce::roundToInt (relative.w * (float) rect.getWidth()),
             juce::roundToInt (relative.h * (float) rect.getHeight()) };
}

juce::Rectangle<int> verticalBand (juce::Rectangle<int> bounds, float start, float end)
{
    const auto top = juce::roundToInt ((float) bounds.getHeight() * start);
    const auto bottom = juce::roundToInt ((float) bounds.getHeight() * end);
    return bounds.withY (bounds.getY() + top).withHeight (bottom - top);
}

// The board can be much taller than it is wide. Keep actions and mode names
// legible in the width left by the key caps, even at the minimum window size.
juce::Font fitBoardLabel (juce::Font font, const juce::String& text, int width)
{
    const auto natural = juce::GlyphArrangement::getStringWidth (font, text);
    if (natural > 0.0f && natural > (float) width)
        font.setHeight (juce::jmax (Type::caption, font.getHeight() * (float) width / natural));
    return font;
}

juce::Colour stateColour (ClipState state)
{
    switch (state)
    {
        case ClipState::ArmedRecord:
        case ClipState::Recording:   return Palette::recording;
        case ClipState::Overdubbing: return Palette::overdubbing;
        case ClipState::Playing:     return Palette::playing;
        case ClipState::Stopped:     return Palette::stopped;
        case ClipState::Empty:       break;
    }
    return Palette::text;
}

/** "press to RECORD" ...: what the next press of a track switch does. */
juce::String nextPress (const Engine& engine, int track, const SlotStatus& slot)
{
    switch (slot.getState())
    {
        case ClipState::Empty:       return "press to RECORD";
        case ClipState::ArmedRecord: return "armed" + dot + "press to CANCEL";
        case ClipState::Recording:   return slot.getPending() == Pending::EndRecord ? "closing loop..." : "press to CLOSE LOOP";
        case ClipState::Playing:
            if (engine.pressMode() == PressMode::Overdub)
                return "press to OVERDUB";
            switch (nextMutePress (engine, track))
            {
                case MutePress::Mute:   return "press to MUTE";
                case MutePress::Unmute: return "MUTED" + dot + "press to UNMUTE";
                case MutePress::Cancel: return juce::String (engine.trackParams (track).mute.load() ? "unmuting" : "muting") + dot + "press to CANCEL";
            }
            return "press to MUTE";
        case ClipState::Overdubbing: return "press to PLAY";
        case ClipState::Stopped:     return "press to PLAY";
    }
    return {};
}

juce::String pageRange (int page) { return juce::String (4 * page + 1) + juce::String::fromUTF8 ("–") + juce::String (4 * page + 4); }

/** Is anything playing or recording (FUNCTION 2: stop all, else play all)? */
bool anythingRuns (const Engine& engine)
{
    const auto& ts = engine.transport();
    for (int t = 0; t < ts.numTracks.load(); ++t)
        for (int s = 0; s < ts.numScenes.load(); ++s)
        {
            const auto state = engine.slotStatus (t, s).getState();
            if (state == ClipState::ArmedRecord || state == ClipState::Recording
                || state == ClipState::Playing || state == ClipState::Overdubbing)
                return ! ts.stopping.load();
        }
    return false;
}

/** The A-D page a BANK press (tap or hold) would show, or -1 when it stays. */
int nextSwitchPage (const Engine& engine, int step)
{
    const auto& ts = engine.transport();
    const auto switches = engine.boardSwitches();
    const auto page = Engine::switchPage (switches, engine.boardTracks(), ts.numScenes.load());
    auto next = switches;
    (switches.scenes ? next.scenePage : next.trackPage) = page + step;
    const auto to = Engine::switchPage (next, engine.boardTracks(), ts.numScenes.load());
    return to == page ? -1 : to;
}

juce::String holdText (const Engine& engine, const BoardController* controller, Action hold)
{
    if (isPagePreset (hold))
        return pagePresetHold (controller, hold);
    if (hold >= Action::UndoTrack1 && hold <= Action::UndoTrack4) return engine.appMode() == AppMode::Song ? "H: undo take" : "H: undo";
    const auto& ts = engine.transport();
    const auto switches = engine.boardSwitches();
    const auto page = Engine::switchPage (switches, engine.boardTracks(), ts.numScenes.load());
    switch (hold)
    {
        case Action::Redo:               return "H: redo";
        case Action::Undo:
        case Action::UndoLive:           return "H: undo";
        case Action::PlayStopAll:        return anythingRuns (engine) ? "H: stop all" : "H: play all";
        case Action::NextPreset:         return juce::String::fromUTF8 ("H: preset \xe2\x96\xb2");
        case Action::PrevPreset:         return juce::String::fromUTF8 ("H: preset \xe2\x96\xbc");
        case Action::ToggleBoardMode:    return engine.fbv().mode() == BoardMode::Loop ? "H: PEDALBOARD" : "H: LOOPER";
        case Action::ToggleSwitchMode:   return switches.scenes ? "H: A-D TRACKS" : "H: A-D SCENES";
        case Action::ToggleSceneSwitch:  // what the hold switches the scenes to
            return "H: scenes " + juce::String (sceneSwitchName (engine.sceneSwitch() == SceneSwitch::LoopEnd ? SceneSwitch::Immediate
                                                                                                                : SceneSwitch::LoopEnd));
        case Action::TogglePressMode:    return engine.pressMode() == PressMode::Mute ? "H: OVERDUB mode" : "H: MUTE mode";
        case Action::PageSwitchesUp:
        case Action::PageSwitchesDown:
        {
            auto next = switches;
            (switches.scenes ? next.scenePage : next.trackPage) = page + (hold == Action::PageSwitchesUp ? 1 : -1);
            const auto to = Engine::switchPage (next, engine.boardTracks(), ts.numScenes.load());
            if (to == page)
                return hold == Action::PageSwitchesUp ? "H: A-D (last page)" : "H: A-D (first page)";
            return "H: A-D " + pageRange (to);
        }
        case Action::ToggleBoardOverlay: return "H: board";
        case Action::ShowTuner:          return "H: tuner";
        case Action::Cycle:
            return "H: " + juce::String (loopCommandLabel (engine, ts.selectedTrack.load(), ts.selectedScene.load())).toLowerCase();
        case Action::Count:              return {};
        default:                         return "H: " + juce::String (actionName (hold));
    }
}

float overlayScale (juce::Rectangle<int> bounds)
{
    return juce::jlimit (0.80f, 1.65f, std::min ((float) bounds.getWidth() / 1000.0f,
                                              (float) bounds.getHeight() / 640.0f));
}
} // namespace

juce::Colour presetMarkColour()
{
    return PedalboardPaint::presetColour();
}

juce::String pagePresetHold (const BoardController* controller, Action hold, bool* marked)
{
    const auto slot = pagePresetIndex (hold);
    if (marked != nullptr)
        *marked = false;
    if (controller == nullptr)
        return "H: preset " + juce::String (slot + 1);
    const auto& slots = controller->presetSlots();
    if (marked != nullptr)
        *marked = slot == slots.selected;
    return PresetPage::holdText (slots, slot);
}

MappingEntry effectiveBoardEntry (const MidiMapping& mapping, BoardSlot slot)
{
    if (const auto own = mapping.findBoardEntry (slot); own >= 0)
        if (const auto entry = mapping.getEntry (own); entry.valid)
            return entry;
    return mapping.factoryEntry (slot);
}

BoardSwitchText describeBoardSwitch (const Engine& engine, const BoardController* controller, BoardSlot slot)
{
    const auto mode = engine.fbv().mode();
    const auto entry = effectiveBoardEntry (engine.mapping(), slot);
    const auto target = entry.targetFor (mode);
    const auto& ts = engine.transport();
    const auto live = ts.selectedTrack.load();
    const auto scene = ts.selectedScene.load();

    BoardSwitchText text;
    text.colour = Palette::text;
    const auto abIndex = mode == BoardMode::Loop ? Engine::switchIndex (slot, target) : -1;
    const auto switches = engine.boardSwitches();
    const auto abBase = 4 * Engine::switchPage (switches, engine.boardTracks(), ts.numScenes.load());
    text.hold = entry.supportsHold() || ! entry.valid ? holdText (engine, controller, entry.holdFor (mode)) : juce::String();
    if (text.hold.isNotEmpty() && isPagePreset (entry.holdFor (mode)) && controller != nullptr)
        text.presetMarked = pagePresetIndex (entry.holdFor (mode)) == controller->presetSlots().selected;
    const auto assignment = target == Target::action (Action::StompSwitch) ? engine.stompAssignment (mode, slot) : BoardStomps::kNone;
    const bool pagedScene = abIndex >= 0 && switches.scenes;   // optional learned A-D mode
    if (pagedScene || BoardStomps::isScene (assignment))
    {
        if (pagedScene)
        {
            text.hold = {};
            text.presetMarked = false;
        }
        const auto s = pagedScene ? abBase + abIndex : BoardStomps::sceneIndex (assignment);
        if (s >= ts.numScenes.load())
        {
            text.meaning = "-";
            text.colour = Palette::textDim;
            return text;
        }
        text.detail = "Scene " + juce::String (s + 1);
        if (controller != nullptr)
        {
            const auto& name = controller->projectInfo().sceneNames[(size_t) s];
            if (name.isNotEmpty() && name != text.detail)
                text.detail = juce::String (s + 1) + dot + name;
        }
        bool playing = false, queued = false, hasLoops = false, armed = false, recording = false;
        for (int t = 0; t < ts.numTracks.load(); ++t)
        {
            const auto& status = engine.slotStatus (t, s);
            const auto state = status.getState();
            playing = playing || state == ClipState::Playing || state == ClipState::Overdubbing;
            armed = armed || state == ClipState::ArmedRecord;
            recording = recording || state == ClipState::Recording;
            queued = queued || status.getPending() == Pending::Play;
            hasLoops = hasLoops || state != ClipState::Empty;
        }
        text.active = s == scene;
        if (armed || recording)
        {
            text.meaning = recording ? "RECORDING" : "ARMED";
            text.colour = Palette::recording;
        }
        else if (queued)
        {
            text.meaning = "QUEUED";
            text.colour = Palette::overdubbing;
        }
        else if (playing)
        {
            text.meaning = "PLAYING";
            text.colour = Palette::playing;
        }
        else if (hasLoops)
        {
            text.meaning = "press to LAUNCH";
            text.colour = Palette::stopped;
        }
        else
        {
            text.meaning = text.active ? "Ready to record" : "Empty";
            text.colour = Palette::textDim;
        }
        return text;
    }

    if (target.isContinuous())
    {
        switch (target.getContinuous())
        {
            case Continuous::LivePedal:
            {
                if (controller != nullptr)
                {
                    // "PEDAL" / "-> GAIN 18.0 dB": what the pedal plays (the toe switch shows VOL / WAH)
                    const auto readout = controller->pedalReadout();
                    text.meaning = juce::String::fromUTF8 ("\xe2\x86\x92 ") + readout.target + " " + readout.value;
                    text.colour = readout.target == "VOL" ? Palette::playing
                                : readout.target == "WAH" ? Palette::overdubbing
                                : readout.target == "WHAMMY" ? Palette::recording : Palette::selected;
                    text.active = true;
                    break;
                }
                const auto percent = juce::String (juce::roundToInt (engine.fbv().pedalPosition() * 100.0f)) + "%";
                if (controller != nullptr && controller->liveEffectState (FxType::Whammy) == 1)
                {
                    text.meaning = "PEDAL: Whammy " + percent;
                    text.colour = Palette::recording;
                }
                else if (engine.fbv().pedalWah() || ts.wahLatched.load())
                {
                    text.meaning = "WAH " + percent;
                    text.colour = Palette::overdubbing;
                }
                else
                {
                    text.meaning = "VOL " + juce::String (juce::roundToInt (std::sqrt (ts.inputPedalGain.load()) * 100.0f)) + "%";
                    text.colour = Palette::playing;
                }
                text.active = true;
                break;
            }
            case Continuous::SelectedTrackVolume: text.meaning = engine.appMode() == AppMode::Song ? "Track volume" : "Loop volume"; break;
            case Continuous::FxExpression:
                text.meaning = engine.fbv().toeActive (BoardMode::Pedalboard) ? "Volume" : "Wah"; break;
            case Continuous::Expression:
                text.meaning = engine.fbv().toeActive (BoardMode::Loop) ? "Overdub feedback" : "Track volume"; break;
            default: text.meaning = targetName (target); break;
        }
        return text;
    }

    const auto action = target.getAction();
    if (action >= Action::CycleTrack1 && action <= Action::CycleTrack8)
    {
        const auto track = abIndex >= 0 ? abBase + abIndex : (int) action - (int) Action::CycleTrack1;
        if (abIndex >= 0 && engine.appMode() == AppMode::Song)
        {
            // Song mode: A-D are the SONG tracks of the page: press punches in / out
            const auto count = engine.getNumSongTracks();
            text.detail = controller != nullptr ? SongNames::songTrack (controller->projectInfo(), track) : "Track " + juce::String (track + 1);
            text.active = track == engine.selectedSongTrack();
            if (track >= count)
            {
                text.meaning = track == count ? "press to ADD + RECORD" : "-";
                text.colour = Palette::textDim;
                text.hold = {};
                return text;
            }
            const auto rec = engine.songRecordStatus (track);
            const bool recording = rec.active || rec.requested;
            const auto all = engine.songRecordStatus();
            const auto arms = engine.songArmMask();
            const bool armed = (arms & songTrackBit (track)) != 0;
            text.active = text.active || armed;
            text.meaning = recording ? "REC" + dot + "Stop"
                         : all.active || all.requested ? juce::String ("Stop take")
                         : armed && std::popcount (arms) > 1 ? "Record " + juce::String (std::popcount (arms)) + " tracks"
                         : juce::String ("Record track");
            text.colour = recording ? Palette::recording : engine.songTrackParams (track).mute.load() ? Palette::muted : Palette::stopped;
            return text;
        }
        const auto name = controller != nullptr ? controller->trackLabel (track) : "Track " + juce::String (track + 1);
        text.detail = name;
        text.active = track == live;
        if (track >= ts.numTracks.load())
        {
            text.meaning = "press to RECORD";   // the press adds the track
            return text;
        }
        const auto& status = engine.slotStatus (track, scene);
        text.meaning = nextPress (engine, track, status);
        text.colour = stateColour (status.getState());
        if (status.getState() == ClipState::Playing && engine.trackParams (track).mute.load())
            text.colour = Palette::muted;
        return text;
    }
    if (action >= Action::RecallPreset1 && action <= Action::RecallPreset4)
    {
        const auto bankSlot = (int) action - (int) Action::RecallPreset1;
        if (controller == nullptr)
        {
            text.meaning = "Preset " + juce::String (bankSlot + 1);
            return text;
        }
        const auto bankIndex = controller->bank();
        if (BoardController::isEffectsBank (bankIndex))
        {
            const auto state = controller->effectState (bankIndex, bankSlot);
            text.active = state == 1;
            text.meaning = controller->switchName (bankIndex, bankSlot) + (state == 1 ? " ON" : state == 0 ? " OFF" : " (add)");
            text.colour = text.active ? Palette::playing : Palette::textDim;
            return text;
        }
        text.active = controller->activeBankSlot() == bankSlot;
        text.meaning = controller->presetName (bankSlot) + (text.active ? tick : juce::String());
        text.colour = text.active ? Palette::playing : Palette::text;
        return text;
    }

    switch (action)
    {
        case Action::NextPresetBank:
        case Action::PrevPresetBank:
        {
            if (controller == nullptr) { text.meaning = targetName (target); break; }
            const auto banks = controller->bankCount();
            const auto step = action == Action::NextPresetBank ? 1 : -1;
            const auto next = ((controller->bank() + step) % banks + banks) % banks;
            text.meaning = "Bank " + juce::String (next + 1) + dot + controller->bankName (next);
            break;
        }
        case Action::Undo:        text.meaning = "Undo layer"; break;
        case Action::AddTrack:
            text.meaning = ts.numTracks.load() >= kMaxTracks ? "Add track (16 in use)" : "Add track";
            break;
        case Action::Redo:        text.meaning = "Redo layer"; break;
        case Action::PlayStopAll: text.meaning = anythingRuns (engine) ? "Stop all" : "Play all"; break;
        case Action::StompSwitch:
        {
            const auto code = assignment;
            if (code == BoardStomps::kNone)
            {
                text.meaning = "-";
                text.colour = Palette::textDim;
                break;
            }
            // the Logic pedalboard's stickers: "AUTO FUNK ON", "PEDAL -> GAIN"
            const auto state = controller != nullptr ? controller->stompState (code) : 0;
            text.active = state == 1;
            if (BoardStomps::isPreset (code))
            {
                // the page's preset by name, ticked while the live track plays it
                if (controller == nullptr)
                    text.meaning = BoardStomps::name (code);
                else if (state < 0)
                    text.meaning = "(no preset)";
                else
                    text.meaning = controller->stompName (code) + (text.active ? tick : juce::String());
                text.colour = text.active ? Palette::playing : state < 0 ? Palette::textDim : Palette::text;
                break;
            }
            if (BoardStomps::isPedal (code))
            {
                text.meaning = (text.active ? juce::String::fromUTF8 ("PEDAL \xe2\x86\x92 ") : juce::String()) + BoardStomps::sticker (code);
                text.colour = text.active ? Palette::selected : Palette::textDim;
                break;
            }
            const auto name = BoardStomps::isPlugin (code) && controller != nullptr ? controller->stompName (code) : BoardStomps::sticker (code);
            text.meaning = name + (state == 1 ? " ON" : state == 0 ? " OFF" : " (none)");
            text.colour = text.active ? Palette::playing : Palette::textDim;
            break;
        }
        case Action::PageSwitchesUp:
        case Action::PageSwitchesDown:
        {
            const auto to = nextSwitchPage (engine, action == Action::PageSwitchesUp ? 1 : -1);
            const auto what = juce::String (engine.boardSwitches().scenes ? "Scenes " : "Tracks ");
            text.meaning = to < 0 ? (action == Action::PageSwitchesUp ? "(last page)" : "(first page)") : what + pageRange (to);
            if (to < 0)
                text.colour = Palette::textDim;
            break;
        }
        case Action::ToggleSceneSwitch:
            text.meaning = "Scenes: " + juce::String (sceneSwitchName (engine.sceneSwitch()));
            break;
        case Action::TapTempo:    text.meaning = "Tap" + dot + juce::String (ts.bpm.load(), 1) + " BPM"; break;
        case Action::TapDelay:
        {
            text.meaning = "Tap delay";
            if (controller != nullptr)
            {
                const auto stack = controller->liveStack();
                for (const auto& effect : stack)
                    if (effect.type == FxType::Delay)
                    {
                        text.meaning << dot << juce::String (juce::roundToInt (effect.values[DelayParam::Time])) << " ms";
                        break;
                    }
            }
            break;
        }
        case Action::TogglePedalMode:
            text.meaning = engine.fbv().pedalWah() ? juce::String (pedalAimLabel (engine.fbv().pedalAim())) + juce::String::fromUTF8 (" \xe2\x86\x92 VOL")
                                                   : juce::String::fromUTF8 ("VOL \xe2\x86\x92 ") + pedalAimLabel (engine.fbv().pedalAim());
            break;
        case Action::ToggleMetronome: text.meaning = clickCommandLabel (ts); break;
        case Action::ToggleBoardMode:
            text.meaning = mode == BoardMode::Loop ? juce::String::fromUTF8 ("\xe2\x86\x92 PEDALBOARD") : juce::String::fromUTF8 ("\xe2\x86\x92 LOOPER");
            text.colour = Palette::selected;
            break;
        case Action::NextPreset:
        case Action::PrevPreset:
            text.meaning = action == Action::NextPreset ? juce::String::fromUTF8 ("Preset \xe2\x96\xb2") : juce::String::fromUTF8 ("Preset \xe2\x96\xbc");
            break;
        case Action::Cycle: text.meaning = loopCommandLabel (engine, live, scene); break;
        default: text.meaning = targetName (target); break;
    }
    return text;
}

juce::String switchModeText (const Engine& engine)
{
    const auto& ts = engine.transport();
    const auto switches = engine.boardSwitches();
    const auto page = Engine::switchPage (switches, engine.boardTracks(), ts.numScenes.load());
    return juce::String::fromUTF8 ("A–" "D: ") + (switches.scenes ? "SCENES " : engine.appMode() == AppMode::Song ? "MULTITRACK " : "TRACKS ") + pageRange (page);
}

juce::String boardModeText (const Engine& engine)
{
    if (engine.fbv().mode() == BoardMode::Pedalboard)
        return "PEDALBOARD";
    if (engine.appMode() == AppMode::Song && ! engine.boardSwitches().scenes)
        return "LOOPER" + dot + switchModeText (engine);   // the press mode is a loop matter
    return "LOOPER" + dot + switchModeText (engine) + dot + pressModeName (engine.pressMode());
}

juce::String liveHeadline (const Engine& engine, const BoardController& controller)
{
    if (engine.appMode() == AppMode::Song)
    {
        const auto targets = engine.songPerformanceMask();
        const auto count = std::popcount (targets);
        const auto recording = engine.songRecordStatus().requested;
        if (count > 1)
            return "MULTITRACK" + dot + juce::String (count) + (recording ? " tracks recording" : " tracks armed");
        if (count == 0 || engine.getNumSongTracks() == 0)
            return "MULTITRACK" + dot + "New track";
        const auto name = SongNames::songTrack (controller.projectInfo(), std::countr_zero (targets));
        return "MULTITRACK" + dot + name + (recording ? dot + "REC" : engine.songArmMask() != 0 ? dot + "Armed" : juce::String());
    }
    return "INPUT FX" + dot + controller.soundName();   // the looper has one sound: the input chain's
}

//==============================================================================
FbvBoardDiagram::FbvBoardDiagram (Engine& e, bool forEditing, const BoardController* c)
    : engine (e), editing (forEditing), controller (c)
{
    for (int i = 0; i < kNumBoardSlots; ++i)
        lastPress[(size_t) i] = engine.fbv().presses ((BoardSlot) i);
    setInterceptsMouseClicks (false, false);
    startTimerHz (30);
}

void FbvBoardDiagram::setMode (BoardMode value)
{
    if (mode != value)
    {
        mode = value;
        repaint();
    }
}

void FbvBoardDiagram::setHighlighted (BoardSlot slot)
{
    if (highlight != slot)
    {
        highlight = slot;
        repaint();
    }
}

juce::Rectangle<int> FbvBoardDiagram::innerBounds() const
{
    const auto bounds = getLocalBounds();
    if (editing)
        return bounds.reduced (12, 12).withTrimmedBottom (24);
    if (compact)
        return bounds.reduced (4, 2);

    const auto padding = juce::jlimit (12, 24, bounds.getWidth() / 74);
    const auto footer = juce::jlimit (23, 39, bounds.getHeight() / 20);
    return bounds.reduced (padding, 12).withTrimmedBottom (footer);
}

juce::Rectangle<int> FbvBoardDiagram::slotBounds (BoardSlot slot) const
{
    if (performHeight > 0)
    {
        const auto layout = PedalboardLayout::compute (getWidth(), performHeight);
        const auto cell = layout.cells[(size_t) slot];
        if (! cell.isEmpty())
            return { cell.x, cell.y, cell.w, cell.h };
        const auto back = layout.cells[(size_t) BoardSlot::Function2];
        if (slot == BoardSlot::ExpressionJack)
            return { layout.cells[(size_t) BoardSlot::Reverb].x, back.y, back.w, back.h };
        const auto row = slot == BoardSlot::ToeSwitch ? back
                       : layout.cells[(size_t) (slot == BoardSlot::ExpressionPedal ? BoardSlot::Reverb : BoardSlot::Tap)];
        return { layout.pedal.x, row.y, layout.pedal.w, row.h };
    }
    const auto& info = boardSlotInfo (slot);
    return place (innerBounds(), { info.x, info.y, info.w, info.h });
}

void FbvBoardDiagram::timerCallback()
{
    const bool showing = isShowing();
    const auto now = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < kNumBoardSlots; ++i)
    {
        const auto count = engine.fbv().presses ((BoardSlot) i);
        if (count != lastPress[(size_t) i])
        {
            lastPress[(size_t) i] = count;
            flashUntil[(size_t) i] = showing ? now + 300.0 : 0.0;
        }
    }
    if (showing)
        repaint();
}

void FbvBoardDiagram::paint (juce::Graphics& g)
{
    if (! compact)
    {
        const auto housing = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (Palette::background);
        g.fillRoundedRectangle (housing, 16.0f);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (housing, 16.0f, 1.5f);
    }

    // the board's display: the mode (LOOPER / PEDALBOARD) and what it acts on
    auto display = place (innerBounds(), boardDisplayArea()).reduced (5, 3);
    if (performHeight > 0)
        display = slotBounds (BoardSlot::Delay).withY (slotBounds (BoardSlot::Function2).getY()).reduced (2);
    const auto boardMode = editing ? mode : engine.fbv().mode();
    const auto modeColour = boardMode == BoardMode::Loop ? Palette::playing : Palette::accent;
    g.setColour (modeColour.withAlpha (0.10f));
    g.fillRoundedRectangle (display.toFloat(), 8.0f);
    {
        const auto area = display.reduced (6, 4);
        g.setColour (modeColour);
        const auto name = boardModeName (boardMode);
        const auto font = uiFont (juce::jlimit (Type::caption, editing ? 26.0f : 46.0f, (float) area.getHeight() * 0.36f), true);
        g.setFont (fitBoardLabel (font, name, area.getWidth()));
        drawFitted (g, name, verticalBand (area, 0.02f, 0.62f), juce::Justification::centred, 1);
        g.setColour (Palette::textDim);
        const auto infoFont = uiFont (juce::jlimit (Type::caption, 22.0f, (float) area.getHeight() * 0.2f));
        juce::String second ("built-in board profile");
        if (controller != nullptr && ! editing)
            second = boardMode == BoardMode::Loop ? switchModeText (engine)
                                                  : controller->soundName();
        g.setFont (fitBoardLabel (infoFont, second, area.getWidth()));
        drawFitted (g, second, verticalBand (area, 0.62f, 1.0f), juce::Justification::centred, 1);
    }

    const auto now = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < kNumBoardSlots; ++i)
    {
        const auto slot = (BoardSlot) i;
        if (! editing && slot == BoardSlot::ExpressionPedal2)
            continue;

        const auto& info = boardSlotInfo (slot);
        bool lit = engine.fbv().pressed (slot) || flashUntil[(size_t) i] > now;
        const bool showPedal = ! editing && slot == BoardSlot::ExpressionPedal;
        if (showPedal)
            lit = lit || engine.fbv().pressed (BoardSlot::ExpressionPedal2) || flashUntil[(size_t) BoardSlot::ExpressionPedal2] > now;
        auto bounds = slotBounds (slot);
        if (showPedal)
            bounds = bounds.getUnion (slotBounds (BoardSlot::ExpressionPedal2));
        bounds.reduce (compact ? 2 : 4, compact ? 2 : 3);

        const auto text = editing ? BoardSwitchText {} : describeBoardSwitch (engine, controller, slot);
        const auto accent = text.active ? Palette::selected : Palette::accent;
        const auto shape = bounds.toFloat();
        g.setColour (lit ? Palette::accent.withAlpha (0.35f) : (text.active ? Palette::panelLight.brighter (0.12f) : Palette::panelLight));
        g.fillRoundedRectangle (shape, 9.0f);
        const bool outlined = slot == highlight || text.active || lit;
        g.setColour (slot == highlight ? Palette::selected : (lit ? Palette::accent : (text.active ? accent : Palette::line)));
        g.drawRoundedRectangle (shape, 9.0f, outlined ? 2.5f : 1.0f);

        int capReserve = 0;
        if (! editing)
        {
            // the computer key that plays this switch (src/midi/BoardKeys.h)
            if (BoardKeys::keyFor (slot) != 0)
            {
                // Use one ordinary switch as the scale even on the double-height expression pedal.
                const auto height = (float) (slotBounds (BoardSlot::A).getHeight() - (compact ? 4 : 6));
                const auto size = compact ? 16.0f : juce::jlimit (14.0f, 20.0f, height * 0.16f);
                auto row = shape.reduced (6.0f).removeFromTop (size);
                const auto drawKey = [&] (char key)
                {
                    const auto cap = row.removeFromRight (size);
                    g.setColour (Palette::background.withAlpha (0.7f));
                    g.fillRoundedRectangle (cap, 4.0f);
                    g.setColour (Palette::line.brighter (0.3f));
                    g.drawRoundedRectangle (cap, 4.0f, 1.0f);
                    g.setColour (Palette::textDim);
                    g.setFont (monoFont (juce::jmax (12.0f, size * 0.68f)).boldened());
                    g.drawText (juce::String::charToString ((juce::juce_wchar) (uint8_t) key), cap, juce::Justification::centred, false);
                    capReserve += juce::roundToInt (size) + 3;
                    row.removeFromRight (3.0f);
                };
                if (showPedal)
                {
                    drawKey (BoardKeys::kPedalUp);
                    drawKey (BoardKeys::kPedalDown);
                }
                else
                    drawKey (BoardKeys::keyFor (slot));
                capReserve += 3;
            }
        }

        bounds.reduce (6, 4);
        auto switchTitle = juce::String (juce::CharPointer_UTF8 (info.label));
        if (text.detail.isNotEmpty())
            switchTitle << dot << text.detail;
        if (editing)
        {
            g.setColour (Palette::text);
            g.setFont (uiFont (juce::jlimit (Type::small, 21.0f, (float) bounds.getWidth() / 7.8f), true));
            drawFitted (g, switchTitle, bounds.removeFromTop (26), juce::Justification::centred, 1);
            continue;
        }

        const auto h = (float) bounds.getHeight();
        const bool hasFooter = text.hold.isNotEmpty() || info.continuous;
        const bool isTrack = slot >= BoardSlot::A && slot <= BoardSlot::D;
        g.setColour (isTrack ? Palette::track ((int) slot - (int) BoardSlot::A) : Palette::textQuiet);
        const auto titleFont = uiFont (juce::jlimit (Type::caption, 34.0f, h * (compact ? 0.21f : 0.16f)), true);
        g.setFont (isTrack ? titleFont : fitBoardLabel (titleFont, switchTitle, bounds.getWidth() - capReserve));
        auto titleBand = verticalBand (bounds, 0.0f, hasFooter ? 0.24f : 0.28f);
        // centred between the key cap's width on each side when the title fits there, else clear of the cap only
        titleBand = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), switchTitle) <= (float) (titleBand.getWidth() - 2 * capReserve)
                        ? titleBand.reduced (capReserve, 0) : titleBand.withTrimmedRight (capReserve);
        drawFitted (g, switchTitle, titleBand, juce::Justification::centred, 1);

        g.setColour (text.colour);
        const auto actionFont = uiFont (juce::jlimit (Type::body, 52.0f, h * (compact ? 0.36f : 0.24f)), true);
        // The mode switch has an arrow followed by one long, unbreakable name.
        g.setFont (text.meaning.startsWith (juce::String::fromUTF8 ("\xe2\x86\x92 ")) && ! showPedal
                       ? fitBoardLabel (actionFont, text.meaning, bounds.getWidth()) : actionFont);
        drawFitted (g, text.meaning, verticalBand (bounds, hasFooter ? 0.24f : 0.28f, hasFooter ? 0.80f : 1.0f), juce::Justification::centred, 2);

        if (! hasFooter)
            continue;
        const auto footer = verticalBand (bounds, 0.80f, 1.0f);
        if (info.continuous)
        {
            const float position = engine.fbv().pedalPosition();
            auto meter = footer.toFloat().reduced (4.0f, 0.0f);
            meter = meter.withSizeKeepingCentre (meter.getWidth(), juce::jmin (10.0f, meter.getHeight()));
            g.setColour (Palette::line);
            g.fillRoundedRectangle (meter, 3.0f);
            g.setColour (Palette::playing);
            g.fillRoundedRectangle (meter.withWidth (meter.getWidth() * (slot == BoardSlot::ExpressionJack ? 0.0f : position)), 3.0f);
        }
        else
        {
            // the switch whose hold recalls the live track's preset: its hold line on the presets' gold
            PedalboardPaint::drawHoldLine (g, text.hold, footer, text.presetMarked,
                                           uiFont (juce::jlimit (Type::caption, 26.0f, h * (compact ? 0.18f : 0.12f)), true), Palette::textDim);
        }
    }

    if (compact)
        return;
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (editing ? Type::caption : juce::jlimit (Type::small, 21.0f, (float) getWidth() / 65.0f)));
    g.drawText ("LINE 6  FBV SHORTBOARD MKII  " + juce::String::fromUTF8 ("\xc2\xb7") + "  LoopMind preset",
                getLocalBounds().reduced (14, 4).removeFromBottom (editing ? 18 : 28),
                juce::Justification::centredLeft);
}

//==============================================================================
FbvBoardOverlay::FbvBoardOverlay (Engine& e, const BoardController& c) : engine (e), controller (c), diagram (e, false, &c)
{
    for (auto* component : std::array<juce::Component*, 4> { &heading, &status, &close, &diagram })
        addAndMakeVisible (*component);

    heading.setFont (uiFont (Type::title, true));
    status.setFont (uiFont (Type::body));
    status.setText (juce::String::fromUTF8 ("B or Esc closes this view.  Keys play the board: Y U I \u00b7 H J K L ; \u00b7 N M , . / \u00b7 [ ] pedal \u00b7 ' toe"), juce::dontSendNotification);
    status.setColour (juce::Label::textColourId, Palette::textDim);
    close.onClick = [this] { if (onClose) onClose(); };
    setWantsKeyboardFocus (true);
    setOpaque (true);
}

void FbvBoardOverlay::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void FbvBoardOverlay::resized()
{
    const auto scale = overlayScale (getLocalBounds());
    const auto scaled = [scale] (int size) { return juce::roundToInt (scale * (float) size); };
    heading.setFont (uiFont (Type::headline * 1.1f * scale, true));
    status.setFont (uiFont (Type::label * scale));
    auto bounds = getLocalBounds().reduced (scaled (22), scaled (15));
    auto header = bounds.removeFromTop (scaled (52));
    close.setBounds (header.removeFromRight (scaled (92)).reduced (2, 5));
    heading.setBounds (header);
    status.setBounds (bounds.removeFromTop (scaled (27)));
    bounds.removeFromTop (scaled (6));
    diagram.setBounds (bounds);
}

void FbvBoardOverlay::visibilityChanged()
{
    if (isVisible())
    {
        timerCallback();
        startTimerHz (15);
    }
    else
    {
        stopTimer();
    }
}

bool FbvBoardOverlay::keyPressed (const juce::KeyPress& key)
{
    if (key.getKeyCode() != juce::KeyPress::escapeKey && key.getKeyCode() != 'B' && key.getKeyCode() != 'b')
        return false;

    if (onClose) onClose();
    return true;
}

void FbvBoardOverlay::timerCallback()
{
    heading.setText (liveHeadline (engine, controller) + "   " + boardModeText (engine), juce::dontSendNotification);
    heading.setColour (juce::Label::textColourId, engine.appMode() == AppMode::Song ? Palette::recording : Palette::accent);
}
} // namespace lm
