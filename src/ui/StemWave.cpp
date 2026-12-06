#include "StemWave.h"
#include "LoopMindLookAndFeel.h"

#include <cmath>

namespace lm
{
namespace
{
constexpr float kHandleSize = 13.0f;   // fade handle diameter
constexpr float kEdgeGrab = 6.0f;      // trim zone each side of an item end, in pixels
constexpr float kLineGrab = 7.0f;      // gain line grab distance
constexpr int64_t kDirectSpan = 512;   // up to this many samples per pixel: read the take itself

juce::String dbText (float db)
{
    if (db <= SongLayout::kMinDb + 0.05f)
        return "-inf dB";
    return (db > 0.05f ? "+" : "") + juce::String (db, 1) + " dB";
}
} // namespace

StemWave::StemWave (Engine& e, SongModel& s) : engine (e), song (s)
{
    setTitle ("Waveform");
    hbar.setAutoHide (false);
    hbar.addListener (this);
    addAndMakeVisible (hbar);
}

StemWave::~StemWave()
{
    hbar.removeListener (this);
}

//==============================================================================
void StemWave::setItem (int id, bool fit)
{
    item = id;
    drag = {};
    hover = Part::None;
    if (fit)
    {
        fitPending = true;
        if (timeRight > timeLeft)
            fitItem();
    }
    repaint();
}

void StemWave::setPlayhead (int64_t sample, bool follow)
{
    if (sample == playhead)
        return;
    playhead = sample;
    if (follow && pps > 0.0 && drag.part == Part::None)
    {
        const auto margin = viewSamples() / 10;
        if (sample > viewStart + viewSamples() - margin / 2 || sample < viewStart)
            scrollTo (sample - margin);
    }
    const auto x = (int) std::lround (xOf (sample));
    repaint (juce::Rectangle<int> (std::min (x, shownPlayX) - 8, 0, std::abs (x - shownPlayX) + 18, getHeight()));
}

void StemWave::songChanged()
{
    for (auto it = peakCache.begin(); it != peakCache.end();)
        it = it->second.take.expired() ? peakCache.erase (it) : std::next (it);
    updateScrollBar();
    repaint();
}

void StemWave::fitItem()
{
    const auto* it = song.find (item);
    if (it == nullptr || timeRight <= timeLeft)
        return;
    fitPending = false;
    const auto margin = std::max<int64_t> (it->length / 12, 1);
    pps = (double) (timeRight - timeLeft) / (double) (it->length + 2 * margin);
    viewStart = it->start - margin;
    updateScrollBar();
    repaint();
}

void StemWave::zoomBy (double factor)
{
    setZoom (pps * factor, 0.5 * (timeLeft + timeRight));
}

//==============================================================================
int64_t StemWave::sampleAt (double x) const noexcept
{
    return viewStart + (int64_t) std::llround ((x - (double) timeLeft) / std::max (1e-9, pps));
}

int64_t StemWave::totalSamples() const
{
    const auto* it = song.find (item);
    return std::max<int64_t> ({ song.end(), it != nullptr ? it->end() : 0, 4 * song.barSamples() }) + 4 * song.barSamples();
}

float StemWave::dbToY (float db) const noexcept
{
    const auto top = (float) waveArea.getY() + 4.0f, bottom = (float) waveArea.getBottom() - 4.0f;
    const auto f = std::clamp ((db - SongLayout::kMinDb) / (SongLayout::kMaxDb - SongLayout::kMinDb), 0.0f, 1.0f);
    return bottom - f * (bottom - top);
}

float StemWave::yToDb (float y) const noexcept
{
    const auto top = (float) waveArea.getY() + 4.0f, bottom = (float) waveArea.getBottom() - 4.0f;
    const auto f = std::clamp ((bottom - y) / std::max (1.0f, bottom - top), 0.0f, 1.0f);
    return SongLayout::kMinDb + f * (SongLayout::kMaxDb - SongLayout::kMinDb);
}

float StemWave::gainY (const SongItem& i) const noexcept
{
    return dbToY (SongLayout::gainToDb (i.gain));
}

juce::Rectangle<float> StemWave::fadeHandle (const SongItem& i, bool fadeIn) const noexcept
{
    const auto x0 = (float) xOf (i.start), x1 = (float) xOf (i.end());
    if (x1 - x0 < 60.0f)
        return {};
    const auto px = (float) std::min ((double) (fadeIn ? i.fadeIn : i.fadeOut) * pps, (double) (x1 - x0) - 40.0);
    const auto cx = fadeIn ? x0 + px + 14.0f : x1 - px - 14.0f;
    const auto cy = (float) waveArea.getY() + 14.0f;
    return { cx - kHandleSize * 0.5f, cy - kHandleSize * 0.5f, kHandleSize, kHandleSize };
}

StemWave::Part StemWave::partAt (juce::Point<float> p) const
{
    if (rulerArea.toFloat().contains (p))
        return Part::Ruler;
    const auto* it = song.find (item);
    if (it == nullptr || ! waveArea.toFloat().contains (p))
        return Part::None;
    const auto x0 = (float) xOf (it->start), x1 = (float) xOf (it->end());
    const auto grab = x1 - x0 < 24.0f ? 3.0f : kEdgeGrab;
    if (std::abs (p.x - x0) <= grab && std::abs (p.x - x0) <= std::abs (p.x - x1))
        return Part::EdgeLeft;
    if (std::abs (p.x - x1) <= grab)
        return Part::EdgeRight;
    if (fadeHandle (*it, true).expanded (3.0f).contains (p))
        return Part::FadeIn;
    if (fadeHandle (*it, false).expanded (3.0f).contains (p))
        return Part::FadeOut;
    if (p.x > x0 && p.x < x1)
        return std::abs (p.y - gainY (*it)) <= kLineGrab ? Part::Gain : Part::Body;
    return Part::Outside;
}

void StemWave::setZoom (double newPps, double anchorX)
{
    const auto lo = (double) std::max (1, timeRight - timeLeft) / (double) totalSamples();
    newPps = std::clamp (newPps, lo, 4.0);
    const auto anchor = (double) sampleAt (anchorX);
    pps = newPps;
    viewStart = (int64_t) std::llround (anchor - (anchorX - (double) timeLeft) / pps);
    scrollTo (viewStart);
}

void StemWave::scrollTo (int64_t start)
{
    viewStart = std::max (start, -viewSamples() / 8);
    updateScrollBar();
    repaint();
}

void StemWave::updateScrollBar()
{
    if (pps <= 0.0)
        return;
    const auto pad = viewSamples() / 8;
    hbar.setRangeLimits ((double) -pad, (double) std::max (totalSamples(), viewStart + viewSamples()));
    hbar.setCurrentRange ((double) viewStart, (double) viewSamples(), juce::dontSendNotification);
}

void StemWave::scrollBarMoved (juce::ScrollBar*, double start)
{
    viewStart = (int64_t) start;
    repaint();
}

void StemWave::resized()
{
    const auto r = getLocalBounds();
    timeLeft = r.getX() + kGutter;
    timeRight = r.getRight() - 2;
    rulerArea = { timeLeft, r.getY(), std::max (0, timeRight - timeLeft), kRuler };
    waveArea = { timeLeft, r.getY() + kRuler, std::max (0, timeRight - timeLeft), std::max (0, r.getHeight() - kRuler - kScroll - 2) };
    hbar.setBounds (timeLeft, r.getBottom() - kScroll, waveArea.getWidth(), kScroll);
    if (fitPending || pps <= 0.0)
        fitItem();
    else
        updateScrollBar();
}

int64_t StemWave::snapped (int64_t sample, bool shift) const
{
    const auto mode = shift ? SongLayout::Snap::Off : (snapMode ? snapMode() : SongLayout::Snap::Bar);
    return SongLayout::snapSample (sample, song.barSamples(), song.beatSamples(), mode);
}

//==============================================================================
const std::vector<SongLayout::Peaks>& StemWave::peaksFor (const std::shared_ptr<const SongTake>& take)
{
    auto& entry = peakCache[take.get()];
    if (entry.take.expired() || entry.take.lock() != take)   // new, or the address was reused
    {
        entry.take = take;
        entry.channels.clear();
        for (int c = 0; c < take->numChannels(); ++c)
            entry.channels.push_back (SongLayout::computePeaks (*take, 256, c));
    }
    return entry.channels;
}

void StemWave::channelPeak (const SongItem& it, int ch, int64_t l0, int64_t l1, float& lo, float& hi)
{
    const auto n = it.take->length();
    if (l1 - l0 > kDirectSpan)
    {
        SongLayout::itemPeaks (peaksFor (it.take)[(size_t) ch], n, it.offset, it.reverse, l0, l1, lo, hi);
        return;
    }
    const auto& data = it.take->channels[(size_t) ch];
    lo = 1e9f;
    hi = -1e9f;
    for (auto l = l0; l < l1; ++l)
    {
        auto i = (it.offset + l) % n;
        if (i < 0)
            i += n;
        const auto v = data[(size_t) (it.reverse ? n - 1 - i : i)];
        lo = std::min (lo, v);
        hi = std::max (hi, v);
    }
    if (lo > hi)
        lo = hi = 0.0f;
}

//==============================================================================
void StemWave::paint (juce::Graphics& g)
{
    g.setColour (Palette::cellEmpty);
    g.fillRect (waveArea);

    const auto* it = song.find (item);
    if (it != nullptr)
    {
        g.saveState();
        g.reduceClipRegion (waveArea);

        // bar and beat lines under everything
        const auto bar = song.barSamples(), beat = song.beatSamples();
        const auto barPx = (double) bar * pps;
        int step = 1;
        while ((double) step * barPx < 14.0 && step < 4096)
            step *= 2;
        for (auto b = std::max<int64_t> (0, viewStart / bar); b <= (viewStart + viewSamples()) / bar + 1; ++b)
        {
            if (b % step != 0)
                continue;
            g.setColour (Palette::line.brighter (0.2f));
            g.fillRect ((float) xOf (b * bar), (float) waveArea.getY(), 1.0f, (float) waveArea.getHeight());
            if ((double) beat * pps >= 22.0 && step == 1)
                for (int k = 1; k < std::max (1, (int) (bar / beat)); ++k)
                {
                    g.setColour (Palette::line.withAlpha (0.55f));
                    g.fillRect ((float) xOf (b * bar + k * beat), (float) waveArea.getY(), 1.0f, (float) waveArea.getHeight());
                }
        }

        // the item's extent
        const auto x0 = (float) xOf (it->start), x1 = (float) xOf (it->end());
        const auto base = Palette::track (it->track);
        g.setColour (base.darker (0.72f).withAlpha (it->muted ? 0.6f : 1.0f));
        g.fillRect (x0, (float) waveArea.getY(), x1 - x0, (float) waveArea.getHeight());

        paintWave (g, *it);
        paintEnvelope (g, *it);
        g.restoreState();
    }

    paintScale (g);
    paintRuler (g);
    paintPlayhead (g);
}

void StemWave::paintRuler (juce::Graphics& g)
{
    g.setColour (Palette::panelLight);
    g.fillRect (juce::Rectangle<int> (0, rulerArea.getY(), getWidth(), kRuler));
    g.setColour (Palette::line);
    g.drawHorizontalLine (rulerArea.getBottom() - 1, 0.0f, (float) getWidth());

    g.saveState();
    g.reduceClipRegion (rulerArea);
    const auto bar = song.barSamples(), beat = song.beatSamples();
    const auto barPx = (double) bar * pps, beatPx = (double) beat * pps;
    int step = 1;
    while ((double) step * barPx < 46.0 && step < 4096)
        step *= 2;
    g.setFont (monoFont (Type::caption));
    for (auto b = std::max<int64_t> (0, viewStart / bar); b <= (viewStart + viewSamples()) / bar + 1; ++b)
    {
        const auto x = (float) xOf (b * bar);
        const bool labelled = b % step == 0;
        if (barPx >= 5.0 || labelled)
        {
            g.setColour (labelled ? Palette::textDim : Palette::stopped.withAlpha (0.5f));
            g.fillRect (x, (float) rulerArea.getBottom() - (labelled ? 11.0f : 6.0f), 1.0f, labelled ? 10.0f : 5.0f);
        }
        if (labelled)
        {
            g.setColour (Palette::textDim);
            g.drawText (juce::String (b + 1), juce::Rectangle<float> (x + 4.0f, (float) rulerArea.getY(), 40.0f, 13.0f), juce::Justification::centredLeft, false);
        }
        if (beatPx >= 14.0 && step == 1)
            for (int k = 1; k < std::max (1, (int) (bar / beat)); ++k)
            {
                g.setColour (Palette::stopped.withAlpha (0.45f));
                g.fillRect ((float) xOf (b * bar + k * beat), (float) rulerArea.getBottom() - 5.0f, 1.0f, 4.0f);
            }
    }
    g.restoreState();
}

void StemWave::paintScale (juce::Graphics& g)
{
    const juce::Rectangle<int> gutter (0, waveArea.getY(), kGutter, waveArea.getHeight());
    g.setColour (Palette::panelLight);
    g.fillRect (gutter);
    g.setColour (Palette::line);
    g.drawVerticalLine (kGutter - 1, (float) gutter.getY(), (float) gutter.getBottom());
    const auto* it = song.find (item);
    if (it == nullptr)
        return;
    g.setFont (monoFont (Type::caption));
    auto lastLabel = -100.0f;
    for (const auto db : { 12.0f, 6.0f, 0.0f, -6.0f, -12.0f, -24.0f, -48.0f })
    {
        const auto y = dbToY (db);
        if (db != 0.0f && (y - lastLabel < 14.0f || std::abs (y - dbToY (0.0f)) < 14.0f))
            continue;   // too close to the one above or to 0 dB: skip (0 dB always shows)
        lastLabel = y;
        g.setColour (db == 0.0f ? Palette::text.withAlpha (0.8f) : Palette::textQuiet);
        g.fillRect ((float) kGutter - 6.0f, y, 5.0f, 1.0f);
        g.drawText (db > 0.0f ? "+" + juce::String ((int) db) : juce::String ((int) db),
                    juce::Rectangle<float> (2.0f, y - 6.0f, (float) kGutter - 10.0f, 12.0f), juce::Justification::centredRight, false);
    }
    if ((float) gutter.getBottom() - 14.0f < lastLabel + 14.0f)
        return;   // no room under the last number: the numbers say what the scale is
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption, true));
    g.drawText ("dB", juce::Rectangle<float> (2.0f, (float) gutter.getBottom() - 14.0f, (float) kGutter - 10.0f, 12.0f), juce::Justification::centredRight, false);
}

