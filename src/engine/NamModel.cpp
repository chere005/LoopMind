#include "NamModel.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#if defined(_M_X64) || defined(__SSE2__)
 #include <immintrin.h>
#endif
#if defined(_M_X64)
 #include <intrin.h>
#endif

namespace lm
{
namespace
{
enum class Act { Identity, Tanh, HardTanh, ReLU, LeakyReLU, Sigmoid, SiLU, Softsign };

float sigmoid (float v) noexcept { return 1.0f / (1.0f + std::exp (-v)); }

float activate (Act act, float slope, float v) noexcept
{
    switch (act)
    {
        case Act::Identity:  return v;
        case Act::Tanh:      return std::tanh (v);
        case Act::HardTanh:  return std::clamp (v, -1.0f, 1.0f);
        case Act::ReLU:      return v > 0.0f ? v : 0.0f;
        case Act::LeakyReLU: return v > 0.0f ? v : slope * v;
        case Act::Sigmoid:   return sigmoid (v);
        case Act::SiLU:      return v * sigmoid (v);
        case Act::Softsign:  return v / (1.0f + std::abs (v));
    }
    return v;
}

size_t nextPowerOfTwo (size_t n) noexcept
{
    size_t p = 1;
    while (p < n)
        p <<= 1;
    return p;
}

/** y (+)= sum over taps of W[tap] x[tap], W stored [tap][in][out]. A fixed output count lets
    the compiler keep the accumulators in registers and vectorise. `taps` input vectors are
    found through `input (tap)`. */
template <int Out, typename Input>
void accumulateFixed (float* y, const float* bias, const float* weights, int in, int taps, Input input) noexcept
{
    float acc[Out];
    for (int o = 0; o < Out; ++o)
        acc[o] = bias != nullptr ? bias[o] : 0.0f;
    for (int k = 0; k < taps; ++k)
    {
        const float* x = input (k);
        for (int j = 0; j < in; ++j, weights += Out)
        {
            const auto v = x[j];
            for (int o = 0; o < Out; ++o)
                acc[o] += weights[o] * v;
        }
    }
    for (int o = 0; o < Out; ++o)
        y[o] = acc[o];
}

#if defined(_M_X64) || defined(__SSE2__)
/** SSE version for output counts that are a multiple of four (accumulators in registers).
    Inputs alternate between two independent accumulator sets, summed at the end: a single
    chain is bound by the add latency (one dependent add per ~4 cycles), not the arithmetic. */
template <int Out, typename Input>
void accumulateSse (float* y, const float* bias, const float* weights, int in, int taps, Input input) noexcept
{
    static_assert (Out % 4 == 0);
    constexpr int lanes = Out / 4;
    __m128 a[lanes], b[lanes];
    for (int q = 0; q < lanes; ++q)
    {
        a[q] = bias != nullptr ? _mm_loadu_ps (bias + 4 * q) : _mm_setzero_ps();
        b[q] = _mm_setzero_ps();
    }
    for (int k = 0; k < taps; ++k)
    {
        const float* x = input (k);
        int j = 0;
        for (; j + 1 < in; j += 2, weights += 2 * Out)
        {
            const auto v0 = _mm_set1_ps (x[j]);
            const auto v1 = _mm_set1_ps (x[j + 1]);
            for (int q = 0; q < lanes; ++q)
            {
                a[q] = _mm_add_ps (a[q], _mm_mul_ps (_mm_loadu_ps (weights + 4 * q), v0));
                b[q] = _mm_add_ps (b[q], _mm_mul_ps (_mm_loadu_ps (weights + Out + 4 * q), v1));
            }
        }
        if (j < in)
        {
            const auto v = _mm_set1_ps (x[j]);
            for (int q = 0; q < lanes; ++q)
                a[q] = _mm_add_ps (a[q], _mm_mul_ps (_mm_loadu_ps (weights + 4 * q), v));
            weights += Out;
        }
    }
    for (int q = 0; q < lanes; ++q)
        _mm_storeu_ps (y + 4 * q, _mm_add_ps (a[q], b[q]));
}

/** One output (e.g. a conv head): dot products, four inputs at a time in two accumulators. */
template <typename Input>
void accumulateSseSingle (float* y, const float* bias, const float* weights, int in, int taps, Input input) noexcept
{
    auto a = _mm_setzero_ps(), b = _mm_setzero_ps();
    float tail = bias != nullptr ? bias[0] : 0.0f;
    const auto vectorIn = in & ~3;
    for (int k = 0; k < taps; ++k, weights += in)
    {
        const float* x = input (k);
        int j = 0;
        for (; j + 7 < vectorIn; j += 8)
        {
            a = _mm_add_ps (a, _mm_mul_ps (_mm_loadu_ps (weights + j), _mm_loadu_ps (x + j)));
            b = _mm_add_ps (b, _mm_mul_ps (_mm_loadu_ps (weights + j + 4), _mm_loadu_ps (x + j + 4)));
        }
        for (; j < vectorIn; j += 4)
            a = _mm_add_ps (a, _mm_mul_ps (_mm_loadu_ps (weights + j), _mm_loadu_ps (x + j)));
        for (; j < in; ++j)
            tail += weights[j] * x[j];
    }
    alignas (16) float sum[4];
    _mm_store_ps (sum, _mm_add_ps (a, b));
    y[0] = tail + (sum[0] + sum[1]) + (sum[2] + sum[3]);
}
 #define LM_NAM_SSE(N) return accumulateSse<N> (y, bias, weights, in, taps, input)
#else
 #define LM_NAM_SSE(N) return accumulateFixed<N> (y, bias, weights, in, taps, input)
#endif

#if defined(_M_X64)
/** AVX2 + FMA kernels (eight outputs per register, fused multiply-add), used when the CPU
    has them (checked once at start-up); MSVC compiles these intrinsics without /arch. */
bool cpuHasAvx2Fma() noexcept
{
    int info[4] {};
    __cpuid (info, 0);
    if (info[0] < 7)
        return false;
    __cpuid (info, 1);
    const bool osxsave = (info[2] & (1 << 27)) != 0, avx = (info[2] & (1 << 28)) != 0, fma = (info[2] & (1 << 12)) != 0;
    if (! (osxsave && avx && fma) || (_xgetbv (0) & 6) != 6)
        return false;
    __cpuidex (info, 7, 0);
    return (info[1] & (1 << 5)) != 0;   // AVX2
}
const bool useAvx = cpuHasAvx2Fma();

template <int Out, typename Input>
void accumulateAvx (float* y, const float* bias, const float* weights, int in, int taps, Input input) noexcept
{
    // Four independent accumulator chains (inputs j, j+1, j+2, j+3): one chain is bound by the
    // FMA latency, not its throughput.
    static_assert (Out % 8 == 0);
    constexpr int lanes = Out / 8;
    __m256 acc[4][lanes];
    for (int q = 0; q < lanes; ++q)
    {
        acc[0][q] = bias != nullptr ? _mm256_loadu_ps (bias + 8 * q) : _mm256_setzero_ps();
        acc[1][q] = acc[2][q] = acc[3][q] = _mm256_setzero_ps();
    }
    for (int k = 0; k < taps; ++k)
    {
        const float* x = input (k);
        int j = 0;
        for (; j + 3 < in; j += 4, weights += 4 * Out)
            for (int q = 0; q < lanes; ++q)
            {
                acc[0][q] = _mm256_fmadd_ps (_mm256_loadu_ps (weights + 8 * q), _mm256_broadcast_ss (x + j), acc[0][q]);
                acc[1][q] = _mm256_fmadd_ps (_mm256_loadu_ps (weights + Out + 8 * q), _mm256_broadcast_ss (x + j + 1), acc[1][q]);
                acc[2][q] = _mm256_fmadd_ps (_mm256_loadu_ps (weights + 2 * Out + 8 * q), _mm256_broadcast_ss (x + j + 2), acc[2][q]);
                acc[3][q] = _mm256_fmadd_ps (_mm256_loadu_ps (weights + 3 * Out + 8 * q), _mm256_broadcast_ss (x + j + 3), acc[3][q]);
            }
        for (; j < in; ++j, weights += Out)
            for (int q = 0; q < lanes; ++q)
                acc[0][q] = _mm256_fmadd_ps (_mm256_loadu_ps (weights + 8 * q), _mm256_broadcast_ss (x + j), acc[0][q]);
    }
    for (int q = 0; q < lanes; ++q)
        _mm256_storeu_ps (y + 8 * q, _mm256_add_ps (_mm256_add_ps (acc[0][q], acc[1][q]), _mm256_add_ps (acc[2][q], acc[3][q])));
    _mm256_zeroupper();
}
 #define LM_NAM_AVX(N) if (useAvx) return accumulateAvx<N> (y, bias, weights, in, taps, input)
#else
 #define LM_NAM_AVX(N)
#endif

template <typename Input>
void accumulateAny (float* y, const float* bias, const float* weights, int in, int out, int taps, Input input) noexcept
{
    switch (out)
    {
#if defined(_M_X64) || defined(__SSE2__)
        case 1:  return accumulateSseSingle (y, bias, weights, in, taps, input);
#else
        case 1:  return accumulateFixed<1> (y, bias, weights, in, taps, input);
#endif
        case 2:  return accumulateFixed<2> (y, bias, weights, in, taps, input);
        case 3:  return accumulateFixed<3> (y, bias, weights, in, taps, input);
        case 4:  LM_NAM_SSE (4);
        case 6:  return accumulateFixed<6> (y, bias, weights, in, taps, input);
        case 8:  LM_NAM_AVX (8); LM_NAM_SSE (8);
        case 12: LM_NAM_SSE (12);
        case 16: LM_NAM_AVX (16); LM_NAM_SSE (16);
        case 20: LM_NAM_SSE (20);
        case 24: LM_NAM_AVX (24); LM_NAM_SSE (24);
        case 32: LM_NAM_AVX (32); LM_NAM_SSE (32);
        default: break;
    }
    if (bias != nullptr)
        std::copy (bias, bias + out, y);
    else
        std::fill (y, y + out, 0.0f);
    for (int k = 0; k < taps; ++k)
    {
        const float* x = input (k);
        for (int j = 0; j < in; ++j, weights += out)
        {
            const auto v = x[j];
            for (int o = 0; o < out; ++o)
                y[o] += weights[o] * v;
        }
    }
}


#if defined(_M_X64)
/** Four samples at once (AVX2/FMA): each weight vector is loaded once and used for four
    samples, four independent accumulator chains. `input (k, s)` is sample s's tap k. */
template <int Out, typename Input>
void accumulateAvx4 (float* y, size_t yStride, const float* bias, const float* weights, int in, int taps, Input input) noexcept
{
    static_assert (Out % 8 == 0);
    constexpr int lanes = Out / 8;
    __m256 acc[4][lanes];
    for (int q = 0; q < lanes; ++q)
    {
        const auto start = bias != nullptr ? _mm256_loadu_ps (bias + 8 * q) : _mm256_setzero_ps();
        acc[0][q] = acc[1][q] = acc[2][q] = acc[3][q] = start;
    }
    for (int k = 0; k < taps; ++k, weights += in * Out)
    {
        const float* x0 = input (k, 0);
        const float* x1 = input (k, 1);
        const float* x2 = input (k, 2);
        const float* x3 = input (k, 3);
        for (int j = 0; j < in; ++j)
            for (int q = 0; q < lanes; ++q)
            {
                const auto w = _mm256_loadu_ps (weights + j * Out + 8 * q);
                acc[0][q] = _mm256_fmadd_ps (w, _mm256_broadcast_ss (x0 + j), acc[0][q]);
                acc[1][q] = _mm256_fmadd_ps (w, _mm256_broadcast_ss (x1 + j), acc[1][q]);
                acc[2][q] = _mm256_fmadd_ps (w, _mm256_broadcast_ss (x2 + j), acc[2][q]);
                acc[3][q] = _mm256_fmadd_ps (w, _mm256_broadcast_ss (x3 + j), acc[3][q]);
            }
    }
    for (int s = 0; s < 4; ++s)
        for (int q = 0; q < lanes; ++q)
            _mm256_storeu_ps (y + (size_t) s * yStride + 8 * q, acc[s][q]);
    _mm256_zeroupper();
}
#endif

/** accumulateAny for n samples: y rows `yStride` apart, `input (k, i)` sample i's tap k. */
template <typename Input>
void accumulateBlock (float* y, size_t yStride, const float* bias, const float* weights, int in, int out, int taps, int n,
                      Input input) noexcept
{
    int i = 0;
#if defined(_M_X64)
    if (useAvx && (out == 8 || out == 16))
        for (; i + 3 < n; i += 4)
        {
            const auto at = [&input, i] (int k, int s) { return input (k, i + s); };
            if (out == 8)
                accumulateAvx4<8> (y + (size_t) i * yStride, yStride, bias, weights, in, taps, at);
            else
                accumulateAvx4<16> (y + (size_t) i * yStride, yStride, bias, weights, in, taps, at);
        }
#endif
    for (; i < n; ++i)
        accumulateAny (y + (size_t) i * yStride, bias, weights, in, out, taps, [&input, i] (int k) { return input (k, i); });
}
/** A causal (dilated) convolution, weights stored [k][in][out] so the inner loop runs
    over contiguous outputs. Kernel 1 is a 1x1 convolution. */
struct Conv
{
    int in = 0, out = 0, kernel = 1, dilation = 1;
    std::vector<float> w, b;
    // History ring of the input (kernel > 1 or a head): offset into the runner state.
    size_t ringOffset = 0;
    uint32_t ringMask = 0;

