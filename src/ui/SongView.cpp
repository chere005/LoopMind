#include "SongView.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
SongView::SongView (Engine& e, ProjectInfo& p, SongModel& s) : engine (e), project (p), song (s)
{
    setTitle ("Song");
}

void SongView::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (6.0f);
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (r, 10.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (r.reduced (0.5f), 10.0f, 1.0f);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (13.0f, true));
    g.drawText ("SONG", r.reduced (14.0f, 10.0f).removeFromTop (20.0f), juce::Justification::centredLeft);
}
} // namespace lm
