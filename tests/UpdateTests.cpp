// Updater tests: feed parsing, versions, URL allowlist, SHA-512 / Ed25519 / minisign vectors,
// eligibility rules for both platforms (the macOS ones as pure logic), prompt and install gating
// while the transport runs or records, and a loopback end-to-end rehearsal of the Windows path
// (feed + signed fake installer served on 127.0.0.1, up to launching the installer, stubbed).

#include "update/UpdateCore.h"
#include "update/UpdateKey.h"
#include "update/Updater.h"
#include "model/AppSettings.h"

extern "C"
{
#include "monocypher-ed25519.h"
}

#include <juce_core/juce_core.h>
#include <map>
#include <mutex>

using namespace lm::update;

namespace
{
// Produced independently with Node's OpenSSL (Ed25519 + BLAKE2b-512) from the RFC 8032 test 1 seed
// and key id 0123456789abcdef, and accepted by MindSuite's tools/minisign-verify.mjs.
constexpr const char* kVectorPublicKey = "untrusted comment: minisign public key\n"
                                         "RWQBI0VniavN79damAGCsQq31Uv+08lkBzoO4XLz2qYjJa8CGmj3B1Ea\n";
constexpr const char* kVectorData = "LoopMind minisign test vector\n";
constexpr const char* kVectorSignature =
    "untrusted comment: signature from minisign secret key\n"
    "RUQBI0VniavN70GvyYg59WGVyYkTCPimCU55xlZ9+iGPJvC+4DD0FcTZ9GhptA2u7Rz5TgXeQrQDli63UMtECkrClkroLhYTdQA=\n"
    "trusted comment: timestamp:1764979200\tfile:vector.txt\tversion:1.2.3\n"
    "r8chN5T/dej5O55nV5P4YMwUA0QBrv/eMYX3dcdWo9E4aFRPyF0ZmJXe7ijkbKVxphb/xeOs3FSVaAZvYTvnBg==\n";
constexpr const char* kVectorLegacySignature =
    "untrusted comment: legacy\n"
    "RWQBI0VniavN70IsHWfg9rtCgDOf2wP6pgfeIcFkxU+8AOO6SELjROps4wmO+2esrY+k/dLVh4ICcpr0ie61Dn3Iem1NIrATcQA=\n"
    "trusted comment: timestamp:1764979200\tfile:vector.txt\tversion:1.2.3\n"
    "wkAjHe6hujRSvku66sluEBMCnuB4EBhPhSd01yCGV6TpciuEUJXu8Gm+LNPlOZqz8B0DxJWCu09NkLNET6GmBg==\n";

juce::MemoryBlock hexBytes (const char* hex)
{
    juce::MemoryBlock b;
    b.loadFromHexString (hex);
    return b;
}

juce::MemoryBlock bytesOf (const juce::String& text)
{
    return { text.toRawUTF8(), text.getNumBytesAsUTF8() };
}

/** Structurally valid minisign text (zero bytes) for feed-parsing tests; it verifies nothing. */
const juce::String kSigned = []
{
    juce::MemoryBlock sig (74, true), global (64, true);
    sig[0] = 'E';
    sig[1] = 'D';
    return "untrusted comment: x\n" + juce::Base64::toBase64 (sig.getData(), sig.getSize()) + "\ntrusted comment: version:0.6.0\n"
           + juce::Base64::toBase64 (global.getData(), global.getSize()) + "\n";
}();

juce::String feedJson (const juce::String& platform, const juce::String& version, const juce::String& url,
                       juce::int64 size, const juce::String& sha, const juce::String& signature, const juce::String& app = "LoopMind")
{
    auto* entry = new juce::DynamicObject();
    entry->setProperty ("version", version);
    entry->setProperty ("notes", "Faster loops.");
    entry->setProperty ("url", url);
    entry->setProperty ("size", size);
    entry->setProperty ("sha512", sha);
    entry->setProperty ("signature", signature);
    auto* platforms = new juce::DynamicObject();
    platforms->setProperty (platform, juce::var (entry));
    auto* root = new juce::DynamicObject();
    root->setProperty ("app", app);
    root->setProperty ("platforms", juce::var (platforms));
    return juce::JSON::toString (juce::var (root));
}

const juce::String kGoodUrl = "https://github.com/chere005/LoopMind/releases/download/v0.6.0/LoopMind_0.6.0_x64-setup.exe";
const juce::String kSha = juce::String::repeatedString ("ab", 64);

//==============================================================================
/** A tiny HTTP/1.1 server on 127.0.0.1 serving fixed bodies (404 for anything else). */
class LoopbackServer final : private juce::Thread
{
public:
    LoopbackServer() : juce::Thread ("update test server")
    {
        listening = listener.createListener (0, "127.0.0.1");
        port = listener.getBoundPort();
        startThread();
    }

    ~LoopbackServer() override
    {
        signalThreadShouldExit();
        listener.close();
        {
            juce::StreamingSocket poke;   // unblocks accept() where close() does not
            poke.connect ("127.0.0.1", port, 200);
        }
        stopThread (5000);
    }

    bool ok() const { return listening && port > 0; }
    juce::String url (const juce::String& path) const { return "http://127.0.0.1:" + juce::String (port) + path; }

    void set (const juce::String& path, const juce::MemoryBlock& body)
    {
        const std::scoped_lock lock (mutex);
        files[path] = body;
    }

    void set (const juce::String& path, const juce::String& text) { set (path, bytesOf (text)); }

