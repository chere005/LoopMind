#include "CabIrLibrary.h"
#include "AmpCab.h"
#include "Resampler.h"
#include "LoopMindCabIrs.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace lm
{
namespace
{
constexpr double kMaxSourceSeconds = 1.0;

/** Average magnitude over the guitar speaker band (150 Hz .. 3 kHz, log spaced). */
double bandMagnitude (const std::vector<float>& taps, double rate)
{
    constexpr int points = 16;
    double sum = 0.0;
    for (int p = 0; p < points; ++p)
    {
        const auto hz = 150.0 * std::pow (3000.0 / 150.0, (double) p / (points - 1));
        const auto w = 2.0 * std::numbers::pi * hz / rate;
        std::complex<double> h {};
        for (size_t n = 0; n < taps.size(); ++n)
            h += (double) taps[n] * std::polar (1.0, -w * (double) n);
        sum += std::abs (h);
    }
    return sum / points;
}

/** The AK-SPKRS captures carry a close-mic proximity hump: 100-250 Hz sits 15-24 dB above
    1 kHz (a miked cab is usually +3..+6 dB there), which made every preset on them boom. A
    low peaking cut (160 Hz, Q 0.7), sized per IR, brings that band to +4 dB over the
    500 Hz-2 kHz average; the response is then re-levelled. Taps keep their length. */
void tameExtremes (std::vector<float>& taps, double rate)
{
    const auto levelDb = [&] (std::initializer_list<double> freqs)
    {
        double sum = 0.0;
        for (const auto hz : freqs)
        {
            std::complex<double> h {};
            for (size_t n = 0; n < taps.size(); ++n)
                h += (double) taps[n] * std::polar (1.0, -2.0 * std::numbers::pi * hz * (double) n / rate);
            sum += 20.0 * std::log10 (std::abs (h) + 1.0e-12);
        }
        return sum / (double) freqs.size();
    };
    // The same for the upper presence band (2.5-4 kHz up to +15 dB on the US captures, which
    // made picking spiky): at most +6 dB over the mids, with a cut at 3.2 kHz (Q 0.9).
    const auto tame = [&] (std::initializer_list<double> band, double allowedDb, double hz, double q)
    {
        for (int pass = 0; pass < 3; ++pass)
        {
            const auto excess = levelDb (band) - levelDb ({ 500.0, 700.0, 1000.0, 1400.0, 2000.0 }) - allowedDb;
            if (excess < 0.5)
                return;
            Biquad cut;
            cut.peak (rate, hz, q, -excess);
            for (auto& t : taps)
                t = cut.process (t, 0);
        }
    };
    tame ({ 100.0, 130.0, 160.0, 200.0, 250.0 }, 4.0, 160.0, 0.7);
    tame ({ 2500.0, 3000.0, 3500.0, 4000.0 }, 6.0, 3200.0, 0.9);
}

/** Resamples an IR to `rate`, trims it and levels it over the speaker band. With
    `trimLead`, the pre-delay before the first arrival (above -34 dB of the peak, keeping two
    samples before it) is cut, so the response starts at once and adds no latency. The tail
    is trimmed below -60 dB, capped at kMaxTaps and faded. The embedded ones (trimLead) also get tameExtremes. Empty on silence. */
std::vector<float> makeTaps (const std::vector<float>& source, double sourceRate, double rate, bool trimLead)
{
    if (source.empty() || ! (sourceRate > 0.0) || ! (rate > 0.0))
        return {};

    size_t first = 0;
    if (trimLead)
    {
        float sourcePeak = 0.0f;
        for (const auto s : source)
            sourcePeak = std::max (sourcePeak, std::abs (s));
        while (first < source.size() && std::abs (source[first]) < sourcePeak * 0.02f)
            ++first;
        first = first >= source.size() ? 0 : first - std::min<size_t> (first, 2);
    }

    const auto step = sourceRate / rate;
    const auto inLength = (int64_t) (source.size() - first);
    const auto outLength = std::max<int64_t> (1, (int64_t) std::ceil ((double) inLength / step));
    std::vector<float> taps ((size_t) outLength);
    Resampler::process (source.data() + first, inLength, taps.data(), outLength, step, false);

    // Trim the tail below -60 dB of the peak, cap the length and fade the end.
    float peak = 0.0f;
    for (const auto t : taps)
        peak = std::max (peak, std::abs (t));
    if (peak <= 0.0f || ! std::isfinite (peak))
        return {};
    size_t last = 0;
    for (size_t i = 0; i < taps.size(); ++i)
        if (std::abs (taps[i]) >= peak * 0.001f)
            last = i;
    const bool truncated = last + 1 > (size_t) CabIrLibrary::kMaxTaps;
    taps.resize (std::min<size_t> (last + 1, (size_t) CabIrLibrary::kMaxTaps));
    if (trimLead)   // the embedded AK-SPKRS captures (user IRs are left as they are)
        tameExtremes (taps, rate);
    // A response cut short by the cap gets a longer raised-cosine fade (no click).
    const auto fade = truncated ? taps.size() / 8 : std::min<size_t> (64, taps.size() / 4);
    for (size_t i = 0; i < fade; ++i)
        taps[taps.size() - 1 - i] *= truncated ? (float) (0.5 - 0.5 * std::cos (std::numbers::pi * (double) i / (double) fade))
                                               : (float) i / (float) fade;

    const auto magnitude = bandMagnitude (taps, rate);
    if (! (magnitude > 1.0e-9) || ! std::isfinite (magnitude))
        return {};
    for (auto& t : taps)
        t = (float) (t / magnitude);
    return taps;
}

/** Decodes an embedded WAV (folded to mono). */
bool decodeEmbedded (const char* fileName, std::vector<float>& samples, double& rate)
{
    for (int i = 0; i < LoopMindCabIrs::namedResourceListSize; ++i)
    {
        const auto* resource = LoopMindCabIrs::namedResourceList[i];
        if (juce::String (LoopMindCabIrs::getNamedResourceOriginalFilename (resource)) != fileName)
            continue;
        int size = 0;
        const auto* data = LoopMindCabIrs::getNamedResource (resource, size);
        if (data == nullptr || size <= 0)
            return false;
        juce::WavAudioFormat wav;
        const std::unique_ptr<juce::AudioFormatReader> reader (
            wav.createReaderFor (new juce::MemoryInputStream (data, (size_t) size, false), true));
        if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
            return false;
        const auto length = (int) std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (reader->sampleRate * kMaxSourceSeconds));
        const auto channels = (int) std::clamp<unsigned int> (reader->numChannels, 1u, 2u);
        juce::AudioBuffer<float> buffer (channels, length);
        if (! reader->read (&buffer, 0, length, 0, true, channels > 1))
            return false;
        samples.assign ((size_t) length, 0.0f);
        for (int c = 0; c < channels; ++c)
            juce::FloatVectorOperations::addWithMultiply (samples.data(), buffer.getReadPointer (c), 1.0f / (float) channels, length);
        rate = reader->sampleRate;
        return true;
    }
    return false;
}
} // namespace