    /** Kernel span plus one processing chunk (NamRunner works layer by layer per chunk). */
    size_t ringSize() const noexcept { return nextPowerOfTwo ((size_t) ((kernel - 1) * dilation + kNamBlock)); }

    /** Plain matrix-vector product (kernel 1): y = W x (+ b). */
    void apply (const float* x, float* y) const noexcept
    {
        accumulateAny (y, b.empty() ? nullptr : b.data(), w.data(), in, out, 1, [x] (int) { return x; });
    }

    /** Causal convolution over the ring (the newest input already written at time t). */
    void applyRing (const float* ring, uint32_t t, float* y) const noexcept
    {
        const auto last = t - (uint32_t) (dilation * (kernel - 1));
        const auto step = (uint32_t) dilation, mask = ringMask;
        const auto stride = (size_t) in;
        accumulateAny (y, b.empty() ? nullptr : b.data(), w.data(), in, out, kernel,
                       [=] (int k) { return ring + (size_t) ((last + step * (uint32_t) k) & mask) * stride; });
    }

    /** apply() for n inputs `xStride` apart into outputs `yStride` apart. */
    void applyBlock (const float* x, size_t xStride, float* y, size_t yStride, int n) const noexcept
    {
        accumulateBlock (y, yStride, b.empty() ? nullptr : b.data(), w.data(), in, out, 1, n,
                         [x, xStride] (int, int i) { return x + (size_t) i * xStride; });
    }

