#include "AllocGuard.h"
#include "engine/NamModel.h"

#include <juce_core/juce_core.h>

#include <chrono>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

namespace
{
using namespace lm;

/** Deterministic weights in [-scale, scale]. */
struct Rng
{
    uint32_t s = 12345u;
    double next (double scale = 0.4)
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return scale * ((double) s / 4294967295.0 * 2.0 - 1.0);
    }
};

double refActivate (const juce::String& type, double slope, double v)
{
    if (type == "Tanh")
        return std::tanh (v);
    if (type == "ReLU")
        return v > 0.0 ? v : 0.0;
    if (type == "LeakyReLU")
        return v > 0.0 ? v : slope * v;
    if (type == "Sigmoid")
        return 1.0 / (1.0 + std::exp (-v));
    if (type == "Hardtanh")
        return std::clamp (v, -1.0, 1.0);
    return v;
}

double refSigmoid (double v) { return 1.0 / (1.0 + std::exp (-v)); }

/** Independent slow WaveNet in NAM's natural indexing (W[o][i][k]), full histories, double. */
struct RefWaveNet
{
    struct Layer
    {
        int kernel = 3, dilation = 1;
        juce::String act = "Tanh";
        double slope = 0.01;
        bool gated = false;
        std::vector<double> conv, convBias, mixin, w1x1, b1x1;   // conv [o][i][k]
        std::vector<std::vector<double>> history;
    };
    struct Array
    {
        int in = 1, channels = 2, bottleneck = 2, headOut = 1, headKernel = 1;
        bool headBias = false;
        std::vector<double> rechannel;                 // [o][i]
        std::vector<Layer> layers;
        std::vector<double> head, headB;               // [o][i][k]
        std::vector<std::vector<double>> headHistory;
    };
    bool a2 = false;
    std::vector<Array> arrays;
    double headScale = 0.7;

    void randomise (Rng& rng)
    {
        for (auto& a : arrays)
        {
            a.rechannel.resize ((size_t) (a.channels * a.in));
            for (auto& v : a.rechannel) v = rng.next (0.8);
            for (auto& l : a.layers)
            {
                const auto z = l.gated ? 2 * a.bottleneck : a.bottleneck;
                l.conv.resize ((size_t) (z * a.channels * l.kernel));
                for (auto& v : l.conv) v = rng.next();
                l.convBias.resize ((size_t) z);
                for (auto& v : l.convBias) v = rng.next (0.2);
                l.mixin.resize ((size_t) z);
                for (auto& v : l.mixin) v = rng.next (0.8);
                l.w1x1.resize ((size_t) (a.channels * a.bottleneck));
                for (auto& v : l.w1x1) v = rng.next();
                l.b1x1.resize ((size_t) a.channels);
                for (auto& v : l.b1x1) v = rng.next (0.2);
            }
            a.head.resize ((size_t) (a.headOut * a.bottleneck * a.headKernel));
            for (auto& v : a.head) v = rng.next();
            a.headB.assign ((size_t) a.headOut, 0.0);
            if (a.headBias)
                for (auto& v : a.headB) v = rng.next (0.2);
        }
    }