CabIrLibrary& CabIrLibrary::instance()
{
    static CabIrLibrary library;
    return library;
}

juce::File CabIrLibrary::folder() const
{
    if (customFolder != juce::File())
        return customFolder;
    auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    base = base.getChildFile ("Application Support");
   #endif
    return base.getChildFile ("LoopMind").getChildFile ("IRs");
}

juce::File CabIrLibrary::documentsFolder()
{
    return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("LoopMind").getChildFile ("IRs");
}

void CabIrLibrary::setFolder (const juce::File& f)
{
    const std::lock_guard guard (lock);
    customFolder = f;
    scanned = false;
}

uint32_t CabIrLibrary::idForName (const juce::String& fileName) noexcept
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

bool CabIrLibrary::readFileLocked (const juce::File& file, Source& out, juce::String& error) const
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
    {
        error = file.getFileName() + " is not a readable audio file.";
        return false;
    }

    const auto length = (int) std::min<juce::int64> (reader->lengthInSamples,
                                                     (juce::int64) (reader->sampleRate * kMaxSourceSeconds));
    const auto channels = (int) std::clamp<unsigned int> (reader->numChannels, 1u, 2u);
    juce::AudioBuffer<float> buffer (channels, length);
    if (! reader->read (&buffer, 0, length, 0, true, channels > 1))
    {
        error = file.getFileName() + " could not be read.";
        return false;
    }

    // A stereo IR is folded to mono: the cab runs the same response on each channel.
    out.samples.assign ((size_t) length, 0.0f);
    for (int c = 0; c < channels; ++c)
        juce::FloatVectorOperations::addWithMultiply (out.samples.data(), buffer.getReadPointer (c),
                                                      1.0f / (float) channels, length);
    out.rate = reader->sampleRate;
    out.name = file.getFileName();
    out.id = idForName (out.name);
    return true;
}