void StemWave::paintWave (juce::Graphics& g, const SongItem& it)
{
    const auto n = it.take != nullptr ? it.take->length() : 0;
    if (n <= 0)
        return;
    const auto base = Palette::track (it.track);
    const auto alpha = it.muted ? 0.45f : 1.0f;
    const auto x0 = xOf (it.start);
    const auto perPixel = 1.0 / pps;
    const auto channels = it.take->numChannels();
    const auto laneH = (float) waveArea.getHeight() / (float) channels;
    const auto half = std::max (1.0f, laneH * 0.5f - 3.0f);
    const int px0 = std::max (timeLeft, waveArea.getX()), px1 = std::min (timeRight, waveArea.getRight());

    for (int c = 0; c < channels; ++c)
    {
        const auto mid = (float) waveArea.getY() + ((float) c + 0.5f) * laneH;
        g.setColour (base.brighter (0.3f).withAlpha (0.3f * alpha));
        g.fillRect ((float) px0, mid, (float) (px1 - px0), 1.0f);
        if (c > 0)
        {
            g.setColour (Palette::line);
            g.fillRect ((float) px0, (float) waveArea.getY() + (float) c * laneH, (float) (px1 - px0), 1.0f);
        }
        const auto draw = [&] (int x, int64_t l0, int64_t l1, juce::Colour colour)
        {
            if (l1 <= l0)
                return;
            float lo = 0.0f, hi = 0.0f;
            channelPeak (it, c, l0, l1, lo, hi);
            lo = std::clamp (lo * it.gain, -1.0f, 1.0f);
            hi = std::clamp (hi * it.gain, -1.0f, 1.0f);
            const auto top = mid - hi * half, bottom = mid - lo * half;
            g.setColour (colour);
            g.fillRect ((float) x, top, 1.0f, std::max (1.0f, bottom - top));
        };
        const auto inside = base.brighter (0.6f).withAlpha (0.95f * alpha);
        const auto outside = Palette::textQuiet.withAlpha (0.5f);
        for (int x = px0; x < px1; ++x)
        {
            const auto l0 = (int64_t) std::floor (((double) x - x0) * perPixel);
            const auto l1 = std::max<int64_t> (l0 + 1, (int64_t) std::floor (((double) x + 1.0 - x0) * perPixel));
            draw (x, std::max<int64_t> (l0, 0), std::min (l1, it.length), inside);
            draw (x, std::max (l0, -it.offset), std::min<int64_t> (l1, 0), outside);               // revealed by trimming left
            draw (x, std::max (l0, it.length), std::min (l1, n - it.offset), outside);             // ... or right
        }
    }

    // the take starting again (a stretched loop): dashed markers
    if ((double) n * pps >= 6.0)
    {
        g.setColour (Palette::text.withAlpha (0.55f * alpha));
        for (const auto at : SongLayout::repeatPoints (it.length, it.offset, n))
        {
            const auto x = (float) xOf (it.start + at);
            if (x < (float) timeLeft - 1.0f || x > (float) timeRight)
                continue;
            for (float y = (float) waveArea.getY(); y < (float) waveArea.getBottom(); y += 8.0f)
                g.fillRect (x, y, 1.0f, 4.0f);
        }
    }
}