    juce::var toJson() const
    {
        juce::Array<juce::var> weights, layerConfigs;
        for (const auto& a : arrays)
        {
            for (const auto v : a.rechannel) weights.add (v);
            juce::Array<juce::var> dilations, kernels, acts, gating, secondary;
            for (const auto& l : a.layers)
            {
                for (const auto v : l.conv) weights.add (v);
                for (const auto v : l.convBias) weights.add (v);
                for (const auto v : l.mixin) weights.add (v);
                for (const auto v : l.w1x1) weights.add (v);
                for (const auto v : l.b1x1) weights.add (v);
                dilations.add (l.dilation);
                kernels.add (l.kernel);
                auto* act = new juce::DynamicObject();
                act->setProperty ("type", l.act);
                if (l.act == "LeakyReLU")
                    act->setProperty ("negative_slope", l.slope);
                acts.add (juce::var (act));
                gating.add ("none");
                secondary.add (juce::var());
            }
            for (const auto v : a.head) weights.add (v);
            if (a.headBias)
                for (const auto v : a.headB) weights.add (v);

            auto* c = new juce::DynamicObject();
            c->setProperty ("input_size", a.in);
            c->setProperty ("condition_size", 1);
            c->setProperty ("channels", a.channels);
            c->setProperty ("dilations", dilations);
            if (a2)
            {
                c->setProperty ("bottleneck", a.bottleneck);
                c->setProperty ("kernel_sizes", kernels);
                c->setProperty ("activation", acts);
                c->setProperty ("gating_mode", gating);
                c->setProperty ("secondary_activation", secondary);
                auto* head = new juce::DynamicObject();
                head->setProperty ("bias", a.headBias);
                head->setProperty ("kernel_size", a.headKernel);
                head->setProperty ("out_channels", a.headOut);
                c->setProperty ("head", juce::var (head));
                auto* off = new juce::DynamicObject();
                off->setProperty ("active", false);
                off->setProperty ("groups", 1);
                c->setProperty ("head1x1", juce::var (off));
                c->setProperty ("conv_pre_film", juce::var (off));
                auto* on = new juce::DynamicObject();
                on->setProperty ("active", true);
                on->setProperty ("groups", 1);
                c->setProperty ("layer1x1", juce::var (on));
                c->setProperty ("groups_input", 1);
            }
            else
            {
                c->setProperty ("kernel_size", a.layers.front().kernel);
                c->setProperty ("activation", a.layers.front().act);
                c->setProperty ("gated", a.layers.front().gated);
                c->setProperty ("head_size", a.headOut);
                c->setProperty ("head_bias", a.headBias);
            }
            layerConfigs.add (juce::var (c));
        }
        weights.add (headScale);
        auto* config = new juce::DynamicObject();
        config->setProperty ("layers", layerConfigs);
        config->setProperty ("head", juce::var());
        config->setProperty ("head_scale", headScale);
        auto* model = new juce::DynamicObject();
        model->setProperty ("version", a2 ? "0.7.0" : "0.5.4");
        model->setProperty ("architecture", "WaveNet");
        model->setProperty ("config", juce::var (config));
        model->setProperty ("weights", weights);
        model->setProperty ("sample_rate", 48000);
        return juce::var (model);
    }

    static std::vector<double> at (const std::vector<std::vector<double>>& h, long index, size_t size)
    {
        return index >= 0 ? h[(size_t) index] : std::vector<double> (size, 0.0);
    }

    double step (double x)
    {
        std::vector<double> input { x }, headAccum, headOut;
        for (size_t ai = 0; ai < arrays.size(); ++ai)
        {
            auto& a = arrays[ai];
            std::vector<double> res ((size_t) a.channels, 0.0);
            for (int o = 0; o < a.channels; ++o)
                for (int i = 0; i < a.in; ++i)
                    res[(size_t) o] += a.rechannel[(size_t) (o * a.in + i)] * input[(size_t) i];
            headAccum = ai == 0 ? std::vector<double> ((size_t) a.bottleneck, 0.0) : headOut;
            for (auto& l : a.layers)
            {
                l.history.push_back (res);
                const auto t = (long) l.history.size() - 1;
                const auto rows = l.gated ? 2 * a.bottleneck : a.bottleneck;
                std::vector<double> z ((size_t) rows);
                for (int o = 0; o < rows; ++o)
                {
                    double sum = l.convBias[(size_t) o] + l.mixin[(size_t) o] * x;
                    for (int i = 0; i < a.channels; ++i)
                        for (int k = 0; k < l.kernel; ++k)
                            sum += l.conv[(size_t) ((o * a.channels + i) * l.kernel + k)]
                                   * at (l.history, t - l.dilation * (l.kernel - 1 - k), (size_t) a.channels)[(size_t) i];
                    z[(size_t) o] = sum;
                }
                std::vector<double> act ((size_t) a.bottleneck);
                for (int o = 0; o < a.bottleneck; ++o)
                {
                    act[(size_t) o] = refActivate (l.act, l.slope, z[(size_t) o]);
                    if (l.gated)
                        act[(size_t) o] *= refSigmoid (z[(size_t) (o + a.bottleneck)]);
                    headAccum[(size_t) o] += act[(size_t) o];
                }
                for (int o = 0; o < a.channels; ++o)
                {
                    double sum = l.b1x1[(size_t) o];
                    for (int i = 0; i < a.bottleneck; ++i)
                        sum += l.w1x1[(size_t) (o * a.bottleneck + i)] * act[(size_t) i];
                    res[(size_t) o] += sum;
                }
            }
            a.headHistory.push_back (headAccum);
            const auto t = (long) a.headHistory.size() - 1;
            headOut.assign ((size_t) a.headOut, 0.0);
            for (int o = 0; o < a.headOut; ++o)
            {
                double sum = a.headB[(size_t) o];
                for (int i = 0; i < a.bottleneck; ++i)
                    for (int k = 0; k < a.headKernel; ++k)
                        sum += a.head[(size_t) ((o * a.bottleneck + i) * a.headKernel + k)]
                               * at (a.headHistory, t - (a.headKernel - 1 - k), (size_t) a.bottleneck)[(size_t) i];
                headOut[(size_t) o] = sum;
            }
            input = res;
        }
        return headScale * headOut[0];
    }
};