void CabIrLibrary::scanFolderLocked()
{
    if (scanned)
        return;
    scanned = true;
    // The app's IR folder, plus Documents/LoopMind/IRs (next to the NAM models folder) unless
    // a test pointed the library somewhere else.
    juce::Array<juce::File> files;
    for (const auto& dir : { folder(), customFolder == juce::File() ? documentsFolder() : juce::File() })
        if (dir != juce::File() && dir.isDirectory())
        {
            auto found = dir.findChildFiles (juce::File::findFiles, false, "*.wav;*.aif;*.aiff;*.flac");
            found.sort();
            files.addArray (found);
        }
    for (const auto& file : files)
    {
        if ((int) sources.size() >= kMaxEntries)
            break;
        const auto id = idForName (file.getFileName());
        if (std::any_of (sources.begin(), sources.end(), [id] (const Source& s) { return s.id == id; }))
            continue;
        Source source;
        juce::String error;
        if (readFileLocked (file, source, error))
            addSourceLocked (std::move (source));
    }
}

uint32_t CabIrLibrary::addSourceLocked (Source&& source)
{
    const auto id = source.id;
    const auto existing = std::find_if (sources.begin(), sources.end(), [id] (const Source& s) { return s.id == id; });
    if (existing != sources.end())
        *existing = std::move (source);
    else if ((int) sources.size() < kMaxEntries)
        sources.push_back (std::move (source));
    else
        return 0;

    const auto& stored = *std::find_if (sources.begin(), sources.end(), [id] (const Source& s) { return s.id == id; });
    for (const auto rate : rates)
        buildLocked (stored, rate);
    return id;
}

void CabIrLibrary::buildLocked (const Source& source, double rate)
{
    auto taps = makeTaps (source.samples, source.rate, rate, false);
    if (taps.empty())
        return;

    auto ir = std::make_unique<CabIr>();
    ir->id = source.id;
    ir->sampleRate = rate;
    ir->taps = std::move (taps);
    publishLocked (std::move (ir));
}

void CabIrLibrary::publishLocked (std::unique_ptr<CabIr> ir)
{
    const auto index = publishedCount.load (std::memory_order_relaxed);
    if (index >= kPublished)
        return;
    published[index].store (ir.get(), std::memory_order_release);
    owned.push_back (std::move (ir));
    publishedCount.store (index + 1, std::memory_order_release);
}