void StemWave::paintEnvelope (juce::Graphics& g, const SongItem& it)
{
    const auto x0 = (float) xOf (it.start), x1 = (float) xOf (it.end());
    const auto w = x1 - x0;
    const auto top = (float) waveArea.getY(), bottom = (float) waveArea.getBottom() - 4.0f;
    const auto gy = gainY (it);
    const auto fi = (float) std::min ((double) it.fadeIn * pps, (double) w);
    const auto fo = (float) std::min ((double) it.fadeOut * pps, (double) w);
    const auto alpha = it.muted ? 0.5f : 1.0f;

    juce::Path line;
    line.startNewSubPath (x0, fi > 0.0f ? bottom : gy);
    if (fi > 0.0f)
    {
        const auto steps = std::max (4, (int) (fi / 3.0f));
        for (int i = 1; i <= steps; ++i)
        {
            const auto t = (float) i / (float) steps;
            line.lineTo (x0 + t * fi, bottom - SongItem::curve (t) * (bottom - gy));
        }
    }
    line.lineTo (x1 - fo, gy);
    if (fo > 0.0f)
    {
        const auto steps = std::max (4, (int) (fo / 3.0f));
        for (int i = 1; i <= steps; ++i)
        {
            const auto t = (float) i / (float) steps;
            line.lineTo (x1 - fo + t * fo, bottom - SongItem::curve (1.0f - t) * (bottom - gy));
        }
    }
    else
        line.lineTo (x1, gy);

    // dim what the envelope takes away
    juce::Path dim = line;
    dim.lineTo (x1, top);
    dim.lineTo (x0, top);
    dim.closeSubPath();
    g.setColour (juce::Colours::black.withAlpha (0.3f));
    g.fillPath (dim);

    const bool gainActive = hover == Part::Gain || drag.part == Part::Gain;
    g.setColour ((gainActive ? Palette::selected : Palette::overdubbing).withAlpha (alpha));
    g.strokePath (line, juce::PathStrokeType (gainActive ? 3.0f : 2.0f));

    // a knob on the flat part says the line can be dragged
    const auto kx = std::clamp ((x0 + fi + x1 - fo) * 0.5f, std::max (x0 + 2.0f, (float) timeLeft + 8.0f), std::min (x1 - 2.0f, (float) timeRight - 8.0f));
    if (kx > x0 + fi && kx < x1 - fo)
    {
        g.setColour (Palette::background);
        g.fillEllipse (kx - 5.0f, gy - 5.0f, 10.0f, 10.0f);
        g.setColour ((gainActive ? Palette::selected : Palette::overdubbing).withAlpha (alpha));
        g.drawEllipse (kx - 5.0f, gy - 5.0f, 10.0f, 10.0f, 2.0f);
    }

    // trim handles at both ends
    const auto base = Palette::track (it.track);
    for (const auto left : { true, false })
    {
        const auto x = left ? x0 : x1;
        const bool lit = (left ? Part::EdgeLeft : Part::EdgeRight) == hover || (left ? Part::EdgeLeft : Part::EdgeRight) == drag.part;
        g.setColour ((lit ? Palette::selected : base.brighter (0.5f)).withAlpha (0.95f * alpha));
        const juce::Rectangle<float> bar (x - (left ? 1.0f : 3.0f), top, 4.0f, (float) waveArea.getHeight());
        g.fillRect (bar);
        g.setColour (Palette::background.withAlpha (0.8f));
        const auto cy = (float) waveArea.getCentreY();
        g.fillRect (bar.getX() + 1.5f, cy - 9.0f, 1.0f, 18.0f);
    }

    // fade handles in the top corners
    for (const auto isIn : { true, false })
    {
        const auto h = fadeHandle (it, isIn);
        if (h.isEmpty())
            continue;
        const bool lit = hover == (isIn ? Part::FadeIn : Part::FadeOut) || drag.part == (isIn ? Part::FadeIn : Part::FadeOut);
        g.setColour (Palette::background);
        g.fillEllipse (h.expanded (1.5f));
        g.setColour ((lit ? Palette::selected : Palette::text).withAlpha (0.9f * alpha));
        g.fillEllipse (h.reduced (2.0f));
    }

    // flags
    g.setFont (uiFont (Type::caption, true));
    auto tagX = std::max (x0, (float) timeLeft) + 22.0f;
    for (const auto& [on, label, colour] : { std::tuple<bool, const char*, juce::Colour> { it.reverse, "REVERSED", Palette::overdubbing },
                                             { it.muted, "MUTED", Palette::muted } })
        if (on && x1 - tagX > 70.0f)
        {
            const auto tw = (float) juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), label) + 12.0f;
            const juce::Rectangle<float> tag (tagX, (float) waveArea.getY() + 28.0f, tw, 14.0f);
            g.setColour (colour.withAlpha (0.9f));
            g.fillRoundedRectangle (tag, 3.0f);
            g.setColour (Palette::background);
            g.drawText (label, tag, juce::Justification::centred, false);
            tagX += tw + 6.0f;
        }

    // the readout of what is being dragged (or the gain line under the mouse)
    if (const auto text = readoutText(); text.isNotEmpty())
    {
        g.setFont (uiFont (Type::small, true));
        const auto tw = (float) juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), text) + 16.0f;
        auto bx = std::clamp ((float) mousePos.x - tw * 0.5f, (float) timeLeft + 2.0f, (float) timeRight - tw - 2.0f);
        auto by = (float) mousePos.y - 30.0f;
        if (by < (float) waveArea.getY() + 2.0f)
            by = (float) mousePos.y + 16.0f;
        const juce::Rectangle<float> badge (bx, by, tw, 20.0f);
        g.setColour (Palette::background.withAlpha (0.92f));
        g.fillRoundedRectangle (badge, 5.0f);
        g.setColour (Palette::line.brighter (0.5f));
        g.drawRoundedRectangle (badge, 5.0f, 1.0f);
        g.setColour (Palette::text);
        g.drawText (text, badge, juce::Justification::centred, false);
    }
}