    int hits (const juce::String& path)
    {
        const std::scoped_lock lock (mutex);
        return counts[path];
    }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            std::unique_ptr<juce::StreamingSocket> client (listener.waitForNextConnection());
            if (client == nullptr || threadShouldExit())
            {
                if (threadShouldExit())
                    return;
                wait (5);
                continue;
            }
            serve (*client);
        }
    }

    void serve (juce::StreamingSocket& client)
    {
        juce::MemoryBlock request;
        char buffer[2048];
        while (request.toString().indexOf ("\r\n\r\n") < 0)
        {
            if (client.waitUntilReady (true, 3000) != 1)
                return;
            const auto n = client.read (buffer, sizeof (buffer), false);
            if (n <= 0)
                return;
            request.append (buffer, (size_t) n);
            if (request.getSize() > 32768)
                return;
        }
        const auto line = request.toString().upToFirstOccurrenceOf ("\r\n", false, false);
        const auto path = line.fromFirstOccurrenceOf (" ", false, false).upToFirstOccurrenceOf (" ", false, false);
        juce::MemoryBlock body;
        bool found = false;
        {
            const std::scoped_lock lock (mutex);
            ++counts[path];
            if (const auto it = files.find (path); it != files.end())
            {
                found = true;
                body = it->second;
            }
        }
        juce::String head = found ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 404 Not Found\r\n";
        head << "Content-Length: " << (juce::int64) (found ? body.getSize() : 0) << "\r\n"
             << "Content-Type: application/octet-stream\r\nConnection: close\r\n\r\n";
        client.write (head.toRawUTF8(), (int) head.getNumBytesAsUTF8());
        for (size_t at = 0; found && at < body.getSize();)
        {
            const auto chunk = (int) juce::jmin ((size_t) 65536, body.getSize() - at);
            const auto sent = client.write (static_cast<const char*> (body.getData()) + at, chunk);
            if (sent <= 0)
                break;
            at += (size_t) sent;
        }
        client.close();
    }

    juce::StreamingSocket listener;
    bool listening = false;
    int port = -1;
    std::mutex mutex;
    std::map<juce::String, juce::MemoryBlock> files;
    std::map<juce::String, int> counts;
};

/** A release on the loopback server: signed fake installers and latest.json. */
struct Rehearsal
{
    SecretKey key = generateSecretKey();
    LoopbackServer server;
    juce::File folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                            .getChildFile ("loopmind-update-test-" + juce::Uuid().toString());

    ~Rehearsal() { folder.deleteRecursively(); }

    static juce::MemoryBlock installerBytes (const juce::String& version)
    {
        juce::MemoryOutputStream out;
        out << "MZ fake LoopMind installer " << version << "\n";
        for (int i = 0; i < 20000; ++i)
            out.writeInt (i * 2654435761u);   // ~80 KB: several reads
        return out.getMemoryBlock();
    }

    /** Publishes `version`; the tamper hooks alter what the feed says. */
    FeedEntry publish (const juce::String& version, const juce::String& signedVersion = {},
                       const std::function<void (FeedEntry&, juce::MemoryBlock&)>& tamper = {})
    {
        auto bytes = installerBytes (version);
        const auto name = "LoopMind_" + version + "_x64-setup.exe";
        FeedEntry e;
        e.version = version;
        e.url = server.url ("/v" + version + "/" + name);
        e.size = (juce::int64) bytes.getSize();
        e.sha512 = sha512Hex (bytes.getData(), bytes.getSize());
        e.signature = signData (key, bytes.getData(), bytes.getSize(),
                                trustedCommentFor (name, signedVersion.isEmpty() ? version : signedVersion, 1764979200));
        if (tamper)
            tamper (e, bytes);
        server.set ("/v" + version + "/" + name, bytes);
        server.set ("/latest.json", feedJson ("windows-x86_64", e.version, e.url, e.size, e.sha512, e.signature));
        return e;
    }

    std::shared_ptr<UpdateService> service (const juce::String& running = "0.5.0")
    {
        UpdateService::Options o;
        o.feedUrl = server.url ("/latest.json");
        o.allowLoopback = true;
        o.platformKey = "windows-x86_64";
        o.runningVersion = running;
        o.publicKey = publicKeyOf (key);
        o.downloadFolder = folder;
        o.timeoutMs = 5000;
        return std::make_shared<UpdateService> (o);
    }
};

struct FakeUi final : UpdateUi
{
    OfferChoice offerAnswer = OfferChoice::Later;
    bool restartAnswer = false;
    SaveChoice saveAnswer = SaveChoice::Cancel;
    int offers = 0, restarts = 0, saveQuestions = 0;
    juce::StringArray messages;
    juce::String badge;

    void offerUpdate (const FeedEntry&, const juce::String&, std::function<void (OfferChoice)> done) override
    {
        ++offers;
        done (offerAnswer);
    }
    void offerRestart (const juce::String&, std::function<void (bool)> done) override
    {
        ++restarts;
        done (restartAnswer);
    }
    void askToSave (std::function<void (SaveChoice)> done) override
    {
        ++saveQuestions;
        done (saveAnswer);
    }
    void showMessage (const juce::String& title, const juce::String& text) override { messages.add (title + ": " + text); }
    void setBadge (const juce::String& text) override { badge = text; }
};

/** Inline threading, a session the test drives, and a stubbed installer launch. */
struct Harness
{
    FakeUi ui;
    SessionState session;
    juce::String skipped;
    bool automatic = true;
    int saves = 0, quits = 0;
    bool saveSucceeds = true;
    juce::File launchedExe;
    juce::StringArray launchedArgs;
    std::unique_ptr<UpdateController> controller;

    Harness (std::shared_ptr<UpdateService> service)
    {
        auto installer = std::make_shared<WindowsInstaller> ([this] (const juce::File& exe, const juce::StringArray& args)
        {
            launchedExe = exe;
            launchedArgs = args;
            return true;
        });
        UpdateHost host;
        host.session = [this] { return session; };
        host.saveProject = [this] (std::function<void (bool)> done)
        {
            ++saves;
            if (saveSucceeds)
                session.unsaved = false;
            done (saveSucceeds);
        };
        host.quit = [this] { ++quits; };
        host.skippedVersion = [this] { return skipped; };
        host.setSkippedVersion = [this] (const juce::String& v) { skipped = v; };
        host.automaticChecks = [this] { return automatic; };
        host.eligibility = [] { return Eligibility { true, {} }; };
        host.background = [] (std::function<void()> work) { work(); };
        host.toMessageThread = [] (std::function<void()> work) { work(); };
        controller = std::make_unique<UpdateController> (std::move (service), std::move (installer), ui, std::move (host));
    }
};
} // namespace

//==============================================================================
class UpdateVersionTests final : public juce::UnitTest
{
public:
    UpdateVersionTests() : juce::UnitTest ("UpdateVersion") {}

