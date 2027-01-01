#include "MixerPanel.h"
#include "AddButtons.h"
#include "../model/VocalStyles.h"
#include "../model/MetronomeRouteEdit.h"
#include "InputSelector.h"
#include "ScrollReveal.h"
#include "InstrumentSlotView.h"
#include "LoopMindLookAndFeel.h"
#include "VolumeSlider.h"
#include "TrackHeader.h"
#include "../model/SongModel.h"
#include "../engine/AmpCab.h"
#include "../engine/CabIrLibrary.h"
#include "../engine/NamModel.h"
#include "../model/FxPresets.h"

namespace lm
{
std::function<std::unique_ptr<PluginStripView>()> MixerPluginUi::create;

namespace
{
constexpr int stripGap = 6;
constexpr int minStripHeight = 502;
constexpr int comboLabelHeight = 18;
constexpr int comboHeight = 27;
constexpr int comboGap = 5;
constexpr int compactSliderHeight = 26;
constexpr int inputMeterHeight = 10;
constexpr int trackControlHeight = 3 * (comboLabelHeight + comboHeight + comboGap)
                                 + 2 * compactSliderHeight + inputMeterHeight;
constexpr int fxRowGap = 8;
constexpr float silenceDb = -60.0f;
constexpr int firstBusId = kMixerOutputCount + 1;
constexpr auto quiet = juce::dontSendNotification;

float decibels (float gain) noexcept
{
    return juce::Decibels::gainToDecibels (gain, silenceDb);
}

float linearGain (double db) noexcept
{
    return juce::Decibels::decibelsToGain ((float) db, silenceDb);
}

void configureLabel (juce::Label& label, float height = Type::caption, bool strong = false)
{
    label.setFont (uiFont (height, strong));
    label.setColour (juce::Label::textColourId, strong ? Palette::text : Palette::textDim);
    label.setBorderSize (juce::BorderSize<int>());
    label.setMinimumHorizontalScale (1.0f);
}

void configureGain (juce::Slider& control, double maxDb, bool vertical = false)
{
    control.setRange (silenceDb, maxDb, 0.1);
    control.setScrollWheelEnabled (false);
    control.setColour (juce::Slider::backgroundColourId, Palette::line);
    control.setSliderStyle (vertical ? juce::Slider::LinearVertical : juce::Slider::LinearHorizontal);
    control.setTextBoxStyle (vertical ? juce::Slider::TextBoxBelow : juce::Slider::TextBoxRight,
                             false, vertical ? 64 : 55, 22);
    control.setDoubleClickReturnValue (true, 0.0);
    control.textFromValueFunction = [] (double db)
    {
        return db <= silenceDb ? juce::String::fromUTF8 ("−∞") : juce::String (db, 1) + " dB";
    };
    control.valueFromTextFunction = [] (const juce::String& text)
    {
        return text.contains (juce::String::fromUTF8 ("∞")) ? (double) silenceDb : text.getDoubleValue();
    };
    control.updateText();
}

juce::Colour stripColour (const ProjectInfo& project, MixerStripKind kind, int index)
{
    switch (kind)
    {
        case MixerStripKind::Track:     return Palette::track (index);
        case MixerStripKind::SongTrack: return songTrackColour (project, index);
        case MixerStripKind::Bus:       return Palette::overdubbing;
        case MixerStripKind::Output:    return Palette::track (2);
        case MixerStripKind::Master:    return Palette::playing;
        case MixerStripKind::Input:     return Palette::accent;
    }
    return Palette::textDim;
}

int enabledCount (const FxStackConfig& stack)
{
    return (int) std::count_if (stack.begin(), stack.end(), [] (const auto& s) { return ! s.bypassed; });
}

void styleSelector (juce::ComboBox& selector)
{
    selector.setColour (juce::ComboBox::backgroundColourId, Palette::background);
    selector.setColour (juce::ComboBox::outlineColourId, Palette::line.brighter (0.08f));
}

void layoutLevel (juce::Rectangle<int> area, juce::Slider& fader, juce::Component& meter)
{
    const int width = std::min (104, area.getWidth());
    area = area.withSizeKeepingCentre (width, area.getHeight());
    fader.setBounds (area.removeFromLeft (width - 18));
    meter.setBounds (area.withTrimmedTop (11).withTrimmedBottom (33));
}

void updateSlider (juce::Slider& slider, double value)
{
    if (! slider.isMouseButtonDown (true) && std::abs (slider.getValue() - value) >= 0.05)
        slider.setValue (value, quiet);
}

void configurePan (juce::Slider& pan)
{
    pan.setRange (-100.0, 100.0, 1.0);
    pan.setScrollWheelEnabled (false);
    pan.setColour (juce::Slider::backgroundColourId, Palette::line);
    pan.setTextBoxStyle (juce::Slider::TextBoxRight, false, 49, 22);
    pan.textFromValueFunction = [] (double value)
    {
        return value == 0 ? juce::String ("C") : juce::String (std::abs ((int) value)) + (value < 0 ? " L" : " R");
    };
    pan.valueFromTextFunction = [] (const juce::String& text)
    {
        const auto value = text.retainCharacters ("-0123456789").getDoubleValue();
        return text.containsIgnoreCase ("L") ? -std::abs (value) : value;
    };
    pan.updateText();
    pan.setDoubleClickReturnValue (true, 0.0);
}

void configureToggle (juce::TextButton& button, const char* description, juce::Colour colour)
{
    button.setComponentID ("compact-control");
    button.setClickingTogglesState (true);
    button.setTooltip (description);
    button.setTitle (description);
    button.setColour (juce::TextButton::buttonOnColourId, colour.darker (0.23f));
}

class StereoMeter final : public juce::Component
{
public:
    explicit StereoMeter (bool verticalMeter) : vertical (verticalMeter)
    {
        setInterceptsMouseClicks (false, false);
    }

    void update (float left, float right)
    {
        const auto updatePeak = [] (float previous, float next)
        {
            return std::max (std::isfinite (next) ? next : 0.0f, previous * 0.80f);
        };
        const auto nextLeft = updatePeak (leftPeak, left);
        const auto nextRight = updatePeak (rightPeak, right);
        if (std::abs (nextLeft - leftPeak) > 1.0e-5f || std::abs (nextRight - rightPeak) > 1.0e-5f)
        {
            leftPeak = nextLeft;
            rightPeak = nextRight;
            if (std::max (leftPeak, rightPeak) < 1.0e-4f)
                leftPeak = rightPeak = 0.0f;
            repaint();
        }
    }

    void update (const MixerMeter& meter)
    {
        update (meter.peakLeft.load (std::memory_order_relaxed),
                meter.peakRight.load (std::memory_order_relaxed));
    }

    void paint (juce::Graphics& g) override
    {
        auto area = getLocalBounds().toFloat().reduced (1.0f);
        const auto lane = vertical ? (area.getWidth() - 3.0f) * 0.5f : (area.getHeight() - 2.0f) * 0.5f;
        const auto left = vertical ? area.removeFromLeft (lane) : area.removeFromTop (lane);
        const auto right = vertical ? area.removeFromRight (lane) : area.removeFromBottom (lane);
        drawLane (g, left, leftPeak);
        drawLane (g, right, rightPeak);
    }

private:
    void drawLane (juce::Graphics& g, juce::Rectangle<float> area, float peak) const
    {
        const auto db = decibels (peak);
        const auto size = vertical ? area.getHeight() : area.getWidth();
        const auto level = size * juce::jlimit (0.0f, 1.0f, (db - silenceDb) / -silenceDb);
        g.setColour (Palette::background);
        g.fillRoundedRectangle (area, 2.0f);
        if (level <= 0.0f)
            return;
        if (! vertical)
        {
            g.setColour (db >= 0.0f ? Palette::recording : db >= -10.0f ? Palette::overdubbing : Palette::playing);
            g.fillRoundedRectangle (area.removeFromLeft (level), 2.0f);
            return;
        }
        const auto lit = area.removeFromBottom (level);
        g.setColour (Palette::playing);
        g.fillRect (lit);
        g.setColour (Palette::overdubbing);
        g.fillRect (lit.withHeight (std::max (0.0f, level - size * 5.0f / 6.0f)));
        if (db >= 0.0f)
        {
            g.setColour (Palette::recording);
            g.fillRect (lit.withHeight (4.0f));
        }
        g.setColour (Palette::background.withAlpha (0.48f));
        for (int y = (int) lit.getBottom() - 4; y > (int) lit.getY(); y -= 5)
            g.drawHorizontalLine (y, lit.getX(), lit.getRight());
    }

    const bool vertical;
    float leftPeak = 0.0f, rightPeak = 0.0f;
};
} // namespace

class MixerPanel::Strip final : public juce::Component
{
public:
    Strip (MixerPanel& panel, MixerStripKind type, int position)
        : owner (panel), kind (type), index (position)
    {
        configureLabel (category, Type::caption, true);
        configureLabel (name, Type::label, true);
        const auto colour = stripColour (owner.project, kind, index);
        category.setColour (juce::Label::textColourId, colour);
        category.setInterceptsMouseClicks (false, false);
        name.addMouseListener (this, false);
        name.setMouseCursor (juce::MouseCursor::PointingHandCursor);
        fader.setLookAndFeel (&owner.faderLook);
        fader.setColour (juce::Slider::trackColourId, colour.withAlpha (0.65f));
        for (auto* choice : { &input, &route, &send })
            styleSelector (*choice);
        for (auto* slider : { &pan, &trim, &sendLevel })
            slider->setColour (juce::Slider::thumbColourId, colour);
        fx.setComponentID ("compact-control");
        fx.setColour (juce::TextButton::buttonOnColourId, colour.withAlpha (0.23f));
        fx.setColour (juce::TextButton::textColourOnId, colour.brighter (0.45f));
        for (auto* label : { &inputLabel, &trimLabel, &routeLabel, &sendLabel, &sendLevelLabel, &panLabel, &volumeLabel })
            configureLabel (*label, Type::caption);
        addAndMakeVisible (category);
        addAndMakeVisible (name);

        configureGain (fader, kind == MixerStripKind::Bus || kind == MixerStripKind::Output ? 6.0 : 0.0, true);
        fader.setTitle ("Fader level");
        fader.setTooltip ("Fader level in dB");
        if (trackLike() || kind == MixerStripKind::Master)
        {
            // 0 dB in the middle of the travel, +12 dB of headroom above it (VolumeLaw.h); the master
            // is the transport bar's OUT slider and fader 9 as well
            configureTrackVolumeSlider (fader);
            fader.setTooltip (kind == MixerStripKind::Master ? "Master level: 0 dB in the middle, up to +12 dB. Double-click for 0 dB."
                                                             : "Track level: 0 dB in the middle, up to +12 dB. Double-click for 0 dB.");
        }
        addAndMakeVisible (fader);
        addAndMakeVisible (volumeLabel);
        addAndMakeVisible (outputMeter);
        fader.onValueChange = [this]
        {
            setVolume (trackLike() || kind == MixerStripKind::Master ? VolumeLaw::faderToGain (fader.getValue())
                                                                    : linearGain (fader.getValue()));
        };

        if (kind != MixerStripKind::Master)
        {
            configureToggle (mute, "Mute", Palette::muted);
            mute.onClick = [this] { setMuted (mute.getToggleState()); };
            fx.setTooltip ("Open this strip's serial effects stack");
            if (kind == MixerStripKind::Bus)
                fx.setTitle ("Bus FX " + juce::String (index + 1));
            fx.onClick = [this]
            {
                owner.selectStrip (kind, index);
                if (kind == MixerStripKind::Bus || kind == MixerStripKind::Output)
                    if (const auto* stack = owner.selectedStack(); stack && stack->empty())
                    {
                        owner.browsing = true;
                        owner.refreshFx();
                    }
            };
            addAndMakeVisible (mute);
            addAndMakeVisible (fx);
        }

        if (trackLike() || kind == MixerStripKind::Bus)
        {
            name.setEditable (false, true);
            name.onTextChange = [this]
            {
                if (kind == MixerStripKind::SongTrack)
                {
                    if (owner.onRenameSongTrack)
                        owner.onRenameSongTrack (index, name.getText().trim());
                    else if ((size_t) index < owner.project.songTracks.size())
                        owner.project.songTracks[(size_t) index].name = name.getText().trim();
                    edited();
                    return;
                }
                auto& stored = kind == MixerStripKind::Track ? owner.project.trackNames[(size_t) index]
                                                            : owner.project.busNames[(size_t) index];
                stored = name.getText().trim();
                edited();
            };
            route.setTitle ("Main output");
            route.setTooltip ("Route this strip to a hardware output or a group bus");
            route.onChange = [this] { changeRoute(); };
            addAndMakeVisible (route);
            addAndMakeVisible (routeLabel);
        }

        if (trackLike())
            configureTrack();

        switch (kind)
        {
            case MixerStripKind::Track:  category.setText ("TRACK " + juce::String (index + 1), quiet); break;
            case MixerStripKind::SongTrack: category.setText ("MULTITRACK " + juce::String (index + 1), quiet); break;
            case MixerStripKind::Bus:    category.setText ("GROUP BUS " + juce::String (index + 1), quiet); break;
            case MixerStripKind::Output: category.setText ("OUTPUT " + juce::String (index + 1), quiet); break;
            case MixerStripKind::Master: category.setText ("MAIN", quiet); break;
            case MixerStripKind::Input:  break;   // the input chain has no strip
        }
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        if (kind != MixerStripKind::Master && event.getEventRelativeTo (this).y < 56 && ! selected)
            owner.selectStrip (kind, index);
    }

