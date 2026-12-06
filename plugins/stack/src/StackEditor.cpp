#include "StackEditor.h"

namespace lm
{
namespace
{
const auto kBack = juce::Colour (0xff14161b);
const auto kPanel = juce::Colour (0xff1e2128);
const auto kText = juce::Colour (0xffe6e8ec);
const auto kDim = juce::Colour (0xff8a909c);
const auto kAccent = juce::Colour (0xff4cc2a8);
const auto kDot = juce::String (juce::CharPointer_UTF8 ("\xc2\xb7"));

constexpr int kWidth = 420, kHeight = 370;
constexpr int kMeterTop = 224, kMeterRow = 18;

float dbOf (float gain) noexcept
{
    return gain > 1.0e-4f ? 20.0f * std::log10 (gain) : -80.0f;
}
} // namespace

StackEditor::StackEditor (StackProcessor& p)
    : AudioProcessorEditor (p), owner (p),
      groupAttachment (*p.parameters().getParameter ("group"), groupBox),
      roleAttachment (*p.parameters().getParameter ("role"), roleBox)
{
    setSize (kWidth, kHeight);

    for (int i = 1; i <= kStackGroups; ++i)
        groupBox.addItem ("Group " + juce::String (i), i);
    roleBox.addItemList ({ "Loop", "Live", "Bus" }, 1);
    // the attachments were made before the items: show the parameters' values now
    groupAttachment.sendInitialUpdate();
    roleAttachment.sendInitialUpdate();
    addAndMakeVisible (groupBox);
    addAndMakeVisible (roleBox);

    setupRow (loopRow, "Loops trim", -12.0, 6.0);
    setupRow (liveRow, "Live trim", -12.0, 6.0);
    setupRow (busRow, "Bus trim", -12.0, 6.0);
    setupRow (ceilingRow, "Limit from", -6.0, 0.0);
    loopRow.slider.onValueChange = [this] { owner.group().setLoopTrimDb ((float) loopRow.slider.getValue()); };
    liveRow.slider.onValueChange = [this] { owner.group().setLiveTrimDb ((float) liveRow.slider.getValue()); };
    busRow.slider.onValueChange = [this] { owner.group().setBusTrimDb ((float) busRow.slider.getValue()); };
    ceilingRow.slider.onValueChange = [this] { owner.group().setCeilingDb ((float) ceilingRow.slider.getValue()); };

    limiterToggle.setColour (juce::ToggleButton::textColourId, kText);
    limiterToggle.setColour (juce::ToggleButton::tickColourId, kAccent);
    limiterToggle.onClick = [this] { owner.group().setLimiterOn (limiterToggle.getToggleState()); };
    addAndMakeVisible (limiterToggle);

    for (auto* box : { &groupBox, &roleBox })
    {
        box->setColour (juce::ComboBox::backgroundColourId, kPanel);
        box->setColour (juce::ComboBox::textColourId, kText);
        box->setColour (juce::ComboBox::outlineColourId, kDim.withAlpha (0.4f));
        box->setColour (juce::ComboBox::arrowColourId, kAccent);
    }

    syncControls();
    startTimerHz (15);
}

StackEditor::~StackEditor() { stopTimer(); }

void StackEditor::setupRow (Row& row, const juce::String& name, double lo, double hi)
{
    row.label.setText (name, juce::dontSendNotification);
    row.label.setFont (juce::FontOptions (13.0f));
    row.label.setColour (juce::Label::textColourId, kText);
    row.slider.setRange (lo, hi, 0.1);
    row.slider.setSliderStyle (juce::Slider::LinearHorizontal);
    row.slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 64, 20);
    row.slider.setTextValueSuffix (" dB");
    row.slider.setDoubleClickReturnValue (true, 0.0);
    row.slider.setColour (juce::Slider::trackColourId, kAccent);
    row.slider.setColour (juce::Slider::thumbColourId, kText);
    row.slider.setColour (juce::Slider::backgroundColourId, kPanel);
    row.slider.setColour (juce::Slider::textBoxTextColourId, kText);
    row.slider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    addAndMakeVisible (row.label);
    addAndMakeVisible (row.slider);
}

void StackEditor::syncControls()
{
    auto& g = owner.group();
    shownGroup = owner.groupIndex();
    shownRevision = g.revision();
    const auto v = g.values();
    const auto set = [] (juce::Slider& s, float value)
    {
        if (! s.isMouseButtonDown() && std::abs (s.getValue() - (double) value) > 1.0e-4)
            s.setValue (value, juce::dontSendNotification);
    };
    set (loopRow.slider, v.loopTrimDb);
    set (liveRow.slider, v.liveTrimDb);
    set (busRow.slider, v.busTrimDb);
    set (ceilingRow.slider, v.ceilingDb);
    limiterToggle.setToggleState (v.limiterOn, juce::dontSendNotification);
    ceilingRow.slider.setEnabled (v.limiterOn);
}