/** Independent slow LSTM (PyTorch gate order i, f, g, o). */
struct RefLstm
{
    int layers = 2, hidden = 3;
    struct Layer { int in; std::vector<double> w, b, h, c; };
    std::vector<Layer> cells;
    std::vector<double> head;
    double headBias = 0.1;

    void build (Rng& rng)
    {
        cells.clear();
        for (int l = 0; l < layers; ++l)
        {
            Layer cell;
            cell.in = l == 0 ? 1 : hidden;
            cell.w.resize ((size_t) (4 * hidden * (cell.in + hidden)));
            for (auto& v : cell.w) v = rng.next (0.6);
            cell.b.resize ((size_t) (4 * hidden));
            for (auto& v : cell.b) v = rng.next (0.3);
            cell.h.resize ((size_t) hidden);
            for (auto& v : cell.h) v = rng.next (0.3);
            cell.c.resize ((size_t) hidden);
            for (auto& v : cell.c) v = rng.next (0.3);
            cells.push_back (cell);
        }
        head.resize ((size_t) hidden);
        for (auto& v : head) v = rng.next (0.8);
    }

    juce::var toJson() const
    {
        juce::Array<juce::var> weights;
        for (const auto& cell : cells)
        {
            for (const auto v : cell.w) weights.add (v);
            for (const auto v : cell.b) weights.add (v);
            for (const auto v : cell.h) weights.add (v);
            for (const auto v : cell.c) weights.add (v);
        }
        for (const auto v : head) weights.add (v);
        weights.add (headBias);
        auto* config = new juce::DynamicObject();
        config->setProperty ("num_layers", layers);
        config->setProperty ("input_size", 1);
        config->setProperty ("hidden_size", hidden);
        auto* model = new juce::DynamicObject();
        model->setProperty ("version", "0.5.4");
        model->setProperty ("architecture", "LSTM");
        model->setProperty ("config", juce::var (config));
        model->setProperty ("weights", weights);
        return juce::var (model);
    }

    double step (double x)
    {
        std::vector<double> input { x };
        for (auto& cell : cells)
        {
            std::vector<double> xh = input;
            xh.insert (xh.end(), cell.h.begin(), cell.h.end());
            std::vector<double> g ((size_t) (4 * hidden));
            for (size_t r = 0; r < g.size(); ++r)
            {
                double sum = cell.b[r];
                for (size_t k = 0; k < xh.size(); ++k)
                    sum += cell.w[r * xh.size() + k] * xh[k];
                g[r] = sum;
            }
            for (int i = 0; i < hidden; ++i)
            {
                const auto ig = refSigmoid (g[(size_t) i]), fg = refSigmoid (g[(size_t) (hidden + i)]);
                const auto gg = std::tanh (g[(size_t) (2 * hidden + i)]), og = refSigmoid (g[(size_t) (3 * hidden + i)]);
                cell.c[(size_t) i] = fg * cell.c[(size_t) i] + ig * gg;
                cell.h[(size_t) i] = og * std::tanh (cell.c[(size_t) i]);
            }
            input = cell.h;
        }
        double y = headBias;
        for (int i = 0; i < hidden; ++i)
            y += head[(size_t) i] * input[(size_t) i];
        return y;
    }
};