    void rebuildSelectors()
    {
        if (trackLike())
        {
            populateInputSelector (input, owner.inputNames, owner.activeInputs);

            send.clear (quiet);
            send.addItem ("Off", 1);
            for (int bus = 0; bus < kMixerBusCount; ++bus)
                send.addItem (owner.stripName (MixerStripKind::Bus, bus), bus + 2);
        }

        if (trackLike() || kind == MixerStripKind::Bus)
        {
            route.clear (quiet);
            route.addSectionHeading ("Hardware outputs");
            for (int pair = 0; pair < owner.outputCount(); ++pair)
                route.addItem (owner.outputDescription (pair), pair + 1);
            route.addSectionHeading ("Group buses");
            for (int bus = 0; bus < kMixerBusCount; ++bus)
                if (kind != MixerStripKind::Bus || bus != index)
                    route.addItem (owner.stripName (MixerStripKind::Bus, bus), firstBusId + bus);
        }
    }

    void refresh (bool chosen)
    {
        if (selected != chosen)
        {
            selected = chosen;
            fx.setToggleState (chosen, quiet);
            repaint();
        }

        const auto display = owner.stripName (kind, index);
        if (name.getText() != display && ! name.isBeingEdited())
        {
            name.setText (display, quiet);
            if (kind != MixerStripKind::Output)
                name.setTooltip (display);
        }

        switch (kind)
        {
            case MixerStripKind::Track:
            case MixerStripKind::SongTrack: refreshTrack(); break;
            case MixerStripKind::Bus:
            {
                const auto& params = owner.engine.busParams (index);
                updateFader (params.volume.load(), params.mute.load(), params.meter);
                updateRoute (owner.engine.getBusOutputBus (index), params.outputChannel.load());
                updateFxLabel (owner.project.busFx[(size_t) index]);
                break;
            }
            case MixerStripKind::Output:
            {
                const auto& params = owner.engine.outputParams (index);
                updateFader (params.volume.load(), params.mute.load(), params.meter);
                updateFxLabel (owner.project.outputFx[(size_t) index]);
                name.setTooltip (owner.outputDescription (index));
                break;
            }
            case MixerStripKind::Input: break;
            case MixerStripKind::Master:
            {
                float left = 0.0f, right = 0.0f;
                for (int pair = 0; pair < owner.outputCount(); ++pair)
                {
                    const auto& meter = owner.engine.outputParams (pair).meter;
                    left = std::max (left, meter.peakLeft.load (std::memory_order_relaxed));
                    right = std::max (right, meter.peakRight.load (std::memory_order_relaxed));
                }
                outputMeter.update (left, right);
                if (const auto position = VolumeLaw::gainToFader (owner.engine.getMasterVolume());
                    ! fader.isMouseButtonDown (true) && std::abs (fader.getValue() - position) >= 1.0e-4)
                    fader.setValue (position, quiet);
                break;
            }
        }
    }

    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        const auto colour = stripColour (owner.project, kind, index);
        g.setColour (selected ? Palette::panel.interpolatedWith (colour, 0.055f) : Palette::panel);
        g.fillRoundedRectangle (area, 7.0f);
        g.setColour (selected ? colour : Palette::line);
        g.drawRoundedRectangle (area, 7.0f, selected ? 1.5f : 1.0f);
        g.setColour (colour);
        g.fillRoundedRectangle (12.0f, 16.0f, 7.0f, 7.0f, 2.0f);
        if (volumeLabel.getY() > 0)
        {
            g.setColour (Palette::line);
            g.drawHorizontalLine (volumeLabel.getY() - 4, 10.0f, (float) getWidth() - 10.0f);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 10);
        category.setBounds (area.removeFromTop (18).withTrimmedLeft (14));
        name.setBounds (area.removeFromTop (28));
        if (fx.isVisible())
        {
            fx.setBounds (area.removeFromTop (28));
            area.removeFromTop (7);
        }

        if (mute.isVisible())
        {
            auto switches = area.removeFromBottom (27);
            area.removeFromBottom (4);
            if (trackLike())
            {
                const auto width = (switches.getWidth() - 8) / 3;
                mute.setBounds (switches.removeFromLeft (width));
                switches.removeFromLeft (4);
                solo.setBounds (switches.removeFromLeft (width));
                switches.removeFromLeft (4);
                monitor.setBounds (switches);
            }
            else
                mute.setBounds (switches);
        }

        if (trackLike())
            inlineRow (area.removeFromBottom (27), panLabel, pan, 32);

        if (! trackLike() && kind != MixerStripKind::Master)
            area.removeFromBottom (27);
        const int controls = trackLike() ? trackControlHeight : kind == MixerStripKind::Bus
                           ? comboLabelHeight + comboHeight + comboGap : 0;
        auto levelArea = area.removeFromBottom (std::max (0, area.getHeight() - controls - 10));
        volumeLabel.setBounds (levelArea.removeFromTop (18));
        layoutLevel (levelArea, fader, outputMeter);

        if (trackLike())
        {
            comboRow (area, inputLabel, input);
            inputMeter.setBounds (area.removeFromTop (inputMeterHeight));
            inlineRow (area.removeFromTop (compactSliderHeight), trimLabel, trim, 34);
        }
        if (trackLike() || kind == MixerStripKind::Bus)
            comboRow (area, routeLabel, route);
        if (trackLike())
        {
            comboRow (area, sendLabel, send);
            inlineRow (area.removeFromTop (compactSliderHeight), sendLevelLabel, sendLevel, 34);
        }
    }

private:
    static void inlineRow (juce::Rectangle<int> area, juce::Label& label, juce::Component& control, int width)
    {
        label.setBounds (area.removeFromLeft (width));
        control.setBounds (area);
    }

    static void comboRow (juce::Rectangle<int>& area, juce::Label& label, juce::ComboBox& control)
    {
        label.setBounds (area.removeFromTop (comboLabelHeight));
        control.setBounds (area.removeFromTop (comboHeight));
        area.removeFromTop (comboGap);
    }

    void configureTrack()
    {
        input.setTitle ("Record input");
        input.setTooltip ("Mono or stereo hardware input recorded on this track. Enable more channels in Audio Inputs.");
        input.onChange = [this]
        {
            // A punch or a source change can happen while the menu is open.
            if (kind == MixerStripKind::SongTrack)
            {
                const auto take = owner.engine.songRecordStatus();
                if (take.active || take.requested || owner.engine.getSongInstrument (index) != nullptr)
                {
                    refreshTrack();
                    return;
                }
            }
            const auto id = input.getSelectedId();
            if (id <= 0)
                return;
            const auto channel = (id - 1) / 2;
            const auto stereo = id % 2 == 0;
            if (! inputRouteAvailable (owner.inputNames, owner.activeInputs, channel, stereo))
                return;
            auto& params = trackParamsOf();
            const bool changed = params.inputChannel.load() != channel || params.stereoInput.load() != stereo;
            if (changed)
            {
                if (kind == MixerStripKind::SongTrack)
                    owner.engine.setSongTrackInput (index, channel, stereo);
                else
                    owner.engine.chooseTrackInput (index, channel, stereo);   // the board follows its only track
            }
            if (changed && kind == MixerStripKind::Track && owner.onTrackInputChosen)
                owner.onTrackInputChosen (channel, stereo);
            if (changed && kind == MixerStripKind::SongTrack && owner.onSongInputChosen)
                owner.onSongInputChosen (index);
            edited();
        };

        configureGain (trim, 12.0);
        trim.setTitle ("Input trim");
        trim.setTooltip ("Input gain before recording and effects");
        trim.onValueChange = [this]
        {
            // the board input has one trim, before the input chain: every track on it shows it
            if (onBoardInput())
                owner.engine.setBoardTrim (linearGain (trim.getValue()));
            else
                trackParamsOf().inputTrim.store (linearGain (trim.getValue()));
            edited();
        };

        send.setTitle ("Post-fader send");
        send.setTooltip ("Send a copy of the post-fader signal to a group bus");
        send.onChange = [this]
        {
            if (const auto id = send.getSelectedId(); id > 0)
            {
                trackParamsOf().sendBus.store (id - 2);
                edited();
            }
        };
        configureGain (sendLevel, 0.0);
        sendLevel.setDoubleClickReturnValue (true, -6.0);
        sendLevel.setTitle ("Send level");
        sendLevel.setTooltip ("Post-fader send level in dB");
        sendLevel.onValueChange = [this]
        {
            trackParamsOf().sendLevel.store (linearGain (sendLevel.getValue()));
            edited();
        };

        configurePan (pan);
        pan.setTooltip ("Stereo pan. Double-click to centre.");
        pan.setTitle ("Pan");
        pan.onValueChange = [this]
        {
            trackParamsOf().pan.store ((float) (pan.getValue() / 100.0));
            edited();
        };

        configureToggle (solo, "Solo", Palette::playing);
        solo.onClick = [this]
        {
            trackParamsOf().solo.store (solo.getToggleState());
            edited();
        };
        configureToggle (monitor, "Live input monitoring", Palette::accent);
        monitor.onClick = [this]
        {
            if (kind == MixerStripKind::SongTrack)
                owner.engine.setSongTrackMonitor (index, monitor.getToggleState());
            else
                owner.engine.setTrackMonitor (index, monitor.getToggleState());
            edited();
        };

        for (auto* component : std::initializer_list<juce::Component*> {
                 &inputLabel, &input, &inputMeter, &trimLabel, &trim, &sendLabel, &send, &sendLevelLabel, &sendLevel,
                 &panLabel, &pan, &solo, &monitor })
            addAndMakeVisible (component);
    }

    void refreshTrack()
    {
        const auto& params = trackParamsOf();
        const auto channel = params.inputChannel.load();
        const bool stereo = params.stereoInput.load();
        const bool present = channel >= 0 && channel < owner.inputNames.size()
                          && (! stereo || channel + 1 < owner.inputNames.size());
        const auto* instrument = kind == MixerStripKind::Track ? owner.engine.getTrackInstrument (index)
                                                                 : owner.engine.getSongInstrument (index);
        const auto take = owner.engine.songRecordStatus();
        input.setEnabled (instrument == nullptr && (kind != MixerStripKind::SongTrack || (! take.active && ! take.requested)));
        if (instrument != nullptr)
            input.setText (juce::String::fromUTF8 (instrument->displayName()), quiet);
        else if (present)
            input.setSelectedId (channel * 2 + (stereo ? 2 : 1), quiet);
        else
            input.setText (inputRouteLabel (owner.inputNames, owner.activeInputs, channel, stereo), quiet);
        inputMeter.update (params.inputMeter);
        updateFader (params.volume.load(), params.mute.load(), params.outputMeter);
        updateRoute (params.outputBus.load(), params.outputChannel.load());
        const auto sendBus = params.sendBus.load();
        send.setSelectedId (sendBus + 2, quiet);
        sendLevel.setEnabled (sendBus >= 0);
        updateSlider (sendLevel, decibels (params.sendLevel.load()));
        updateSlider (pan, params.pan.load() * 100.0f);
        const bool board = onBoardInput();
        updateSlider (trim, decibels (board ? owner.engine.getBoardTrim() : params.inputTrim.load()));
        if (board != trimIsBoard)
        {
            trimIsBoard = board;
            trim.setTooltip (board ? "Input gain before the Input FX chain (shared by every track on this input)"
                                   : "Input gain before recording and effects");
        }
        solo.setToggleState (params.solo.load(), quiet);
        monitor.setToggleState (params.monitor.load(), quiet);
        if (kind == MixerStripKind::SongTrack)
        {
            if ((size_t) index < owner.project.songTracks.size())
                updateFxLabel (owner.project.songTracks[(size_t) index].fx);
        }
        else if (instrument != nullptr)
            updateFxLabel (owner.project.trackFx[(size_t) index]);   // the instrument's own FX
        else if (kind == MixerStripKind::Track && owner.engine.recordsVocals (index))
        {
            const auto text = "Vocal FX" + juce::String::fromUTF8 ("  \xc2\xb7  ") + juce::String (enabledCount (owner.project.vocalFx[(size_t) index])) + " active";
            if (fx.getButtonText() != text)
            {
                fx.setButtonText (text);
                fx.setTooltip ("Edit the vocal effects this track is heard and recorded through");
            }
        }
        else if (board)
            updateFxLabel (owner.project.inputFx, true);
        else if (fx.getButtonText() != "Instrument")
        {
            // an audio track has no FX: it records its input (the Input FX chain on the board input)
            fx.setButtonText ("Instrument");
            fx.setTooltip ("This track records its input and has no effects of its own. Open its instrument slot.");
        }
    }

    /** A LOOPER audio track on the board input: it records the input chain's output. */
    bool onBoardInput() const { return kind == MixerStripKind::Track && owner.engine.recordsBoardInput (index); }

    void updateFader (float gain, bool muted, const MixerMeter& meter)
    {
        if (trackLike())
        {
            const auto position = VolumeLaw::gainToFader (gain);
            if (! fader.isMouseButtonDown (true) && std::abs (fader.getValue() - position) >= 1.0e-4)
                fader.setValue (position, quiet);
        }
        else
            updateSlider (fader, decibels (gain));
        mute.setToggleState (muted, quiet);
        outputMeter.update (meter);
    }