juce::String StemWave::readoutText() const
{
    const auto* it = song.find (item);
    if (it == nullptr)
        return {};
    const auto rate = std::max (1.0, engine.getSampleRate());
    const auto ms = [rate] (int64_t samples) { return juce::String (juce::roundToInt ((double) samples * 1000.0 / rate)) + " ms"; };
    const auto active = drag.moved ? drag.part : Part::None;
    if (active == Part::Gain || (drag.part == Part::None && hover == Part::Gain))
        return dbText (SongLayout::gainToDb (it->gain));
    if (active == Part::FadeIn)
        return "Fade in " + ms (it->fadeIn);
    if (active == Part::FadeOut)
        return "Fade out " + ms (it->fadeOut);
    if (active == Part::EdgeLeft || active == Part::EdgeRight)
        return "Length " + ms (it->length);
    if (active == Part::Body && drag.slip)
        return "Slip " + juce::String (juce::roundToInt ((double) (it->offset - drag.orig.offset) * 1000.0 / rate)) + " ms";
    return {};
}

void StemWave::paintPlayhead (juce::Graphics& g)
{
    const auto x = (int) std::lround (xOf (playhead));
    shownPlayX = x;
    if (x < timeLeft || x > timeRight)
        return;
    g.setColour (Palette::overdubbing);
    g.fillRect (x, rulerArea.getY(), 2, waveArea.getBottom() - rulerArea.getY());
    juce::Path flag;
    flag.addTriangle ((float) x - 5.0f, (float) rulerArea.getY(), (float) x + 7.0f, (float) rulerArea.getY(), (float) x + 1.0f, (float) rulerArea.getY() + 8.0f);
    g.fillPath (flag);
}