    void runTest() override
    {
        beginTest ("plain x.y.z only");
        expect (Version::parse ("0.5.0").has_value());
        expect (Version::parse (" 1.20.3 ").has_value());
        for (const auto* bad : { "", "1", "1.2", "1.2.3.4", "1.2.x", "v1.2.3", "1.2.3-rc1", "1..3", ".1.2", "1.2.", "-1.2.3", "1.2.+3" })
            expect (! Version::parse (bad).has_value(), bad);

        beginTest ("numeric comparison, not text");
        expectEquals (*compareVersions ("0.10.0", "0.9.9"), 1);
        expectEquals (*compareVersions ("1.0.0", "1.0.0"), 0);
        expectEquals (*compareVersions ("0.5.0", "0.5.1"), -1);
        expectEquals (*compareVersions ("2.0.0", "10.0.0"), -1);
        expect (! compareVersions ("1.0", "1.0.0").has_value());

        beginTest ("strictly newer");
        expect (isNewer ("0.5.1", "0.5.0"));
        expect (isNewer ("1.0.0", "0.99.99"));
        expect (! isNewer ("0.5.0", "0.5.0"));
        expect (! isNewer ("0.4.9", "0.5.0"));
        expect (! isNewer ("garbage", "0.5.0"));
        expect (! isNewer ("0.6.0", "garbage"));
    }
};

class UpdateFeedTests final : public juce::UnitTest
{
public:
    UpdateFeedTests() : juce::UnitTest ("UpdateFeed") {}

    void runTest() override
    {
        beginTest ("a complete entry parses");
        {
            const auto r = parseFeed (feedJson ("windows-x86_64", "0.6.0", kGoodUrl, 1234, kSha.toUpperCase(), kSigned),
                                      "windows-x86_64", false);
            expect (r.ok, r.error);
            expectEquals (r.entry.version, juce::String ("0.6.0"));
            expectEquals (r.entry.url, kGoodUrl);
            expectEquals (r.entry.size, (juce::int64) 1234);
            expectEquals (r.entry.sha512, kSha);   // normalised to lower case
            expectEquals (r.entry.notes, juce::String ("Faster loops."));
        }

        beginTest ("another platform's entry is 'no update for this system'");
        {
            const auto r = parseFeed (feedJson ("darwin-aarch64", "0.6.0", kGoodUrl, 1, kSha, kSigned), "windows-x86_64", false);
            expect (! r.ok);
            expect (r.error.startsWith ("There is no update for this system"));
        }

        beginTest ("malformed or incomplete feeds are refused");
        {
            const auto refuse = [this] (const juce::String& json, const juce::String& why)
            {
                expect (! parseFeed (json, "windows-x86_64", false).ok, why);
            };
            refuse ("", "empty");
            refuse ("not json", "not json");
            refuse ("[]", "array");
            refuse (feedJson ("windows-x86_64", "0.6.0", kGoodUrl, 1, kSha, kSigned, "MindSuite"), "another app");
            refuse (feedJson ("windows-x86_64", "0.6", kGoodUrl, 1, kSha, kSigned), "version");
            refuse (feedJson ("windows-x86_64", "0.6.0-rc1", kGoodUrl, 1, kSha, kSigned), "pre-release");
            refuse (feedJson ("windows-x86_64", "0.6.0", kGoodUrl, 0, kSha, kSigned), "zero size");
            refuse (feedJson ("windows-x86_64", "0.6.0", kGoodUrl, kMaxAssetBytes + 1, kSha, kSigned), "huge");
            refuse (feedJson ("windows-x86_64", "0.6.0", kGoodUrl, 1, kSha.substring (2), kSigned), "short sha");
            refuse (feedJson ("windows-x86_64", "0.6.0", kGoodUrl, 1, kSha.replace ("a", "g"), kSigned), "non-hex sha");
            refuse (feedJson ("windows-x86_64", "0.6.0", kGoodUrl, 1, kSha, ""), "unsigned");
            refuse (feedJson ("windows-x86_64", "0.6.0", kGoodUrl, 1, kSha, "untrusted comment: x\nnope\n"), "bad signature");
            refuse (feedJson ("windows-x86_64", "0.6.0", "https://example.com/LoopMind.exe", 1, kSha, kSigned), "off-domain");
            refuse (feedJson ("windows-x86_64", "0.6.0", "http://127.0.0.1:8080/x/LoopMind.exe", 1, kSha, kSigned),
                    "loopback without the test override");
        }

        beginTest ("a loopback asset only with the test override");
        expect (parseFeed (feedJson ("windows-x86_64", "0.6.0", "http://127.0.0.1:8080/v0.6.0/LoopMind.exe", 1, kSha, kSigned),
                           "windows-x86_64", true).ok);

        beginTest ("loopback feed override");
        expectEquals (loopbackFeed ("http://127.0.0.1:4321/latest.json"), juce::String ("http://127.0.0.1:4321/latest.json"));
        expectEquals (loopbackFeed ("http://localhost:80/feed.json"), juce::String ("http://localhost:80/feed.json"));
        expectEquals (loopbackFeed ("http://[::1]:80/feed.json"), juce::String ("http://[::1]:80/feed.json"));
        expect (loopbackFeed ("https://127.0.0.1/latest.json").isEmpty());
        expect (loopbackFeed ("http://127.0.0.1.evil.com/latest.json").isEmpty());
        expect (loopbackFeed ("http://evil.com@127.0.0.1/latest.json").isEmpty());
        expect (loopbackFeed ("http://192.168.1.2/latest.json").isEmpty());
        expect (loopbackFeed ("").isEmpty());
    }
};

class UpdateUrlAllowlistTests final : public juce::UnitTest
{
public:
    UpdateUrlAllowlistTests() : juce::UnitTest ("UpdateUrlAllowlist") {}