    void updateFxLabel (const FxStackConfig& stack, bool shared = false)
    {
        const int active = enabledCount (stack);
        auto text = juce::String (shared ? "Input FX" : "FX");
        if (active > 0)
            text << juce::String::fromUTF8 ("  ·  ") << active << " active";
        else if (stack.empty() && (kind == MixerStripKind::Bus || kind == MixerStripKind::Output))
            text = "+ FX";
        if (fx.getButtonText() != text)
        {
            fx.setButtonText (text);
            fx.setTooltip (text == "+ FX" ? "Add an effect to this channel" : shared ? "Edit the shared input effects recorded into new loops" : "Edit this channel's effects");
        }
    }

    void updateRoute (int bus, int channel)
    {
        if (bus >= 0)
            route.setSelectedId (firstBusId + bus, quiet);
        else if (channel / 2 < owner.outputCount())
            route.setSelectedId (channel / 2 + 1, quiet);
        else
            route.setText (owner.outputDescription (channel / 2), quiet);
    }

    void changeRoute()
    {
        const auto id = route.getSelectedId();
        if (id <= 0)
            return;

        const auto bus = id >= firstBusId ? id - firstBusId : kMixerHardware;
        const auto channel = (id - 1) * 2;
        if (trackLike())
        {
            auto& params = trackParamsOf();
            if (bus == kMixerHardware)
                params.outputChannel.store (channel);
            params.outputBus.store (bus);
        }
        else
        {
            auto& params = owner.engine.busParams (index);
            if (bus == kMixerHardware)
                params.outputChannel.store (channel);
            if (! owner.engine.setBusOutputBus (index, bus))
            {
                owner.setRouteMessage ("A bus cannot route back into itself.");
                updateRoute (owner.engine.getBusOutputBus (index), params.outputChannel.load());
                return;
            }
        }

        owner.setRouteMessage ({});
        edited();
    }

    void setVolume (float gain)
    {
        switch (kind)
        {
            case MixerStripKind::Track:  owner.engine.trackParams (index).volume.store (gain); break;
            case MixerStripKind::SongTrack: owner.engine.songTrackParams (index).volume.store (gain); break;
            case MixerStripKind::Bus:    owner.engine.busParams (index).volume.store (gain); break;
            case MixerStripKind::Output: owner.engine.outputParams (index).volume.store (gain); break;
            case MixerStripKind::Master: owner.engine.setMasterVolume (gain); break;
            case MixerStripKind::Input:  break;
        }
        edited();
    }

    void setMuted (bool muted)
    {
        switch (kind)
        {
            case MixerStripKind::Track:  owner.engine.trackParams (index).mute.store (muted); break;
            case MixerStripKind::SongTrack: owner.engine.songTrackParams (index).mute.store (muted); break;
            case MixerStripKind::Bus:    owner.engine.busParams (index).mute.store (muted); break;
            case MixerStripKind::Output: owner.engine.outputParams (index).mute.store (muted); break;
            case MixerStripKind::Input:
            case MixerStripKind::Master: return;
        }
        edited();
    }

    void edited()
    {
        if (owner.onEdited)
            owner.onEdited();
    }

    bool trackLike() const noexcept { return kind == MixerStripKind::Track || kind == MixerStripKind::SongTrack; }
    TrackParams& trackParamsOf() const noexcept
    {
        return kind == MixerStripKind::SongTrack ? owner.engine.songTrackParams (index) : owner.engine.trackParams (index);
    }

    MixerPanel& owner;
    const MixerStripKind kind;
    const int index;
    juce::Label category, name, inputLabel { {}, "Input" }, trimLabel { {}, "Trim" }, routeLabel { {}, "Main output" },
                sendLabel { {}, "Post-fader send" }, sendLevelLabel { {}, "Level" }, panLabel { {}, "Pan" },
                volumeLabel { {}, "Output level" };
    juce::ComboBox input, route, send;
    juce::Slider fader, trim, sendLevel;
    juce::Slider pan { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::TextButton fx { "FX" }, mute { "Mute" }, solo { "Solo" }, monitor { "Mon" };
    StereoMeter inputMeter { false }, outputMeter { true };
    bool selected = false;
    bool trimIsBoard = false;   // the trim shown is the board input's (see onBoardInput)
};

/** Stream out: copies one output pair's mix to another pair for a call or stream app. With a
    Focusrite interface the copy goes to a spare pair (S/PDIF), and Focusrite Control's Loopback mix
    plays that pair back into the computer. */
class MixerPanel::StreamStrip final : public juce::Component
{
public:
    explicit StreamStrip (MixerPanel& panel) : owner (panel)
    {
        configureLabel (category);
        configureLabel (name, Type::label, true);
        for (auto* label : { &fromLabel, &toLabel, &volumeLabel })
            configureLabel (*label, Type::caption);
        configureLabel (hint, Type::caption);
        hint.setJustificationType (juce::Justification::topLeft);
        hint.setColour (juce::Label::textColourId, Palette::textQuiet);
        category.setText ("STREAM OUT", quiet);
        category.setFont (uiFont (Type::caption, true));
        category.setColour (juce::Label::textColourId, Palette::accent);
        name.setInterceptsMouseClicks (false, false);
        category.setInterceptsMouseClicks (false, false);
        name.setText ("Stream", quiet);
        fromLabel.setText ("From", quiet);
        toLabel.setText ("To", quiet);
        volumeLabel.setText ("Level", quiet);

        source.setTitle ("Stream source");
        source.setTooltip ("The output pair whose mix is copied");
        destination.setTitle ("Stream destination");
        destination.setTooltip ("The output pair that receives the copy, e.g. a spare pair a loopback or virtual device listens to");
        source.onChange = [this] { choose (owner.engine.streamParams().source, source.getSelectedId() - 1); };
        destination.onChange = [this] { choose (owner.engine.streamParams().destination, destination.getSelectedId() - 2); };

        click.setTooltip ("Send the click to the stream too");
        click.onClick = [this]
        {
            owner.engine.streamParams().includeClick.store (click.getToggleState());
            edited();
        };

        styleSelector (source);
        styleSelector (destination);
        fader.setLookAndFeel (&owner.faderLook);
        configureGain (fader, 6.0, true);
        fader.setTitle ("Stream level");
        fader.setTooltip ("Level of the copy in dB");
        fader.onValueChange = [this]
        {
            owner.engine.streamParams().volume.store (linearGain (fader.getValue()));
            edited();
        };
        configureToggle (mute, "Mute the stream", Palette::overdubbing);
        mute.onClick = [this]
        {
            owner.engine.streamParams().mute.store (mute.getToggleState());
            edited();
        };

        for (auto* c : std::initializer_list<juce::Component*> { &category, &name, &fromLabel, &source, &toLabel, &destination,
                                                                  &click, &volumeLabel, &fader, &meter, &mute, &hint })
            addAndMakeVisible (c);
    }

    void rebuildSelectors()
    {
        source.clear (quiet);
        destination.clear (quiet);
        destination.addItem ("Off", 1);
        for (int pair = 0; pair < owner.outputCount(); ++pair)
        {
            source.addItem (owner.outputDescription (pair), pair + 1);
            destination.addItem (owner.outputDescription (pair), pair + 2);
        }
        const bool loopback = owner.inputNames.joinIntoString (" ").containsIgnoreCase ("loopback");
        hint.setText (loopback ? "Focusrite: send to S/PDIF, then route that playback to Loopback 1/2 in Focusrite Control."
                               : "Send to a pair a loopback or virtual device records.",
                      quiet);
        refresh();
    }

    void refresh()
    {
        const auto& params = owner.engine.streamParams();
        const auto from = params.source.load();
        const auto to = params.destination.load();
        source.setSelectedId (from + 1, quiet);
        destination.setSelectedId (to >= 0 && to < owner.outputCount() ? to + 2 : 1, quiet);
        click.setToggleState (params.includeClick.load(), quiet);
        mute.setToggleState (params.mute.load(), quiet);
        updateSlider (fader, decibels (params.volume.load()));
        meter.update (params.meter);
        const bool active = to >= 0 && to != from;
        name.setText (active ? (owner.streamSelected ? "Sending" : "Stream") : (to >= 0 ? "Same pair" : "Off"), quiet);
        name.setColour (juce::Label::textColourId, active ? Palette::text : Palette::textQuiet);
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        if (! owner.streamSelected && event.y < 58)
            owner.showStream();
    }

    void paint (juce::Graphics& g) override
    {
        if (owner.streamSelected)
            return;
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (Palette::panel);
        g.fillRoundedRectangle (area, 8.0f);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (area, 8.0f, 1.0f);
        g.setColour (Palette::accent);
        g.fillRoundedRectangle (12.0f, 16.0f, 7.0f, 7.0f, 2.0f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 10);
        if (owner.streamSelected)
        {
            auto level = area.removeFromRight (99);
            volumeLabel.setBounds (level.removeFromTop (20));
            mute.setBounds (level.removeFromBottom (32));
            layoutLevel (level, fader, meter);
            area.removeFromRight (12);
            category.setBounds (area.removeFromTop (18));
            name.setBounds (area.removeFromTop (30));
        }
        else
        {
            category.setBounds (area.removeFromTop (18).withTrimmedLeft (14));
            name.setBounds (area.removeFromTop (28));
        }
        const auto row = [&area] (juce::Label& label, juce::Component& control)
        {
            label.setBounds (area.removeFromTop (comboLabelHeight));
            control.setBounds (area.removeFromTop (comboHeight));
            area.removeFromTop (comboGap);
        };
        row (fromLabel, source);
        row (toLabel, destination);
        click.setBounds (area.removeFromTop (26));
        hint.setBounds (area.removeFromTop (72));
        if (owner.streamSelected)
            return;
        area.removeFromTop (4);
        mute.setBounds (area.removeFromBottom (27));
        area.removeFromBottom (4);
        volumeLabel.setBounds (area.removeFromTop (16));
        layoutLevel (area, fader, meter);
    }

private:
    void choose (std::atomic<int>& target, int pair)
    {
        target.store (pair);
        refresh();
        edited();
    }

    void edited()
    {
        if (owner.onEdited)
            owner.onEdited();
    }

    MixerPanel& owner;
    juce::Label category, name, fromLabel, toLabel, volumeLabel, hint;
    juce::ComboBox source, destination;
    juce::ToggleButton click { "Include click" };
    juce::Slider fader;
    juce::TextButton mute { "Mute" };
    StereoMeter meter { true };
};

/** The click track: the metronome's own controls as a strip. Its level is the click's one level, its
    mute the active scene's (the song's while the Multitrack is the target), its output the first of the click's destinations. */
class MixerPanel::ClickStrip final : public juce::Component
{
public:
    explicit ClickStrip (MixerPanel& panel) : owner (panel)
    {
        configureLabel (category, Type::caption, true);
        configureLabel (name, Type::label, true);
        for (auto* label : { &routeLabel, &panLabel, &volumeLabel })
            configureLabel (*label, Type::caption);
        category.setText ("CLICK", quiet);
        name.setText ("Click", quiet);
        styleSelector (route);
        route.setTitle ("Click output");
        route.setTooltip ("Where the click plays. The metronome's settings can send it to more outputs.");
        route.onChange = [this]
        {
            auto next = owner.engine.transport().metronomeRoutes[0].get();
            const auto pair = route.getSelectedId() - 1;
            if (pair < 0)
                return;
            next.channel = pair * 2;
            next.channels = 2;
            next.enabled = true;
            row.posted (next, owner.engine.transport().blocksProcessed.load());
            owner.engine.postMetronomeRoute (0, next);
            if (owner.onClickRoute) owner.onClickRoute (0, next);
        };
        configurePan (pan);
        pan.setTooltip ("Click pan, on stereo outputs. Double-click to centre.");
        pan.setTitle ("Click pan");
        pan.onValueChange = [this] { owner.engine.clickTrack().pan.store ((float) pan.getValue() * 0.01f); edited(); };
        fader.setLookAndFeel (&owner.faderLook);
        configureGain (fader, 6.0, true);
        fader.setTitle ("Click level");
        fader.setTooltip ("Click level in dB");
        fader.onValueChange = [this]
        {
            Command c;
            c.type = Command::Type::SetMetronomeLevel;
            c.value = linearGain (fader.getValue());
            owner.engine.post (c);
            edited();
        };
        configureToggle (mute, "Mute the click in the scene that plays", Palette::muted);
        configureToggle (solo, "Solo the click", Palette::playing);
        mute.onClick = [this] { owner.engine.setClickOnForTarget (! mute.getToggleState()); edited(); };
        solo.onClick = [this] { owner.engine.clickTrack().solo.store (solo.getToggleState()); edited(); };
        for (auto* c : std::initializer_list<juce::Component*> { &category, &name, &routeLabel, &route, &panLabel, &pan,
                                                                  &volumeLabel, &fader, &mute, &solo })
            addAndMakeVisible (c);
    }
    ~ClickStrip() override { fader.setLookAndFeel (nullptr); }

    void rebuildSelectors()
    {
        route.clear (quiet);
        for (int pair = 0; pair < owner.outputCount(); ++pair)
            route.addItem (owner.outputDescription (pair), pair + 1);
        refresh();
    }

