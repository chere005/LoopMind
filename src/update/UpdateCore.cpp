#include "UpdateCore.h"

extern "C"
{
#include "monocypher.h"
#include "monocypher-ed25519.h"
}

#include <random>

namespace lm::update
{
namespace
{
bool allDigits (const juce::String& s)
{
    return s.isNotEmpty() && s.length() <= 9 && s.containsOnly ("0123456789");
}

juce::StringArray lines (const juce::String& text)
{
    juce::StringArray out;
    out.addTokens (text.replace ("\r\n", "\n").replace ("\r", "\n"), "\n", "");
    while (! out.isEmpty() && out[out.size() - 1].trim().isEmpty())
        out.remove (out.size() - 1);
    return out;
}

juce::MemoryBlock fromBase64 (const juce::String& text)
{
    juce::MemoryOutputStream out;
    if (! juce::Base64::convertFromBase64 (out, text.trim()))
        return {};
    return out.getMemoryBlock();
}

juce::String toBase64 (const void* data, size_t size)
{
    return juce::Base64::toBase64 (data, size);
}

/** scheme://host[:port]/path split; empty scheme when it is not of that form. */
struct UrlParts
{
    juce::String scheme, host, port, path;
};

UrlParts splitUrl (const juce::String& url)
{
    UrlParts p;
    const auto schemeEnd = url.indexOf ("://");
    if (schemeEnd <= 0)
        return {};
    p.scheme = url.substring (0, schemeEnd).toLowerCase();
    auto rest = url.substring (schemeEnd + 3);
    const auto slash = rest.indexOfChar ('/');
    auto hostPort = slash < 0 ? rest : rest.substring (0, slash);
    p.path = slash < 0 ? juce::String ("/") : rest.substring (slash);
    if (hostPort.containsChar ('@'))
        return {};   // no credentials in URLs
    if (hostPort.startsWithChar ('['))
    {
        const auto close = hostPort.indexOfChar (']');
        if (close < 0)
            return {};
        p.host = hostPort.substring (0, close + 1);
        const auto after = hostPort.substring (close + 1);
        if (after.isNotEmpty())
        {
            if (! after.startsWithChar (':'))
                return {};
            p.port = after.substring (1);
        }
    }
    else
    {
        const auto colon = hostPort.lastIndexOfChar (':');
        p.host = colon < 0 ? hostPort : hostPort.substring (0, colon);
        p.port = colon < 0 ? juce::String() : hostPort.substring (colon + 1);
    }
    p.host = p.host.toLowerCase();
    if (p.port.isNotEmpty() && ! allDigits (p.port))
        return {};
    return p;
}

constexpr const char* kSafeNameChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-+";

bool safeSegment (const juce::String& s)
{
    return s.isNotEmpty() && s.length() <= 200 && s.containsOnly (kSafeNameChars) && ! s.startsWithChar ('.')
           && ! s.contains ("..");
}

juce::String normaliseWindowsPath (juce::String path)
{
    path = path.replaceCharacter ('/', '\\').trim();
    while (path.endsWithChar ('\\'))
        path = path.dropLastCharacters (1);
    return path;
}

void fillRandom (uint8_t* out, size_t size)
{
    // std::random_device is the OS CSPRNG on MSVC (RtlGenRandom), libc++ (arc4random) and
    // libstdc++ (/dev/urandom or RDRAND); it is used only by the release tooling's key generator.
    std::random_device device;
    for (size_t i = 0; i < size; ++i)
        out[i] = (uint8_t) (device() & 0xff);
}

struct ParsedSignature
{
    juce::String error;
    bool prehashed = false;
    std::array<uint8_t, 8> keyId {};
    std::array<uint8_t, 64> signature {};
    juce::String trustedComment;
    std::array<uint8_t, 64> global {};
};

ParsedSignature parseSignatureText (const juce::String& text)
{
    ParsedSignature p;
    const auto l = lines (text);
    if (l.size() != 4 || ! l[0].startsWith ("untrusted comment:") || ! l[2].startsWith ("trusted comment: "))
    {
        p.error = "The update signature is not a minisign signature.";
        return p;
    }
    const auto sig = fromBase64 (l[1]);
    const auto global = fromBase64 (l[3]);
    if (sig.getSize() != 74 || global.getSize() != 64)
    {
        p.error = "The update signature is not a minisign signature.";
        return p;
    }
    const auto* s = static_cast<const uint8_t*> (sig.getData());
    if (s[0] == 'E' && s[1] == 'D')
        p.prehashed = true;
    else if (! (s[0] == 'E' && s[1] == 'd'))
    {
        p.error = "The update signature uses an unknown algorithm.";
        return p;
    }
    std::memcpy (p.keyId.data(), s + 2, 8);
    std::memcpy (p.signature.data(), s + 10, 64);
    std::memcpy (p.global.data(), global.getData(), 64);
    p.trustedComment = l[2].fromFirstOccurrenceOf ("trusted comment: ", false, false);
    return p;
}

SignatureCheck finishCheck (const ParsedSignature& p, const PublicKey& key, const uint8_t* message, size_t messageSize,
                            const juce::String& requiredVersion)
{
    SignatureCheck r;
    if (p.keyId != key.keyId)
    {
        r.error = "The update was signed by another key.";
        return r;
    }
    if (crypto_ed25519_check (p.signature.data(), key.key.data(), message, messageSize) != 0)
    {
        r.error = "The update signature does not match the file.";
        return r;
    }
    juce::MemoryBlock globalMessage (p.signature.data(), p.signature.size());
    const auto* comment = p.trustedComment.toRawUTF8();
    globalMessage.append (comment, std::strlen (comment));
    if (crypto_ed25519_check (p.global.data(), key.key.data(), static_cast<const uint8_t*> (globalMessage.getData()),
                              globalMessage.getSize()) != 0)
    {
        r.error = "The update signature's trusted comment was altered.";
        return r;
    }
    if (requiredVersion.isNotEmpty())
    {
        const auto tokens = juce::StringArray::fromTokens (p.trustedComment, "\t", "");
        if (! tokens.contains ("version:" + requiredVersion))
        {
            r.error = "The update signature is for another version than " + requiredVersion + ".";
            return r;
        }
    }
    r.ok = true;
    r.trustedComment = p.trustedComment;
    return r;
}

juce::String formatSignature (const SecretKey& key, const uint8_t prehash[64], const juce::String& trustedComment,
                              const juce::String& untrustedComment)
{
    uint8_t sig[64];
    crypto_ed25519_sign (sig, key.key.data(), prehash, 64);
    uint8_t line[74];
    line[0] = 'E';
    line[1] = 'D';
    std::memcpy (line + 2, key.keyId.data(), 8);
    std::memcpy (line + 10, sig, 64);

    juce::MemoryBlock globalMessage (sig, 64);
    const auto* comment = trustedComment.toRawUTF8();
    globalMessage.append (comment, std::strlen (comment));
    uint8_t global[64];
    crypto_ed25519_sign (global, key.key.data(), static_cast<const uint8_t*> (globalMessage.getData()), globalMessage.getSize());

    return "untrusted comment: " + untrustedComment + "\n" + toBase64 (line, sizeof (line)) + "\n"
           + "trusted comment: " + trustedComment + "\n" + toBase64 (global, sizeof (global)) + "\n";
}

bool blake2bOfFile (const juce::File& file, uint8_t out[64])
{
    juce::FileInputStream in (file);
    if (! in.openedOk())
        return false;
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init (&ctx, 64);
    juce::HeapBlock<uint8_t> buffer (1 << 16);
    for (;;)
    {
        const auto n = in.read (buffer.get(), 1 << 16);
        if (n < 0)
            return false;
        if (n == 0)
            break;
        crypto_blake2b_update (&ctx, buffer.get(), (size_t) n);
    }
    crypto_blake2b_final (&ctx, out);
    return true;
}
} // namespace

//==============================================================================
std::optional<Version> Version::parse (const juce::String& text)
{
    const auto t = text.trim();
    juce::StringArray parts;
    parts.addTokens (t, ".", "");
    if (parts.size() != 3 || t.endsWithChar ('.') || t.startsWithChar ('.'))
        return std::nullopt;
    for (const auto& part : parts)
        if (! allDigits (part))
            return std::nullopt;
    return Version { parts[0].getIntValue(), parts[1].getIntValue(), parts[2].getIntValue() };
}

std::optional<int> compareVersions (const juce::String& a, const juce::String& b)
{
    const auto l = Version::parse (a), r = Version::parse (b);
    if (! l || ! r)
        return std::nullopt;
    if (l->major != r->major) return l->major < r->major ? -1 : 1;
    if (l->minor != r->minor) return l->minor < r->minor ? -1 : 1;
    if (l->patch != r->patch) return l->patch < r->patch ? -1 : 1;
    return 0;
}

bool isNewer (const juce::String& candidate, const juce::String& running)
{
    const auto c = compareVersions (candidate, running);
    return c.has_value() && *c > 0;
}

//==============================================================================
juce::String currentPlatformKey()
{
   #if JUCE_WINDOWS
    return "windows-x86_64";
   #elif JUCE_MAC
    #if defined (__aarch64__) || defined (__arm64__)
    return "darwin-aarch64";
    #else
    return "darwin-x86_64";
    #endif
   #else
    return "linux-x86_64";
   #endif
}

bool isLoopbackUrl (const juce::String& url)
{
    const auto p = splitUrl (url);
    return p.scheme == "http" && (p.host == "127.0.0.1" || p.host == "localhost" || p.host == "[::1]");
}

juce::String loopbackFeed (const juce::String& value)
{
    const auto v = value.trim();
    return isLoopbackUrl (v) ? v : juce::String();
}

bool isAllowedAssetUrl (const juce::String& url, bool allowLoopback)
{
    if (url.containsAnyOf ("?#%\\ \t\r\n"))
        return false;
    if (url.startsWith (kAssetPrefix))
    {
        juce::StringArray segments;
        segments.addTokens (url.substring ((int) std::strlen (kAssetPrefix)), "/", "");
        return segments.size() == 2 && safeSegment (segments[0]) && safeSegment (segments[1]);
    }
    if (allowLoopback && isLoopbackUrl (url))
    {
        const auto path = splitUrl (url).path;
        juce::StringArray segments;
        segments.addTokens (path.substring (1), "/", "");
        if (segments.isEmpty())
            return false;
        for (const auto& s : segments)
            if (! safeSegment (s))
                return false;
        return true;
    }
    return false;
}

juce::String assetFileName (const juce::String& url)
{
    const auto name = url.fromLastOccurrenceOf ("/", false, false);
    return safeSegment (name) ? name : juce::String();
}

FeedResult parseFeed (const juce::String& json, const juce::String& platformKey, bool allowLoopback)
{
    FeedResult r;
    juce::var root;
    if (json.length() > kMaxFeedBytes || ! juce::JSON::parse (json, root).wasOk() || ! root.isObject())
    {
        r.error = "The update information is not readable.";
        return r;
    }
    if (root.getProperty ("app", {}).toString() != kAppName)
    {
        r.error = "The update information is not LoopMind's.";
        return r;
    }
    const auto entry = root.getProperty ("platforms", {}).getProperty (platformKey, {});
    if (! entry.isObject())
    {
        r.error = "There is no update for this system yet.";
        return r;
    }
    auto& e = r.entry;
    e.version = entry.getProperty ("version", {}).toString().trim();
    e.notes = entry.getProperty ("notes", {}).toString().substring (0, 4000);
    e.url = entry.getProperty ("url", {}).toString().trim();
    e.sha512 = entry.getProperty ("sha512", {}).toString().trim().toLowerCase();
    e.signature = entry.getProperty ("signature", {}).toString();
    const auto size = entry.getProperty ("size", {});
    e.size = (size.isInt() || size.isInt64() || size.isDouble()) ? (juce::int64) size : 0;

    if (! Version::parse (e.version))
        r.error = "The update does not announce a plain version.";
    else if (! isAllowedAssetUrl (e.url, allowLoopback) || assetFileName (e.url).isEmpty())
        r.error = "The update's download address is not LoopMind's release page.";
    else if (e.size <= 0 || e.size > kMaxAssetBytes)
        r.error = "The update's size is not plausible.";
    else if (e.sha512.length() != 128 || ! e.sha512.containsOnly ("0123456789abcdef"))
        r.error = "The update has no SHA-512 checksum.";
    else if (parseSignatureText (e.signature).error.isNotEmpty())
        r.error = "The update is not signed.";
    else
        r.ok = true;
    return r;
}

//==============================================================================
juce::String toHex (const uint8_t* data, size_t size)
{
    return juce::String::toHexString (data, (int) size, 0).toLowerCase();
}

juce::String sha512Hex (const void* data, size_t size)
{
    uint8_t hash[64];
    crypto_sha512 (hash, static_cast<const uint8_t*> (data), size);
    return toHex (hash, 64);
}

juce::String sha512HexOfFile (const juce::File& file)
{
    juce::FileInputStream in (file);
    if (! in.openedOk())
        return {};
    crypto_sha512_ctx ctx;
    crypto_sha512_init (&ctx);
    juce::HeapBlock<uint8_t> buffer (1 << 16);
    for (;;)
    {
        const auto n = in.read (buffer.get(), 1 << 16);
        if (n < 0)
            return {};
        if (n == 0)
            break;
        crypto_sha512_update (&ctx, buffer.get(), (size_t) n);
    }
    uint8_t hash[64];
    crypto_sha512_final (&ctx, hash);
    return toHex (hash, 64);
}

//==============================================================================
std::optional<PublicKey> parsePublicKey (const juce::String& text)
{
    for (const auto& line : lines (text))
    {
        if (line.startsWith ("untrusted comment:") || line.trim().isEmpty())
            continue;
        const auto raw = fromBase64 (line);
        const auto* b = static_cast<const uint8_t*> (raw.getData());
        if (raw.getSize() != 42 || b[0] != 'E' || b[1] != 'd')
            return std::nullopt;
        PublicKey key;
        std::memcpy (key.keyId.data(), b + 2, 8);
        std::memcpy (key.key.data(), b + 10, 32);
        return key;
    }
    return std::nullopt;
}

juce::String keyIdText (const std::array<uint8_t, 8>& keyId)
{
    juce::String s;
    for (int i = 7; i >= 0; --i)
        s << juce::String::toHexString ((int) keyId[(size_t) i]).paddedLeft ('0', 2);
    return s.toUpperCase();
}

juce::String publicKeyLine (const PublicKey& key)
{
    uint8_t raw[42];
    raw[0] = 'E';
    raw[1] = 'd';
    std::memcpy (raw + 2, key.keyId.data(), 8);
    std::memcpy (raw + 10, key.key.data(), 32);
    return toBase64 (raw, sizeof (raw));
}

juce::String formatPublicKey (const PublicKey& key)
{
    return "untrusted comment: minisign public key " + keyIdText (key.keyId) + "\n" + publicKeyLine (key) + "\n";
}

SignatureCheck verifySignature (const juce::String& signatureText, const PublicKey& key, const void* data, size_t size,
                                const juce::String& requiredVersion)
{
    const auto p = parseSignatureText (signatureText);
    if (p.error.isNotEmpty())
        return { false, p.error, {} };
    if (p.prehashed)
    {
        uint8_t hash[64];
        crypto_blake2b (hash, 64, static_cast<const uint8_t*> (data), size);
        return finishCheck (p, key, hash, 64, requiredVersion);
    }
    return finishCheck (p, key, static_cast<const uint8_t*> (data), size, requiredVersion);
}

SignatureCheck verifySignatureOfFile (const juce::String& signatureText, const PublicKey& key, const juce::File& file,
                                      const juce::String& requiredVersion)
{
    const auto p = parseSignatureText (signatureText);
    if (p.error.isNotEmpty())
        return { false, p.error, {} };
    if (p.prehashed)
    {
        uint8_t hash[64];
        if (! blake2bOfFile (file, hash))
            return { false, "The downloaded update cannot be read.", {} };
        return finishCheck (p, key, hash, 64, requiredVersion);
    }
    if (file.getSize() > 64 * 1024 * 1024)
        return { false, "The update signature must be prehashed for a file this large.", {} };
    juce::MemoryBlock data;
    if (! file.loadFileAsData (data))
        return { false, "The downloaded update cannot be read.", {} };
    return finishCheck (p, key, static_cast<const uint8_t*> (data.getData()), data.getSize(), requiredVersion);
}

//==============================================================================
SecretKey generateSecretKey()
{
    SecretKey key;
    uint8_t seed[32];
    fillRandom (seed, sizeof (seed));
    fillRandom (key.keyId.data(), key.keyId.size());
    uint8_t pk[32];
    crypto_ed25519_key_pair (key.key.data(), pk, seed);   // wipes the seed
    crypto_wipe (pk, sizeof (pk));
    return key;
}

PublicKey publicKeyOf (const SecretKey& key)
{
    PublicKey pk;
    pk.keyId = key.keyId;
    std::memcpy (pk.key.data(), key.key.data() + 32, 32);
    return pk;
}

juce::String formatSecretKey (const SecretKey& key)
{
    // sig_alg "Ed", kdf_alg 0 (not encrypted), chk_alg "B2", salt, opslimit, memlimit,
    // key id, secret key, BLAKE2b-256(sig_alg + key id + secret key)
    uint8_t raw[158] {};
    raw[0] = 'E'; raw[1] = 'd';
    raw[4] = 'B'; raw[5] = '2';
    std::memcpy (raw + 54, key.keyId.data(), 8);
    std::memcpy (raw + 62, key.key.data(), 64);
    uint8_t checked[2 + 8 + 64];
    checked[0] = 'E'; checked[1] = 'd';
    std::memcpy (checked + 2, key.keyId.data(), 8);
    std::memcpy (checked + 10, key.key.data(), 64);
    crypto_blake2b (raw + 126, 32, checked, sizeof (checked));
    const auto text = "untrusted comment: LoopMind update secret key (unencrypted minisign key; keep private)\n"
                      + toBase64 (raw, sizeof (raw)) + "\n";
    crypto_wipe (raw, sizeof (raw));
    crypto_wipe (checked, sizeof (checked));
    return text;
}

std::optional<SecretKey> parseSecretKey (const juce::String& text, juce::String& error)
{
    const auto l = lines (text);
    if (l.size() < 2)
    {
        error = "not a minisign secret key";
        return std::nullopt;
    }
    const auto raw = fromBase64 (l[1]);
    const auto* b = static_cast<const uint8_t*> (raw.getData());
    if (raw.getSize() != 158 || b[0] != 'E' || b[1] != 'd' || b[4] != 'B' || b[5] != '2')
    {
        error = "not a minisign secret key";
        return std::nullopt;
    }
    if (b[2] != 0 || b[3] != 0)
    {
        error = "the secret key is password-protected; LoopMind's tooling expects an unencrypted key (minisign -W)";
        return std::nullopt;
    }
    SecretKey key;
    std::memcpy (key.keyId.data(), b + 54, 8);
    std::memcpy (key.key.data(), b + 62, 64);
    uint8_t checked[2 + 8 + 64];
    checked[0] = 'E'; checked[1] = 'd';
    std::memcpy (checked + 2, b + 54, 8);
    std::memcpy (checked + 10, b + 62, 64);
    uint8_t sum[32];
    crypto_blake2b (sum, 32, checked, sizeof (checked));
    crypto_wipe (checked, sizeof (checked));
    if (crypto_verify32 (sum, b + 126) != 0)
    {
        error = "the secret key's checksum does not match (damaged file)";
        return std::nullopt;
    }
    return key;
}

juce::String signFile (const SecretKey& key, const juce::File& file, const juce::String& trustedComment,
                       const juce::String& untrustedComment)
{
    uint8_t hash[64];
    if (! blake2bOfFile (file, hash))
        return {};
    return formatSignature (key, hash, trustedComment, untrustedComment);
}

juce::String signData (const SecretKey& key, const void* data, size_t size, const juce::String& trustedComment,
                       const juce::String& untrustedComment)
{
    uint8_t hash[64];
    crypto_blake2b (hash, 64, static_cast<const uint8_t*> (data), size);
    return formatSignature (key, hash, trustedComment, untrustedComment);
}

juce::String trustedCommentFor (const juce::String& fileName, const juce::String& version, juce::int64 unixTime)
{
    return "timestamp:" + juce::String (unixTime) + "\tfile:" + fileName + "\tversion:" + version;
}

//==============================================================================
Eligibility windowsEligibility (const WindowsInstallFacts& facts, bool feedOverride)
{
    if (! facts.is64Bit)
        return { false, "LoopMind updates itself on 64-bit Windows only." };
    if (feedOverride)
        return { true, {} };
    const auto folder = normaliseWindowsPath (facts.exePath).upToLastOccurrenceOf ("\\", false, false);
    const auto expected = normaliseWindowsPath (facts.localAppData) + "\\Programs\\LoopMind";
    if (facts.localAppData.trim().isEmpty() || ! folder.equalsIgnoreCase (expected) || ! facts.hasUninstaller)
        return { false, "Only the installed copy of LoopMind updates itself. Install LoopMind with its installer to get updates." };
    return { true, {} };
}

CodeSignature parseCodesign (const juce::String& text)
{
    CodeSignature s;
    for (const auto& raw : lines (text))
    {
        const auto line = raw.trim();
        if (line.startsWith ("Identifier="))
            s.identifier = line.fromFirstOccurrenceOf ("=", false, false).trim();
        else if (line.startsWith ("TeamIdentifier="))
        {
            const auto team = line.fromFirstOccurrenceOf ("=", false, false).trim();
            if (team.length() == 10 && team.containsOnly ("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"))
                s.team = team;
        }
        else if (line == "Signature=adhoc")
            s.adhoc = true;
        else if (line.startsWith ("Authority=Developer ID Application: "))
            s.developerId = true;
        else if (line.startsWith ("Timestamp="))
            s.timestamp = true;

        if (line.startsWith ("CodeDirectory ") && line.contains ("flags=0x"))
        {
            const auto flags = line.fromFirstOccurrenceOf ("flags=0x", false, false)
                                   .fromFirstOccurrenceOf ("(", false, false)
                                   .upToFirstOccurrenceOf (")", false, false);
            const auto names = juce::StringArray::fromTokens (flags, ",", "");
            if (names.contains ("runtime"))
                s.hardened = true;
            if (names.contains ("adhoc"))
                s.adhoc = true;
        }
    }
    return s;
}

bool spctlSaysNotarized (const juce::String& text)
{
    for (const auto& line : lines (text))
        if (line.trim().startsWith ("source=Notarized Developer ID"))
            return text.contains (": accepted");
    return false;
}

Eligibility macEligibility (const MacInstallFacts& facts, bool feedOverride)
{
    const auto& path = facts.bundlePath;
    if (! path.endsWith (".app") || path.startsWith ("/Volumes/") || path.contains ("/AppTranslocation/"))
        return { false, "Move LoopMind to the Applications folder to update it." };
    if (! facts.parentWritable)
        return { false, "LoopMind cannot replace itself in " + path.upToLastOccurrenceOf ("/", false, false)
                            + " (no write access). Move it to the Applications folder." };
    if (feedOverride)
        return { true, {} };
    const auto& s = facts.signature;
    if (! s.developerId || s.adhoc || s.team.isEmpty() || ! s.hardened)
        return { false, "Only the Developer ID signed LoopMind updates itself." };
    return { true, {} };
}

juce::String checkMacBundle (const MacBundleFacts& facts, const juce::String& announced, const juce::String& runningVersion,
                             const juce::String& runningTeam, bool requireNotarized)
{
    if (facts.topLevelItems != 1 || facts.topLevelName != "LoopMind.app")
        return "The update holds " + (facts.topLevelItems == 1 ? facts.topLevelName : juce::String (facts.topLevelItems) + " items")
               + ", not just LoopMind.app.";
    if (runningTeam.isEmpty())
        return "This copy of LoopMind has no Developer ID team to compare the update with.";
    if (! Version::parse (announced))
        return "The update does not announce a plain version.";
    if (! facts.deepVerifyOk)
        return "The downloaded app does not verify: " + facts.verifyError.upToFirstOccurrenceOf ("\n", false, false);
    const auto& s = facts.signature;
    if (s.adhoc || ! s.developerId)
        return "The downloaded app is not signed by a Developer ID.";
    if (s.identifier != kBundleId)
        return "The downloaded app is not LoopMind.";
    if (s.team != runningTeam)
        return "The downloaded app is signed by a different team than this copy.";
    if (! s.hardened || ! s.timestamp)
        return "The downloaded app lacks the hardened runtime or a secure timestamp.";
    if (facts.shortVersion != announced)
        return "The downloaded app is version " + (facts.shortVersion.isEmpty() ? juce::String ("unknown") : facts.shortVersion)
               + ", not the announced " + announced + ".";
    if (! isNewer (facts.shortVersion, runningVersion))
        return "Version " + facts.shortVersion + " is not newer than " + runningVersion + ".";
    if (requireNotarized && ! facts.notarized)
        return "Apple has not notarized the downloaded app.";
    return {};
}

juce::String shellQuote (const juce::String& text)
{
    return "'" + text.replace ("'", "'\\''") + "'";
}

juce::String macSwapScript (int pid, const juce::String& currentApp, const juce::String& stagedApp)
{
    juce::String s;
    s << "#!/bin/sh\n"
      << "# LoopMind update helper: written by the running app after the update was verified, run once\n"
      << "# after it quits. Swaps the app (rolling back on failure) and reopens LoopMind.\n"
      << "PID=" << pid << "\n"
      << "CURRENT=" << shellQuote (currentApp) << "\n"
      << "STAGED=" << shellQuote (stagedApp) << "\n"
      << "NEXT=\"$CURRENT.update-new\"\n"
      << "OLD=\"$CURRENT.update-old\"\n"
      << "n=0\n"
      << "while kill -0 \"$PID\" 2>/dev/null; do\n"
      << "  n=$((n + 1))\n"
      << "  if [ \"$n\" -gt 1200 ]; then echo \"LoopMind did not quit\"; exit 1; fi\n"
      << "  sleep 0.1\n"
      << "done\n"
      << "/bin/rm -rf \"$NEXT\" \"$OLD\"\n"
      << "if ! /usr/bin/ditto \"$STAGED\" \"$NEXT\"; then /bin/rm -rf \"$NEXT\"; /usr/bin/open \"$CURRENT\"; exit 1; fi\n"
      << "if ! /bin/mv \"$CURRENT\" \"$OLD\"; then /bin/rm -rf \"$NEXT\"; /usr/bin/open \"$CURRENT\"; exit 1; fi\n"
      << "if /bin/mv \"$NEXT\" \"$CURRENT\"; then\n"
      << "  /bin/rm -rf \"$OLD\"\n"
      << "  echo \"LoopMind updated\"\n"
      << "else\n"
      << "  /bin/mv \"$OLD\" \"$CURRENT\"\n"
      << "  echo \"LoopMind update failed; the previous copy was restored\"\n"
      << "fi\n"
      << "/usr/bin/open \"$CURRENT\"\n";
    return s;
}

//==============================================================================
OfferStyle offerStyle (const SessionState& state)
{
    return state.transportRunning || state.recording ? OfferStyle::Badge : OfferStyle::Dialog;
}

InstallGate installGate (const SessionState& state)
{
    if (state.transportRunning || state.recording || state.exporting)
        return InstallGate::Blocked;
    return state.unsaved ? InstallGate::AskToSave : InstallGate::Go;
}
} // namespace lm::update
