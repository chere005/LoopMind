#include "MixerPanel.h"
#include "InputSelector.h"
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
constexpr int stripWidth = 154;
constexpr int stripGap = 8;
constexpr int minStripHeight = 432;
constexpr int comboLabelHeight = 15;
constexpr int comboHeight = 25;
constexpr int comboGap = 3;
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

void updateSlider (juce::Slider& slider, double value)
{
    if (! slider.isMouseButtonDown (true) && std::abs (slider.getValue() - value) >= 0.05)
        slider.setValue (value, quiet);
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
        g.setColour (db >= 0.0f ? Palette::recording : db >= -10.0f ? Palette::overdubbing : Palette::playing);
        if (level > 0.0f)
            g.fillRoundedRectangle (vertical ? area.removeFromBottom (level) : area.removeFromLeft (level), 2.0f);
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
        configureLabel (category);
        configureLabel (name, Type::label, true);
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
            fx.onClick = [this] { owner.selectStrip (kind, index); };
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
            case MixerStripKind::Output: category.setText ("HARDWARE OUTPUT", quiet); break;
            case MixerStripKind::Master: category.setText ("MAIN", quiet); break;
            case MixerStripKind::Input:  break;   // the input chain has no strip
        }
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
        g.setColour (selected ? Palette::panelLight : Palette::panel);
        g.fillRoundedRectangle (area, 8.0f);
        g.setColour (selected ? Palette::accent : Palette::line);
        g.drawRoundedRectangle (area, 8.0f, 1.0f);
        g.setColour (kind == MixerStripKind::Track ? Palette::track (index)
                    : kind == MixerStripKind::SongTrack ? songTrackColour (owner.project, index)
                    : kind == MixerStripKind::Bus ? Palette::overdubbing
                    : kind == MixerStripKind::Master ? Palette::playing : Palette::textQuiet);
        g.fillRoundedRectangle (area.reduced (8.0f, 0.0f).withHeight (3.0f), 1.5f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 10);
        category.setBounds (area.removeFromTop (17));
        name.setBounds (area.removeFromTop (27));
        if (fx.isVisible())
        {
            fx.setBounds (area.removeFromTop (28));
            area.removeFromTop (4);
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

        auto railHeight = getHeight() - (kind == MixerStripKind::Master ? 94 : 309);
        if (trackLike())
            railHeight = area.getHeight() - trackControlHeight - 4;
        railHeight = std::max (40, railHeight);
        auto levelArea = area.removeFromBottom (railHeight);
        volumeLabel.setBounds (levelArea.removeFromTop (16));
        fader.setBounds (levelArea.removeFromLeft (80));
        outputMeter.setBounds (levelArea.withWidth (22).reduced (1, 7).withTrimmedBottom (17));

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

        pan.setRange (-100.0, 100.0, 1.0);
        pan.setTextBoxStyle (juce::Slider::TextBoxRight, false, 49, 22);
        pan.setTextValueSuffix ("%");
        pan.setDoubleClickReturnValue (true, 0.0);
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
            input.setText ("Instrument: " + juce::String::fromUTF8 (instrument->displayName()), quiet);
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
        else if (fx.getButtonText() != "Inst")
        {
            // an audio track has no FX: it records its input (the Input FX chain on the board input)
            fx.setButtonText ("Inst");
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

    void updateFxLabel (const FxStackConfig& stack)
    {
        const auto text = stack.empty() ? juce::String ("FX") : "FX (" + juce::String ((int) stack.size()) + ")";
        if (fx.getButtonText() != text)
        {
            fx.setButtonText (text);
            fx.setTooltip ("Open this strip's serial effects stack");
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
        name.setText (active ? "Stream" : (to >= 0 ? "Same pair" : "Off"), quiet);
        name.setColour (juce::Label::textColourId, active ? Palette::text : Palette::textQuiet);
    }

    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (Palette::panel);
        g.fillRoundedRectangle (area, 8.0f);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (area, 8.0f, 1.0f);
        g.setColour (Palette::accent);
        g.fillRoundedRectangle (area.reduced (8.0f, 0.0f).withHeight (3.0f), 1.5f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10, 10);
        category.setBounds (area.removeFromTop (17));
        name.setBounds (area.removeFromTop (27));
        const auto row = [&area] (juce::Label& label, juce::Component& control)
        {
            label.setBounds (area.removeFromTop (comboLabelHeight));
            control.setBounds (area.removeFromTop (comboHeight));
            area.removeFromTop (comboGap);
        };
        row (fromLabel, source);
        row (toLabel, destination);
        click.setBounds (area.removeFromTop (26));
        hint.setBounds (area.removeFromTop (44));
        area.removeFromTop (4);
        mute.setBounds (area.removeFromBottom (27));
        area.removeFromBottom (4);
        volumeLabel.setBounds (area.removeFromTop (16));
        fader.setBounds (area.removeFromLeft (80));
        meter.setBounds (area.withWidth (22).reduced (1, 7).withTrimmedBottom (17));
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

class MixerPanel::FxRow final : public juce::Component
{
public:
    FxRow (MixerPanel& panel, int position) : owner (panel), index (position)
    {
        configureLabel (effectName, Type::body, true);
        configureLabel (mixLabel);
        addAndMakeVisible (effectName);
        addAndMakeVisible (mixLabel);
        addAndMakeVisible (mix);
        for (auto* control : { &up, &down, &bypass, &remove })
            addAndMakeVisible (control);

        up.setTitle ("Move effect earlier");
        up.setTooltip ("Move effect earlier");
        up.onClick = [this] { move (-1); };
        down.setTitle ("Move effect later");
        down.setTooltip ("Move effect later");
        down.onClick = [this] { move (1); };
        configureToggle (bypass, "Bypass effect", Palette::overdubbing);
        bypass.onClick = [this]
        {
            const bool pressed = bypass.getToggleState();
            owner.syncLiveFx();
            if (auto* slot = config())
            {
                slot->bypassed = pressed;
                owner.commitFx();
            }
        };
        remove.setTitle ("Remove effect");
        remove.setTooltip ("Remove effect from this stack");
        remove.onClick = [this]
        {
            owner.syncLiveFx();
            if (auto* stack = owner.selectedStack(); stack != nullptr && index < (int) stack->size())
            {
                stack->erase (stack->begin() + index);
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
                    refresh (*slot, (int) owner.selectedStack()->size(), slotLabel, fixed);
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

    /** fixedChain: a track's chain (fixed slots in a fixed order): no move or remove, and
        a slot that is off folds to its heading with the On / Off switch. */
    void refresh (const FxSlotConfig& slot, int stackLength, const juce::String& label = {}, bool fixedChain = false)
    {
        fixed = fixedChain;
        for (auto* control : { &up, &down, &remove })
            control->setVisible (! fixed);
        const auto& info = fxTypeInfo (slot.type);
        auto heading = juce::String (index + 1) + "  " + (label.isNotEmpty() ? label : juce::String (info.name));
        if (slot.type == FxType::Whammy)   // shifted path only; the dry path and the chain are not delayed
            heading << "  (" << juce::String (whammyNominalLatencyMs(), 0) << " ms shift latency)";
        effectName.setText (heading, quiet);
        slotLabel = label;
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
        if (folded())
            return 38;
        return 70 + 28 * parameterCount + (showsIr ? 30 : 0);
    }

    bool folded() const { return fixed && bypass.getToggleState(); }

    void showWahPosition (float position)
    {
        auto& control = params[0].control;
        if (! control.hasKeyboardFocus (true) && ! control.isMouseButtonDown (true))
            control.setValue (position, quiet);
    }

    /** Returns true when the row folded or unfolded (the list needs a new layout). */
    bool showBypass (bool bypassed)
    {
        if (bypass.isMouseButtonDown())
            return false;
        const auto wasFolded = folded();
        bypass.setToggleState (bypassed, quiet);
        if (fixed)
        {
            bypass.setButtonText (bypassed ? "Off" : "On");
            bypass.setTooltip (bypassed ? "Switch this effect on" : "Switch this effect off");
            effectName.setColour (juce::Label::textColourId, bypassed ? Palette::textDim : Palette::text);
        }
        else
        {
            bypass.setButtonText (bypassed ? "Bypassed" : "Bypass");
            effectName.setColour (juce::Label::textColourId, Palette::text);
        }
        const auto changed = wasFolded != folded();
        if (changed)
            resized();
        return changed;
    }

    void paint (juce::Graphics& g) override
    {
        const auto area = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (folded() ? Palette::panel : Palette::cellEmpty);
        g.fillRoundedRectangle (area, 7.0f);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (area, 7.0f, 1.0f);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (9, 6);
        auto actions = area.removeFromTop (26);
        const auto open = ! folded();
        for (auto* control : std::initializer_list<juce::Component*> { &mix, &mixLabel, &irButton, &irName })
            control->setVisible (open && (control == &mix || control == &mixLabel || showsIr));
        for (auto& param : params)
        {
            param.label.setVisible (open && param.visible);
            param.control.setVisible (open && param.visible && ! param.isChoice);
            param.choice.setVisible (open && param.visible && param.isChoice);
        }
        if (fixed)
        {
            // a track chain: the On / Off switch sits in the heading, no move or remove
            bypass.setBounds (actions.removeFromRight (64).reduced (0, 1));
            actions.removeFromRight (4);
            effectName.setBounds (actions);
            if (! open)
                return;
            area.removeFromTop (3);
            auto row = area.removeFromTop (28);
            mixLabel.setBounds (row.removeFromLeft (74));
            mix.setBounds (row);
            layoutParameters (area);
            return;
        }
        remove.setBounds (actions.removeFromRight (63));
        actions.removeFromRight (4);
        down.setBounds (actions.removeFromRight (27));
        actions.removeFromRight (3);
        up.setBounds (actions.removeFromRight (27));
        actions.removeFromRight (4);
        effectName.setBounds (actions);
        area.removeFromTop (3);

        auto row = area.removeFromTop (28);
        mixLabel.setBounds (row.removeFromLeft (74));
        bypass.setBounds (row.removeFromRight (84).reduced (1, 2));
        row.removeFromRight (3);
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
            row = area.removeFromTop (28);
            param.label.setBounds (row.removeFromLeft (74));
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
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&irButton), [safe, items] (int result)
        {
            if (safe == nullptr || result == 0)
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
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&irButton), [safe, items] (int result)
        {
            if (safe == nullptr || result == 0)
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
                              [safe] (const juce::FileChooser& fc)
        {
            const auto file = fc.getResult();
            if (safe == nullptr || file == juce::File())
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
        slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 63, 23);
    }

    FxSlotConfig* config() const
    {
        if (auto* stack = owner.selectedStack(); stack != nullptr && index < (int) stack->size())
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
            owner.commitFx();
        }
    }

    MixerPanel& owner;
    const int index;
    juce::Label effectName, mixLabel { {}, "Wet mix" };
    juce::TextButton up { juce::String::fromUTF8 ("↑") }, down { juce::String::fromUTF8 ("↓") },
                     bypass { "Bypass" }, remove { "Remove" };
    juce::Slider mix;
    std::array<Parameter, kMaxFxParameters> params;
    int parameterCount = 0;
    bool showsIr = false, fixed = false;
    juce::String slotLabel;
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
    configureLabel (inputDevice, Type::body);
    configureLabel (inputCount, Type::body, true);
    inputCount.setJustificationType (juce::Justification::centredRight);
    configureLabel (fxTitle, Type::label, true);
    configureLabel (fxTarget, Type::small);
    configureLabel (fxEmpty, Type::small);
    fxEmpty.setJustificationType (juce::Justification::topLeft);
    fxEmpty.setMinimumHorizontalScale (1.0f);
    configureLabel (captureNote, Type::caption);
    fxEmpty.setInterceptsMouseClicks (false, false);

    stripViewport.setViewedComponent (&stripBank, false);
    stripViewport.setScrollBarsShown (true, true);
    stripViewport.setScrollBarThickness (10);
    if (MixerPluginUi::create)
        if ((pluginView = MixerPluginUi::create()) != nullptr)
        {
            fxList.addAndMakeVisible (*pluginView);
            pluginView->onHeightChanged = [this] { layoutFx(); };
        }
    // the instrument slot: the first row of a track's effects, before the fixed chain
    instrumentSlot = std::make_unique<InstrumentSlotView> (engine, project, InstrumentSlotView::Style::Mixer);
    instrumentSlot->onHeightChanged = [this] { layoutFx(); };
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
             &stripViewport, &fxViewport, &fxTitle, &fxTarget, &addFx, &presets })
        addAndMakeVisible (component);
    for (auto* component : std::initializer_list<juce::Component*> {
             &liveFx, &captureFx, &captureNote, &replayMoves, &fxEmpty, &duplicateTrack })
        fxList.addAndMakeVisible (component);

    for (auto* label : { &boardInputLabel, &boardTrimLabel })
        configureLabel (*label, Type::small);
    for (auto* component : std::initializer_list<juce::Component*> { &boardInputLabel, &boardInputPick, &boardTrimLabel, &boardTrim })
        fxList.addChildComponent (component);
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
        // the pedalboard moves to another socket: the tracks that record it come along
        std::array<bool, kMaxTracks> follows {};
        const auto count = juce::jlimit (0, kMaxTracks, engine.transport().numTracks.load());
        for (int t = 0; t < count; ++t)
            follows[(size_t) t] = engine.recordsBoardInput (t);
        engine.setBoardInput (chosen);
        for (int t = 0; t < count; ++t)
            if (follows[(size_t) t])
                engine.setTrackInput (t, chosen.channel, chosen.stereo);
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
    inputFx.setColour (juce::TextButton::buttonOnColourId, Palette::accent);
    inputFx.setTooltip ("The looper's one effects chain: on the live input, before the looper. Loops are recorded through it.");
    inputFx.onClick = [this] { selectStrip (MixerStripKind::Input, 0); };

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
            stripViewport.setViewPosition (first->getX(), 0);
    };
    goToTracks.onClick = [this, jumpTo] { jumpTo (showSong ? MixerStripKind::SongTrack : MixerStripKind::Track); };
    goToBuses.onClick = [jumpTo] { jumpTo (MixerStripKind::Bus); };
    goToOutputs.onClick = [jumpTo] { jumpTo (MixerStripKind::Output); };
    goToStream.setTooltip ("Stream out: send the mix to a call or streaming app");
    goToStream.onClick = [this] { showStream(); };
    audioInputs.setTooltip ("Open audio settings and choose which input channels are active");
    audioInputs.onClick = [this] { if (onAudioSettings) onAudioSettings(); };
    const auto bindTrackToggle = [this] (juce::ToggleButton& toggle, std::atomic<bool> TrackParams::* setting,
                                         const char* tooltip)
    {
        toggle.setTooltip (tooltip);
        toggle.onClick = [this, control = &toggle, setting]
        {
            if (selectedKind == MixerStripKind::Track)
            {
                (engine.trackParams (selectedIndex).*setting).store (control->getToggleState());
                if (onEdited) onEdited();
            }
        };
    };
    // an instrument track's own FX (an audio track has none: these are hidden for it)
    bindTrackToggle (liveFx, &TrackParams::liveFx, "Apply the instrument's effects to live monitoring. Its recorded audio stays dry.");
    bindTrackToggle (captureFx, &TrackParams::captureFxChanges,
                     "Enable before recording to replay effect moves with the loop. Its audio stays dry.");
    bindTrackToggle (replayMoves, &TrackParams::replayFxChanges,
                     "With Replay FX on, use the captured moves. Turn off to use the instrument's current effects.");

    master = std::make_unique<Strip> (*this, MixerStripKind::Master, 0);
    addAndMakeVisible (*master);
    streamStrip = std::make_unique<StreamStrip> (*this);
    stripBank.addAndMakeVisible (*streamStrip);
    streamStrip->rebuildSelectors();

    for (int row = 0; row < kMaxFxSlots; ++row)
    {
        fxRows.push_back (std::make_unique<FxRow> (*this, row));
        fxList.addChildComponent (*fxRows.back());
    }
    for (int type = 0; type < (int) FxType::Count; ++type)
        addFx.addItem (fxTypeInfo ((FxType) type).name, type + 1);
    addFx.setTextWhenNothingSelected (juce::String::fromUTF8 ("Add effect…"));
    addFx.setTitle ("Add effect");
    addFx.onChange = [this]
    {
        const auto type = addFx.getSelectedId() - 1;
        addFx.setSelectedId (0, quiet);
        syncLiveFx();
        if (auto* stack = selectedStack(); stack != nullptr && type >= 0 && (int) stack->size() < kMaxFxSlots)
        {
            stack->push_back (defaultFxSlot ((FxType) type));
            commitFx();
            fxViewport.setViewPosition (0, fxList.getHeight());
        }
    };

    visibleTracks = juce::jlimit (0, kMaxTracks, engine.transport().numTracks.load());
    refreshDeviceNames();
    setSize (1260, 610);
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
        if (wantSong != showSong)
        {
            showSong = wantSong;   // the strips of the other kind step aside
            visibleSongTracks = engine.getNumSongTracks();
            layoutStrips();
        }
    }
    // the input chain has no strip: it is the looper's one chain, shown in the effects panel
    const bool inputChain = kind == MixerStripKind::Input;
    const auto* strip = inputChain ? nullptr : findStrip (kind, index);
    if (! inputChain && (strip == nullptr || ! strip->isVisible()))
        return;
    selectedKind = kind;
    selectedIndex = inputChain ? 0 : index;
    fxViewport.setViewPosition (0, 0);
    refreshFx();
    timerCallback();
    if (strip != nullptr && kind != MixerStripKind::Master)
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

void MixerPanel::resized()
{
    auto area = getLocalBounds().reduced (13, 10);
    auto header = area.removeFromTop (45);
    audioInputs.setBounds (header.removeFromRight (140).reduced (2, 8));
    title.setBounds (header.removeFromLeft (95));
    goToTracks.setBounds (header.removeFromLeft (77).reduced (2, 8));
    goToBuses.setBounds (header.removeFromLeft (109).reduced (2, 8));
    goToOutputs.setBounds (header.removeFromLeft (85).reduced (2, 8));
    goToStream.setBounds (header.removeFromLeft (80).reduced (2, 8));
    header.removeFromLeft (8);
    inputFx.setBounds (header.removeFromLeft (92).reduced (2, 8));
    header.removeFromLeft (8);
    routeMessage.setBounds (header);
    auto inputStatus = area.removeFromTop (27).withTrimmedBottom (4);
    inputCount.setBounds (inputStatus.removeFromRight (150));
    inputDevice.setBounds (inputStatus);

    if (area.getWidth() >= 920)
    {
        fxBounds = area.removeFromRight (320);
        area.removeFromRight (stripGap);
    }
    else
    {
        fxBounds = area.removeFromBottom (std::max (170, area.getHeight() / 2));
        area.removeFromBottom (stripGap);
    }

    master->setBounds (area.removeFromRight (area.getWidth() >= 500 ? 123 : 106));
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
    const bool songMode = engine.appMode() == AppMode::Song;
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
    if (visibleTracks != count)
    {
        visibleTracks = count;
        layoutStrips();
        if (selectedKind == MixerStripKind::Track && selectedIndex >= visibleTracks)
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
    master->refresh (selectedKind == MixerStripKind::Master);
    streamStrip->refresh();
    syncLiveFx (true);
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
    {
        // the slot changed elsewhere (Keys, a project load): the panel follows
        if (instrumentTrackSelected() != shownInstrumentTrack)
            refreshFx();
        const auto& params = engine.trackParams (selectedIndex);
        liveFx.setToggleState (params.liveFx.load(), quiet);
        captureFx.setToggleState (params.captureFxChanges.load(), quiet);
        replayMoves.setToggleState (params.replayFxChanges.load(), quiet);
        const auto captured = shownInstrumentTrack
                           && engine.slotStatus (selectedIndex, engine.transport().selectedScene.load()).hasFxAutomation.load();
        if (replayMoves.isVisible() != captured)
        {
            replayMoves.setVisible (captured);
            layoutFx();
        }
    }
    const auto target = stripName (selectedKind, selectedIndex);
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
                                                      : "Input device  " + inputDeviceName;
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
    streamStrip->refresh();
    stripViewport.setViewPosition (streamStrip->getX(), 0);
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
    populateInputSelector (boardInputPick, inputNames, activeInputs);
}

void MixerPanel::layoutStrips()
{
    const auto height = std::max (minStripHeight, stripViewport.getHeight() - stripViewport.getScrollBarThickness());
    int x = 0;
    const auto layout = [&] (auto& strips, int count)
    {
        if (x != 0 && count > 0)
            x += 4;
        for (size_t i = 0; i < strips.size(); ++i)
        {
            auto& strip = *strips[i];
            const auto visible = (int) i < count;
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
    layout (buses, kMixerBusCount);
    layout (outputs, outputCount());
    if (streamStrip != nullptr)
    {
        x += 4;
        streamStrip->setBounds (x, 0, stripWidth, height);
        x += stripWidth + stripGap;
    }
    stripBank.setSize (x, height);
}

void MixerPanel::refreshFx()
{
    const auto trackSelected = selectedKind == MixerStripKind::Track;
    const bool songSelected = selectedKind == MixerStripKind::SongTrack;
    const bool inputSelected = selectedKind == MixerStripKind::Input;
    // A LOOPER track has effects of its own only while it plays an instrument. An audio track
    // records its input (the Input FX chain on the board input): nothing to edit here.
    const bool instrumentTrack = instrumentTrackSelected();
    shownInstrumentTrack = instrumentTrack;
    const bool fixedChain = instrumentTrack || songSelected || inputSelected;
    const auto* stack = selectedStack();
    const auto count = stack == nullptr ? 0 : std::min (kMaxFxSlots, (int) stack->size());
    for (int index = 0; index < kMaxFxSlots; ++index)
    {
        auto& row = *fxRows[(size_t) index];
        row.setVisible (index < count);
        if (index < count)
            row.refresh ((*stack)[(size_t) index], count, fxSlotLabel (*stack, (size_t) index), fixedChain);
    }
    // A fixed chain (every effect loaded, in order): effects switch on and off but are never
    // added, removed or moved. Buses and outputs keep a free stack.
    addFx.setEnabled (stack != nullptr && count < kMaxFxSlots);
    addFx.setVisible (stack != nullptr && ! fixedChain);
    presets.setVisible (stack != nullptr);
    for (auto* component : std::initializer_list<juce::Component*> { &liveFx, &captureFx, &captureNote })
        component->setVisible (instrumentTrack);
    duplicateTrack.setVisible (trackSelected);
    for (auto* component : std::initializer_list<juce::Component*> { &boardInputLabel, &boardInputPick, &boardTrimLabel, &boardTrim })
        component->setVisible (inputSelected);
    replayMoves.setVisible (instrumentTrack
                            && engine.slotStatus (selectedIndex, engine.transport().selectedScene.load()).hasFxAutomation.load());
    const bool audioTrack = trackSelected && ! instrumentTrack;
    fxEmpty.setText (audioTrack ? (engine.recordsBoardInput (selectedIndex)
                                       ? "This track records the Input FX chain: its loops carry that sound. Open Input FX to edit it."
                                       : "This track records its input as it is. It is not on the Input FX chain's input.")
                                : stack != nullptr ? "No effects" : "Select a track, group bus or hardware output.", quiet);
    fxEmpty.setVisible (count == 0);
    const bool plugins = stack != nullptr && ! songSelected;   // no plugin inserts on SONG tracks yet
    if (pluginView != nullptr)
    {
        pluginView->setVisible (plugins);
        if (plugins)
            pluginView->showStrip (selectedKind, selectedIndex);
    }
    if (instrumentSlot != nullptr)
    {
        instrumentSlot->setVisible (trackSelected);
        if (trackSelected)
            instrumentSlot->setTrack (selectedIndex);
    }
    layoutFx();
}

void MixerPanel::layoutFx()
{
    auto editor = fxBounds.reduced (11, 8);
    auto editorHeading = editor.removeFromTop (29);
    addFx.setBounds (editorHeading.removeFromRight (128));
    editorHeading.removeFromRight (4);
    presets.setBounds (editorHeading.removeFromRight (76).reduced (0, 1));
    fxTitle.setBounds (editorHeading);
    fxTarget.setBounds (editor.removeFromTop (22));
    editor.removeFromTop (4);
    fxViewport.setBounds (editor);

    const auto width = std::max (0, fxViewport.getWidth() - fxViewport.getScrollBarThickness());
    int y = 0;
    const auto next = [&] (int height)
    {
        auto row = juce::Rectangle<int> (0, y, width, height);
        y += height;
        return row;
    };
    if (instrumentSlot != nullptr && instrumentSlot->isVisible())
    {
        instrumentSlot->setBounds (next (instrumentSlot->preferredHeight (width)));
        y += fxRowGap;
    }
    if (boardInputPick.isVisible())
    {
        auto inputRow = next (29);
        boardInputLabel.setBounds (inputRow.removeFromLeft (48));
        boardInputPick.setBounds (inputRow.reduced (0, 1));
        auto trimRow = next (compactSliderHeight);
        boardTrimLabel.setBounds (trimRow.removeFromLeft (48));
        boardTrim.setBounds (trimRow);
        y += fxRowGap;
    }
    if (liveFx.isVisible())
    {
        auto options = next (28);
        liveFx.setBounds (options.removeFromLeft (100));
        captureFx.setBounds (options);
        captureNote.setBounds (next (34));
        if (replayMoves.isVisible())
            replayMoves.setBounds (next (28));
    }
    if (duplicateTrack.isVisible())
    {
        duplicateTrack.setBounds (next (30).reduced (0, 2));
        y += fxRowGap;
    }
    if (pluginView != nullptr && pluginView->isVisible())
    {
        pluginView->setBounds (next (pluginView->preferredHeight()));
        y += fxRowGap;
    }
    if (fxEmpty.isVisible())
        fxEmpty.setBounds (next (selectedKind == MixerStripKind::Track ? 52 : 28));   // an audio track's note wraps
    for (auto& row : fxRows)
        if (row->isVisible())
        {
            row->setBounds (0, y, width, row->rowHeight());
            y += row->rowHeight() + fxRowGap;
        }
    fxList.setSize (width, y);
}

void MixerPanel::syncLiveFx (bool refreshWah)
{
    auto* stack = selectedStack();
    if (stack == nullptr || stack->empty())
        return;

    const InputProcessor* processor = nullptr;
    switch (selectedKind)
    {
        case MixerStripKind::Input: processor = engine.getInputChain(); break;
        case MixerStripKind::Track: processor = engine.getTrackChain (selectedIndex); break;
        case MixerStripKind::SongTrack: processor = engine.getSongTrackChain (selectedIndex); break;
        case MixerStripKind::Bus: processor = engine.getBusChain (selectedIndex); break;
        case MixerStripKind::Output: processor = engine.getOutputChain (selectedIndex); break;
        case MixerStripKind::Master: break;
    }
    const auto* live = dynamic_cast<const MixerFxStack*> (processor);
    if (live == nullptr)
        return;

    const auto count = std::min (stack->size(), fxRows.size());
    bool relayout = false;
    for (size_t i = 0; i < count; ++i)
        if (const auto slot = live->readSlot ((int) i); slot && slot->type == (*stack)[i].type)
        {
            (*stack)[i].bypassed = slot->bypassed;
            if (fxRows[i]->showBypass (slot->bypassed))
                relayout = true;
            if (slot->type == FxType::Wah)
            {
                (*stack)[i].values[0] = slot->values[0];
                if (refreshWah)
                    fxRows[i]->showWahPosition (slot->values[0]);
            }
        }
    if (relayout)   // a board switch folded or unfolded a track-chain row
        layoutFx();
}

void MixerPanel::notifyFxChange()
{
    if (onStackChanged)
        onStackChanged (selectedKind, selectedIndex);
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
    refreshFx();
}

void MixerPanel::showPresetMenu()
{
    if (selectedStack() == nullptr)
        return;

    const auto all = FxPresets::all (FxPresets::defaultUserFolder());
    juce::PopupMenu factory, user, remove;
    for (size_t i = 0; i < all.size(); ++i)
    {
        const auto bank = (int) i / FxPresets::kBankSize + 1;
        const auto slot = juce::String::charToString ((juce::juce_wchar) ('A' + (int) i % FxPresets::kBankSize));
        const auto label = all[i].name + "    (bank " + juce::String (bank) + " " + slot + ")";
        if (all[i].factory)
            factory.addItem ((int) i + 1, label);
        else
        {
            user.addItem ((int) i + 1, label);
            remove.addItem (10000 + (int) i, all[i].name);
        }
    }

    juce::PopupMenu menu;
    menu.addSectionHeader ("Replace this stack with");
    menu.addSubMenu ("Factory presets", factory);
    menu.addSubMenu ("My presets", user, user.getNumItems() > 0);
    menu.addSeparator();
    menu.addItem (9001, juce::String::fromUTF8 ("Save this stack as a preset…"));
    menu.addSubMenu ("Delete a saved preset", remove, remove.getNumItems() > 0);
    menu.addItem (9002, "Open presets folder");

    const juce::Component::SafePointer<MixerPanel> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&presets), [safe, all] (int result)
    {
        if (safe == nullptr || result == 0)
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
        const auto& chosen = all[index].stack;
        stack->assign (chosen.begin(), chosen.begin() + std::min<size_t> (chosen.size(), (size_t) kMaxFxSlots));
        safe->setRouteMessage ("Preset: " + all[index].name);
        safe->commitFx();
        // a user preset saved with plugins brings them back on the input chain (presets are its sounds)
        if (safe->selectedKind == MixerStripKind::Input && all[index].plugins.isArray() && FxPresets::pluginHooks().apply)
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
    window->addTextEditor ("name", stripName (selectedKind, selectedIndex) + " tone");
    window->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    const juce::Component::SafePointer<MixerPanel> safe (this);
    const auto copy = *stack;
    // a preset of the input chain also stores its plugin slots (identity + state)
    const auto plugins = selectedKind == MixerStripKind::Input && FxPresets::pluginHooks().capture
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
    switch (selectedKind)
    {
        case MixerStripKind::Input:
            return &project.inputFx;
        case MixerStripKind::Track:
            // only an instrument track has a chain of its own
            return instrumentTrackSelected() ? &project.trackFx[(size_t) selectedIndex] : nullptr;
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