    void refresh()
    {
        const auto& ts = owner.engine.transport();
        const auto current = ts.metronomeRoutes[0].get();
        row.refresh (current, ts.blocksProcessed.load());
        route.setSelectedId (row.shown.channel / 2 + 1, quiet);
        updateSlider (pan, owner.engine.clickTrack().pan.load() * 100.0f);
        updateSlider (fader, decibels (ts.metronomeLevel.load()));
        const bool song = owner.engine.appMode() == AppMode::Song;
        mute.setToggleState (! owner.engine.clickOnForTarget(), quiet);
        mute.setTooltip (song ? "Mute the click for the song" : "Mute the click in the scene that plays");
        solo.setEnabled (! song);   // (solo is among the loops)
        solo.setToggleState (owner.engine.clickTrack().solo.load(), quiet);
    }

    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (Palette::panel);
        g.fillRoundedRectangle (area, 7.0f);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (area, 7.0f, 1.0f);
        g.drawHorizontalLine (volumeLabel.getY() - 4, 10.0f, (float) getWidth() - 10.0f);
        g.setColour (Palette::textDim);
        g.fillPath (trackIconPath (TrackIcon::Click), juce::AffineTransform::scale (0.8f).translated (16.0f, 19.0f));
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 10);
        category.setBounds (area.removeFromTop (18).withTrimmedLeft (18));
        name.setBounds (area.removeFromTop (28));
        auto switches = area.removeFromBottom (27);
        area.removeFromBottom (4);
        mute.setBounds (switches.removeFromLeft ((switches.getWidth() - 4) / 2));
        switches.removeFromLeft (4);
        solo.setBounds (switches);
        auto panRow = area.removeFromBottom (27);
        panLabel.setBounds (panRow.removeFromLeft (32));
        pan.setBounds (panRow);
        // the level lies on the tracks' line: they have three selectors above it
        auto levelArea = area.removeFromBottom (std::max (0, area.getHeight() - trackControlHeight - 10));
        volumeLabel.setBounds (levelArea.removeFromTop (18));
        layoutLevel (levelArea, fader, spacer);
        routeLabel.setBounds (area.removeFromTop (comboLabelHeight));
        route.setBounds (area.removeFromTop (comboHeight));
    }

private:
    void edited()
    {
        if (owner.onEdited)
            owner.onEdited();
    }

    MixerPanel& owner;
    juce::Label category, name, routeLabel { {}, "Main output" }, panLabel { {}, "Pan" }, volumeLabel { {}, "Output level" };
    juce::ComboBox route;
    juce::Slider fader, pan { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::TextButton mute { "Mute" }, solo { "Solo" };
    juce::Component spacer;   // where a track's meter is
    MetronomeRouteRow row;
};

class MixerPanel::FxRow final : public juce::Component
{
public:
    explicit FxRow (MixerPanel& panel) : owner (panel)
    {
        configureLabel (effectName, Type::body, true);
        configureLabel (mixLabel);
        addAndMakeVisible (effectName);
        addAndMakeVisible (mixLabel);
        addAndMakeVisible (mix);
        for (auto* control : { &up, &down, &power, &remove })
            addAndMakeVisible (control);

        up.setTitle ("Move effect earlier");
        up.setTooltip ("Move effect earlier");
        up.onClick = [this] { move (-1); };
        down.setTitle ("Move effect later");
        down.setTooltip ("Move effect later");
        down.onClick = [this] { move (1); };
        power.setTitle ("Enable effect");
        power.setColour (juce::TextButton::buttonOnColourId, Palette::playing.darker (0.58f));
        power.onClick = [this] { owner.toggleEffect (index); };
        for (auto* control : { &up, &down, &remove, &power })
            control->setComponentID ("compact-control");
        remove.setColour (juce::TextButton::textColourOffId, Palette::recording.brighter (0.4f));
        remove.setTitle ("Remove effect");
        remove.setTooltip ("Remove effect from this stack");
        remove.onClick = [this]
        {
            owner.syncLiveFx();
            if (auto* stack = owner.selectedStack(); stack != nullptr && index < (int) stack->size())
            {
                stack->erase (stack->begin() + index);
                owner.selectedEffect = -1;
                owner.commitFx();
            }
        };

        configureSlider (mix);
        mix.setRange (0.0, 100.0, 1.0);
        mix.setTextValueSuffix ("%");
        mix.setTitle ("Wet mix");
        mix.setTooltip ("0% dry, 100% wet");
        mix.onValueChange = [this]
        {
            owner.syncLiveFx();
            if (auto* slot = config())
            {
                slot->mix = (float) mix.getValue() * 0.01f;
                owner.notifyFxChange();
            }
        };

        for (size_t p = 0; p < params.size(); ++p)
        {
            auto& param = params[p];
            configureLabel (param.label);
            configureSlider (param.control);
            addChildComponent (param.label);
            addChildComponent (param.control);
            addChildComponent (param.choice);
            param.control.onValueChange = [this, p]
            {
                owner.syncLiveFx();
                if (auto* slot = config())
                {
                    slot->values[p] = (float) params[p].control.getValue();
                    owner.notifyFxChange();
                }
            };
            param.choice.onChange = [this, p]
            {
                const auto choice = params[p].choice.getSelectedId() - 1;
                owner.syncLiveFx();
                if (auto* slot = config(); slot != nullptr && choice >= 0)
                {
                    slot->values[p] = (float) choice;
                    owner.notifyFxChange();
                    refresh (*owner.selectedStack(), index, fixed);
                    owner.layoutFx();
                }
            };
        }

        irButton.setTitle ("Choose a cabinet impulse response");
        irButton.setTooltip ("Pick a loaded IR or load a WAV/AIFF/FLAC impulse response (it is copied to the IR folder)");
        irButton.onClick = [this]
        {
            if (const auto* slot = config(); slot != nullptr && slot->type == FxType::Amp)
                showModelMenu();
            else
                showIrMenu();
        };
        configureLabel (irName);
        addChildComponent (irButton);
        addChildComponent (irName);
    }

    void refresh (const FxStackConfig& stack, int position, bool fixedChain)
    {
        index = position;
        const auto& slot = stack[(size_t) index];
        const int stackLength = (int) stack.size();
        fixed = fixedChain;
        for (auto* control : { &up, &down, &remove })
            control->setVisible (! fixed);
        const auto& info = fxTypeInfo (slot.type);
        auto heading = juce::String (fxSlotLabel (stack, (size_t) index));
        effectName.setText (heading, quiet);
        effectName.setTooltip (slot.type == FxType::Whammy
                                  ? "Shift latency " + juce::String (whammyNominalLatencyMs(), 1) + " ms (shifted path only)"
                                  : heading);
        up.setEnabled (index > 0);
        down.setEnabled (index + 1 < stackLength);
        showBypass (slot.bypassed);
        mix.setValue (slot.mix * 100.0, quiet);
        mix.setDoubleClickReturnValue (true, info.initialMix * 100.0);
        parameterCount = 0;

        for (size_t p = 0; p < params.size(); ++p)
        {
            auto& param = params[p];
            const auto& spec = info.parameters[p];
            const bool visible = (int) p < info.numParameters && ! spec.hidden;
            param.visible = visible;
            param.isChoice = spec.choices != nullptr;
            param.label.setVisible (visible);
            param.control.setVisible (visible && spec.choices == nullptr);
            param.choice.setVisible (visible && spec.choices != nullptr);
            if (! visible)
                continue;
            ++parameterCount;
            param.label.setText (spec.name, quiet);
            if (spec.choices != nullptr)
            {
                param.choice.clear (quiet);
                // ids stay the stored choice index; only the display order changes
                // ("User IR" goes last, after the built-in and bundled cabinets)
                int userIrChoice = -1;
                for (int c = 0; c < spec.numChoices; ++c)
                    if (juce::String (spec.choices[c]) == "User IR")
                        userIrChoice = c;
                for (int c = 0; c < spec.numChoices; ++c)
                    if (c != userIrChoice)
                        param.choice.addItem (spec.choices[c], c + 1);
                if (userIrChoice >= 0)
                    param.choice.addItem (spec.choices[userIrChoice], userIrChoice + 1);
                param.choice.setTitle (spec.name);
                param.choice.setSelectedId ((int) std::lround (slot.values[p]) + 1, quiet);
                continue;
            }
            param.control.setTitle (spec.name);
            param.control.setRange (spec.minimum, spec.maximum, spec.step);
            param.control.setDoubleClickReturnValue (true, spec.initial);
            const juce::String unit (spec.unit);
            param.control.setTextValueSuffix (unit.isEmpty() || unit == "%" ? unit : " " + unit);
            if (spec.offAtMinimum)
            {
                // e.g. the Amp's Gate: its minimum switches it off
                const auto minimum = (double) spec.minimum;
                auto& control = param.control;
                control.textFromValueFunction = [minimum, &control] (double v)
                { return v <= minimum ? juce::String ("Off") : juce::String (v, control.getNumDecimalPlacesToDisplay()); };
                control.valueFromTextFunction = [minimum] (const juce::String& text)
                { return text.trim().equalsIgnoreCase ("off") ? minimum : text.getDoubleValue(); };
                control.setTooltip ("Amp input gate: turns hum and hiss down between phrases, set over the measured "
                                    "noise floor so ringing notes fade on their own. Higher closes sooner; Off at the left.");
            }
            else
            {
                param.control.textFromValueFunction = nullptr;
                param.control.valueFromTextFunction = nullptr;
                param.control.setTooltip ({});
            }
            param.control.setValue (slot.values[p], quiet);
            param.control.updateText();
        }

        const bool namAmp = slot.type == FxType::Amp && (int) std::lround (slot.values[AmpParam::Voicing]) == kNamVoicing;
        showsIr = slot.type == FxType::Cab || namAmp;
        irButton.setVisible (showsIr);
        irName.setVisible (showsIr);
        if (namAmp)
        {
            // The NAM model row reuses the IR button and label.
            irButton.setButtonText (juce::String::fromUTF8 ("Model…"));
            irButton.setTitle ("Choose a Neural Amp Modeler model");
            irButton.setTooltip ("Pick a .nam model from the models folder (Documents/LoopMind/Models)");
            const auto id = (uint32_t) std::lround (slot.values[AmpParam::Model]);
            const auto name = id != 0 ? NamLibrary::instance().nameFor (id) : juce::String();
            juce::String text = name.isNotEmpty() ? name : juce::String ("Choose model - using Clean");
            if (id != 0 && name.isEmpty())
                text = "Model missing - using Clean";
            irName.setText (text, quiet);
            irName.setTooltip (text);
        }
        else if (showsIr)
        {
            irButton.setButtonText (juce::String::fromUTF8 ("IR…"));
            irButton.setTitle ("Choose a cabinet impulse response");
            irButton.setTooltip ("Pick a loaded IR or load a WAV/AIFF/FLAC impulse response (it is copied to the IR folder)");
            const auto id = (uint32_t) std::lround (slot.values[CabParam::UserIr]);
            const auto name = id != 0 ? CabIrLibrary::instance().nameFor (id) : juce::String();
            const bool userIr = (int) std::lround (slot.values[CabParam::Cabinet]) == kUserIrCabinet;
            juce::String text = name.isNotEmpty() ? name : juce::String ("No IR loaded");
            if (userIr && id != 0 && name.isEmpty())
                text = "IR missing - using 2x12";
            else if (userIr && id == 0)
                text = "No IR loaded - using 2x12";
            else if (! userIr && name.isNotEmpty())
                text = name + " (choose User IR to hear it)";
            irName.setText (text, quiet);
            irName.setTooltip (text);
        }
        resized();
    }

    int rowHeight() const
    {
        return 76 + 27 * parameterCount + (showsIr ? 32 : 0);
    }

    void showLive (const FxSlotConfig& slot)
    {
        for (size_t i = 0; i < params.size(); ++i)
        {
            auto& p = params[i];
            if (p.visible && ! p.isChoice && ! p.control.hasKeyboardFocus (true)
                && ! p.control.isMouseButtonDown (true) && std::abs (p.control.getValue() - slot.values[i]) > 0.00001)
                p.control.setValue (slot.values[i], quiet);
        }
    }

    void showBypass (bool bypassed)
    {
        power.setToggleState (! bypassed, quiet);
        power.setButtonText (bypassed ? "Off" : "On");
        power.setTooltip (bypassed ? "Switch this effect on" : "Bypass this effect");
    }

    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat();
        g.setColour (Palette::panelLight);
        g.fillRoundedRectangle (area, 6.0f);
        g.setColour (Palette::line);
        g.drawHorizontalLine (40, 10.0f, area.getWidth() - 10.0f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 6);
        auto actions = area.removeFromTop (28);
        power.setBounds (actions.removeFromLeft (52));
        actions.removeFromLeft (7);
        if (! fixed)
        {
            remove.setBounds (actions.removeFromRight (66));
            actions.removeFromRight (3);
            down.setBounds (actions.removeFromRight (28));
            up.setBounds (actions.removeFromRight (28));
        }
        effectName.setBounds (actions);
        area.removeFromTop (9);
        auto row = area.removeFromTop (27);
        mixLabel.setBounds (row.removeFromLeft (82));
        mix.setBounds (row);
        layoutParameters (area);
    }

    void layoutParameters (juce::Rectangle<int> area)
    {
        juce::Rectangle<int> row;
        for (auto& param : params)
        {
            if (! param.visible)
                continue;
            row = area.removeFromTop (27);
            param.label.setBounds (row.removeFromLeft (82));
            param.control.setBounds (row);
            param.choice.setBounds (row.reduced (0, 2));
        }
        if (showsIr)
        {
            row = area.removeFromTop (30).reduced (0, 2);
            irButton.setBounds (row.removeFromLeft (74).withTrimmedRight (6));
            irName.setBounds (row);
        }
    }

