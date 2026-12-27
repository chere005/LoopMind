#pragma once

// The pure rules of LoopMind's updater: no network, no UI, no processes. Everything here is unit
// tested on every platform (tests/UpdateTests.cpp), including the macOS rules that only run on a Mac.
//
// The model is MindSuite's (docs/RELEASING.md): ONE fixed feed baked into the app, per-platform
// entries naming a versioned release asset with its size, SHA-512 and a minisign (Ed25519)
// signature made by the key whose public half is compiled in (UpdateKey.h). Updates are asked for,
// never pushed, and never while the transport is running or a take is being recorded.

#include <juce_core/juce_core.h>
#include <array>
#include <cstdint>
#include <optional>

namespace lm::update
{
inline constexpr const char* kFeedUrl = "https://github.com/chere005/LoopMind/releases/download/LoopMind-updates/latest.json";
/** Every downloadable asset must live under this prefix (a versioned release of the same repo). */
inline constexpr const char* kAssetPrefix = "https://github.com/chere005/LoopMind/releases/download/";
inline constexpr const char* kAppName = "LoopMind";
inline constexpr const char* kBundleId = "com.loopmind.app";
/** Test-only feed override; only a loopback http address is honoured (loopbackFeed). */
inline constexpr const char* kFeedEnvVar = "LOOPMIND_UPDATE_FEED";
inline constexpr const char* kWindowsUninstaller = "Uninstall LoopMind.exe";
inline constexpr int kFirstCheckMs = 20 * 1000;
inline constexpr juce::int64 kCheckEveryMs = 12LL * 60 * 60 * 1000;
inline constexpr juce::int64 kMaxFeedBytes = 256 * 1024;
inline constexpr juce::int64 kMaxAssetBytes = 1024LL * 1024 * 1024;

//==============================================================================
// Versions: plain x.y.z only (no pre-releases in the feed).
struct Version
{
    int major = 0, minor = 0, patch = 0;
    static std::optional<Version> parse (const juce::String& text);
    juce::String toString() const { return juce::String (major) + "." + juce::String (minor) + "." + juce::String (patch); }
};

/** <0, 0, >0 like a comparison; nullopt when either side is not a plain x.y.z. */
std::optional<int> compareVersions (const juce::String& a, const juce::String& b);
/** True only when `candidate` is a plain version strictly newer than `running`. */
bool isNewer (const juce::String& candidate, const juce::String& running);

//==============================================================================
// Feed and URLs
/** "windows-x86_64", "darwin-aarch64", "darwin-x86_64", "linux-x86_64" for this build. */
juce::String currentPlatformKey();

/** The loopback feed URL if `value` is an http URL on 127.0.0.1 / localhost / [::1], else empty. */
juce::String loopbackFeed (const juce::String& value);
bool isLoopbackUrl (const juce::String& url);

/** https://github.com/chere005/LoopMind/releases/download/<tag>/<file> (no query, no "..", no
    escapes into another path); a loopback URL only when allowLoopback (tests). */
bool isAllowedAssetUrl (const juce::String& url, bool allowLoopback);
/** The file name an asset URL ends in, safe to use in a folder of ours ("" when it is not). */
juce::String assetFileName (const juce::String& url);

struct FeedEntry
{
    juce::String version, notes, url, sha512, signature;
    juce::int64 size = 0;
};

struct FeedResult
{
    bool ok = false;
    juce::String error;
    FeedEntry entry;
};

/** latest.json -> this platform's entry, refusing anything malformed, off-domain or unsigned:
    { "app": "LoopMind", "platforms": { "<key>": { version, notes, url, size, sha512, signature } } } */
FeedResult parseFeed (const juce::String& json, const juce::String& platformKey, bool allowLoopback);

//==============================================================================
// Hashes
juce::String toHex (const uint8_t* data, size_t size);
juce::String sha512Hex (const void* data, size_t size);
/** Streams the file; "" when it cannot be read. */
juce::String sha512HexOfFile (const juce::File& file);

//==============================================================================
// minisign (Ed25519). Public key: "Ed" + key id (8) + key (32), base64, optionally after an
// "untrusted comment:" line. Signature file: untrusted comment, base64("ED"|"Ed" + key id + sig),
// "trusted comment: ...", base64(global signature over sig + trusted comment).
struct PublicKey
{
    std::array<uint8_t, 8> keyId {};
    std::array<uint8_t, 32> key {};
};

struct SecretKey
{
    std::array<uint8_t, 8> keyId {};
    std::array<uint8_t, 64> key {};   // seed + public key (libsodium / minisign layout)
};

std::optional<PublicKey> parsePublicKey (const juce::String& text);
/** The two-line minisign .pub text. */
juce::String formatPublicKey (const PublicKey& key);
/** The base64 line alone (what UpdateKey.h embeds). */
juce::String publicKeyLine (const PublicKey& key);
/** Hex of the key id as minisign prints it (little-endian, upper case). */
juce::String keyIdText (const std::array<uint8_t, 8>& keyId);

struct SignatureCheck
{
    bool ok = false;
    juce::String error;
    juce::String trustedComment;
};

/** Verifies a minisign signature over `data`. When `requiredVersion` is given, the trusted comment
    must carry the tab-separated token "version:<requiredVersion>" (binds the file to its version). */
SignatureCheck verifySignature (const juce::String& signatureText, const PublicKey& key,
                                const void* data, size_t size, const juce::String& requiredVersion = {});
/** The same over a file, streamed (prehashed "ED" signatures; legacy "Ed" only below 64 MB). */
SignatureCheck verifySignatureOfFile (const juce::String& signatureText, const PublicKey& key,
                                      const juce::File& file, const juce::String& requiredVersion = {});

// Signing side (release tooling and tests only; the app never holds a secret key).
SecretKey generateSecretKey();
PublicKey publicKeyOf (const SecretKey& key);
/** Unencrypted minisign secret key file (minisign -W compatible). */
juce::String formatSecretKey (const SecretKey& key);
std::optional<SecretKey> parseSecretKey (const juce::String& text, juce::String& error);
/** A prehashed ("ED") minisign signature of the file. */
juce::String signFile (const SecretKey& key, const juce::File& file, const juce::String& trustedComment,
                       const juce::String& untrustedComment = "signature from LoopMind update key");
juce::String signData (const SecretKey& key, const void* data, size_t size, const juce::String& trustedComment,
                       const juce::String& untrustedComment = "signature from LoopMind update key");
/** "timestamp:<unix>\tfile:<name>\tversion:<v>" */
juce::String trustedCommentFor (const juce::String& fileName, const juce::String& version, juce::int64 unixTime);

//==============================================================================
// Can this copy replace itself?
struct Eligibility
{
    bool ok = false;
    juce::String why;
};

struct WindowsInstallFacts
{
    juce::String exePath;          // the running LoopMind.exe
    juce::String localAppData;     // %LOCALAPPDATA%
    bool hasUninstaller = false;   // "Uninstall LoopMind.exe" beside it (the installer's mark)
    bool is64Bit = true;
};

/** Only the copy the per-user installer put in %LOCALAPPDATA%\Programs\LoopMind (it has the
    uninstaller next to it) updates itself; a loopback test feed lifts the location rule. */
Eligibility windowsEligibility (const WindowsInstallFacts& facts, bool feedOverride);

/** `codesign -dvv` output as facts; every field empty/false when the text does not say it. */
struct CodeSignature
{
    juce::String identifier, team;
    bool adhoc = false, developerId = false, hardened = false, timestamp = false;
};
CodeSignature parseCodesign (const juce::String& text);
/** `spctl --assess --type execute --verbose=4` output says "Notarized Developer ID". */
bool spctlSaysNotarized (const juce::String& text);

struct MacInstallFacts
{
    juce::String bundlePath;      // the running LoopMind.app
    bool parentWritable = false;  // its folder can take the swap
    CodeSignature signature;      // of the running copy
};
Eligibility macEligibility (const MacInstallFacts& facts, bool feedOverride);

/** What the Mac side learned about the app inside a downloaded zip. */
struct MacBundleFacts
{
    int topLevelItems = 0;            // visible items in the unpacked zip
    juce::String topLevelName;        // the single one, expected "LoopMind.app"
    bool deepVerifyOk = false;        // codesign --verify --deep --strict
    juce::String verifyError;
    CodeSignature signature;
    juce::String shortVersion;        // CFBundleShortVersionString
    bool notarized = false;           // spctl says Notarized Developer ID
};
/** "" when the bundle is an acceptable update for the running copy, else the reason in plain words
    (same bundle id, same Team ID, Developer ID, hardened runtime + timestamp, announced and newer
    version, notarized unless a loopback test feed is in use). */
juce::String checkMacBundle (const MacBundleFacts& facts, const juce::String& announced,
                             const juce::String& runningVersion, const juce::String& runningTeam,
                             bool requireNotarized);

/** POSIX single quoting for the helper script. */
juce::String shellQuote (const juce::String& text);
/** The helper that runs after LoopMind quits: waits for `pid`, copies the verified app beside the
    current one, swaps them (rolling back on failure), removes the old copy and reopens LoopMind. */
juce::String macSwapScript (int pid, const juce::String& currentApp, const juce::String& stagedApp);

//==============================================================================
// When may the updater speak, and when may it install?
struct SessionState
{
    bool transportRunning = false;   // the transport or any clip is playing
    bool recording = false;          // armed, counting in, recording or overdubbing
    bool unsaved = false;            // the session has edits not saved to a project
    bool exporting = false;          // an export or the Stems folder is being written
};

enum class OfferStyle { Dialog, Badge };
/** Never a modal while music is playing or a take is being recorded: a badge instead. */
OfferStyle offerStyle (const SessionState& state);

enum class InstallGate { Go, AskToSave, Blocked };
/** Blocked while playing, recording or exporting; AskToSave when the session is unsaved. */
InstallGate installGate (const SessionState& state);
} // namespace lm::update