//==============================================================================
void StemWave::mouseDown (const juce::MouseEvent& e)
{
    if (auto* parent = getParentComponent())
        parent->grabKeyboardFocus();   // keys (space, delete, undo) go to the editor
    drag = {};
    mousePos = e.getPosition();
    const auto* it = song.find (item);
    drag.part = partAt (e.position);
    drag.start = e.getPosition();
    if (it != nullptr)
        drag.orig = *it;
    if (e.mods.isPopupMenu())
    {
        drag.part = Part::None;
        return;
    }
    if (drag.part == Part::Ruler || drag.part == Part::Outside || (drag.part == Part::Body && ! e.mods.isAltDown()))
    {
        if (onLocate)
            onLocate (snapped (sampleAt (e.position.x), e.mods.isShiftDown()));
        return;
    }
    drag.slip = drag.part == Part::Body && e.mods.isAltDown();
}

void StemWave::applyDrag (const juce::MouseEvent& e)
{
    const auto& o = drag.orig;
    const auto dx = (int64_t) std::llround ((double) (e.x - drag.start.x) / std::max (1e-9, pps));
    const auto minLen = std::max<int64_t> (1, (int64_t) (4.0 / pps));
    const bool shift = e.mods.isShiftDown();
    auto moved = o;
    switch (drag.part)
    {
        case Part::EdgeLeft:
        {
            const auto newStart = std::clamp<int64_t> (snapped (o.start + dx, shift), 0, o.end() - minLen);
            const auto delta = newStart - o.start;
            moved.start = newStart;
            moved.offset = o.offset + delta;
            moved.length = o.length - delta;
            break;
        }
        case Part::EdgeRight:
            moved.length = std::max (minLen, snapped (o.end() + dx, shift) - o.start);
            break;
        case Part::FadeIn:
            moved.fadeIn = std::clamp<int64_t> (o.fadeIn + dx, 0, o.length - o.fadeOut);
            break;
        case Part::FadeOut:
            moved.fadeOut = std::clamp<int64_t> (o.fadeOut - dx, 0, o.length - o.fadeIn);
            break;
        case Part::Gain:
        {
            auto db = std::round (yToDb ((float) e.y) * 10.0f) / 10.0f;
            if (db <= SongLayout::kMinDb + 0.25f)
                db = SongLayout::kMinDb;
            moved.gain = SongLayout::dbToGain (std::min (db, SongLayout::kMaxDb));
            break;
        }
        case Part::Body:
            if (drag.slip)
                moved.offset = o.offset - dx;   // the picture follows the mouse; the item stays put
            else
                return;
            break;
        case Part::None:
        case Part::Ruler:
        case Part::Outside: return;   // these do not edit
    }
    song.update (moved);
}