private:
    struct Parameter
    {
        juce::Label label;
        juce::Slider control;
        juce::ComboBox choice;
        bool visible = false, isChoice = false;
    };

    // Native file choosers can return after the user has switched channel or slot.
    auto currentTarget() const { return std::make_tuple (owner.fxKind(), owner.fxIndex(), index, owner.editingPlayback()); }

    void showIrMenu()
    {
        juce::PopupMenu menu;
        const auto* slot = config();
        const auto current = slot != nullptr ? (uint32_t) std::lround (slot->values[CabParam::UserIr]) : 0u;
        const auto items = CabIrLibrary::instance().list();
        for (size_t i = 0; i < items.size(); ++i)
            menu.addItem ((int) i + 100, items[i].name, true, items[i].id == current);
        if (! items.empty())
            menu.addSeparator();
        menu.addItem (1, juce::String::fromUTF8 ("Load IR file…"));
        menu.addItem (2, "Open IR folder");

        const juce::Component::SafePointer<FxRow> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&irButton), [safe, items, target = currentTarget()] (int result)
        {
            if (safe == nullptr || result == 0 || safe->currentTarget() != target)
                return;
            if (result == 1)
                return safe->chooseIrFile();
            if (result == 2)
            {
                const auto folder = CabIrLibrary::instance().folder();
                folder.createDirectory();
                folder.startAsProcess();
                return;
            }
            const auto item = (size_t) (result - 100);
            if (item < items.size())
                safe->useIr (items[item].id);
        });
    }

    void showModelMenu()
    {
        auto& library = NamLibrary::instance();
        library.scan();   // message thread: loads new or changed .nam files
        juce::PopupMenu menu;
        const auto* slot = config();
        const auto current = slot != nullptr ? (uint32_t) std::lround (slot->values[AmpParam::Model]) : 0u;
        const auto items = library.list();
        for (size_t i = 0; i < items.size(); ++i)
            menu.addItem ((int) i + 100, items[i].name.upToLastOccurrenceOf (".nam", false, true), true, items[i].id == current);
        if (items.empty())
            menu.addItem (3, "No .nam models in the models folder", false, false);
        for (const auto& error : library.errors())
            menu.addItem (4, "Not loaded: " + error, false, false);
        menu.addSeparator();
        menu.addItem (2, "Open models folder");

        const juce::Component::SafePointer<FxRow> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&irButton), [safe, items, target = currentTarget()] (int result)
        {
            if (safe == nullptr || result == 0 || safe->currentTarget() != target)
                return;
            if (result == 2)
            {
                const auto folder = NamLibrary::instance().folder();
                folder.createDirectory();
                folder.startAsProcess();
                return;
            }
            const auto item = (size_t) (result - 100);
            if (result >= 100 && item < items.size())
                safe->useModel (items[item].id);
        });
    }

    void useModel (uint32_t id)
    {
        owner.syncLiveFx();
        if (auto* slot = config(); slot != nullptr && slot->type == FxType::Amp)
        {
            slot->values[AmpParam::Voicing] = (float) kNamVoicing;
            slot->values[AmpParam::Model] = (float) id;
            owner.setRouteMessage ({});
            owner.commitFx();
        }
    }

    void chooseIrFile()
    {
        chooser = std::make_unique<juce::FileChooser> ("Load a cabinet impulse response", juce::File(),
                                                       "*.wav;*.aif;*.aiff;*.flac");
        const juce::Component::SafePointer<FxRow> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [safe, target = currentTarget()] (const juce::FileChooser& fc)
        {
            const auto file = fc.getResult();
            if (safe == nullptr || file == juce::File() || safe->currentTarget() != target)
                return;
            juce::String error;
            // Reads and resamples here, on the message thread, at every prepared rate.
            const auto id = CabIrLibrary::instance().import (file, error);
            if (id == 0)
            {
                safe->owner.setRouteMessage (error);
                return;
            }
            safe->useIr (id);
        });
    }

    void useIr (uint32_t id)
    {
        owner.syncLiveFx();
        if (auto* slot = config(); slot != nullptr && slot->type == FxType::Cab)
        {
            slot->values[CabParam::Cabinet] = (float) kUserIrCabinet;
            slot->values[CabParam::UserIr] = (float) id;
            owner.setRouteMessage ({});
            owner.commitFx();
        }
    }

    static void configureSlider (juce::Slider& slider)
    {
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 76, 23);
        slider.setScrollWheelEnabled (false);
        slider.setColour (juce::Slider::backgroundColourId, Palette::line);
    }

    FxSlotConfig* config() const
    {
        if (auto* stack = owner.selectedStack(); stack != nullptr && index >= 0 && index < (int) stack->size())
            return &(*stack)[(size_t) index];
        return nullptr;
    }

    void move (int offset)
    {
        owner.syncLiveFx();
        auto* stack = owner.selectedStack();
        const auto next = index + offset;
        if (stack != nullptr && next >= 0 && next < (int) stack->size() && index < (int) stack->size())
        {
            std::swap ((*stack)[(size_t) index], (*stack)[(size_t) next]);
            owner.selectedEffect = next;
            owner.commitFx();
        }
    }

    MixerPanel& owner;
    int index = -1;
    juce::Label effectName, mixLabel { {}, "Wet mix" };
    juce::TextButton up { juce::String::fromUTF8 ("↑") }, down { juce::String::fromUTF8 ("↓") },
                     power { "On" }, remove { "Remove" };
    juce::Slider mix;
    std::array<Parameter, kMaxFxParameters> params;
    int parameterCount = 0;
    bool showsIr = false, fixed = false;
    juce::TextButton irButton { juce::String::fromUTF8 ("IR…") };
    juce::Label irName;
    std::unique_ptr<juce::FileChooser> chooser;
};

MixerPanel::MixerPanel (Engine& eng, ProjectInfo& info, juce::AudioDeviceManager& devices)
    : engine (eng), project (info), deviceManager (devices)
{
    configureLabel (title, Type::title, true);
    configureLabel (routeMessage, Type::small);
    routeMessage.setColour (juce::Label::textColourId, Palette::overdubbing);
    routeMessage.setJustificationType (juce::Justification::centredRight);
    configureLabel (inputDevice, Type::small);
    inputDevice.setJustificationType (juce::Justification::centredRight);
    configureLabel (inputCount, Type::small, true);
    inputCount.setJustificationType (juce::Justification::centredRight);
    configureLabel (fxTarget, Type::label, true);
    configureLabel (chainHeading, Type::small, true);
    configureLabel (scope, Type::small);
    scope.setColour (juce::Label::textColourId, Palette::textDim);
    for (auto* button : { &effectsTab, &pluginsTab, &instrumentTab, &addFx, &goToTracks, &goToBuses,
                          &goToOutputs, &goToStream, &audioInputs, &inputFx })
    {
        button->setComponentID ("compact-control");
        button->setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.45f));
    }
    presets.setComponentID ("compact-control");
    addFx.setColour (juce::TextButton::buttonColourId, Palette::accent.darker (0.4f));
    configureLabel (fxEmpty, Type::small);
    fxEmpty.setJustificationType (juce::Justification::topLeft);
    fxEmpty.setMinimumHorizontalScale (1.0f);
    fxEmpty.setInterceptsMouseClicks (false, false);

    stripViewport.setViewedComponent (&stripBank, false);
    stripViewport.setScrollBarsShown (true, true);
    stripViewport.setScrollBarThickness (10);
    for (auto* view : { &stripViewport, &fxViewport })
        for (auto* bar : { &view->getHorizontalScrollBar(), &view->getVerticalScrollBar() })
            bar->setColour (juce::ScrollBar::thumbColourId, Palette::textQuiet.withAlpha (0.55f));
    if (MixerPluginUi::create)
        if ((pluginView = MixerPluginUi::create()) != nullptr)
        {
            fxList.addAndMakeVisible (*pluginView);
            pluginView->onHeightChanged = [this] { layoutFx(); };
        }
    // Instrument selection and capture options share a tab, separate from effect editing.
    instrumentSlot = std::make_unique<InstrumentSlotView> (engine, project, InstrumentSlotView::Style::Mixer);
    instrumentSlot->onHeightChanged = [this] { layoutFx(); };
    instrumentSlot->onEditVocals = [this] (int)
    {
        page = Page::Effects;
        refreshFx();
    };
    instrumentSlot->onEdited = [this]
    {
        if (onEdited) onEdited();
        refreshFx();   // an audio track that became an instrument track has the instrument's FX; back to audio: none
    };
    fxList.addChildComponent (*instrumentSlot);
    fxViewport.setViewedComponent (&fxList, false);
    fxViewport.setScrollBarsShown (true, false);
    fxViewport.setScrollBarThickness (10);

    for (auto* component : std::initializer_list<juce::Component*> {
             &title, &goToTracks, &goToBuses, &goToOutputs, &goToStream, &inputFx, &routeMessage, &audioInputs, &inputDevice, &inputCount,
             &stripViewport, &fxViewport, &effectsTab, &pluginsTab, &instrumentTab, &fxTarget, &presets, &scope })
        addAndMakeVisible (component);
    for (auto* component : std::initializer_list<juce::Component*> {
             &liveFx, &fxEmpty, &duplicateTrack, &addFx,
             &chainHeading, &chain, &fxLibrary })
        fxList.addAndMakeVisible (component);

    for (auto* label : { &boardInputLabel, &boardTrimLabel })
        configureLabel (*label, Type::small);
    for (auto* component : std::initializer_list<juce::Component*> { &boardInputLabel, &boardInputPick, &boardTrimLabel, &boardTrim })
        fxList.addChildComponent (component);
    styleSelector (boardInputPick);
    boardInputPick.setTitle ("Input FX input");
    boardInputPick.setTooltip ("The input the Input FX chain is on. The tracks that record it move with it.");
    boardInputPick.onChange = [this]
    {
        const auto id = boardInputPick.getSelectedId();
        if (id <= 0)
            return;
        const TrackInput chosen { (id - 1) / 2, id % 2 == 0 };
        const auto before = engine.boardInput();
        if (chosen == before || ! inputRouteAvailable (inputNames, activeInputs, chosen.channel, chosen.stereo))
            return;
        // the pedalboard moves to another socket: the tracks that record it come along, each
        // with the MON it has
        engine.moveBoardInput (chosen);
        if (onTrackInputChosen) onTrackInputChosen (chosen.channel, chosen.stereo);
        if (onEdited) onEdited();
    };
    configureGain (boardTrim, 12.0);
    boardTrim.setTitle ("Input FX trim");
    boardTrim.setTooltip ("Input gain before the Input FX chain");
    boardTrim.onValueChange = [this]
    {
        engine.setBoardTrim (linearGain (boardTrim.getValue()));
        if (onEdited) onEdited();
    };

    inputFx.setClickingTogglesState (false);
    inputFx.setColour (juce::TextButton::textColourOffId, Palette::accent.brighter (0.45f));
    inputFx.setTooltip ("The looper's one effects chain: on the live input, before the looper. Loops are recorded through it.");
    inputFx.onClick = [this] { selectStrip (MixerStripKind::Input, 0); };

    resetPlayback.setTitle ("Reset playback FX");
    resetPlayback.setTooltip ("Restore the original loop playback for this track");
    resetPlayback.onClick = [this]
    {
        if (! editingPlayback()) return;
        project.setPlaybackFx (engine, selectedIndex, {});
        refreshFromProject();
        if (onEdited) onEdited();
    };
    addChildComponent (resetPlayback);
    presets.setTitle ("FX presets");
    presets.setTooltip ("Replace this stack with a factory or saved preset, or save this stack as a preset");
    presets.onClick = [this] { showPresetMenu(); };
    duplicateTrack.setTooltip ("Add a track with this track's instrument, input, routing and levels, and no clips");
    duplicateTrack.onClick = [this]
    {
        if (selectedKind == MixerStripKind::Track && onDuplicateTrack)
        {
            syncLiveFx();
            onDuplicateTrack (selectedIndex);
        }
    };


    const auto jumpTo = [this] (MixerStripKind kind)
    {
        if (const auto* first = findStrip (kind, 0))
        {
            selectStrip (kind, 0);
            stripViewport.setViewPosition (first->getX(), 0);
        }
    };
    goToBuses.setTitle ("Show group buses");
    goToTracks.onClick = [this, jumpTo] { jumpTo (showSong ? MixerStripKind::SongTrack : MixerStripKind::Track); };
    goToBuses.onClick = [jumpTo] { jumpTo (MixerStripKind::Bus); };
    goToOutputs.onClick = [jumpTo] { jumpTo (MixerStripKind::Output); };
    goToStream.setTooltip ("Stream out: send the mix to a call or streaming app");
    goToStream.onClick = [this] { showStream(); };
    audioInputs.setTooltip ("Open audio settings and choose which input channels are active");
    audioInputs.onClick = [this] { if (onAudioSettings) onAudioSettings(); };
    // an instrument track's own FX (an audio track has none: this is hidden for it)
    liveFx.setTooltip ("Play the instrument through its effects and plugins. What you hear is what is recorded.");
    liveFx.onClick = [this]
    {
        if (selectedKind == MixerStripKind::Track)
        {
            engine.trackParams (selectedIndex).liveFx.store (liveFx.getToggleState());
            if (onEdited) onEdited();
        }
    };

    master = std::make_unique<Strip> (*this, MixerStripKind::Master, 0);
    addAndMakeVisible (*master);
    streamStrip = std::make_unique<StreamStrip> (*this);
    stripBank.addAndMakeVisible (*streamStrip);
    clickStrip = std::make_unique<ClickStrip> (*this);
    stripBank.addChildComponent (*clickStrip);
    clickStrip->rebuildSelectors();
    streamStrip->rebuildSelectors();

    editor = std::make_unique<FxRow> (*this);
    fxList.addChildComponent (*editor);
    instrumentTab.setTitle ("Track instrument");
    pluginsTab.setTitle ("Effect plugins");
    effectsTab.onClick = [this] { showPage (Page::Effects); };
    pluginsTab.onClick = [this] { showPage (Page::Plugins); };
    instrumentTab.onClick = [this] { showPage (Page::Instrument); };
    chain.onSelect = [this] (int slot) { selectEffect (slot); };
    chain.onPower = [this] (int slot) { toggleEffect (slot); };
    addFx.setTitle ("Browse effects");
    addFx.onClick = [this]
    {
        browsing = ! browsing;
        refreshFx();
        fxViewport.setViewPosition (0, 0);
    };
    fxLibrary.onAdd = [this] (FxType type)
    {
        syncLiveFx();
        if (auto* stack = selectedStack(); stack != nullptr && (int) stack->size() < kMaxFxSlots
            && (selectedKind == MixerStripKind::Bus || selectedKind == MixerStripKind::Output))
        {
            selectedEffect = -1;
            stack->push_back (defaultFxSlot (type));
            browsing = false;
            commitFx();
            fxViewport.setViewPosition (0, fxList.getHeight());
        }
    };

    visibleSlots = engine.trackSlots(), visibleTracks = visibleSlots.count;
    refreshDeviceNames();
    setSize (1260, 744);
    refreshFx();
    timerCallback();
    deviceManager.addChangeListener (this);
    startTimerHz (24);
}