void CabIrLibrary::prepareBuiltIns (double rate)
{
    if (! (rate > 0.0))
        return;
    const std::lock_guard guard (lock);
    if (std::any_of (builtInRates.begin(), builtInRates.end(), [rate] (double r) { return std::abs (r - rate) < 0.5; }))
        return;
    builtInRates.push_back (rate);
    for (int model = 0; model < kNumBuiltInCabinets; ++model)
    {
        auto ir = std::make_unique<CabIr>();
        ir->id = kBuiltInIdBase + (uint32_t) model;
        ir->sampleRate = rate;
        ir->taps = designBuiltInCabinet (model, rate);
        const auto magnitude = bandMagnitude (ir->taps, rate);
        if (ir->taps.empty() || magnitude <= 1.0e-9)
            continue;
        for (auto& t : ir->taps)
            t = (float) (t / magnitude);
        publishLocked (std::move (ir));
    }

    // The embedded Adventure Kid AK-SPKRS cabinets: decoded once, then resampled, trimmed
    // and levelled like user IRs (plus pre-delay trimming) for each rate.
    if (embedded.empty())
        for (int i = 0; i < kNumAkCabinets; ++i)
        {
            Source source;
            source.id = kBuiltInIdBase + (uint32_t) (kFirstAkCabinet + i);
            source.name = kAkCabinetFiles[i];
            if (! decodeEmbedded (kAkCabinetFiles[i], source.samples, source.rate))
                source.samples.clear();
            embedded.push_back (std::move (source));
        }
    for (const auto& source : embedded)
    {
        auto taps = makeTaps (source.samples, source.rate, rate, true);
        if (taps.empty())
            continue;
        auto ir = std::make_unique<CabIr>();
        ir->id = source.id;
        ir->sampleRate = rate;
        ir->taps = std::move (taps);
        publishLocked (std::move (ir));
    }
}

void CabIrLibrary::prepareRate (double rate)
{
    if (! (rate > 0.0))
        return;
    const std::lock_guard guard (lock);
    scanFolderLocked();
    if (std::any_of (rates.begin(), rates.end(), [rate] (double r) { return std::abs (r - rate) < 0.5; }))
        return;
    rates.push_back (rate);
    for (const auto& source : sources)
        buildLocked (source, rate);
}

uint32_t CabIrLibrary::import (const juce::File& file, juce::String& error)
{
    const std::lock_guard guard (lock);
    scanFolderLocked();

    Source source;
    if (! readFileLocked (file, source, error))
        return 0;

    const auto dir = folder();
    auto target = dir.getChildFile (file.getFileName());
    if (file != target)
    {
        if (! dir.createDirectory())
        {
            error = "Could not create " + dir.getFullPathName();
            return 0;
        }
        if (target.existsAsFile() && ! target.hasIdenticalContentTo (file))
            target = target.getNonexistentSibling (true);
        if (! target.existsAsFile() && ! file.copyFileTo (target))
        {
            error = "Could not copy the IR to " + dir.getFullPathName();
            return 0;
        }
        source.name = target.getFileName();
        source.id = idForName (source.name);
    }

    for (const auto& s : sources)
        if (s.id == source.id && s.name != source.name)
        {
            error = "Rename " + file.getFileName() + ": its id collides with " + s.name + ".";
            return 0;
        }

    const auto id = addSourceLocked (std::move (source));
    if (id == 0)
        error = "The IR library is full (" + juce::String (kMaxEntries) + " files).";
    return id;
}

uint32_t CabIrLibrary::registerImpulse (const juce::String& name, const float* samples, int length, double sourceRate)
{
    if (samples == nullptr || length <= 0 || ! (sourceRate > 0.0))
        return 0;
    const std::lock_guard guard (lock);
    Source source;
    source.name = name;
    source.id = idForName (name);
    source.samples.assign (samples, samples + length);
    source.rate = sourceRate;
    return addSourceLocked (std::move (source));
}

const CabIr* CabIrLibrary::find (uint32_t id, double rate) const noexcept
{
    if (id == 0)
        return nullptr;
    // Newest first: a re-imported file replaces the older response.
    for (auto i = publishedCount.load (std::memory_order_acquire); i-- > 0;)
        if (const auto* ir = published[i].load (std::memory_order_acquire);
            ir != nullptr && ir->id == id && std::abs (ir->sampleRate - rate) < 0.5)
            return ir;
    return nullptr;
}

juce::String CabIrLibrary::nameFor (uint32_t id) const
{
    const std::lock_guard guard (lock);
    for (const auto& s : sources)
        if (s.id == id)
            return s.name;
    return {};
}

std::vector<CabIrLibrary::Item> CabIrLibrary::list() const
{
    const std::lock_guard guard (lock);
    const_cast<CabIrLibrary*> (this)->scanFolderLocked();
    std::vector<Item> items;
    for (const auto& s : sources)
        items.push_back ({ s.id, s.name });
    return items;
}
} // namespace lm