    /** applyRing() at times t .. t + n - 1 (all already written), outputs `yStride` apart. */
    void applyRingBlock (const float* ring, uint32_t t, int n, float* y, size_t yStride) const noexcept
    {
        const auto last = t - (uint32_t) (dilation * (kernel - 1));
        const auto step = (uint32_t) dilation, mask = ringMask;
        const auto stride = (size_t) in;
        accumulateBlock (y, yStride, b.empty() ? nullptr : b.data(), w.data(), in, out, kernel, n,
                         [=] (int k, int i) { return ring + (size_t) ((last + (uint32_t) i + step * (uint32_t) k) & mask) * stride; });
    }

    /** Steady-state output for a constant input. */
    void applyConstant (const float* x, float* y) const noexcept
    {
        if (b.empty())
            std::fill (y, y + out, 0.0f);
        else
            std::copy (b.begin(), b.end(), y);
        const auto* weights = w.data();
        for (int k = 0; k < kernel; ++k)
            for (int j = 0; j < in; ++j, weights += out)
                for (int o = 0; o < out; ++o)
                    y[o] += weights[o] * x[j];
    }
};

struct Layer
{
    Conv conv, mixin, out1x1;
    bool hasOut1x1 = true, gated = false;
    Act act = Act::Tanh;
    float slope = 0.01f;
    int channels = 0, bottleneck = 0;
    std::vector<float> silence;   // the layer input for silent audio (fills the ring on reset)
};

struct LayerArray
{
    int inputSize = 1, channels = 0, headRows = 0;
    Conv rechannel, head;
    std::vector<Layer> layers;
    std::vector<float> headSilence;   // head accumulator for silent audio
};

struct LstmLayer
{
    int in = 0, hidden = 0;
    std::vector<float> w, b;   // w: 4H x (in + H) row-major; gates i, f, g, o
    std::vector<float> h, c;   // steady state for silent audio
    size_t offset = 0;         // h then c in the runner state
};

/** Reads the flat weight list in order and checks the count. */
struct WeightReader
{
    const std::vector<float>& weights;
    size_t position = 0;
    bool overrun = false;

    float next() noexcept
    {
        if (position >= weights.size())
        {
            overrun = true;
            return 0.0f;
        }
        return weights[position++];
    }