    void runTest() override
    {
        beginTest ("only https assets of chere005/LoopMind releases");
        expect (isAllowedAssetUrl (kGoodUrl, false));
        expect (isAllowedAssetUrl ("https://github.com/chere005/LoopMind/releases/download/v0.6.0/LoopMind_0.6.0_aarch64.app.zip", false));
        for (const auto* bad : {
                 "http://github.com/chere005/LoopMind/releases/download/v0.6.0/LoopMind.exe",           // not https
                 "https://github.com/chere005/MindSuite/releases/download/v0.6.0/LoopMind.exe",         // other repo
                 "https://github.com/evil/LoopMind/releases/download/v0.6.0/LoopMind.exe",              // other owner
                 "https://github.com.evil.com/chere005/LoopMind/releases/download/v1/LoopMind.exe",     // look-alike host
                 "https://evil.com/https://github.com/chere005/LoopMind/releases/download/v1/x.exe",    // embedded
                 "https://github.com/chere005/LoopMind/releases/download/LoopMind.exe",                 // no tag
                 "https://github.com/chere005/LoopMind/releases/download/v1/sub/LoopMind.exe",          // extra path
                 "https://github.com/chere005/LoopMind/releases/download/../x/LoopMind.exe",            // traversal
                 "https://github.com/chere005/LoopMind/releases/download/v1/..",                        // traversal
                 "https://github.com/chere005/LoopMind/releases/download/v1/%2e%2e",                    // escapes
                 "https://github.com/chere005/LoopMind/releases/download/v1/x.exe?redirect=evil",       // query
                 "https://github.com/chere005/LoopMind/releases/download/v1/x.exe#frag",
                 "https://github.com/chere005/LoopMind/releases/download/v1/.hidden",
                 "https://github.com/chere005/LoopMind/releases/download/v1/a b.exe",
                 "https://user@github.com/chere005/LoopMind/releases/download/v1/x.exe",
                 "file:///C:/LoopMind.exe",
                 "" })
            expect (! isAllowedAssetUrl (bad, false), bad);

        beginTest ("loopback only when allowed, and never a remote http host");
        expect (isAllowedAssetUrl ("http://127.0.0.1:5555/v0.6.0/LoopMind_0.6.0_x64-setup.exe", true));
        expect (! isAllowedAssetUrl ("http://127.0.0.1:5555/v0.6.0/LoopMind_0.6.0_x64-setup.exe", false));
        expect (! isAllowedAssetUrl ("http://10.0.0.1:5555/v0.6.0/LoopMind.exe", true));
        expect (! isAllowedAssetUrl ("http://127.0.0.1:5555/../LoopMind.exe", true));

        beginTest ("asset file names");
        expectEquals (assetFileName (kGoodUrl), juce::String ("LoopMind_0.6.0_x64-setup.exe"));
        expect (assetFileName ("https://x/..").isEmpty());
        expect (assetFileName ("https://x/").isEmpty());
    }
};

class UpdateCryptoTests final : public juce::UnitTest
{
public:
    UpdateCryptoTests() : juce::UnitTest ("UpdateCrypto") {}