void StemWave::mouseDrag (const juce::MouseEvent& e)
{
    mousePos = e.getPosition();
    if (drag.part == Part::Ruler || drag.part == Part::Outside || (drag.part == Part::Body && ! drag.slip))
    {
        if (onLocate)
            onLocate (snapped (sampleAt (e.position.x), e.mods.isShiftDown()));
        return;
    }
    if (drag.part == Part::None)
        return;
    if (! drag.moved)
    {
        if (e.getDistanceFromDragStart() < 3)
            return;
        drag.moved = true;
        drag.gesture = true;
        song.beginGesture();
    }
    applyDrag (e);
    repaint();
}

void StemWave::mouseUp (const juce::MouseEvent&)
{
    if (drag.gesture)
        song.endGesture();
    drag = {};
    repaint();
}

void StemWave::mouseMove (const juce::MouseEvent& e)
{
    mousePos = e.getPosition();
    const auto part = partAt (e.position);
    if (part != hover || part == Part::Gain)
    {
        hover = part;
        repaint();
    }
    switch (part)
    {
        case Part::EdgeLeft:
        case Part::EdgeRight: setMouseCursor (juce::MouseCursor::LeftRightResizeCursor); break;
        case Part::FadeIn:
        case Part::FadeOut:   setMouseCursor (juce::MouseCursor::PointingHandCursor); break;
        case Part::Gain:      setMouseCursor (juce::MouseCursor::UpDownResizeCursor); break;
        case Part::None:
        case Part::Ruler:
        case Part::Outside:
        case Part::Body:      setMouseCursor (juce::MouseCursor::NormalCursor); break;
    }
}

void StemWave::mouseExit (const juce::MouseEvent&)
{
    if (hover != Part::None)
    {
        hover = Part::None;
        repaint();
    }
}

void StemWave::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (partAt (e.position) == Part::Gain)
        if (const auto* it = song.find (item))
        {
            auto copy = *it;
            copy.gain = 1.0f;   // back to 0 dB
            song.update (copy);
        }
}

void StemWave::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (e.mods.isCommandDown() || e.mods.isCtrlDown())
    {
        setZoom (pps * std::exp ((double) (w.deltaY != 0.0f ? w.deltaY : w.deltaX) * 1.2), (double) e.x);
        return;
    }
    const auto d = w.deltaX != 0.0f ? w.deltaX : w.deltaY;
    if (d != 0.0f && pps > 0.0)
        scrollTo (viewStart - (int64_t) ((double) d * 600.0 / pps));
}

void StemWave::mouseMagnify (const juce::MouseEvent& e, float scaleFactor)
{
    if (scaleFactor > 0.0f)
        setZoom (pps * (double) scaleFactor, (double) e.x);
}
} // namespace lm
