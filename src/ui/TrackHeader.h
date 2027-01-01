#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "../model/VocalStyles.h"
#include "LoopMindLookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The colour of SONG track `st` (its Palette::track index in the project). */
inline juce::Colour songTrackColour (const ProjectInfo& info, int st)
{
    return Palette::track (st >= 0 && (size_t) st < info.songTracks.size() ? info.songTracks[(size_t) st].colour : std::max (0, st));
}

/** The pan knob look (ring, arc from the centre, pointer) shared by the SONG view's stack rows. */
juce::LookAndFeel& sharedPanKnobLookAndFeel();

/** Track header column: name, live source, monitor, solo, mute, Song arm, FX, volume and pan.
    The source menu chooses a channel or sound. The button beside it switches the
    existing track between its audio input and an instrument, leaving clips in place. */
class TrackHeader : public juce::Component
{
public:
    /** `songTrack`: the header of SONG track `trackIndex` (docs/SONG-TRACKS.md): the same name,
        input, MON / S / M, volume and pan controls writing to its songTrackParams, an independent
        record-arm button, and a menu with Rename / Delete. */
    TrackHeader (Engine& e, ProjectInfo& info, int trackIndex, bool songTrack = false);
    ~TrackHeader() override;

    static constexpr int kToggleWidth = 26, kToggleHeight = 22;   // S, M and R

    void setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                          const juce::BigInteger& activeInputs);
    void refresh();   // pull state from the engine (e.g. volume moved by the expression pedal)

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    /** The header is dragged up or down (its background or its name), in the parent's coordinates;
        `ended`: released there. */
    std::function<void (juce::Point<int> position, bool ended)> onDragRow;
    /** "Add a new instrument track": the last built-in sound chosen, in the next free instrument slot. */
    void addInstrumentTrack();

    std::function<void()> onEdited;
    std::function<void()> onEditFx;
    std::function<void()> onEditVocals;     // open the vocal chain's controls
    std::function<void()> onVocalsChanged;  // VOX or its style changed here: an open mixer shows it
    std::function<void()> onDuplicate;
    std::function<void()> onDelete;    // the track whose header opened the menu
    std::function<void (int channel, bool stereo)> onInputChosen;   // the user picked an input
    // SONG track headers
    std::function<void (const juce::String&)> onRename;   // the name was edited (the model owns the name)
    std::function<void()> onSelect;                        // a click on the header
    std::function<bool()> isSelected;
    std::function<bool()> isArmed;
    std::function<void()> onToggleArm;
    std::function<juce::String()> songInstrumentName;   // empty for an audio input
    std::function<void (int)> onSongInstrument;         // built-in preset, or kNoInstrument for audio
    /** Start editing the name (the lane menu's Rename). */
    void beginRename();

    /** The header's menu (right-click or the more button; also for the snapshots). */
    juce::PopupMenu trackMenu();

private:
    static constexpr int kInputBase = 1000, kOutputBase = 1500, kChangeBase = 2000, kAddBase = 3000;
    /** Reuse the most recent built-in instrument on this track. */
    static constexpr int kMakeInstrumentItem = 10;
    static juce::String lastPresetName();
    void selectTrack();
    void showTrackMenu (juce::Component* target);
    void trackMenuChosen (int result, int lastPreset);
    juce::PopupMenu sourceMenu();
    juce::String instrumentName() const;
    /** A take is recording or about to: the track's input and instrument cannot change now. */
    bool sourceLocked() const;
    void chooseInstrument (int preset);
    /** VOX styles, Off and the editor: the button's right-click menu, and a submenu of the track's. */
    juce::PopupMenu vocalMenu();
    void chooseVocalStyle (const VocalStyle&);
    void switchVocals (bool on);
    void vocalsEdited();
    void showInstrumentPanel();
    void rebuildInputCombo();
    void refreshInputSelection();
    void rebuildOutputCombo();
    static void styleToggle (juce::TextButton& b, juce::Colour onColour);

    TrackParams& params() const noexcept { return song ? engine.songTrackParams (track) : engine.trackParams (track); }
    juce::String storedName() const;
    juce::Colour colour() const;
    Engine& engine;
    ProjectInfo& project;
    const int track;
    const bool song;
    juce::StringArray inputNames, outputNames;
    juce::BigInteger activeInputChannels;
    std::array<juce::String, kMixerBusCount> busNames;

    juce::Label name;
    bool draggingRow = false;
    // The channel lists supply menu items, including unavailable interface channels.
    juce::ComboBox input, output;
    MenuButton source { "Input", MenuButton::Glyph::Chevron };
    // Show the destination of the one-click switch, beside the current source.
    struct SourceSwitch final : juce::TextButton
    {
        void setDestination (bool audio, const juce::String& trackName);
        void paintButton (juce::Graphics&, bool over, bool down) override;

    private:
        bool toAudio = false;
    };
    SourceSwitch convert;
    juce::TextButton arm { "R" };
    /** A Loops track's vocal FX: a click switches them, a right-click opens their styles. */
    struct VoxButton final : juce::TextButton
    {
        VoxButton() : juce::TextButton ("VOX") {}
        std::function<void()> onMenu;
        void mouseDown (const juce::MouseEvent& e) override
        {
            if (! e.mods.isPopupMenu())
                return juce::TextButton::mouseDown (e);
            if (isEnabled() && onMenu) onMenu();
        }
        void mouseUp (const juce::MouseEvent& e) override
        {
            if (! e.mods.isPopupMenu())
                juce::TextButton::mouseUp (e);
        }
    };
    VoxButton vox;
    juce::TextButton monitor { "MON" }, mute { "M" }, solo { "S" }, fxButton { "FX" };
    MenuButton more;
    juce::Slider volume { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Slider pan { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
};
} // namespace lm