juce::String StackEditor::noticeText() const
{
    const auto path = juce::PluginHostType::getHostPath();
    if (path.containsIgnoreCase ("AUHostingService"))
        return "Only this instance is linked. This host runs plugins in separate processes (AUHostingService), "
               "so Stack instances cannot link: set each instance by hand.";
    if (juce::PluginHostType().type == juce::PluginHostType::UnknownHost || path.containsIgnoreCase ("AUHostingServiceXPC"))
        return "Only this instance is linked. If other tracks use Stack, this host runs plugins in separate "
               "processes: set each instance by hand.";
    return {};
}

void StackEditor::timerCallback()
{
    auto& g = owner.group();
    if (owner.groupIndex() != shownGroup || g.revision() != shownRevision)
        syncControls();

    const auto loops = g.count (StackRole::Loop), lives = g.count (StackRole::Live), buses = g.count (StackRole::Bus);
    status = "Group " + juce::String (owner.groupIndex() + 1) + " " + kDot + " " + juce::String (loops)
             + " Loop " + kDot + " " + juce::String (lives) + " Live " + kDot + " " + juce::String (buses)
             + " Bus linked";

    loopPeak = g.maxPeak (StackRole::Loop);
    livePeak = g.maxPeak (StackRole::Live);
    busPeak = g.maxPeak (StackRole::Bus);
    reduction = g.busReductionDb();

    const auto now = juce::Time::getMillisecondCounter();
    if (g.totalCount() > 1)
        aloneSince = 0;
    else if (aloneSince == 0)
        aloneSince = (juce::int64) now;
    showNotice = aloneSince != 0 && (juce::int64) now - aloneSince > 3000 && noticeText().isNotEmpty();
    repaint();
}

void StackEditor::resized()
{
    auto area = getLocalBounds().reduced (12);
    area.removeFromTop (28);   // title
    auto selectors = area.removeFromTop (26);
    groupBox.setBounds (selectors.removeFromLeft (150));
    selectors.removeFromLeft (8);
    roleBox.setBounds (selectors.removeFromLeft (110));
    area.removeFromTop (8);

    for (auto* row : { &loopRow, &liveRow, &busRow })
    {
        auto line = area.removeFromTop (26);
        row->label.setBounds (line.removeFromLeft (90));
        row->slider.setBounds (line);
    }
    auto limiterLine = area.removeFromTop (26);
    limiterToggle.setBounds (limiterLine.removeFromLeft (150));
    auto line = limiterLine;
    ceilingRow.label.setBounds (line.removeFromLeft (60));
    ceilingRow.slider.setBounds (line);
}

void StackEditor::paint (juce::Graphics& g)
{
    g.fillAll (kBack);
    g.setColour (kText);
    g.setFont (juce::FontOptions (17.0f, juce::Font::bold));
    g.drawText ("LoopMind Stack", 12, 8, 250, 24, juce::Justification::centredLeft);

    g.setColour (kDim);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText (status, 12, kMeterTop - 22, kWidth - 24, 18, juce::Justification::centredLeft);

    const auto dbText = [] (float db) { return db <= -59.9f ? juce::String ("-inf") : juce::String (std::min (db, -0.0f) > -0.05f ? 0.0f : db, 1) + " dB"; };
    struct Meter { const char* name; float dbValue; float lo; float hi; juce::String text; };
    const Meter meters[] = {
        { "Loop peak", dbOf (loopPeak), -60.0f, 0.0f, dbText (dbOf (loopPeak)) },
        { "Live peak", dbOf (livePeak), -60.0f, 0.0f, dbText (dbOf (livePeak)) },
        { "Bus out", dbOf (busPeak), -60.0f, 0.0f, dbText (dbOf (busPeak)) },
        { "Bus limiter", reduction, 0.0f, 6.0f,
          reduction > 0.05f ? "limiting " + juce::String (reduction, 1) + " dB" : juce::String ("not limiting") }
    };
    int y = kMeterTop;
    for (const auto& m : meters)
    {
        g.setColour (kText);
        g.setFont (juce::FontOptions (12.0f));
        g.drawText (m.name, 12, y, 80, kMeterRow, juce::Justification::centredLeft);
        const auto bar = juce::Rectangle<float> (96.0f, (float) y + 4.0f, 200.0f, (float) kMeterRow - 8.0f);
        g.setColour (kPanel);
        g.fillRoundedRectangle (bar, 3.0f);
        const auto frac = juce::jlimit (0.0f, 1.0f, (m.dbValue - m.lo) / (m.hi - m.lo));
        g.setColour (kAccent);
        g.fillRoundedRectangle (bar.withWidth (juce::jmax (0.0f, bar.getWidth() * frac)), 3.0f);
        g.setColour (kDim);
        g.drawText (m.text, 304, y, 104, kMeterRow, juce::Justification::centredLeft);
        y += kMeterRow;
    }

    if (showNotice)
    {
        g.setColour (kAccent);
        g.setFont (juce::FontOptions (11.0f));
        g.drawFittedText (noticeText(), 12, y + 4, kWidth - 24, 30, juce::Justification::topLeft, 2);
    }
    g.setColour (kDim);
    g.setFont (juce::FontOptions (11.0f));
    g.drawFittedText ("Live on the guitar track, Loop on each loop track (or a summing stack), Bus on the stereo out.",
                      12, kHeight - 36, kWidth - 24, 28, juce::Justification::bottomLeft, 2);
}
} // namespace lm