MixerPanel::~MixerPanel()
{
    stopTimer();
    deviceManager.removeChangeListener (this);
    stripViewport.setViewedComponent (nullptr);
    fxViewport.setViewedComponent (nullptr);
}

void MixerPanel::selectStrip (MixerStripKind kind, int index)
{
    if (kind == MixerStripKind::SongTrack || kind == MixerStripKind::Track)
    {
        const bool wantSong = kind == MixerStripKind::SongTrack;
        // (a track the engine added since the last tick has no strip here yet)
        const bool fresh = ! wantSong && ! visibleSlots.used (index) && engine.trackUsed (index);
        if (wantSong != showSong || fresh || (stackOnly && ! wantSong && index >= visibleTracks))
        {
            visibleSlots = engine.trackSlots(), visibleTracks = visibleSlots.count;
            showSong = wantSong;   // the strips of the other kind step aside
            visibleSongTracks = engine.getNumSongTracks();
            layoutStrips();
        }
    }
    // The shared input is also accessible directly from the header.
    const bool inputChain = kind == MixerStripKind::Input;
    const auto* strip = inputChain ? nullptr : findStrip (kind, index);
    if (! inputChain && (strip == nullptr || ! strip->isVisible()))
        return;
    selectedEffect = -1;
    chain.retainBypassed (-1);
    page = Page::Effects;
    browsing = false;
    streamSelected = false;
    selectedKind = kind;
    selectedIndex = inputChain ? 0 : index;
    lastSelectedLoopTrack = engine.transport().selectedTrack.load();
    if (stackOnly)
    {
        shownSongMode = showSong;
        if (messageTicks > 0) setRouteMessage ({});
    }
    readPlaybackFx();
    fxViewport.setViewPosition (0, 0);
    refreshFx();
    timerCallback();
    if (! stackOnly && strip != nullptr && kind != MixerStripKind::Master)
    {
        const auto view = stripViewport.getViewArea();
        if (strip->getX() < view.getX())
            stripViewport.setViewPosition (strip->getX(), view.getY());
        else if (strip->getRight() > view.getRight())
            stripViewport.setViewPosition (strip->getRight() - view.getWidth(), view.getY());
    }
}

void MixerPanel::setPreviewChannels (const juce::String& deviceName, const juce::StringArray& inputs,
                                     const juce::StringArray& outputChannels, const juce::BigInteger& enabledInputs)
{
    useSuppliedChannelNames = true;
    inputNames = inputs;
    inputDeviceName = deviceName;
    outputNames = outputChannels;
    activeInputs = enabledInputs;
    activeOutputs.clear();
    activeOutputs.setRange (0, outputNames.size(), true);
    syncStrips();
    timerCallback();
}

void MixerPanel::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    const auto area = fxBounds.toFloat().reduced (0.5f);
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (area, 8.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (area, 8.0f, 1.0f);
}

void MixerPanel::setStackOnly (bool enabled)
{
    if (stackOnly == enabled)
        return;
    stackOnly = enabled;
    for (auto* component : std::initializer_list<juce::Component*> {
             &title, &goToTracks, &goToBuses, &goToOutputs, &goToStream, &inputFx,
             &audioInputs, &inputDevice, &inputCount, &stripViewport, master.get() })
        component->setVisible (! stackOnly);
    resized();
}

void MixerPanel::resized()
{
    auto area = getLocalBounds().reduced (10, 10);
    if (stackOnly)
    {
        routeMessage.setVisible (messageTicks > 0);
        if (routeMessage.isVisible())
            routeMessage.setBounds (area.removeFromBottom (26));
        fxBounds = area;
        layoutFx();
        return;
    }
    auto header = area.removeFromTop (36);
    area.removeFromTop (9);
    title.setBounds (header.removeFromLeft (78));
    const auto nav = [&header] (juce::TextButton& button, int width)
    {
        button.setBounds (header.removeFromLeft (width).reduced (1, 2));
    };
    nav (goToTracks, 70);
    nav (goToBuses, 99);
    nav (goToOutputs, 80);
    nav (goToStream, 73);
    header.removeFromLeft (8);
    nav (inputFx, 90);
    audioInputs.setBounds (header.removeFromRight (110).reduced (0, 2));
    header = header.reduced (12, 0);
    const bool message = messageTicks > 0;
    routeMessage.setVisible (message);
    routeMessage.setBounds (header);
    inputCount.setVisible (! message && header.getWidth() >= 132);
    inputDevice.setVisible (! message && header.getWidth() >= 320);
    inputCount.setBounds (header.removeFromRight (110));
    inputDevice.setBounds (header);
    audioInputs.setTooltip (inputDevice.getText() + "   " + inputCount.getText());

    fxBounds = area.removeFromRight (juce::jlimit (350, 480, getWidth() / 3));
    area.removeFromRight (10);
    master->setBounds (area.removeFromRight (getWidth() < 950 ? 102 : 118).withTrimmedBottom (10));
    area.removeFromRight (stripGap);
    stripViewport.setBounds (area);
    layoutStrips();
    layoutFx();
}

void MixerPanel::changeListenerCallback (juce::ChangeBroadcaster*)
{
    if (! useSuppliedChannelNames)
        refreshDeviceNames();
}

void MixerPanel::timerCallback()
{
    // Song mode shows the SONG track strips instead of the LOOPER track strips
    const bool songMode = stackOnly ? showSong : engine.appMode() == AppMode::Song;
    const auto songCount = engine.getNumSongTracks();
    if (songMode != shownSongMode || (showSong && songCount != visibleSongTracks))
    {
        const bool modeChanged = songMode != shownSongMode;
        shownSongMode = songMode;
        if (modeChanged)
            showSong = songMode;
        visibleSongTracks = songCount;
        layoutStrips();
        if (modeChanged || (selectedKind == MixerStripKind::SongTrack && selectedIndex >= songCount))
        {
            // the selection follows: the first strip of the kind on show
            selectedKind = showSong ? MixerStripKind::SongTrack : MixerStripKind::Track;
            selectedIndex = juce::jlimit (0, std::max (0, (showSong ? songCount : visibleTracks) - 1),
                                          showSong ? engine.selectedSongTrack() : engine.transport().selectedTrack.load());
            if (showSong && songCount == 0)
                selectedKind = MixerStripKind::Master, selectedIndex = 0;
            refreshFx();
        }
    }
    const auto count = juce::jlimit (0, kMaxTracks, engine.transport().numTracks.load());
    if (editingPlayback() && count > 0)
    {
        const auto current = juce::jlimit (0, count - 1, engine.transport().selectedTrack.load());
        if ((current != lastSelectedLoopTrack && current != selectedIndex) || selectedIndex >= count)
        {
            selectStrip (MixerStripKind::Track, current);
            return;
        }
        lastSelectedLoopTrack = current;
    }
    if (! (visibleSlots == engine.trackSlots()))
    {
        visibleSlots = engine.trackSlots();
        visibleTracks = visibleSlots.count;
        layoutStrips();
        if (selectedKind == MixerStripKind::Track && ! visibleSlots.used (selectedIndex))
        {
            selectedKind = MixerStripKind::Master;
            selectedIndex = 0;
            refreshFx();
        }
    }
    for (int bus = 0; bus < kMixerBusCount; ++bus)
        if (knownBusNames[bus] != stripName (MixerStripKind::Bus, bus))
        {
            refreshSelectors();
            break;
        }

    const auto refresh = [this] (const auto& strips, MixerStripKind kind, int stripCount)
    {
        for (int index = 0; index < stripCount; ++index)
            strips[(size_t) index]->refresh (selectedKind == kind && selectedIndex == index);
    };
    refresh (tracks, MixerStripKind::Track, showSong ? 0 : visibleTracks);
    if (showSong)
        refresh (songTracks, MixerStripKind::SongTrack, visibleSongTracks);
    refresh (buses, MixerStripKind::Bus, kMixerBusCount);
    refresh (outputs, MixerStripKind::Output, outputCount());
    master->refresh (! streamSelected && selectedKind == MixerStripKind::Master);
    goToStream.setToggleState (streamSelected, quiet);
    streamStrip->refresh();
    if (engine.clickTrack().exists.load() != clickStrip->isVisible())
    {
        clickStrip->setVisible (engine.clickTrack().exists.load());
        layoutStrips();
    }
    if (clickStrip->isVisible())
        clickStrip->refresh();
    if (selectedKind == MixerStripKind::Track
        && (instrumentTrackSelected() != shownInstrumentTrack || vocalTrackSelected() != shownVocals || (! stackOnly && engine.recordsBoardInput (selectedIndex) != sharedInput)))
    {
        refreshFromProject();
    }
    syncLiveFx (true);
    if (messageTicks > 0 && --messageTicks == 0)
        setRouteMessage ({});
    goToTracks.setEnabled (showSong ? visibleSongTracks > 0 : visibleTracks > 0);
    goToTracks.setToggleState (selectedKind == MixerStripKind::Track || selectedKind == MixerStripKind::SongTrack, quiet);
    goToBuses.setToggleState (selectedKind == MixerStripKind::Bus, quiet);
    goToOutputs.setToggleState (selectedKind == MixerStripKind::Output, quiet);
    inputFx.setToggleState (selectedKind == MixerStripKind::Input, quiet);
    if (selectedKind == MixerStripKind::Input)
    {
        const auto in = engine.boardInput();
        if (in.channel < inputNames.size() && (! in.stereo || in.channel + 1 < inputNames.size()))
            boardInputPick.setSelectedId (in.channel * 2 + (in.stereo ? 2 : 1), quiet);
        else
            boardInputPick.setText (inputRouteLabel (inputNames, activeInputs, in.channel, in.stereo), quiet);
        updateSlider (boardTrim, decibels (engine.getBoardTrim()));
    }
    if (selectedKind == MixerStripKind::Track)
        liveFx.setToggleState (engine.trackParams (selectedIndex).liveFx.load(), quiet);
    const auto target = streamSelected ? juce::String ("Stream routing")
                      : selectedKind == MixerStripKind::Input ? juce::String ("Shared input") : stripName (selectedKind, selectedIndex);
    if (fxTarget.getText() != target)
    {
        fxTarget.setText (target, quiet);
        fxTarget.setTooltip (target);
    }
}

void MixerPanel::refreshDeviceNames()
{
    inputNames.clear();
    inputDeviceName.clear();
    outputNames.clear();
    activeInputs.clear();
    activeOutputs.clear();
    if (auto* device = deviceManager.getCurrentAudioDevice())
    {
        inputNames = device->getInputChannelNames();
        if (! inputNames.isEmpty())
        {
            inputDeviceName = deviceManager.getAudioDeviceSetup().inputDeviceName;
            if (inputDeviceName.isEmpty())
                inputDeviceName = device->getName();
        }
        outputNames = device->getOutputChannelNames();
        activeInputs = device->getActiveInputChannels();
        activeOutputs = device->getActiveOutputChannels();
    }
    syncStrips();
}