    /** NAM order: for out i, for in j, for k: W[k](i, j); then the bias. */
    void readConv (Conv& c, bool bias)
    {
        c.w.assign ((size_t) (c.kernel * c.in * c.out), 0.0f);
        for (int i = 0; i < c.out; ++i)
            for (int j = 0; j < c.in; ++j)
                for (int k = 0; k < c.kernel; ++k)
                    c.w[((size_t) k * (size_t) c.in + (size_t) j) * (size_t) c.out + (size_t) i] = next();
        c.b.clear();
        if (bias)
            for (int i = 0; i < c.out; ++i)
                c.b.push_back (next());
    }
};
} // namespace

struct NamWeights
{
    enum class Kind { WaveNet, Lstm } kind = Kind::WaveNet;
    bool a2 = false;
    std::vector<LayerArray> arrays;
    float headScale = 1.0f;
    std::vector<LstmLayer> lstm;
    std::vector<float> lstmHead;
    float lstmHeadBias = 0.0f;
    double sampleRate = 48000.0;
    float loudness = std::numeric_limits<float>::quiet_NaN();
    int maxDim = 1;
    size_t scratchOffset = 0, stateFloats = 0;
    juce::String description;
};

namespace
{
bool readActivation (const juce::var& v, Act& act, float& slope, juce::String& error)
{
    juce::String type;
    slope = 0.01f;
    if (v.isString())
        type = v.toString();
    else if (v.isObject())
    {
        type = v.getProperty ("type", {}).toString();
        if (v.hasProperty ("negative_slope"))
            slope = (float) (double) v.getProperty ("negative_slope", 0.01);
    }
    const auto t = type.toLowerCase();
    if (t == "tanh" || t == "fasttanh")
        act = Act::Tanh;
    else if (t == "hardtanh")
        act = Act::HardTanh;
    else if (t == "relu")
        act = Act::ReLU;
    else if (t == "leakyrelu")
        act = Act::LeakyReLU;
    else if (t == "sigmoid")
        act = Act::Sigmoid;
    else if (t == "silu" || t == "swish")
        act = Act::SiLU;
    else if (t == "softsign")
        act = Act::Softsign;
    else if (t == "identity" || t == "linear" || t == "none")
        act = Act::Identity;
    else
    {
        error = "unsupported activation \"" + type + "\"";
        return false;
    }
    return true;
}

/** Element i of a per-layer list, or the value itself when it is a scalar. */
juce::var perLayer (const juce::var& v, int i)
{
    if (const auto* array = v.getArray())
        return i < array->size() ? (*array)[i] : juce::var();
    return v;
}

bool inactive (const juce::var& block)
{
    return block.isVoid() || ! block.isObject() || ! (bool) block.getProperty ("active", false);
}

bool groupsAreOne (const juce::var& v)
{
    return v.isVoid() || (int) v == 1;
}

bool parseWaveNet (const juce::var& config, const std::vector<float>& weights, NamWeights& m, juce::String& error)
{
    const auto* arrays = config.getProperty ("layers", {}).getArray();
    if (arrays == nullptr || arrays->isEmpty())
    {
        error = "WaveNet without layers";
        return false;
    }
    if (! config.getProperty ("head", {}).isVoid())
    {
        error = "WaveNet with a post-head is not supported";
        return false;
    }

    WeightReader reader { weights };
    int totalLayers = 0, maxChannels = 0;
    for (int a = 0; a < arrays->size(); ++a)
    {
        const auto& ac = (*arrays)[a];
        LayerArray array;
        array.inputSize = (int) ac.getProperty ("input_size", 1);
        const auto conditionSize = (int) ac.getProperty ("condition_size", 1);
        array.channels = (int) ac.getProperty ("channels", 0);
        const auto* dilations = ac.getProperty ("dilations", {}).getArray();
        const bool a2 = ac.hasProperty ("kernel_sizes") || ac.hasProperty ("bottleneck") || ac.hasProperty ("layer1x1")
                        || ac.getProperty ("head", {}).isObject();
        m.a2 = m.a2 || a2;
        if (array.channels <= 0 || dilations == nullptr || dilations->isEmpty() || conditionSize != 1
            || array.inputSize <= 0 || (a == 0 && array.inputSize != 1))
        {
            error = "WaveNet layer array " + juce::String (a) + " has an unsupported shape";
            return false;
        }

        const auto bottleneck = a2 ? (int) ac.getProperty ("bottleneck", array.channels) : array.channels;
        bool hasOut1x1 = true;
        if (a2)
        {
            for (const auto* key : { "groups_input", "groups_input_mixin" })
                if (! groupsAreOne (ac.getProperty (key, {})))
                {
                    error = juce::String ("grouped convolutions (") + key + ") are not supported";
                    return false;
                }
            if (const auto* props = ac.getDynamicObject())
                for (const auto& p : props->getProperties())
                    if (p.name.toString().endsWith ("_film") && ! inactive (p.value))
                    {
                        error = "FiLM conditioning (" + p.name.toString() + ") is not supported";
                        return false;
                    }
            if (! ac.getProperty ("slimmable", {}).isVoid())
            {
                error = "slimmable layers are not supported";
                return false;
            }
            const auto layer1x1 = ac.getProperty ("layer1x1", {});
            hasOut1x1 = layer1x1.isVoid() || (bool) layer1x1.getProperty ("active", true);
            if (! layer1x1.isVoid() && ! groupsAreOne (layer1x1.getProperty ("groups", {})))
            {
                error = "grouped layer 1x1 is not supported";
                return false;
            }
            if (! inactive (ac.getProperty ("head1x1", {})))
            {
                error = "an active head 1x1 is not supported";
                return false;
            }
            if (! hasOut1x1 && bottleneck != array.channels)
            {
                error = "bottleneck without a layer 1x1";
                return false;
            }
        }
        if (bottleneck <= 0)
        {
            error = "bad bottleneck";
            return false;
        }

        array.rechannel.in = array.inputSize;
        array.rechannel.out = array.channels;
        reader.readConv (array.rechannel, false);

        for (int l = 0; l < dilations->size(); ++l)
        {
            Layer layer;
            layer.channels = array.channels;
            layer.bottleneck = bottleneck;
            layer.hasOut1x1 = hasOut1x1;
            const auto kernel = a2 && ac.hasProperty ("kernel_sizes") ? (int) perLayer (ac.getProperty ("kernel_sizes", {}), l)
                                                                       : (int) ac.getProperty ("kernel_size", 0);
            const auto dilation = (int) (*dilations)[l];
            if (kernel <= 0 || dilation <= 0 || (size_t) (kernel - 1) * (size_t) dilation > 65536)
            {
                error = "bad kernel size or dilation in layer " + juce::String (l);
                return false;
            }
            if (! readActivation (perLayer (ac.getProperty ("activation", {}), l), layer.act, layer.slope, error))
                return false;
            if (a2)
            {
                const auto gating = perLayer (ac.getProperty ("gating_mode", "none"), l).toString();
                if (gating.isNotEmpty() && gating != "none")
                {
                    error = "gating mode \"" + gating + "\" is not supported";
                    return false;
                }
                const auto secondary = perLayer (ac.getProperty ("secondary_activation", {}), l);
                if (! secondary.isVoid())
                {
                    error = "secondary activations are not supported";
                    return false;
                }
            }
            else
            {
                layer.gated = (bool) ac.getProperty ("gated", false);
            }
            const auto zRows = layer.gated ? 2 * bottleneck : bottleneck;
            layer.conv = { array.channels, zRows, kernel, dilation };
            reader.readConv (layer.conv, true);
            layer.mixin = { conditionSize, zRows, 1, 1 };
            reader.readConv (layer.mixin, false);
            if (hasOut1x1)
            {
                layer.out1x1 = { bottleneck, array.channels, 1, 1 };
                reader.readConv (layer.out1x1, true);
            }
            array.layers.push_back (std::move (layer));
        }

        array.headRows = bottleneck;
        if (a2)
        {
            const auto head = ac.getProperty ("head", {});
            array.head = { bottleneck, (int) head.getProperty ("out_channels", 1), (int) head.getProperty ("kernel_size", 1), 1 };
            if (array.head.out <= 0 || array.head.kernel <= 0 || array.head.kernel > 4096)
            {
                error = "bad head";
                return false;
            }
            reader.readConv (array.head, (bool) head.getProperty ("bias", true));
        }
        else
        {
            array.head = { array.channels, (int) ac.getProperty ("head_size", 1), 1, 1 };
            reader.readConv (array.head, (bool) ac.getProperty ("head_bias", false));
        }

        if (a > 0)
        {
            const auto& previous = m.arrays.back();
            if (previous.channels != array.inputSize || previous.head.out != array.headRows)
            {
                error = "layer array " + juce::String (a) + " does not match the previous one";
                return false;
            }
        }
        totalLayers += (int) array.layers.size();
        maxChannels = std::max (maxChannels, array.channels);
        m.arrays.push_back (std::move (array));
    }
    if (m.arrays.back().head.out != 1)
    {
        error = "the last head must have one output";
        return false;
    }
    m.headScale = reader.next();
    if (reader.overrun || reader.position != weights.size())
    {
        error = "weight count mismatch (expected " + juce::String ((int) reader.position) + ", file has "
                + juce::String ((int) weights.size()) + ")";
        return false;
    }

    // State layout: one ring per layer (its input) and per head (its accumulator), then scratch.
    size_t offset = 0;
    int maxDim = 1;
    for (auto& array : m.arrays)
    {
        maxDim = std::max ({ maxDim, array.inputSize, array.channels, array.headRows, array.head.out });
        for (auto& layer : array.layers)
        {
            maxDim = std::max ({ maxDim, layer.conv.out, layer.bottleneck });
            const auto size = layer.conv.ringSize();
            layer.conv.ringOffset = offset;
            layer.conv.ringMask = (uint32_t) size - 1;
            offset += size * (size_t) layer.conv.in;
        }
        const auto size = array.head.ringSize();
        array.head.ringOffset = offset;
        array.head.ringMask = (uint32_t) size - 1;
        offset += size * (size_t) array.head.in;
    }
    m.maxDim = maxDim;
    m.scratchOffset = offset;
    // Scratch: eight [chunk][dim] rows (z twice: gated) and the chunk's input.
    m.stateFloats = offset + (size_t) kNamBlock * (8 * (size_t) maxDim + 1);

    // The silent steady state: with a constant (zero) input every ring holds a constant,
    // so each layer's input follows from the summed kernel. NAM prewarms with zeros to the
    // same end.
    std::vector<float> input (1, 0.0f), residual, z, act, next, headAccum, headOut;
    for (auto& array : m.arrays)
    {
        residual.assign ((size_t) array.channels, 0.0f);
        array.rechannel.apply (input.data(), residual.data());
        if (&array == &m.arrays.front())
            headAccum.assign ((size_t) array.headRows, 0.0f);
        else
            headAccum = headOut;
        for (auto& layer : array.layers)
        {
            layer.silence = residual;
            z.assign ((size_t) layer.conv.out, 0.0f);
            layer.conv.applyConstant (residual.data(), z.data());   // the mixin sees a zero condition
            act.assign ((size_t) layer.bottleneck, 0.0f);
            for (int o = 0; o < layer.bottleneck; ++o)
            {
                act[(size_t) o] = activate (layer.act, layer.slope, z[(size_t) o]);
                if (layer.gated)
                    act[(size_t) o] *= sigmoid (z[(size_t) (o + layer.bottleneck)]);
                headAccum[(size_t) o] += act[(size_t) o];
            }
            if (layer.hasOut1x1)
            {
                next.assign ((size_t) array.channels, 0.0f);
                layer.out1x1.apply (act.data(), next.data());
                for (size_t c = 0; c < residual.size(); ++c)
                    residual[c] += next[c];
            }
            else
            {
                for (size_t c = 0; c < residual.size(); ++c)
                    residual[c] += act[c];
            }
        }
        array.headSilence = headAccum;
        headOut.assign ((size_t) array.head.out, 0.0f);
        array.head.applyConstant (headAccum.data(), headOut.data());
        input = residual;
    }

    m.kind = NamWeights::Kind::WaveNet;
    m.description = juce::String ("WaveNet (") + (m.a2 ? "A2" : "A1") + ", " + juce::String (maxChannels) + " ch, "
                    + juce::String (totalLayers) + " layers)";
    return true;
}

bool parseLstm (const juce::var& config, const std::vector<float>& weights, NamWeights& m, juce::String& error)
{
    const auto layers = (int) config.getProperty ("num_layers", 0);
    const auto inputSize = (int) config.getProperty ("input_size", 1);
    const auto hidden = (int) config.getProperty ("hidden_size", 0);
    if (layers <= 0 || layers > 16 || inputSize != 1 || hidden <= 0 || hidden > 1024)
    {
        error = "LSTM has an unsupported shape";
        return false;
    }
    WeightReader reader { weights };
    size_t offset = 0;
    for (int l = 0; l < layers; ++l)
    {
        LstmLayer layer;
        layer.in = l == 0 ? inputSize : hidden;
        layer.hidden = hidden;
        const auto cols = (size_t) (layer.in + hidden);
        layer.w.resize (4 * (size_t) hidden * cols);
        for (auto& v : layer.w)
            v = reader.next();
        layer.b.resize (4 * (size_t) hidden);
        for (auto& v : layer.b)
            v = reader.next();
        layer.h.resize ((size_t) hidden);
        for (auto& v : layer.h)
            v = reader.next();
        layer.c.resize ((size_t) hidden);
        for (auto& v : layer.c)
            v = reader.next();
        layer.offset = offset;
        offset += 2 * (size_t) hidden;
        m.lstm.push_back (std::move (layer));
    }
    m.lstmHead.resize ((size_t) hidden);
    for (auto& v : m.lstmHead)
        v = reader.next();
    m.lstmHeadBias = reader.next();
    if (reader.overrun || reader.position != weights.size())
    {
        error = "weight count mismatch (expected " + juce::String ((int) reader.position) + ", file has "
                + juce::String ((int) weights.size()) + ")";
        return false;
    }
    m.kind = NamWeights::Kind::Lstm;
    m.maxDim = 2 * hidden + 1 + 4 * hidden;   // [input, h], then the gates
    m.scratchOffset = offset;
    m.stateFloats = offset + (size_t) m.maxDim;
    m.description = "LSTM (" + juce::String (layers) + " x " + juce::String (hidden) + ")";
    return true;
}

std::shared_ptr<NamWeights> parseAny (const juce::var& json, juce::String& error, int depth)
{
    if (depth > 4 || ! json.isObject())
    {
        error = "not a NAM model";
        return {};
    }
    const auto architecture = json.getProperty ("architecture", {}).toString();
    const auto config = json.getProperty ("config", {});
    auto m = std::make_shared<NamWeights>();

    if (architecture == "SlimmableContainer")
    {
        const auto* submodels = config.getProperty ("submodels", {}).getArray();
        if (submodels == nullptr || submodels->isEmpty())
        {
            error = "SlimmableContainer without submodels";
            return {};
        }
        const juce::var* best = nullptr;
        double bestValue = -1.0e9;
        for (const auto& sub : *submodels)
        {
            const auto value = (double) sub.getProperty ("max_value", 0.0);
            if (best == nullptr || value > bestValue)
            {
                best = &sub;
                bestValue = value;
            }
        }
        auto inner = parseAny (best->getProperty ("model", {}), error, depth + 1);
        if (inner == nullptr)
            return {};
        inner->description = "Slimmable " + inner->description;
        m = inner;
    }
    else
    {
        std::vector<float> weights;
        if (const auto* list = json.getProperty ("weights", {}).getArray())
        {
            weights.reserve ((size_t) list->size());
            for (const auto& v : *list)
                weights.push_back ((float) (double) v);
        }
        bool ok = false;
        if (architecture == "WaveNet")
            ok = parseWaveNet (config, weights, *m, error);
        else if (architecture == "LSTM")
            ok = parseLstm (config, weights, *m, error);
        else
            error = "unsupported architecture \"" + architecture + "\"";
        if (! ok)
            return {};
    }

    if (json.hasProperty ("sample_rate"))
        m->sampleRate = (double) json.getProperty ("sample_rate", 48000.0);
    const auto loudness = json.getProperty ("metadata", {}).getProperty ("loudness", {});
    if (loudness.isDouble() || loudness.isInt() || loudness.isInt64())
        m->loudness = (float) (double) loudness;
    return m;
}
} // namespace

std::shared_ptr<const NamWeights> parseNamModel (const juce::var& json, juce::String& error)
{
    auto m = parseAny (json, error, 0);
    if (m == nullptr)
        return {};
    if (m->kind == NamWeights::Kind::Lstm)
    {
        // Prewarm: settle the file's initial state on silence and keep it as the reset state.
        NamRunner runner;
        runner.prepare (m->stateFloats);
        runner.bind (m.get());
        std::array<float, 256> silence {};
        for (int i = 0; i < 16; ++i)
        {
            silence.fill (0.0f);
            runner.process (silence.data(), silence.data(), (int) silence.size());
        }
        for (auto& layer : m->lstm)
        {
            const auto* s = runner.stateData() + layer.offset;
            std::copy (s, s + layer.hidden, layer.h.begin());
            std::copy (s + layer.hidden, s + 2 * layer.hidden, layer.c.begin());
        }
    }
    return m;
}

std::shared_ptr<const NamWeights> loadNamModel (const juce::File& file, juce::String& error)
{
    if (! file.existsAsFile())
    {
        error = file.getFileName() + " does not exist";
        return {};
    }
    juce::var json;
    const auto result = juce::JSON::parse (file.loadFileAsString(), json);
    if (result.failed())
    {
        error = file.getFileName() + " is not valid JSON: " + result.getErrorMessage();
        return {};
    }
    auto model = parseNamModel (json, error);
    if (model == nullptr)
        error = file.getFileName() + ": " + error;
    return model;
}

double namSampleRate (const NamWeights& m) noexcept { return m.sampleRate; }
float namLoudnessDb (const NamWeights& m) noexcept { return m.loudness; }
size_t namStateFloats (const NamWeights& m) noexcept { return m.stateFloats; }
juce::String namArchitecture (const NamWeights& m) { return m.description; }

//==============================================================================
void NamRunner::prepare (size_t capacityFloats)
{
    model = nullptr;
    state.assign (capacityFloats, 0.0f);
}

bool NamRunner::bind (const NamWeights* m) noexcept
{
    model = nullptr;
    if (m == nullptr || m->stateFloats > state.size())
        return false;
    model = m;
    reset();
    return true;
}

void NamRunner::reset() noexcept
{
    t = 0;
    if (model == nullptr)
        return;
    auto* s = state.data();
    if (model->kind == NamWeights::Kind::WaveNet)
    {
        for (const auto& array : model->arrays)
        {
            for (const auto& layer : array.layers)
                for (size_t slot = 0; slot <= layer.conv.ringMask; ++slot)
                    std::copy (layer.silence.begin(), layer.silence.end(), s + layer.conv.ringOffset + slot * (size_t) layer.conv.in);
            for (size_t slot = 0; slot <= array.head.ringMask; ++slot)
                std::copy (array.headSilence.begin(), array.headSilence.end(), s + array.head.ringOffset + slot * (size_t) array.head.in);
        }
    }
    else
    {
        for (const auto& layer : model->lstm)
        {
            std::copy (layer.h.begin(), layer.h.end(), s + layer.offset);
            std::copy (layer.c.begin(), layer.c.end(), s + layer.offset + (size_t) layer.hidden);
        }
    }
}

void NamRunner::process (const float* in, float* out, int n) noexcept
{
    if (model == nullptr)
    {
        std::fill (out, out + n, 0.0f);
        return;
    }
    if (model->kind == NamWeights::Kind::WaveNet)
        for (int done = 0; done < n; done += kNamBlock)
            processWaveNet (in + done, out + done, std::min (kNamBlock, n - done));
    else
        for (int i = 0; i < n; ++i)
            out[i] = stepLstm (in[i]);
}

void NamRunner::processWaveNet (const float* in, float* out, int n) noexcept
{
    // Layer by layer over the whole chunk (up to kNamBlock samples), the same arithmetic per
    // sample as a sample-by-sample pass. A layer's ring is then read in runs of consecutive
    // slots instead of one scattered slot per tap per sample: the rings of a large model
    // (hundreds of KB) no longer miss the cache on every tap, which made the model several
    // times slower than its arithmetic. Each ring holds kNamBlock slots more than its kernel
    // span, so a chunk's own writes never overwrite history it still reads.
    const auto& m = *model;
    auto* s = state.data();
    const auto dim = (size_t) m.maxDim;
    constexpr auto block = (size_t) kNamBlock;
    float* residual = s + m.scratchOffset;     // [sample][dim]
    float* z = residual + block * dim;         // [sample][2 dim] (gated)
    float* headAccum = z + 2 * block * dim;    // [sample][dim]
    float* headOut = headAccum + block * dim;  // [sample][dim]
    float* input = headOut + block * dim;      // [sample][dim]
    float* act = input + block * dim;          // [sample][dim]
    float* nextResidual = act + block * dim;   // [sample][dim]
    float* x = nextResidual + block * dim;     // [sample] (in may alias out)
    std::copy (in, in + n, x);
    for (int i = 0; i < n; ++i)
        input[(size_t) i * dim] = x[i];

    for (size_t a = 0; a < m.arrays.size(); ++a)
    {
        const auto& array = m.arrays[a];
        array.rechannel.applyBlock (input, dim, residual, dim, n);
        for (int i = 0; i < n; ++i)
        {
            const auto row = (size_t) i * dim;
            if (a == 0)
                std::fill (headAccum + row, headAccum + row + (size_t) array.headRows, 0.0f);
            else
                std::copy (headOut + row, headOut + row + (size_t) array.headRows, headAccum + row);
        }

        for (const auto& layer : array.layers)
        {
            auto* ring = s + layer.conv.ringOffset;
            const auto channels = (size_t) layer.channels;
            const auto mask = layer.conv.ringMask;
            for (int i = 0; i < n; ++i)
                std::copy (residual + (size_t) i * dim, residual + (size_t) i * dim + channels,
                           ring + (size_t) ((t + (uint32_t) i) & mask) * channels);
            const auto* mix = layer.mixin.w.data();
            const auto rows = layer.bottleneck;
            layer.conv.applyRingBlock (ring, t, n, z, 2 * dim);
            for (int i = 0; i < n; ++i)
            {
                auto* zi = z + (size_t) i * 2 * dim;
                auto* ai = act + (size_t) i * dim;
                auto* head = headAccum + (size_t) i * dim;
                for (int o = 0; o < layer.conv.out; ++o)
                    zi[o] += mix[o] * x[i];
                for (int o = 0; o < rows; ++o)
                {
                    auto v = activate (layer.act, layer.slope, zi[o]);
                    if (layer.gated)
                        v *= sigmoid (zi[o + rows]);
                    ai[o] = v;
                    head[o] += v;
                }
            }
            const float* add = act;
            if (layer.hasOut1x1)
            {
                layer.out1x1.applyBlock (act, dim, nextResidual, dim, n);
                add = nextResidual;
            }
            for (int i = 0; i < n; ++i)
            {
                auto* res = residual + (size_t) i * dim;
                const auto* d = add + (size_t) i * dim;
                for (size_t c = 0; c < channels; ++c)
                    res[c] += d[c];
            }
        }

        auto* headRing = s + array.head.ringOffset;
        const auto headRows = (size_t) array.headRows;
        for (int i = 0; i < n; ++i)
            std::copy (headAccum + (size_t) i * dim, headAccum + (size_t) i * dim + headRows,
                       headRing + (size_t) ((t + (uint32_t) i) & array.head.ringMask) * headRows);
        for (int i = 0; i < n; ++i)
        {
            const auto row = (size_t) i * dim;
            array.head.applyRing (headRing, t + (uint32_t) i, headOut + row);
            // The residual stream feeds the next array.
            std::copy (residual + row, residual + row + (size_t) array.channels, input + row);
        }
    }
    for (int i = 0; i < n; ++i)
        out[i] = m.headScale * headOut[(size_t) i * dim];
    t += (uint32_t) n;
}

float NamRunner::stepLstm (float x) noexcept
{
    const auto& m = *model;
    auto* s = state.data();
    float* xh = s + m.scratchOffset;   // [input, h]
    float* gates = xh + 2 * m.lstm.front().hidden + 1;
    xh[0] = x;
    int inputSize = 1;
    float* lastH = nullptr;
    for (const auto& layer : m.lstm)
    {
        const auto hidden = layer.hidden;
        float* h = s + layer.offset;
        float* c = h + hidden;
        if (lastH != nullptr)
            std::copy (lastH, lastH + hidden, xh);
        std::copy (h, h + hidden, xh + inputSize);
        const auto cols = inputSize + hidden;
        for (int r = 0; r < 4 * hidden; ++r)
        {
            const auto* row = layer.w.data() + (size_t) r * (size_t) cols;
            float sum = layer.b[(size_t) r];
            for (int k = 0; k < cols; ++k)
                sum += row[k] * xh[k];
            gates[r] = sum;
        }
        for (int i = 0; i < hidden; ++i)
        {
            const auto ig = sigmoid (gates[i]);
            const auto fg = sigmoid (gates[hidden + i]);
            const auto gg = std::tanh (gates[2 * hidden + i]);
            const auto og = sigmoid (gates[3 * hidden + i]);
            c[i] = fg * c[i] + ig * gg;
            h[i] = og * std::tanh (c[i]);
        }
        lastH = h;
        inputSize = hidden;
    }
    float y = m.lstmHeadBias;
    for (size_t i = 0; i < m.lstmHead.size(); ++i)
        y += m.lstmHead[i] * lastH[i];
    return y;
}

//==============================================================================
NamLibrary& NamLibrary::instance()
{
    static NamLibrary library;
    return library;
}

juce::File NamLibrary::folder() const
{
    const std::lock_guard guard (lock);
    if (customFolder != juce::File())
        return customFolder;
    return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("LoopMind").getChildFile ("Models");
}

void NamLibrary::setFolder (const juce::File& f)
{
    const std::lock_guard guard (lock);
    customFolder = f;
    entries.clear();   // published models stay alive (owned) for running slots
}

uint32_t NamLibrary::idForName (const juce::String& fileName) noexcept
{
    uint32_t hash = 2166136261u;
    for (const auto c : fileName.toLowerCase())
    {
        hash ^= (uint32_t) c;
        hash *= 16777619u;
    }
    const auto id = (hash ^ (hash >> 24)) & 0xffffffu;
    return id == 0 ? 1u : id;
}

void NamLibrary::scan()
{
    const auto dir = folder();
    const std::lock_guard guard (lock);
    loadErrors.clear();
    if (! dir.isDirectory())
        return;
    auto files = dir.findChildFiles (juce::File::findFiles, false, "*.nam");
    files.sort();
    for (const auto& file : files)
    {
        const auto name = file.getFileName();
        const auto id = idForName (name);
        const auto modified = file.getLastModificationTime();
        auto existing = std::find_if (entries.begin(), entries.end(), [id] (const Entry& e) { return e.id == id; });
        if (existing != entries.end() && existing->modified == modified && existing->name == name)
            continue;
        if (existing == entries.end() && (int) entries.size() >= kMaxEntries)
            break;
        juce::String error;
        auto weights = loadNamModel (file, error);
        if (weights == nullptr)
        {
            loadErrors.add (error);
            continue;
        }
        const auto index = publishedCount.load (std::memory_order_relaxed);
        if (index >= kPublished)
        {
            loadErrors.add (name + ": too many model loads; restart LoopMind");
            continue;
        }
        publishedWeights[index].store (weights.get(), std::memory_order_relaxed);
        publishedIds[index].store (id, std::memory_order_relaxed);
        publishedCount.store (index + 1, std::memory_order_release);
        maxState.store (std::max (maxState.load (std::memory_order_relaxed), namStateFloats (*weights)), std::memory_order_release);
        owned.push_back (weights);
        if (existing != entries.end())
            *existing = { id, name, modified, weights };
        else
            entries.push_back ({ id, name, modified, weights });
    }
}

const NamWeights* NamLibrary::find (uint32_t id) const noexcept
{
    if (id == 0)
        return nullptr;
    // Newest first: a changed file replaces the older model.
    for (auto i = publishedCount.load (std::memory_order_acquire); i-- > 0;)
        if (publishedIds[i].load (std::memory_order_relaxed) == id)
            return publishedWeights[i].load (std::memory_order_relaxed);
    return nullptr;
}

std::vector<NamLibrary::Item> NamLibrary::list() const
{
    const std::lock_guard guard (lock);
    std::vector<Item> items;
    for (const auto& e : entries)
        items.push_back ({ e.id, e.name });
    return items;
}

juce::String NamLibrary::nameFor (uint32_t id) const
{
    const std::lock_guard guard (lock);
    for (const auto& e : entries)
        if (e.id == id)
            return e.name;
    return {};
}

juce::StringArray NamLibrary::errors() const
{
    const std::lock_guard guard (lock);
    return loadErrors;
}
} // namespace lm
