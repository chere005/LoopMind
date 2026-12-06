#include "StemModelFile.h"

#include <juce_cryptography/juce_cryptography.h>

#include <map>
#include <tuple>
#include <mutex>

namespace lm
{
namespace StemModelFile
{
namespace
{
struct VerifiedKey
{
    juce::String path;
    juce::int64 size = 0;
    juce::int64 modified = 0;
    juce::String sha;
    bool operator< (const VerifiedKey& o) const
    {
        return std::tie (path, size, modified, sha) < std::tie (o.path, o.size, o.modified, o.sha);
    }
};

std::mutex verifiedLock;
std::map<VerifiedKey, bool> verified;
} // namespace

std::vector<juce::String> defaultUrls()
{
    return { "https://github.com/chere005/LoopMind/releases/download/LoopMind-models/" + juce::String (kFileName),
             "https://huggingface.co/datasets/Retrobear/demucs.cpp/resolve/main/" + juce::String (kFileName) };
}

juce::File path()
{
    if (const auto over = juce::SystemStats::getEnvironmentVariable ("LOOPMIND_STEM_MODEL", {}); over.isNotEmpty())
        return juce::File (over);
    auto folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    folder = folder.getChildFile ("Application Support");
   #endif
    return folder.getChildFile ("LoopMind").getChildFile ("models").getChildFile (kFileName);
}

juce::String hashOf (const juce::File& file)
{
    juce::FileInputStream in (file);
    if (! in.openedOk())
        return {};
    return juce::SHA256 (in).toHexString().toLowerCase();
}

bool verify (const juce::File& file, juce::int64 size, const juce::String& sha256)
{
    if (! file.existsAsFile() || file.getSize() != size)
        return false;
    const VerifiedKey key { file.getFullPathName(), size, file.getLastModificationTime().toMilliseconds(), sha256.toLowerCase() };
    {
        const std::lock_guard<std::mutex> lock (verifiedLock);
        if (const auto found = verified.find (key); found != verified.end())
            return found->second;
    }
    const auto ok = hashOf (file) == key.sha;
    const std::lock_guard<std::mutex> lock (verifiedLock);
    verified[key] = ok;
    return ok;
}

bool isInstalled()
{
    return verify (path(), kSize, kSha256);
}

//==============================================================================
struct Download::Shared
{
    std::atomic<bool> alive { true }, cancelled { false };
    StemPoster post;
    std::function<void (double, juce::int64, juce::int64)> onProgress;
    std::function<void (bool, const juce::String&)> onDone;
};

Download::Download (Spec s, std::function<void (double, juce::int64, juce::int64)> progress,
                    std::function<void (bool, const juce::String&)> done)
    : juce::Thread ("Stem model download"), spec (std::move (s)), shared (std::make_shared<Shared>())
{
    shared->post = spec.post;
    shared->onProgress = std::move (progress);
    shared->onDone = std::move (done);
}

Download::~Download()
{
    shared->alive = false;
    shared->cancelled = true;
    stopThread (30000);
}

void Download::start()
{
    startThread();
}

void Download::cancel()
{
    shared->cancelled = true;
}

bool Download::tryUrl (const juce::String& url, juce::String& error)
{
    const auto part = spec.target.getSiblingFile (spec.target.getFileName() + ".part");
    part.deleteFile();

    juce::URL u (url);
    auto stream = u.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                           .withConnectionTimeoutMs (20000)
                                           .withNumRedirectsToFollow (8));
    if (stream == nullptr)
    {
        error = "Could not connect to " + (u.isLocalFile() ? u.getLocalFile().getFullPathName() : u.getDomain());
        return false;
    }
    auto total = stream->getTotalLength();
    if (total <= 0)
        total = spec.size;

    {
        juce::FileOutputStream out (part);
        if (! out.openedOk())
        {
            error = "Could not write " + part.getFullPathName() + " (" + out.getStatus().getErrorMessage() + ")";
            return false;
        }
        std::vector<char> buffer (256 * 1024);
        juce::int64 done = 0;
        int lastPercent = -1;
        while (! stream->isExhausted())
        {
            if (shared->cancelled)
            {
                out.flush();
                part.deleteFile();
                error = "Cancelled";
                return false;
            }
            const auto n = stream->read (buffer.data(), (int) buffer.size());
            if (n < 0)
            {
                error = "The download was interrupted";
                part.deleteFile();
                return false;
            }
            if (n == 0)
                break;
            if (! out.write (buffer.data(), (size_t) n))
            {
                error = "Could not write the model (" + out.getStatus().getErrorMessage() + "). Is the disk full?";
                part.deleteFile();
                return false;
            }
            done += n;
            const auto percent = (int) std::min<juce::int64> (100, done * 100 / std::max<juce::int64> (1, total));
            if (percent != lastPercent)
            {
                lastPercent = percent;
                shared->post ([s = shared, done, total]
                {
                    if (s->alive && ! s->cancelled && s->onProgress)
                        s->onProgress ((double) done / (double) std::max<juce::int64> (1, total), done, total);
                });
            }
        }
        out.flush();
    }

    if (part.getSize() != spec.size)
    {
        error = "The download was incomplete (" + juce::String (part.getSize()) + " of " + juce::String (spec.size) + " bytes)";
        part.deleteFile();
        return false;
    }
    if (hashOf (part) != spec.sha256.toLowerCase())
    {
        error = "The downloaded file is not the expected model (checksum mismatch)";
        part.deleteFile();
        return false;
    }
    spec.target.getParentDirectory().createDirectory();
    spec.target.deleteFile();
    if (! part.moveFileTo (spec.target))
    {
        error = "Could not move the model into " + spec.target.getParentDirectory().getFullPathName();
        part.deleteFile();
        return false;
    }
    return true;
}

void Download::run()
{
    spec.target.getParentDirectory().createDirectory();
    juce::String last = "No download address";
    bool ok = false;
    for (const auto& url : spec.urls)
    {
        if (shared->cancelled)
            break;
        juce::String error;
        if (tryUrl (url, error))
        {
            ok = true;
            break;
        }
        last = error;
    }
    if (shared->cancelled)
        return;   // nothing is delivered after a cancel
    shared->post ([s = shared, ok, last]
    {
        if (s->alive && ! s->cancelled && s->onDone)
            s->onDone (ok, ok ? juce::String() : last);
    });
}
} // namespace StemModelFile
} // namespace lm