void MixerPanel::syncStrips()
{
    for (auto* names : { &inputNames, &outputNames })
        if (names->size() > kMaxDeviceChannels)
            names->removeRange (kMaxDeviceChannels, names->size() - kMaxDeviceChannels);
    const auto deviceText = inputDeviceName.isEmpty() ? juce::String ("No audio input device")
                                                      : inputDeviceName;
    inputDevice.setText (deviceText, quiet);
    inputDevice.setTooltip (deviceText);
    const auto available = inputNames.size();
    int enabled = 0;
    for (int channel = 0; channel < available; ++channel)
        if (activeInputs[channel])
            ++enabled;
    inputCount.setText (enabled != available ? juce::String (enabled) + " of " + juce::String (available) + " active"
                                             : juce::String(), quiet);
    const auto ensure = [this] (auto& strips, MixerStripKind kind, int count)
    {
        while ((int) strips.size() < count)
        {
            strips.push_back (std::make_unique<Strip> (*this, kind, (int) strips.size()));
            stripBank.addChildComponent (*strips.back());
        }
    };
    ensure (tracks, MixerStripKind::Track, kMaxTracks);
    ensure (songTracks, MixerStripKind::SongTrack, kMaxSongTracks);
    ensure (buses, MixerStripKind::Bus, kMixerBusCount);
    ensure (outputs, MixerStripKind::Output, outputCount());
    refreshSelectors();
    layoutStrips();
    if (selectedKind == MixerStripKind::Output && selectedIndex >= outputCount())
        selectStrip (MixerStripKind::Master, 0);
}

void MixerPanel::showStream()
{
    streamSelected = true;
    selectedKind = MixerStripKind::Master;
    selectedIndex = 0;
    refreshFx();
    timerCallback();
    fxViewport.setViewPosition (0, 0);
    stripViewport.setViewPosition (stripBank.getWidth(), 0);
}

void MixerPanel::refreshSelectors()
{
    knownBusNames.clear();
    for (int bus = 0; bus < kMixerBusCount; ++bus)
        knownBusNames.add (stripName (MixerStripKind::Bus, bus));
    for (auto* strips : { &tracks, &songTracks, &buses })
        for (auto& strip : *strips)
            strip->rebuildSelectors();
    if (streamStrip != nullptr)
        streamStrip->rebuildSelectors();
    if (clickStrip != nullptr)
        clickStrip->rebuildSelectors();
    populateInputSelector (boardInputPick, inputNames, activeInputs);
}

void MixerPanel::layoutStrips()
{
    const auto height = std::max (minStripHeight, stripViewport.getHeight() - stripViewport.getScrollBarThickness());
    const auto scrollbar = stripViewport.getScrollBarThickness();
    const auto width = stripViewport.getWidth() - (height > stripViewport.getHeight() - scrollbar ? scrollbar : 0);
    const int columns = std::max (1, (width + stripGap) / (154 + stripGap));
    const int stripWidth = juce::jlimit (150, 195, (width + stripGap) / columns - stripGap);
    int x = 0;
    const auto layout = [&] (auto& strips, int count)
    {
        if (x != 0 && count > 0)
            x += 4;
        for (size_t i = 0; i < strips.size(); ++i)
        {
            auto& strip = *strips[i];
            const auto visible = (int) i < count && (&strips != &tracks || visibleSlots.used ((int) i));
            strip.setVisible (visible);
            if (visible)
            {
                strip.setBounds (x, 0, stripWidth, height);
                x += stripWidth + stripGap;
            }
        }
    };
    layout (tracks, showSong ? 0 : visibleTracks);
    layout (songTracks, showSong ? visibleSongTracks : 0);
    if (clickStrip != nullptr && clickStrip->isVisible())
    {
        clickStrip->setBounds (x, 0, stripWidth, height);
        x += stripWidth + stripGap;
    }
    layout (buses, kMixerBusCount);
    layout (outputs, outputCount());
    if (streamStrip != nullptr && ! streamSelected)
    {
        x += 4;
        streamStrip->setBounds (x, 0, stripWidth, height);
        x += stripWidth + stripGap;
    }
    stripBank.setSize (std::max (0, x - stripGap), height);
}

MixerStripKind MixerPanel::fxKind() const
{
    return sharedInput ? MixerStripKind::Input : selectedKind;
}

int MixerPanel::fxIndex() const
{
    return sharedInput ? 0 : selectedIndex;
}

void MixerPanel::showPage (Page next)
{
    page = next;
    selectedEffect = -1;
    chain.retainBypassed (-1);
    browsing = false;
    refreshFx();
    fxViewport.setViewPosition (0, 0);
}

void MixerPanel::selectEffect (int slot)
{
    syncLiveFx();
    const auto* stack = selectedStack();
    if (stack == nullptr || slot < 0 || slot >= (int) stack->size())
        return;
    selectedEffect = ! browsing && selectedEffect == slot ? -1 : slot;
    browsing = false;
    refreshFx();
    if (editor->isVisible()) revealEditor();
}

void MixerPanel::revealEditor()
{
    const auto view = fxViewport.getViewArea();
    fxViewport.setViewPosition (0, scrollToShow (view.getY(), view.getHeight(), editor->getY() - 34, editor->getBottom()));
}

void MixerPanel::toggleEffect (int slot)
{
    syncLiveFx();
    auto* stack = selectedStack();
    if (stack == nullptr || slot < 0 || slot >= (int) stack->size())
        return;
    auto& bypassed = (*stack)[(size_t) slot].bypassed;
    bypassed = ! bypassed;
    if (bypassed)
        chain.retainBypassed (slot);
    if (browsing)
    {
        selectedEffect = -1;
        browsing = false;
        refreshFx();
    }
    else
        syncChain (*stack);
    notifyFxChange();
}

void MixerPanel::syncChain (const FxStackConfig& stack)
{
    const bool changed = chain.isVisible() && chain.syncPower (stack);
    const auto active = enabledCount (stack);
    chainHeading.setText (browsing ? juce::String ("Choose an effect")
                                   : "FX stack   /   " + juce::String (active) + " active", quiet);
    if (changed)
    {
        if (active > 0) fxEmpty.setVisible (false);
        layoutFx();
    }
    if (selectedEffect >= 0 && selectedEffect < (int) stack.size())
        editor->showBypass (stack[(size_t) selectedEffect].bypassed);
}

void MixerPanel::refreshFx()
{
    streamSelected = streamSelected && selectedKind == MixerStripKind::Master;
    auto& streamParent = streamSelected ? fxList : stripBank;
    if (streamStrip->getParentComponent() != &streamParent)
    {
        streamParent.addAndMakeVisible (*streamStrip);
        layoutStrips();
    }
    const bool track = selectedKind == MixerStripKind::Track;
    const bool input = selectedKind == MixerStripKind::Input;
    const bool song = selectedKind == MixerStripKind::SongTrack;
    shownInstrumentTrack = instrumentTrackSelected();
    shownVocals = vocalTrackSelected();
    // A looper audio strip can expose the shared input chain. It never owns a copy.
    sharedInput = ! stackOnly && track && engine.recordsBoardInput (selectedIndex);
    const bool fixed = track || song || input;
    const auto* stack = selectedStack();
    const int count = stack == nullptr ? 0 : std::min (kMaxFxSlots, (int) stack->size());
    const bool plugins = ! stackOnly && stack != nullptr && pluginView != nullptr && ! song && ! shownVocals;
    if (stack == nullptr)
        page = track ? Page::Instrument : Page::Effects;
    else if ((page == Page::Plugins && ! plugins) || (page == Page::Instrument && ! track))
        page = Page::Effects;

    const bool effects = page == Page::Effects && stack != nullptr;
    const bool instrument = page == Page::Instrument;
    const bool showTabs = ! stackOnly && stack != nullptr && (track || plugins);
    effectsTab.setButtonText (sharedInput || input ? "Input FX" : shownVocals ? "Vocal FX" : "Effects");
    effectsTab.setVisible (showTabs);
    pluginsTab.setVisible (plugins);
    instrumentTab.setVisible (track && showTabs);
    effectsTab.setToggleState (effects, quiet);
    pluginsTab.setToggleState (page == Page::Plugins, quiet);
    instrumentTab.setToggleState (instrument, quiet);
    presets.setVisible (effects);
    browsing = effects && browsing && (fixed || count < kMaxFxSlots);
    fxLibrary.setVisible (browsing && ! fixed);
    // A new audio track opens directly on the choices. There is no empty stack to go back to.
    addFx.setVisible (effects && ! (editingPlayback() && browsing && fxStackIsDry (playbackDraft) && selectedEffect < 0));
    addFx.setEnabled (fixed || count < kMaxFxSlots);
    addFx.setButtonText (browsing ? "Back" : ! fixed && count == kMaxFxSlots ? "Stack full" : "+ FX");
    chainHeading.setVisible (effects);
    chain.setVisible (effects && count > 0 && ! fxLibrary.isVisible());
    editor->setVisible (false);
    if (stack != nullptr)
    {
        if (selectedEffect >= count)
            selectedEffect = -1;
        if (chain.isVisible())
        {
            chain.update (*stack, selectedEffect, fixed, browsing);
            editor->setVisible (! browsing && selectedEffect >= 0);
            if (editor->isVisible())
                editor->refresh (*stack, selectedEffect, fixed);
        }
        syncChain (*stack);
    }
    liveFx.setVisible (instrument && shownInstrumentTrack);
    duplicateTrack.setVisible (instrument);
    for (auto* component : std::initializer_list<juce::Component*> { &boardInputLabel, &boardInputPick, &boardTrimLabel, &boardTrim })
        component->setVisible (input && effects);

    resetPlayback.setVisible (editingPlayback());
    resetPlayback.setEnabled (editingPlayback() && ! project.playbackFx[(size_t) selectedIndex].empty());
    scope.setVisible (editingPlayback() || (sharedInput && ! instrument));
    scope.setText (editingPlayback() ? "Loop playback only" : "Shared input FX apply to new takes on this input.", quiet);
    const bool emptyStack = effects && ! browsing && (count == 0 || (fixed && ! chain.hasRows()));
    fxEmpty.setVisible (emptyStack || (stack == nullptr && ! streamSelected));
    fxEmpty.setText (emptyStack ? "No effects active. Choose + FX to add one." : track ? "This input records dry. VOX on the track adds vocal effects, Input FX is the shared recording input."
                           : "Select a track, group bus or hardware output to edit its sound.", quiet);
    if (pluginView != nullptr)
    {
        pluginView->setVisible (page == Page::Plugins);
        if (pluginView->isVisible())
            pluginView->showStrip (fxKind(), fxIndex());
    }
    instrumentSlot->setVisible (instrument);
    if (instrument)
        instrumentSlot->setTrack (selectedIndex);
    layoutFx();
}

void MixerPanel::layoutFx()
{
    auto area = fxBounds.reduced (13, 10);
    auto top = area.removeFromTop (30);
    if (presets.isVisible())
    {
        presets.setBounds (top.removeFromRight (94));
        top.removeFromRight (6);
    }
    fxTarget.setBounds (top);
    area.removeFromTop (6);
    if (effectsTab.isVisible())
    {
        auto tabs = area.removeFromTop (31);
        const int tabWidth = tabs.getWidth() / (1 + (int) instrumentTab.isVisible() + (int) pluginsTab.isVisible());
        effectsTab.setBounds (tabs.removeFromLeft (tabWidth).reduced (1, 0));
        if (pluginsTab.isVisible())
            pluginsTab.setBounds (tabs.removeFromLeft (tabWidth).reduced (1, 0));
        if (instrumentTab.isVisible())
            instrumentTab.setBounds (tabs.reduced (1, 0));
        area.removeFromTop (6);
    }
    if (scope.isVisible())
    {
        auto line = area.removeFromTop (editingPlayback() ? 32 : 20);
        if (resetPlayback.isVisible())
            resetPlayback.setBounds (line.removeFromRight (94).reduced (0, 2));
        scope.setBounds (line);
    }
    fxViewport.setBounds (area);
    const int width = std::max (0, fxViewport.getWidth() - fxViewport.getScrollBarThickness() - 3);
    int y = 0;
    const auto next = [&] (int height)
    {
        auto row = juce::Rectangle<int> (0, y, width, height);
        y += height;
        return row;
    };
    if (streamSelected)
        streamStrip->setBounds (next (std::max (340, area.getHeight())));
    if (instrumentSlot->isVisible())
    {
        instrumentSlot->setBounds (next (instrumentSlot->preferredHeight()));
        y += fxRowGap;
    }
    if (boardInputPick.isVisible())
    {
        auto row = next (30);
        boardInputLabel.setBounds (row.removeFromLeft (42));
        boardTrim.setBounds (row.removeFromRight (128));
        boardTrimLabel.setBounds (row.removeFromRight (36));
        boardInputPick.setBounds (row.reduced (0, 2).withTrimmedRight (10));
        y += 4;
    }
    if (liveFx.isVisible())
        liveFx.setBounds (next (28).removeFromLeft (100));

    if (duplicateTrack.isVisible())
        duplicateTrack.setBounds (next (32));
    if (pluginView != nullptr && pluginView->isVisible())
        pluginView->setBounds (next (pluginView->preferredHeight()));
    if (chainHeading.isVisible())
    {
        auto row = next (addFx.isVisible() ? 34 : 27);
        if (addFx.isVisible())
            addFx.setBounds (row.removeFromRight (92).reduced (0, 2));
        chainHeading.setBounds (row);
        y += 3;
    }
    if (fxEmpty.isVisible())
        fxEmpty.setBounds (next (48));
    if (fxLibrary.isVisible())
        fxLibrary.setBounds (next (mixer::Library::height));
    if (chain.isVisible())
    {
        const int detail = editor->isVisible() ? editor->rowHeight() : 0;
        chain.setBounds (next (chain.preferredHeight (detail > 0 ? detail + 6 : 0)));
        if (detail > 0)
            editor->setBounds (0, chain.getY() + chain.editorOffset(), width, detail);
    }
    fxList.setSize (width, y);
}