    void runTest() override
    {
        beginTest ("SHA-512 vectors (FIPS 180-2)");
        expectEquals (sha512Hex ("abc", 3),
                      juce::String ("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                                    "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"));
        expectEquals (sha512Hex ("", 0),
                      juce::String ("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
                                    "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e"));
        {
            const auto file = juce::File::createTempFile ("sha");
            juce::MemoryBlock big (300000);
            for (size_t i = 0; i < big.getSize(); ++i)
                big[i] = (char) (i * 31);
            file.replaceWithData (big.getData(), big.getSize());
            expectEquals (sha512HexOfFile (file), sha512Hex (big.getData(), big.getSize()), "streamed = one shot");
            file.deleteFile();
        }

        beginTest ("Ed25519 RFC 8032 test 1 (SHA-512 Ed25519)");
        {
            const auto seed = hexBytes ("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
            const auto expectedPk = hexBytes ("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
            const auto expectedSig = hexBytes ("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e3970"
                                               "1cf9b46bd25bf5f0595bbe24655141438e7a100b");
            uint8_t s[32], sk[64], pk[32], sig[64];
            std::memcpy (s, seed.getData(), 32);
            crypto_ed25519_key_pair (sk, pk, s);
            expect (std::memcmp (pk, expectedPk.getData(), 32) == 0, "public key");
            crypto_ed25519_sign (sig, sk, nullptr, 0);
            expect (std::memcmp (sig, expectedSig.getData(), 64) == 0, "signature");
            expectEquals (crypto_ed25519_check (static_cast<const uint8_t*> (expectedSig.getData()), pk, nullptr, 0), 0);
            sig[5] ^= 1;
            expect (crypto_ed25519_check (sig, pk, nullptr, 0) != 0, "a flipped bit fails");
        }

        const auto key = parsePublicKey (kVectorPublicKey);
        const juce::String data (kVectorData);
        expect (key.has_value());
        expectEquals (keyIdText (key->keyId), juce::String ("EFCDAB8967452301"));

        beginTest ("the key compiled into LoopMind is a minisign public key");
        expect (parsePublicKey (kUpdatePublicKey).has_value());
        expect (trustedPublicKey().key == parsePublicKey (kUpdatePublicKey)->key);

        beginTest ("minisign vector (prehashed ED) verifies");
        {
            const auto r = verifySignature (kVectorSignature, *key, data.toRawUTF8(), (size_t) data.length(), "1.2.3");
            expect (r.ok, r.error);
            expectEquals (r.trustedComment, juce::String ("timestamp:1764979200\tfile:vector.txt\tversion:1.2.3"));
        }

        beginTest ("minisign vector (legacy Ed) verifies");
        {
            const auto r = verifySignature (kVectorLegacySignature, *key, data.toRawUTF8(), (size_t) data.length(), "1.2.3");
            expect (r.ok, r.error);
        }

        beginTest ("tampering is refused");
        {
            const juce::String other ("LoopMind minisign test vector!\n");
            expect (! verifySignature (kVectorSignature, *key, other.toRawUTF8(), (size_t) other.length()).ok, "other data");
            expect (! verifySignature (kVectorSignature, *key, data.toRawUTF8(), (size_t) data.length(), "1.2.4").ok,
                    "the version is bound in the trusted comment");
            const auto altered = juce::String (kVectorSignature).replace ("version:1.2.3", "version:9.9.9");
            expect (! verifySignature (altered, *key, data.toRawUTF8(), (size_t) data.length(), "9.9.9").ok,
                    "an edited trusted comment");
            auto otherKey = *key;
            otherKey.keyId[0] ^= 1;
            expect (! verifySignature (kVectorSignature, otherKey, data.toRawUTF8(), (size_t) data.length()).ok, "key id");
            auto wrongKey = *key;
            wrongKey.key[3] ^= 1;
            expect (! verifySignature (kVectorSignature, wrongKey, data.toRawUTF8(), (size_t) data.length()).ok, "key");
            expect (! verifySignature ("", *key, data.toRawUTF8(), (size_t) data.length()).ok, "empty");
        }

        beginTest ("sign / verify round trip, files and key files");
        {
            const auto secret = generateSecretKey();
            const auto pub = publicKeyOf (secret);
            juce::String error;
            const auto reparsed = parseSecretKey (formatSecretKey (secret), error);
            expect (reparsed.has_value(), error);
            expect (reparsed->key == secret.key && reparsed->keyId == secret.keyId);
            const auto pubAgain = parsePublicKey (formatPublicKey (pub));
            expect (pubAgain.has_value() && pubAgain->key == pub.key && pubAgain->keyId == pub.keyId);
            expect (parsePublicKey (publicKeyLine (pub)).has_value(), "the bare line form (UpdateKey.h)");

            auto damaged = formatSecretKey (secret);
            const auto line = damaged.fromFirstOccurrenceOf ("\n", false, false).trim();
            juce::MemoryOutputStream raw;
            juce::Base64::convertFromBase64 (raw, line);
            auto bytes = raw.getMemoryBlock();
            bytes[70] = (char) (bytes[70] ^ 1);
            damaged = "untrusted comment: x\n" + juce::Base64::toBase64 (bytes.getData(), bytes.getSize()) + "\n";
            expect (! parseSecretKey (damaged, error).has_value(), "checksum catches damage");

            const auto file = juce::File::createTempFile ("exe");
            const auto content = Rehearsal::installerBytes ("0.6.0");
            file.replaceWithData (content.getData(), content.getSize());
            const auto signature = signFile (secret, file, trustedCommentFor ("x.exe", "0.6.0", 1));
            expect (verifySignatureOfFile (signature, pub, file, "0.6.0").ok);
            expect (verifySignature (signature, pub, content.getData(), content.getSize(), "0.6.0").ok, "file = memory");
            expect (! verifySignatureOfFile (signature, pub, file, "0.6.1").ok);
            expect (! verifySignatureOfFile (signature, *key, file).ok, "another key");
            file.appendText ("x");
            expect (! verifySignatureOfFile (signature, pub, file, "0.6.0").ok, "a changed file");
            file.deleteFile();
        }
    }
};

class UpdateEligibilityTests final : public juce::UnitTest
{
public:
    UpdateEligibilityTests() : juce::UnitTest ("UpdateEligibility") {}

    void runTest() override
    {
        beginTest ("Windows: only the per-user installed copy");
        {
            WindowsInstallFacts f;
            f.exePath = "C:\\Users\\someone\\AppData\\Local\\Programs\\LoopMind\\LoopMind.exe";
            f.localAppData = "C:\\Users\\someone\\AppData\\Local";
            f.hasUninstaller = true;
            expect (windowsEligibility (f, false).ok);
            auto g = f;
            g.exePath = "c:/users/SOMEONE/appdata/local/programs/loopmind/LoopMind.exe";
            expect (windowsEligibility (g, false).ok, "case and slashes");
            g = f;
            g.hasUninstaller = false;
            expect (! windowsEligibility (g, false).ok, "a hand-copied install");
            g = f;
            g.exePath = "C:\\GIT\\LoopMind\\build\\LoopMind_artefacts\\Release\\LoopMind.exe";
            expect (! windowsEligibility (g, false).ok, "a development build");
            expect (windowsEligibility (g, true).ok, "a loopback test feed lifts the location rule");
            g = f;
            g.exePath = "C:\\Users\\someone\\AppData\\Local\\Programs\\LoopMind\\sub\\LoopMind.exe";
            expect (! windowsEligibility (g, false).ok);
            g = f;
            g.is64Bit = false;
            expect (! windowsEligibility (g, true).ok);
            g = f;
            g.localAppData = {};
            expect (! windowsEligibility (g, false).ok);
        }

        const juce::String devId = "Executable=/Applications/LoopMind.app/Contents/MacOS/LoopMind\n"
                                   "Identifier=com.loopmind.app\n"
                                   "Format=app bundle with Mach-O thin (arm64)\n"
                                   "CodeDirectory v=20500 size=9000 flags=0x10000(runtime) hashes=270+7 location=embedded\n"
                                   "Signature size=9035\n"
                                   "Authority=Developer ID Application: Example Developer (ABCDE12345)\n"
                                   "Authority=Developer ID Certification Authority\n"
                                   "Authority=Apple Root CA\n"
                                   "Timestamp=5 Dec 2026 at 10:00:00\n"
                                   "Info.plist entries=22\n"
                                   "TeamIdentifier=ABCDE12345\n"
                                   "Runtime Version=14.0.0\n";
        const juce::String adhoc = "Executable=/Users/x/LoopMind.app/Contents/MacOS/LoopMind\n"
                                   "Identifier=com.loopmind.app\n"
                                   "CodeDirectory v=20400 size=500 flags=0x20002(adhoc,linker-signed) hashes=10+0 location=embedded\n"
                                   "Signature=adhoc\n"
                                   "TeamIdentifier=not set\n";

        beginTest ("macOS: codesign output as facts");
        {
            const auto s = parseCodesign (devId);
            expectEquals (s.identifier, juce::String ("com.loopmind.app"));
            expectEquals (s.team, juce::String ("ABCDE12345"));
            expect (s.developerId && s.hardened && s.timestamp && ! s.adhoc);
            const auto a = parseCodesign (adhoc);
            expect (a.adhoc && ! a.developerId && ! a.hardened && a.team.isEmpty());
            const auto none = parseCodesign ("");
            expect (none.identifier.isEmpty() && ! none.developerId);
            expect (parseCodesign ("TeamIdentifier=abc\n").team.isEmpty(), "malformed team");
        }

        beginTest ("macOS: notarization from spctl");
        expect (spctlSaysNotarized ("/Applications/LoopMind.app: accepted\nsource=Notarized Developer ID\norigin=Developer ID Application: Example (ABCDE12345)\n"));
        expect (! spctlSaysNotarized ("/Applications/LoopMind.app: accepted\nsource=Developer ID\n"));
        expect (! spctlSaysNotarized ("/Applications/LoopMind.app: rejected\nsource=Unnotarized Developer ID\n"));
        expect (! spctlSaysNotarized (""));

        beginTest ("macOS: eligibility");
        {
            MacInstallFacts f;
            f.bundlePath = "/Applications/LoopMind.app";
            f.parentWritable = true;
            f.signature = parseCodesign (devId);
            expect (macEligibility (f, false).ok);
            auto g = f;
            g.bundlePath = "/Volumes/LoopMind/LoopMind.app";
            expect (! macEligibility (g, false).ok, "run from the disk image");
            g.bundlePath = "/private/var/folders/xy/T/AppTranslocation/1234/d/LoopMind.app";
            expect (! macEligibility (g, false).ok, "translocated");
            g.bundlePath = "/Applications/LoopMind.app/Contents/MacOS/LoopMind";
            expect (! macEligibility (g, false).ok, "not a bundle");
            g = f;
            g.parentWritable = false;
            expect (! macEligibility (g, false).ok, "read-only folder");
            g = f;
            g.signature = parseCodesign (adhoc);
            expect (! macEligibility (g, false).ok, "ad-hoc signed build");
            expect (macEligibility (g, true).ok, "a loopback test feed lifts the signature rule");
            g.signature.hardened = false;
            g.signature = parseCodesign (devId);
            g.signature.hardened = false;
            expect (! macEligibility (g, false).ok, "no hardened runtime");
        }

        beginTest ("macOS: the app inside the update");
        {
            MacBundleFacts good;
            good.topLevelItems = 1;
            good.topLevelName = "LoopMind.app";
            good.deepVerifyOk = true;
            good.signature = parseCodesign (devId);
            good.shortVersion = "0.6.0";
            good.notarized = true;
            const auto check = [&] (const MacBundleFacts& f, bool notarized = true, const juce::String& team = "ABCDE12345",
                                    const juce::String& announced = "0.6.0")
            {
                return checkMacBundle (f, announced, "0.5.0", team, notarized);
            };
            expectEquals (check (good), juce::String());
            auto f = good;
            f.topLevelItems = 2;
            expect (check (f).isNotEmpty(), "two items");
            f = good;
            f.topLevelName = "Other.app";
            expect (check (f).isNotEmpty(), "another app");
            expect (check (good, true, {}).isNotEmpty(), "running copy has no team");
            expect (check (good, true, "ZZZZZ99999").isNotEmpty(), "another team");
            f = good;
            f.deepVerifyOk = false;
            expect (check (f).isNotEmpty(), "codesign --verify fails");
            f = good;
            f.signature = parseCodesign (adhoc);
            expect (check (f).isNotEmpty(), "ad-hoc");
            f = good;
            f.signature.identifier = "com.evil.app";
            expect (check (f).isNotEmpty(), "bundle id");
            f = good;
            f.signature.hardened = false;
            expect (check (f).isNotEmpty(), "hardened runtime");
            f = good;
            f.signature.timestamp = false;
            expect (check (f).isNotEmpty(), "timestamp");
            f = good;
            f.shortVersion = "0.6.1";
            expect (check (f).isNotEmpty(), "version differs from the feed");
            f = good;
            f.shortVersion = "0.5.0";
            expect (check (f, true, "ABCDE12345", "0.5.0").isNotEmpty(), "not newer");
            f.shortVersion = "0.4.0";
            expect (check (f, true, "ABCDE12345", "0.4.0").isNotEmpty(), "downgrade");
            f = good;
            f.notarized = false;
            expect (check (f).isNotEmpty(), "not notarized");
            expectEquals (check (f, false), juce::String(), "notarization skipped only for a loopback rehearsal");
        }

        beginTest ("macOS: the swap helper");
        {
            expectEquals (shellQuote ("/Users/o'neil/App"), juce::String ("'/Users/o'\\''neil/App'"));
            const auto script = macSwapScript (4242, "/Applications/LoopMind.app", "/Users/o'neil/Library/Caches/LoopMind/Updates/stage-0.6.0/LoopMind.app");
            expect (script.startsWith ("#!/bin/sh\n"));
            expect (script.contains ("PID=4242\n"));
            expect (script.contains ("CURRENT='/Applications/LoopMind.app'\n"));
            expect (script.contains ("STAGED='/Users/o'\\''neil/Library/Caches/LoopMind/Updates/stage-0.6.0/LoopMind.app'\n"));
            expect (script.contains ("kill -0 \"$PID\""), "waits for LoopMind to quit");
            expect (script.contains ("/bin/mv \"$OLD\" \"$CURRENT\""), "rolls back");
            expect (script.trimEnd().endsWith ("/usr/bin/open \"$CURRENT\""), "reopens LoopMind");
        }
    }
};

class UpdateGatingTests final : public juce::UnitTest
{
public:
    UpdateGatingTests() : juce::UnitTest ("UpdateGating") {}

    void runTest() override
    {
        beginTest ("rules");
        expect (offerStyle ({}) == OfferStyle::Dialog);
        expect (offerStyle ({ true, false, false }) == OfferStyle::Badge);
        expect (offerStyle ({ false, true, false }) == OfferStyle::Badge);
        expect (offerStyle ({ false, false, true }) == OfferStyle::Dialog);
        expect (installGate ({}) == InstallGate::Go);
        expect (installGate ({ true, false, false }) == InstallGate::Blocked);
        expect (installGate ({ false, true, true }) == InstallGate::Blocked);
        expect (installGate ({ false, false, true }) == InstallGate::AskToSave);
        expect (installGate ({ false, false, false, true }) == InstallGate::Blocked, "an export finishes first");

        beginTest ("the automatic switch and a skipped version survive a restart");
        {
            const auto file = juce::File::createTempFile ("json");
            lm::AppSettings saved;
            expect (saved.updateAutoCheck, "on by default");
            saved.updateAutoCheck = false;
            saved.updateSkippedVersion = "0.6.0";
            expect (saved.save (file));
            lm::AppSettings loaded;
            expect (loaded.load (file));
            expect (! loaded.updateAutoCheck);
            expectEquals (loaded.updateSkippedVersion, juce::String ("0.6.0"));
            file.deleteFile();
        }

        Rehearsal r;
        expect (r.server.ok(), "loopback server");
        r.publish ("0.6.0");

        beginTest ("schedule: first look after 20 s, then every 12 h, only when automatic");
        {
            Harness h (r.service());
            h.controller->start (1000);
            h.controller->tick (1000 + kFirstCheckMs - 1);
            expectEquals (r.server.hits ("/latest.json"), 0);
            h.controller->tick (1000 + kFirstCheckMs);
            expectEquals (r.server.hits ("/latest.json"), 1);
            expectEquals (h.ui.offers, 1, "offered once");
            h.controller->tick (1000 + kFirstCheckMs + kCheckEveryMs - 1);
            expectEquals (r.server.hits ("/latest.json"), 1);
            h.controller->tick (1000 + kFirstCheckMs + kCheckEveryMs);
            expectEquals (r.server.hits ("/latest.json"), 2);
            expectEquals (h.ui.offers, 1, "one prompt per version per launch");
            h.automatic = false;
            h.controller->tick (1000 + kFirstCheckMs + 3 * kCheckEveryMs);
            expectEquals (r.server.hits ("/latest.json"), 2, "automatic checks off");
            h.controller->checkNow();
            expectEquals (h.ui.offers, 2, "a manual check always asks");
        }

        beginTest ("while playing: a badge, never a dialog; download, then no restart prompt until stopped");
        {
            Harness h (r.service());
            h.session.transportRunning = true;
            h.controller->start (0);
            h.controller->tick (kFirstCheckMs);
            expectEquals (h.ui.offers, 0);
            expect (h.ui.badge.contains ("0.6.0"), h.ui.badge);
            h.ui.offerAnswer = UpdateUi::OfferChoice::Download;
            h.controller->badgeClicked();   // the player asked: the offer, then the download
            expectEquals (h.ui.offers, 1);
            expect (h.controller->phase() == UpdateController::Phase::Ready);
            expectEquals (h.ui.restarts, 0, "no restart dialog while playing");
            expect (h.ui.badge.contains ("ready"), h.ui.badge);

            beginTest ("never installs while playing or recording");
            h.ui.restartAnswer = true;
            h.controller->badgeClicked();
            expectEquals (h.ui.restarts, 1);
            expectEquals (h.quits, 0);
            expect (h.launchedExe == juce::File());
            expect (h.ui.messages[h.ui.messages.size() - 1].startsWith ("Stop first"));
            h.session.transportRunning = false;
            h.session.recording = true;
            h.controller->badgeClicked();
            expectEquals (h.quits, 0, "recording");
            expect (h.launchedExe == juce::File());

            beginTest ("unsaved: asks to save; cancel keeps the update waiting");
            h.session.recording = false;
            h.session.unsaved = true;
            h.ui.saveAnswer = UpdateUi::SaveChoice::Cancel;
            h.controller->badgeClicked();
            expectEquals (h.ui.saveQuestions, 1);
            expectEquals (h.quits, 0);
            expect (h.ui.badge.contains ("ready"));

            beginTest ("a failed save does not install");
            h.ui.saveAnswer = UpdateUi::SaveChoice::Save;
            h.saveSucceeds = false;
            h.controller->badgeClicked();
            expectEquals (h.saves, 1);
            expectEquals (h.quits, 0);

            beginTest ("saved: the installer runs and LoopMind quits");
            h.saveSucceeds = true;
            h.controller->badgeClicked();
            expectEquals (h.saves, 2);
            expectEquals (h.quits, 1);
            expect (h.launchedExe.existsAsFile());
            expect (h.launchedArgs == WindowsInstaller::installerArguments());
            expect (h.controller->phase() == UpdateController::Phase::Installing);
        }

        beginTest ("\"Don't save\" installs without saving");
        {
            Harness h (r.service());
            h.session.unsaved = true;
            h.ui.offerAnswer = UpdateUi::OfferChoice::Download;
            h.ui.restartAnswer = true;
            h.ui.saveAnswer = UpdateUi::SaveChoice::DontSave;
            h.controller->checkNow();
            expectEquals (h.saves, 0);
            expectEquals (h.quits, 1);
        }

        beginTest ("Later, and Skip this version");
        {
            Harness h (r.service());
            const auto downloads = r.server.hits ("/v0.6.0/LoopMind_0.6.0_x64-setup.exe");
            h.controller->checkNow();
            expectEquals (h.ui.offers, 1);
            expect (h.controller->phase() == UpdateController::Phase::Idle);
            expectEquals (r.server.hits ("/v0.6.0/LoopMind_0.6.0_x64-setup.exe"), downloads, "nothing downloaded without Download");
            h.ui.offerAnswer = UpdateUi::OfferChoice::Skip;
            h.controller->checkNow();
            expectEquals (h.skipped, juce::String ("0.6.0"));

            Harness next (r.service());   // the next launch remembers the skipped version
            next.skipped = h.skipped;
            next.controller->start (0);
            next.controller->tick (kFirstCheckMs);
            expectEquals (next.ui.offers, 0, "skipped: no automatic prompt");
            expect (next.ui.badge.isEmpty());
            next.controller->checkNow();
            expectEquals (next.ui.offers, 1, "a manual check still offers it");
        }

        beginTest ("not eligible: a manual check explains, an automatic one stays silent");
        {
            auto service = r.service();
            FakeUi ui;
            UpdateHost host;
            host.eligibility = [] { return Eligibility { false, "Only the installed copy of LoopMind updates itself." }; };
            host.background = [] (std::function<void()> work) { work(); };
            host.toMessageThread = [] (std::function<void()> work) { work(); };
            UpdateController c (service, std::make_shared<WindowsInstaller> ([] (const juce::File&, const juce::StringArray&) { return true; }),
                                ui, host);
            const auto before = r.server.hits ("/latest.json");
            c.start (0);
            c.tick (kFirstCheckMs);
            expect (ui.messages.isEmpty());
            c.checkNow();
            expectEquals (ui.messages.size(), 1);
            expectEquals (r.server.hits ("/latest.json"), before, "no network when not eligible");
        }
    }
};

class UpdateLoopbackTests final : public juce::UnitTest
{
public:
    UpdateLoopbackTests() : juce::UnitTest ("UpdateLoopback") {}

    void runTest() override
    {
        beginTest ("loopback server");
        Rehearsal r;
        expect (r.server.ok(), "loopback server");

        beginTest ("no feed published: no update info, silently");
        {
            const auto outcome = r.service()->check();
            expect (outcome.kind == CheckOutcome::Kind::NoInfo, outcome.message);
            Harness h (r.service());
            h.controller->start (0);
            h.controller->tick (kFirstCheckMs);
            expect (h.ui.messages.isEmpty() && h.ui.badge.isEmpty() && h.ui.offers == 0);
            h.controller->checkNow();
            expectEquals (h.ui.messages.size(), 1, "a manual check says so");
        }

        beginTest ("a signed release is found, downloaded, verified and handed to the installer");
        {
            const auto entry = r.publish ("0.6.0");
            const auto outcome = r.service()->check();
            expect (outcome.kind == CheckOutcome::Kind::Available, outcome.message);
            expectEquals (outcome.entry.version, juce::String ("0.6.0"));

            Harness h (r.service());
            h.ui.offerAnswer = UpdateUi::OfferChoice::Download;
            h.ui.restartAnswer = true;
            h.controller->start (0);
            h.controller->tick (kFirstCheckMs);
            expectEquals (h.ui.offers, 1);
            expectEquals (h.ui.restarts, 1);
            expectEquals (h.quits, 1);
            expect (h.launchedExe.existsAsFile());
            expectEquals (h.launchedExe.getFileName(), juce::String ("LoopMind_0.6.0_x64-setup.exe"));
            expect (h.launchedExe.getParentDirectory() == r.folder);
            expectEquals (sha512HexOfFile (h.launchedExe), entry.sha512);
            expect (h.launchedArgs == juce::StringArray { "/S", "/UPDATE", "/RELAUNCH" });
            expect (h.ui.messages.isEmpty(), h.ui.messages.joinIntoString ("; "));
        }

        const auto refusedDownload = [&] (const juce::String& why, const std::function<void (FeedEntry&, juce::MemoryBlock&)>& tamper,
                                          const juce::String& signedVersion = {})
        {
            beginTest ("refused: " + why);
            r.folder.deleteRecursively();
            r.publish ("0.6.0", signedVersion, tamper);
            auto service = r.service();
            const auto outcome = service->check();
            expect (outcome.kind == CheckOutcome::Kind::Available, outcome.message);
            const auto download = service->download (outcome.entry);
            expect (! download.ok, why);
            expect (download.error.isNotEmpty());
            expect (! r.folder.getChildFile ("LoopMind_0.6.0_x64-setup.exe").exists(), "nothing left behind");

            Harness h (r.service());
            h.ui.offerAnswer = UpdateUi::OfferChoice::Download;
            h.ui.restartAnswer = true;
            h.controller->checkNow();
            expectEquals (h.quits, 0);
            expect (h.launchedExe == juce::File(), "the installer never runs");
            expectEquals (h.ui.messages.size(), 1);
            return download.error;
        };

        expect (refusedDownload ("tampered SHA-512", [] (FeedEntry& e, juce::MemoryBlock&)
        {
            e.sha512 = juce::String::repeatedString ("0", 128);
        }).contains ("SHA-512"));

        expect (refusedDownload ("tampered installer (hash and signature no longer match)", [] (FeedEntry&, juce::MemoryBlock& bytes)
        {
            bytes[100] = (char) (bytes[100] ^ 0x55);
        }).isNotEmpty());

        expect (refusedDownload ("tampered installer with a matching hash (signature catches it)", [] (FeedEntry& e, juce::MemoryBlock& bytes)
        {
            bytes[100] = (char) (bytes[100] ^ 0x55);
            e.sha512 = sha512Hex (bytes.getData(), bytes.getSize());
        }).contains ("signature"));

        expect (refusedDownload ("signed by another key", [] (FeedEntry& e, juce::MemoryBlock& bytes)
        {
            e.signature = signData (generateSecretKey(), bytes.getData(), bytes.getSize(), "version:0.6.0");
        }).contains ("another key"));

        expect (refusedDownload ("signature for another version (replay of an older signed file)", {}, "0.5.9")
                    .contains ("another version"));

        expect (refusedDownload ("larger than announced", [] (FeedEntry& e, juce::MemoryBlock&) { e.size -= 10; }).isNotEmpty());

        beginTest ("older or equal versions are not offered (downgrade / replay)");
        {
            r.publish ("0.4.0");
            expect (r.service()->check().kind == CheckOutcome::Kind::UpToDate);
            r.publish ("0.5.0");
            expect (r.service()->check().kind == CheckOutcome::Kind::UpToDate);
            Harness h (r.service());
            h.controller->checkNow();
            expectEquals (h.ui.offers, 0);
            expect (h.ui.messages[0].startsWith ("LoopMind is up to date"));

            // a correctly signed older release, handed in directly, is still refused
            const auto older = r.publish ("0.4.0");
            auto service = r.service();
            expect (service->verify (r.folder.getChildFile ("missing.exe"), older).contains ("not newer"));
        }

        beginTest ("off-domain asset URLs are refused before any download");
        {
            r.publish ("0.6.0");
            r.server.set ("/latest.json", feedJson ("windows-x86_64", "0.6.0", "https://example.com/v0.6.0/LoopMind.exe",
                                                    10, kSha, kSigned));
            const auto outcome = r.service()->check();
            expect (outcome.kind == CheckOutcome::Kind::Error, outcome.message);
            expect (outcome.message.contains ("download address"));

            UpdateService::Options o = r.service()->options();
            o.allowLoopback = false;   // the real app: a loopback asset is off-domain too
            r.publish ("0.6.0");
            expect (UpdateService (o).check().kind == CheckOutcome::Kind::Error);
        }

        beginTest ("the file is verified again right before the installer runs");
        {
            r.folder.deleteRecursively();
            r.publish ("0.6.0");
            Harness h (r.service());
            h.ui.offerAnswer = UpdateUi::OfferChoice::Download;
            h.session.transportRunning = true;   // ready, waiting behind the badge
            h.controller->checkNow();
            expect (h.controller->phase() == UpdateController::Phase::Ready);
            const auto file = r.folder.getChildFile ("LoopMind_0.6.0_x64-setup.exe");
            expect (file.existsAsFile());
            {
                juce::FileOutputStream out (file);
                out.setPosition (64);
                out.writeByte (0x42);
            }
            h.session.transportRunning = false;
            h.ui.restartAnswer = true;
            h.controller->badgeClicked();
            expectEquals (h.quits, 0);
            expect (h.launchedExe == juce::File());
            expect (h.ui.messages.size() == 1 && h.ui.messages[0].contains ("SHA-512"), h.ui.messages.joinIntoString ("; "));
        }
    }
};

static UpdateVersionTests updateVersionTests;
static UpdateFeedTests updateFeedTests;
static UpdateUrlAllowlistTests updateUrlAllowlistTests;
static UpdateCryptoTests updateCryptoTests;
static UpdateEligibilityTests updateEligibilityTests;
static UpdateGatingTests updateGatingTests;
static UpdateLoopbackTests updateLoopbackTests;