RefWaveNet makeA1()
{
    RefWaveNet net;
    RefWaveNet::Array a0;
    a0.in = 1; a0.channels = 3; a0.bottleneck = 3; a0.headOut = 2; a0.headBias = false;
    for (const auto d : { 1, 2, 4 })
    {
        RefWaveNet::Layer l;
        l.kernel = 3; l.dilation = d; l.gated = true; l.act = "Tanh";
        a0.layers.push_back (l);
    }
    RefWaveNet::Array a1;
    a1.in = 3; a1.channels = 2; a1.bottleneck = 2; a1.headOut = 1; a1.headBias = true;
    for (const auto d : { 1, 3 })
    {
        RefWaveNet::Layer l;
        l.kernel = 3; l.dilation = d; l.gated = false; l.act = "Tanh";
        a1.layers.push_back (l);
    }
    net.arrays = { a0, a1 };
    Rng rng;
    net.randomise (rng);
    return net;
}

RefWaveNet makeA2 (bool twoArrays)
{
    RefWaveNet net;
    net.a2 = true;
    RefWaveNet::Array a0;
    a0.in = 1; a0.channels = 4; a0.bottleneck = 3; a0.headOut = twoArrays ? 2 : 1; a0.headKernel = 4; a0.headBias = true;
    const int kernels[] { 3, 5, 2 }, dilations[] { 1, 2, 5 };
    const char* acts[] { "LeakyReLU", "Tanh", "ReLU" };
    for (int i = 0; i < 3; ++i)
    {
        RefWaveNet::Layer l;
        l.kernel = kernels[i]; l.dilation = dilations[i]; l.act = acts[i]; l.slope = 0.05;
        a0.layers.push_back (l);
    }
    net.arrays = { a0 };
    if (twoArrays)
    {
        RefWaveNet::Array a1;
        a1.in = 4; a1.channels = 2; a1.bottleneck = 2; a1.headOut = 1; a1.headKernel = 3; a1.headBias = false;
        RefWaveNet::Layer l;
        l.kernel = 2; l.dilation = 3; l.act = "Sigmoid";
        a1.layers.push_back (l);
        net.arrays.push_back (a1);
    }
    Rng rng { 777u };
    net.randomise (rng);
    return net;
}

std::vector<float> testSignal (int n)
{
    std::vector<float> x ((size_t) n);
    Rng rng { 99u };
    for (int i = 0; i < n; ++i)
        x[(size_t) i] = (float) (0.5 * std::sin (0.03 * i) + 0.3 * rng.next (1.0));
    return x;
}

juce::File localTwinReverb()
{
    return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
        .getChildFile ("LoopMind").getChildFile ("Models").getChildFile ("73 Twin Reverb V 555 DI 2.nam");
}

class NamModelTest : public juce::UnitTest
{
public:
    NamModelTest() : juce::UnitTest ("NamModel", "Mixer FX") {}

    template <typename Ref>
    void compare (const juce::String& name, const juce::var& json, Ref& reference, int prewarm)
    {
        juce::String error;
        const auto model = parseNamModel (json, error);
        expect (model != nullptr, name + ": " + error);
        if (model == nullptr)
            return;
        for (int i = 0; i < prewarm; ++i)
            reference.step (0.0);

        NamRunner runner;
        runner.prepare (namStateFloats (*model));
        expect (runner.bind (model.get()), name);
        const auto input = testSignal (1500);
        std::vector<float> output (input.size());
        const auto before = allocguard::count();
        for (size_t offset = 0; offset < input.size(); offset += 32)
        {
            allocguard::Scope guard;
            const auto n = (int) std::min<size_t> (32, input.size() - offset);
            runner.process (input.data() + offset, output.data() + offset, n);
        }
        expectEquals (allocguard::count() - before, 0LL, name + " allocates");
        double worst = 0.0;
        for (size_t i = 0; i < input.size(); ++i)
            worst = std::max (worst, std::abs ((double) output[i] - reference.step ((double) input[i])));
        expectLessThan (worst, 1.0e-4, name + " differs from the reference");
        expect (std::all_of (output.begin(), output.end(), [] (float v) { return std::isfinite (v); }), name);

        NamRunner small;
        small.prepare (namStateFloats (*model) - 1);
        expect (! small.bind (model.get()), name + ": bind with too little capacity");
        expect (! small.bound());
    }