void MixerPanel::readPlaybackFx()
{
    if (! editingPlayback())
        return;
    // Opening the editor, inspecting a bypassed effect and browsing must not create an override.
    playbackDraft = project.playbackFx[(size_t) selectedIndex];
    if (playbackDraft.empty())
        playbackDraft = trackChain();
    browsing = fxStackIsDry (playbackDraft);
}

void MixerPanel::syncLiveFx (bool refreshControls)
{
    if (editingPlayback()) return;
    auto* stack = selectedStack();
    if (stack == nullptr || stack->empty())
        return;

    const InputProcessor* processor = nullptr;
    switch (fxKind())
    {
        case MixerStripKind::Input: processor = engine.getInputChain(); break;
        case MixerStripKind::Track:
            processor = vocalTrackSelected() ? engine.getVocalChain (selectedIndex) : engine.getTrackChain (selectedIndex);
            break;
        case MixerStripKind::SongTrack: processor = engine.getSongTrackChain (selectedIndex); break;
        case MixerStripKind::Bus: processor = engine.getBusChain (selectedIndex); break;
        case MixerStripKind::Output: processor = engine.getOutputChain (selectedIndex); break;
        case MixerStripKind::Master: break;
    }
    if (dynamic_cast<const MixerFxStack*> (processor) == nullptr)
        return;

    // The board, the pedal and TAP move bypass and values on the live chain: take them all, so
    // an edit here (which writes the whole stack back) never reverts what the board set.
    *stack = ProjectIO::withLiveSettings (*stack, processor);
    if (refreshControls && chain.isVisible())
    {
        if (! browsing && fxEmpty.isVisible() && enabledCount (*stack) > 0)
        {
            refreshFx();
            return;
        }
        syncChain (*stack);
        if (selectedEffect >= 0 && selectedEffect < (int) stack->size())
            editor->showLive ((*stack)[(size_t) selectedEffect]);
    }
}

void MixerPanel::notifyFxChange()
{
    if (editingPlayback())
    {
        project.setPlaybackFx (engine, selectedIndex, playbackDraft);
        resetPlayback.setEnabled (true);
    }
    else if (onStackChanged)
        onStackChanged (fxKind(), fxIndex());
    if (onEdited)
        onEdited();
}

void MixerPanel::commitFx()
{
    notifyFxChange();
    refreshFx();
}

void MixerPanel::refreshFromProject()
{
    chain.retainBypassed (-1);
    selectedEffect = -1;
    browsing = false;
    readPlaybackFx();
    refreshFx();
}

void MixerPanel::showVocalMenu()
{
    // the vocal chain's own styles: a guitar preset has no place on it
    juce::PopupMenu menu;
    const juce::Component::SafePointer<MixerPanel> safe (this);
    syncLiveFx();
    const auto* now = selectedStack();
    const bool looper = selectedKind == MixerStripKind::Track;   // (a Multitrack lane does not keep its style's name)
    const auto use = [safe, kind = selectedKind, index = selectedIndex] (const VocalStyle& style)
    {
        if (safe == nullptr || safe->selectedKind != kind || safe->selectedIndex != index)
            return;
        auto* stack = safe->selectedStack();
        if (stack == nullptr || ! isVocalChain (*stack))
            return;
        *stack = style.stack;
        if (kind == MixerStripKind::Track)
        {
            safe->project.vocalStyle[(size_t) index] = style.name;
            safe->engine.clearVocoderKeys (index);
        }
        safe->chain.retainBypassed (-1);
        safe->selectedEffect = -1;
        safe->browsing = false;
        safe->setRouteMessage (juce::String ("Vocal FX: ") + style.name);
        safe->commitFx();
    };
    for (const auto& style : VocalStyles::all())
        menu.addItem (style.name, true, *now == style.stack, [use, &style] { use (style); });
    if (looper)
    {
        const auto& original = VocalStyles::original (project.vocalStyle[(size_t) selectedIndex].toRawUTF8(), *now);
        menu.addSeparator();
        menu.addItem (juce::String ("Reset to the original ") + original.name, true, false, [use, &original] { use (original); });
    }
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&presets).withMinimumWidth (220));
}

void MixerPanel::showPresetMenu()
{
    if (selectedStack() == nullptr)
        return;
    if (isVocalChain (*selectedStack()))
        return showVocalMenu();

    const auto all = FxPresets::all (FxPresets::defaultUserFolder());
    juce::PopupMenu menu, remove;
    menu.addItem (9001, juce::String::fromUTF8 ("Save current chain as a preset…"));
    menu.addSectionHeader ("Factory presets");
    for (size_t i = 0; i < all.size(); ++i)
    {
        const auto& preset = all[i];
        if (! preset.factory)
        {
            if (remove.getNumItems() == 0)
                menu.addSectionHeader ("My presets");
            remove.addItem (10000 + (int) i, preset.name);
        }
        const auto bank = (int) i / FxPresets::kBankSize + 1;
        const auto slot = juce::String::charToString ((juce::juce_wchar) ('A' + (int) i % FxPresets::kBankSize));
        juce::PopupMenu::Item item (juce::String (bank) + slot + "    " + preset.name);
        item.itemID = (int) i + 1;
        item.shortcutKeyDescription = juce::String (enabledCount (preset.stack)) + " active";
        menu.addItem (std::move (item));
    }
    menu.addSeparator();
    menu.addItem (9002, "Open presets folder");
    if (remove.getNumItems() > 0)
        menu.addSubMenu ("Delete a saved preset", remove);

    const juce::Component::SafePointer<MixerPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&presets).withMinimumWidth (310),
                        [safe, all, kind = fxKind(), strip = fxIndex(), playback = editingPlayback()] (int result)
    {
        if (safe == nullptr || result == 0 || safe->fxKind() != kind || safe->fxIndex() != strip || safe->editingPlayback() != playback)
            return;
        if (result == 9001)
            return safe->saveUserPreset();
        if (result == 9002)
        {
            const auto folder = FxPresets::defaultUserFolder();
            folder.createDirectory();
            folder.startAsProcess();
            return;
        }
        if (result >= 10000)
        {
            juce::String error;
            const auto index = (size_t) (result - 10000);
            if (index < all.size() && ! FxPresets::removeUser (all[index], error))
                safe->setRouteMessage (error);
            return;
        }
        const auto index = (size_t) (result - 1);
        auto* stack = safe->selectedStack();
        if (stack == nullptr || index >= all.size())
            return;
        safe->chain.retainBypassed (-1);
        safe->selectedEffect = -1;
        safe->browsing = false;
        if (kind == MixerStripKind::Input && safe->onRecallInputPreset)
        {
            safe->onRecallInputPreset (all[index]);   // sound, plugins and switch table, as a switch
            if (safe != nullptr)
            {
                safe->setRouteMessage ("Preset: " + all[index].name);
                safe->refreshFx();
            }
            return;
        }
        const auto& chosen = all[index].stack;
        if (playback)
            *stack = toTrackChain (chosen).chain;
        else
            stack->assign (chosen.begin(), chosen.begin() + std::min<size_t> (chosen.size(), (size_t) kMaxFxSlots));
        safe->setRouteMessage ("Preset: " + all[index].name);
        safe->commitFx();
        // a user preset saved with plugins brings them back on the input chain (presets are its sounds)
        if (kind == MixerStripKind::Input && all[index].plugins.isArray() && FxPresets::pluginHooks().apply)
        {
            FxPresets::pluginHooks().apply (all[index].plugins);
            safe->refreshFx();
        }
    });
}

void MixerPanel::saveUserPreset()
{
    syncLiveFx();
    const auto* stack = selectedStack();
    if (stack == nullptr)
        return;

    auto* window = new juce::AlertWindow ("Save FX preset",
                                          "The preset is saved in " + FxPresets::defaultUserFolder().getFullPathName()
                                              + " and follows the factory presets in the FBV banks.",
                                          juce::MessageBoxIconType::NoIcon);
    window->addTextEditor ("name", stripName (fxKind(), fxIndex()) + " tone");
    window->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    const juce::Component::SafePointer<MixerPanel> safe (this);
    const auto copy = *stack;
    // a preset of the input chain also stores its plugin slots (identity + state)
    const auto plugins = fxKind() == MixerStripKind::Input && FxPresets::pluginHooks().capture
                             ? FxPresets::pluginHooks().capture() : juce::var();
    window->enterModalState (true, juce::ModalCallbackFunction::create ([safe, window, copy, plugins] (int result)
    {
        if (result != 1 || safe == nullptr)
            return;
        juce::String error;
        const auto name = window->getTextEditorContents ("name").trim();
        if (FxPresets::saveUser (FxPresets::defaultUserFolder(), name, copy, error, nullptr, plugins))
            safe->setRouteMessage ("Saved preset " + name);
        else
            safe->setRouteMessage (error);
    }), true);
}

void MixerPanel::setRouteMessage (const juce::String& text)
{
    routeMessage.setText (text, quiet);
    routeMessage.setTooltip (text);
    messageTicks = text.isEmpty() ? 0 : 144;
    resized();
}

int MixerPanel::outputCount() const
{
    return juce::jlimit (1, kMixerOutputCount, (outputNames.size() + 1) / 2);
}


juce::String MixerPanel::outputName (int pair) const
{
    const auto first = 2 * pair;
    auto label = "Out " + juce::String (first + 1);
    if (first + 1 < outputNames.size() || first >= outputNames.size())
        label += "/" + juce::String (first + 2);
    if (! activeOutputs[first] && ! activeOutputs[first + 1])
        label += " (off)";
    return label;
}

juce::String MixerPanel::outputDescription (int pair) const
{
    const auto first = 2 * pair;
    auto label = outputName (pair);
    if (first < outputNames.size())
        label += "  " + outputNames[first];
    if (first + 1 < outputNames.size())
        label += " / " + outputNames[first + 1];
    return label;
}

juce::String MixerPanel::stripName (MixerStripKind kind, int index) const
{
    switch (kind)
    {
        case MixerStripKind::Track:  return project.trackNames[(size_t) index].isEmpty()
                                          ? "Track " + juce::String (index + 1) : project.trackNames[(size_t) index];
        case MixerStripKind::SongTrack: return SongNames::songTrack (project, index);
        case MixerStripKind::Bus:    return project.busNames[(size_t) index].isEmpty()
                                          ? "Bus " + juce::String (index + 1) : project.busNames[(size_t) index];
        case MixerStripKind::Output: return outputName (index);
        case MixerStripKind::Master: return "Master";
        case MixerStripKind::Input:  return "Input FX";
    }
    return {};
}

bool MixerPanel::instrumentTrackSelected() const
{
    return selectedKind == MixerStripKind::Track && engine.getTrackInstrument (selectedIndex) != nullptr;
}

FxStackConfig* MixerPanel::selectedStack()
{
    if (editingPlayback()) return &playbackDraft;
    switch (fxKind())
    {
        case MixerStripKind::Input:
            return &project.inputFx;
        case MixerStripKind::Track:
            // an instrument track has a chain of its own, and an audio track with VOX on its vocal chain
            return instrumentTrackSelected() ? &project.trackFx[(size_t) selectedIndex]
                 : vocalTrackSelected() ? &project.vocalFx[(size_t) selectedIndex] : nullptr;
        case MixerStripKind::SongTrack:
            return (size_t) selectedIndex < project.songTracks.size() ? &project.songTracks[(size_t) selectedIndex].fx : nullptr;
        case MixerStripKind::Bus:    return &project.busFx[(size_t) selectedIndex];
        case MixerStripKind::Output: return &project.outputFx[(size_t) selectedIndex];
        case MixerStripKind::Master: return nullptr;
    }
    return nullptr;
}

MixerPanel::Strip* MixerPanel::findStrip (MixerStripKind kind, int index) const
{
    if (index < 0)
        return nullptr;
    switch (kind)
    {
        case MixerStripKind::Track:  return index < visibleTracks && ! showSong ? tracks[(size_t) index].get() : nullptr;
        case MixerStripKind::SongTrack: return index < visibleSongTracks && showSong ? songTracks[(size_t) index].get() : nullptr;
        case MixerStripKind::Bus:    return index < kMixerBusCount ? buses[(size_t) index].get() : nullptr;
        case MixerStripKind::Output: return index < outputCount() ? outputs[(size_t) index].get() : nullptr;
        case MixerStripKind::Master: return master.get();
        case MixerStripKind::Input:  break;
    }
    return nullptr;
}
} // namespace lm
