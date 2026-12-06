#include "StemEditor.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
StemEditor::StemEditor (Engine& e, ProjectInfo& p, SongModel& s) : engine (e), project (p), song (s)
{
    setTitle ("Edit");
}

void StemEditor::showItem (int itemId)
{
    item = itemId;
    repaint();
}

void StemEditor::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (6.0f);
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (r, 10.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (r.reduced (0.5f), 10.0f, 1.0f);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (13.0f, true));
    g.drawFittedText (juce::String::fromUTF8 ("EDIT \xe2\x80\x94 double-click an item in SONG to edit it"),
                      r.reduced (14.0f, 10.0f).removeFromTop (20.0f).toNearestInt(), juce::Justification::centredLeft, 1);
}
} // namespace lm
