// A loop printed through effects, off the audio thread: the loops an older project recorded dry
// (ProjectMigration), and a loop heard through its Playback FX that is copied to where they do not
// follow it (SceneMerge, SongModel).

#include "Engine.h"

#include <algorithm>

namespace lm
{
bool Engine::renderPrint (const PrintSource& source, std::vector<float>& outLeft, std::vector<float>& outRight)
{
    const auto length = source.length;
    if (source.left == nullptr || length <= 0 || source.rate <= 0.0)
        return false;
    const auto* dryRight = source.right != nullptr ? source.right : source.left;
    FxState stack;
    stack.count = std::min ((int) source.stack.size(), kMaxFxSlots);
    for (int i = 0; i < stack.count; ++i)
        stack.slots[(size_t) i] = source.stack[(size_t) i];

    MixerFxPlayback rack;
    rack.prepare (source.rate, kChunk);
    rack.setHostTempo (source.bpm);
    if (source.inserts != nullptr)
        source.inserts->setHostTempo (source.bpm);
    // The rack starts from silence: passes of the loop first, so its tails wrap the seam and an
    // amp's leveller has settled, then the one that is kept.
    const auto preRoll = std::max<int64_t> (1, (int64_t) std::ceil (source.preRollSeconds * source.rate / (double) length));
    const auto* points = source.points.data();
    const auto pointCount = (int) source.points.size();
    std::vector<float> left ((size_t) length), right ((size_t) length);
    std::array<float, kChunk> l {}, r {};

    const auto renderPart = [&rack, &l, &r, inserts = source.inserts] (int from, int to)
    {
        float* channels[] { l.data() + from, r.data() + from };
        if (inserts != nullptr)
            rack.processWithInserts (channels, 2, to - from, inserts);
        else
            rack.process (channels, 2, to - from);
    };
    for (int64_t pass = 0; pass <= preRoll; ++pass)
        for (int64_t start = 0; start < length; start += kChunk)
        {
            const auto n = (int) std::min<int64_t> (kChunk, length - start);
            for (int i = 0; i < n; ++i)
            {
                l[(size_t) i] = source.left[start + i] * source.gain;
                r[(size_t) i] = dryRight[start + i] * source.gain;
            }
            if (pointCount == 0)
            {
                rack.setState (stack);
                renderPart (0, n);
            }
            else
            {
                int from = 0;
                while (from < n)
                {
                    const auto at = start + from;
                    const auto next = std::upper_bound (points, points + pointCount, at, [] (int64_t phase, const FxAutomationPoint& point)
                    {
                        return phase < point.sample;
                    });
                    const auto current = (int) (next - points) - 1;
                    const auto to = next != points + pointCount ? (int) std::clamp<int64_t> (next->sample - start, from + 1, n) : n;
                    rack.setState (current >= 0 ? points[current].state : FxState {});
                    renderPart (from, to);
                    from = to;
                }
            }
            if (pass == preRoll)
            {
                std::copy_n (l.data(), n, left.data() + start);
                std::copy_n (r.data(), n, right.data() + start);
            }
        }
    outLeft = std::move (left);
    outRight = std::move (right);
    return true;
}

struct Engine::OverridePrint
{
    std::vector<float> left, right;   // copies: the live buffer is never touched again
    PrintSource source;
};

std::shared_ptr<Engine::OverridePrint> Engine::beginOverridePrint (int track, int scene)
{
    if (! isCell (track, scene))
        return nullptr;
    const auto& state = cell (track, scene);   // the loop sounds as in its own scene
    const auto* stack = state.playbackOn.load() ? static_cast<const MixerFxStack*> (state.playback.owned.get()) : nullptr;
    ClipSnapshot snap;
    if (stack == nullptr || ! readClip (track, scene, snap) || snap.audio == nullptr || snap.length <= 0)
        return nullptr;

    auto print = std::make_shared<OverridePrint>();
    const auto length = (size_t) snap.length;
    print->left.assign (snap.audio->channel (0), snap.audio->channel (0) + length);
    if (snap.channels > 1)
        print->right.assign (snap.audio->channel (1), snap.audio->channel (1) + length);
    auto& source = print->source;
    source.left = print->left.data();
    source.right = snap.channels > 1 ? print->right.data() : nullptr;
    source.length = snap.length;
    source.gain = 1.0f / (float) std::max (1, snap.layerCount);
    source.rate = sampleRateAtomic.load() > 0.0 ? sampleRateAtomic.load() : 48000.0;
    // (the tempo of its own scene, whichever scene is active)
    const auto& ts = transport();
    source.bpm = ts.bpm.load();
    if (const auto sceneLength = ts.sceneLength[(size_t) scene].load(); ts.mode.load() == (int) LoopMode::Free && sceneLength > 0)
        source.bpm = TempoGrid::freeTempo (source.rate, sceneLength, ts.sceneBpm[(size_t) scene].load(),
                                           ts.numerator.load(), ts.denominator.load());
    source.stack = stack->currentConfig();
    source.preRollSeconds = config.printPreRollSeconds;
    return print;
}

bool Engine::finishOverridePrint (const OverridePrint& print, std::vector<float>& outLeft, std::vector<float>& outRight)
{
    return renderPrint (print.source, outLeft, outRight);
}

bool Engine::renderOverridePrint (int track, int scene, std::vector<float>& outLeft, std::vector<float>& outRight)
{
    const auto print = beginOverridePrint (track, scene);
    return print != nullptr && finishOverridePrint (*print, outLeft, outRight);
}
} // namespace lm