    void runTest() override
    {
        beginTest ("A1 WaveNet (gated and ungated arrays) matches a reference implementation");
        {
            auto ref = makeA1();
            const auto json = ref.toJson();
            compare ("A1", json, ref, 4096);
        }

        beginTest ("A2 WaveNet (bottleneck, per-layer kernels and activations, conv head) matches the reference");
        for (const auto two : { false, true })
        {
            auto ref = makeA2 (two);
            const auto json = ref.toJson();
            compare (two ? "A2 two arrays" : "A2", json, ref, 4096);
        }

        beginTest ("LSTM matches the reference");
        {
            RefLstm ref;
            Rng rng { 4242u };
            ref.build (rng);
            const auto json = ref.toJson();
            compare ("LSTM", json, ref, 4096);
        }

        beginTest ("SlimmableContainer runs its largest submodel");
        {
            auto big = makeA1();
            auto smallNet = makeA2 (false);
            auto* container = new juce::DynamicObject();
            juce::Array<juce::var> subs;
            for (const auto& [value, net] : { std::pair { 0.5, &smallNet }, std::pair { 1.0, &big } })
            {
                auto* sub = new juce::DynamicObject();
                sub->setProperty ("max_value", value);
                sub->setProperty ("model", net->toJson());
                subs.add (juce::var (sub));
            }
            auto* config = new juce::DynamicObject();
            config->setProperty ("submodels", subs);
            container->setProperty ("version", "0.7.0");
            container->setProperty ("architecture", "SlimmableContainer");
            container->setProperty ("config", juce::var (config));
            container->setProperty ("weights", juce::Array<juce::var>());
            auto* meta = new juce::DynamicObject();
            meta->setProperty ("loudness", -16.5);
            container->setProperty ("metadata", juce::var (meta));
            container->setProperty ("sample_rate", 48000);
            const juce::var json (container);
            compare ("Slimmable", json, big, 4096);
            juce::String error;
            if (const auto model = parseNamModel (json, error))
            {
                expectWithinAbsoluteError (namLoudnessDb (*model), -16.5f, 1.0e-4f);
                expectEquals (namSampleRate (*model), 48000.0);
                expect (namArchitecture (*model).contains ("A1"));
            }
        }

        beginTest ("wrong weight counts, unknown architectures and bad JSON are rejected cleanly");
        {
            auto ref = makeA2 (false);
            auto json = ref.toJson();
            auto* weights = json.getProperty ("weights", {}).getArray();
            weights->removeLast();
            juce::String error;
            expect (parseNamModel (json, error) == nullptr);
            expect (error.contains ("weight count"), error);
            weights->add (0.0);
            weights->add (0.0);
            expect (parseNamModel (json, error) == nullptr);

            auto* odd = new juce::DynamicObject();
            odd->setProperty ("architecture", "Transformer");
            expect (parseNamModel (juce::var (odd), error) == nullptr);
            expect (parseNamModel (juce::var ("nonsense"), error) == nullptr);

            const auto file = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("LoopMindBad.nam");
            file.replaceWithText ("{ not json");
            expect (loadNamModel (file, error) == nullptr);
            file.deleteFile();
        }

        beginTest ("the library loads a folder of .nam files and finds them by file-name id");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindNam_" + juce::Uuid().toString());
            folder.createDirectory();
            auto ref = makeA2 (true);
            folder.getChildFile ("Test Amp.nam").replaceWithText (juce::JSON::toString (ref.toJson()));
            folder.getChildFile ("Broken.nam").replaceWithText ("{}");
            auto& library = NamLibrary::instance();
            library.setFolder (folder);
            library.scan();
            const auto id = NamLibrary::idForName ("Test Amp.nam");
            expect (id != 0 && id <= 0xffffffu);
            expect (library.find (id) != nullptr);
            expectEquals (library.nameFor (id), juce::String ("Test Amp.nam"));
            expectEquals ((int) library.list().size(), 1);
            expectEquals (library.errors().size(), 1);
            expect (library.maxStateFloats() >= namStateFloats (*library.find (id)));
            library.scan();   // unchanged: cheap, same model
            expectEquals ((int) library.list().size(), 1);
            library.setFolder (juce::File());
            folder.deleteRecursively();
        }

        beginTest ("the local TONE3000 Twin Reverb model (A2 SlimmableContainer) plays clean");
        {
            const auto file = localTwinReverb();
            if (! file.existsAsFile())
            {
                logMessage ("  (skipped: " + file.getFullPathName() + " is not on this machine)");
            }
            else
            {
                juce::String error;
                const auto model = loadNamModel (file, error);
                expect (model != nullptr, error);
                if (model != nullptr)
                {
                    logMessage ("  " + namArchitecture (*model) + ", " + juce::String (namStateFloats (*model)) + " state floats, loudness "
                                + juce::String (namLoudnessDb (*model), 1) + " dB, " + juce::String (namSampleRate (*model)) + " Hz");
                    expect (namArchitecture (*model).contains ("A2"));
                    NamRunner runner;
                    runner.prepare (namStateFloats (*model));
                    expect (runner.bind (model.get()));
                    constexpr double rate = 48000.0;
                    std::vector<float> x ((size_t) rate);
                    for (size_t i = 0; i < x.size(); ++i)
                        x[i] = 0.1f * (float) std::sin (2.0 * std::numbers::pi * 220.0 * (double) i / rate);
                    std::vector<float> y (x.size());
                    for (size_t offset = 0; offset < x.size(); offset += 32)
                        runner.process (x.data() + offset, y.data() + offset, 32);
                    expect (std::all_of (y.begin(), y.end(), [] (float v) { return std::isfinite (v); }));
                    double fundamental = 0.0, harmonics = 0.0, rms = 0.0;
                    for (int h = 1; h <= 10; ++h)
                    {
                        std::complex<double> bin {};
                        for (size_t i = y.size() / 2; i < y.size(); ++i)
                            bin += (double) y[i] * std::polar (1.0, -2.0 * std::numbers::pi * 220.0 * h * (double) i / rate);
                        (h == 1 ? fundamental : harmonics) += std::norm (bin);
                    }
                    for (size_t i = y.size() / 2; i < y.size(); ++i)
                        rms += (double) y[i] * y[i];
                    rms = std::sqrt (rms / (double) (y.size() / 2));
                    const auto thd = std::sqrt (harmonics / std::max (1.0e-30, fundamental));
                    logMessage ("  -20 dBFS 220 Hz sine: output " + juce::String (20.0 * std::log10 (rms + 1.0e-12) + 3.01, 1)
                                + " dBFS (sine-equivalent peak), THD " + juce::String (100.0 * thd, 2) + " %");
                    expectGreaterThan (rms, 1.0e-4);
                    expectLessThan (thd, 0.10);
                }
            }
        }
    }
};

/** Judges processor time, so it is a case of its own: ctest runs it alone, in quiet time (CMakeLists.txt). */
class NamCpuTest : public juce::UnitTest
{
public:
    NamCpuTest() : juce::UnitTest ("NamCpu", "LoopMind") {}

    void runTest() override
    {
        beginTest ("the local TONE3000 Twin Reverb model runs at 3x real time or better");
        const auto file = localTwinReverb();
        if (! file.existsAsFile())
        {
            logMessage ("  (skipped: " + file.getFullPathName() + " is not on this machine)");
            return;
        }
        juce::String error;
        const auto model = loadNamModel (file, error);
        expect (model != nullptr, error);
        if (model == nullptr)
            return;
        NamRunner runner;
        runner.prepare (namStateFloats (*model));
        expect (runner.bind (model.get()));

        // 5 s of audio in 32-sample blocks, one channel, after a second to warm up.
        constexpr double rate = 48000.0;
        std::vector<float> audio ((size_t) (rate * 5.0));
        for (size_t i = 0; i < audio.size(); ++i)
            audio[i] = 0.1f * (float) std::sin (2.0 * std::numbers::pi * 220.0 * (double) i / rate);
        auto warm = std::vector<float> (audio.begin(), audio.begin() + (int) rate);
        for (size_t offset = 0; offset < warm.size(); offset += 32)
            runner.process (warm.data() + offset, warm.data() + offset, 32);
        const auto begin = std::chrono::steady_clock::now();
        for (size_t offset = 0; offset < audio.size(); offset += 32)
            runner.process (audio.data() + offset, audio.data() + offset, 32);
        const auto seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - begin).count();
        logMessage ("  realtime factor (32-sample blocks, one channel): " + juce::String (5.0 / seconds, 1) + "x");
        expectGreaterThan (5.0 / seconds, 3.0);
    }
};

NamModelTest namModelTest;
NamCpuTest namCpuTest;
} // namespace
