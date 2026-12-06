// LoopMindUpdateTool: the release side of LoopMind's updater, built from the same code the app
// verifies with (src/update/UpdateCore.cpp + vendored Monocypher), so the two cannot drift apart.
// Used by tools/release/*.ps1 / *.sh; never shipped.
//
//   keygen  --out-dir DIR                write DIR/loopmind-update.key (secret, unencrypted minisign
//                                         format) and DIR/loopmind-update.pub; refuses to overwrite
//   pubkey  --key FILE                    print the public key line (for src/update/UpdateKey.h)
//   sign    --key FILE --file F --version V [--out F.minisig] [--allow-foreign-key]
//                                         prehashed minisign signature whose trusted comment carries
//                                         version:V; refuses a key the app does not trust
//   verify  --file F --sig S [--version V] [--pub FILE]     (default: the key compiled into LoopMind)
//   hash    --file F                      print "<sha512 hex> <size>"
//   feed    --feed latest.json --platform KEY --version V --url URL --file F --sig S
//           [--notes-file N] [--pub FILE] [--force]
//                                         add/replace this platform's entry (other platforms kept);
//                                         refuses an entry that is not newer than the one it replaces
//   check-feed --feed latest.json [--platform KEY]
//                                         parse it the way the app does; print each entry
//                                         (signatures are checked against the files by `feed`)
//
// Exit codes: 0 ok, 1 refused/failed, 2 usage.

#include "update/UpdateCore.h"
#include "update/UpdateKey.h"

#include <iostream>

using namespace lm::update;

namespace
{
int fail (const juce::String& message)
{
    std::cerr << "LoopMindUpdateTool: " << message << std::endl;
    return 1;
}

int usage()
{
    std::cerr << "usage: LoopMindUpdateTool keygen|pubkey|sign|verify|hash|feed|check-feed [options] (see the source header)\n";
    return 2;
}

struct Args
{
    juce::String command;
    juce::StringPairArray values;
    juce::StringArray flags;

    juce::String operator[] (const char* key) const { return values[key]; }
    bool has (const char* flag) const { return flags.contains (flag); }
};

std::optional<Args> parseArgs (int argc, char* argv[])
{
    if (argc < 2)
        return std::nullopt;
    Args a;
    a.command = argv[1];
    for (int i = 2; i < argc; ++i)
    {
        const juce::String k (argv[i]);
        if (! k.startsWith ("--"))
            return std::nullopt;
        const auto name = k.substring (2);
        if (name == "force" || name == "allow-foreign-key")
            a.flags.add (name);
        else if (i + 1 < argc)
            a.values.set (name, juce::String::fromUTF8 (argv[++i]));
        else
            return std::nullopt;
    }
    return a;
}

juce::File fileArg (const juce::String& path)
{
    return juce::File::getCurrentWorkingDirectory().getChildFile (path);
}

std::optional<SecretKey> loadSecretKey (const juce::String& path, juce::String& error)
{
    const auto f = fileArg (path);
    if (! f.existsAsFile())
    {
        error = "no secret key at " + f.getFullPathName();
        return std::nullopt;
    }
    return parseSecretKey (f.loadFileAsString(), error);
}

bool trustedByApp (const PublicKey& key)
{
    const auto embedded = parsePublicKey (kUpdatePublicKey);
    return embedded && embedded->keyId == key.keyId && embedded->key == key.key;
}

std::optional<PublicKey> verifyingKey (const Args& a, juce::String& error)
{
    if (a["pub"].isNotEmpty())
    {
        auto key = parsePublicKey (fileArg (a["pub"]).loadFileAsString());
        if (! key)
            error = "not a minisign public key: " + a["pub"];
        return key;
    }
    auto key = parsePublicKey (kUpdatePublicKey);
    if (! key)
        error = "src/update/UpdateKey.h holds no valid public key";
    return key;
}

int keygen (const Args& a)
{
    if (a["out-dir"].isEmpty())
        return usage();
    const auto dir = fileArg (a["out-dir"]);
    const auto secret = dir.getChildFile ("loopmind-update.key");
    const auto pub = dir.getChildFile ("loopmind-update.pub");
    if (secret.exists() || pub.exists())
        return fail ("a key already exists in " + dir.getFullPathName() + "; rotating it strands every installed copy (docs/RELEASING.md)");
    if (! dir.createDirectory())
        return fail ("cannot create " + dir.getFullPathName());
    const auto key = generateSecretKey();
    if (! secret.replaceWithText (formatSecretKey (key)) || ! pub.replaceWithText (formatPublicKey (publicKeyOf (key))))
        return fail ("cannot write the key files in " + dir.getFullPathName());
    std::cout << "secret key: " << secret.getFullPathName() << "\n"
              << "public key: " << pub.getFullPathName() << "\n"
              << "key id:     " << keyIdText (key.keyId) << "\n"
              << "UpdateKey.h line: " << publicKeyLine (publicKeyOf (key)) << std::endl;
    return 0;
}

int pubkey (const Args& a)
{
    juce::String error;
    const auto key = loadSecretKey (a["key"], error);
    if (! key)
        return fail (error);
    std::cout << publicKeyLine (publicKeyOf (*key)) << std::endl;
    return 0;
}

int sign (const Args& a)
{
    if (a["key"].isEmpty() || a["file"].isEmpty() || a["version"].isEmpty())
        return usage();
    if (! Version::parse (a["version"]))
        return fail ("not a plain x.y.z version: " + a["version"]);
    juce::String error;
    const auto key = loadSecretKey (a["key"], error);
    if (! key)
        return fail (error);
    const auto pub = publicKeyOf (*key);
    if (! a.has ("allow-foreign-key") && ! trustedByApp (pub))
        return fail ("this key (" + keyIdText (pub.keyId) + ") is not the one LoopMind trusts (src/update/UpdateKey.h); "
                     "a feed signed with it would strand every installed copy");
    const auto file = fileArg (a["file"]);
    if (! file.existsAsFile())
        return fail ("no such file: " + file.getFullPathName());
    const auto comment = trustedCommentFor (file.getFileName(), a["version"], juce::Time::currentTimeMillis() / 1000);
    const auto signature = signFile (*key, file, comment);
    const auto check = verifySignatureOfFile (signature, pub, file, a["version"]);
    if (signature.isEmpty() || ! check.ok)
        return fail ("the new signature does not verify: " + check.error);
    const auto out = a["out"].isNotEmpty() ? fileArg (a["out"]) : file.getSiblingFile (file.getFileName() + ".minisig");
    if (! out.replaceWithText (signature))
        return fail ("cannot write " + out.getFullPathName());
    std::cout << out.getFullPathName() << std::endl;
    return 0;
}

int verify (const Args& a)
{
    if (a["file"].isEmpty() || a["sig"].isEmpty())
        return usage();
    juce::String error;
    const auto key = verifyingKey (a, error);
    if (! key)
        return fail (error);
    const auto check = verifySignatureOfFile (fileArg (a["sig"]).loadFileAsString(), *key, fileArg (a["file"]), a["version"]);
    if (! check.ok)
        return fail (check.error);
    std::cout << "ok: " << check.trustedComment.replace ("\t", "  ") << std::endl;
    return 0;
}

int hash (const Args& a)
{
    const auto file = fileArg (a["file"]);
    const auto digest = sha512HexOfFile (file);
    if (digest.isEmpty())
        return fail ("cannot read " + file.getFullPathName());
    std::cout << digest << " " << file.getSize() << std::endl;
    return 0;
}

juce::var loadFeed (const juce::File& file, juce::String& error)
{
    if (! file.existsAsFile())
        return {};
    juce::var root;
    if (! juce::JSON::parse (file.loadFileAsString(), root).wasOk() || ! root.isObject())
        error = file.getFullPathName() + " is not a JSON object";
    return root;
}

int feed (const Args& a)
{
    for (const auto* k : { "feed", "platform", "version", "url", "file", "sig" })
        if (a[k].isEmpty())
            return usage();
    const auto platform = a["platform"], version = a["version"], url = a["url"];
    if (! juce::StringArray { "windows-x86_64", "darwin-aarch64", "darwin-x86_64" }.contains (platform))
        return fail ("unknown platform " + platform);
    if (! Version::parse (version))
        return fail ("not a plain x.y.z version: " + version);
    if (! isAllowedAssetUrl (url, false))
        return fail ("the asset URL must be " + juce::String (kAssetPrefix) + "<tag>/<file>: " + url);
    const auto file = fileArg (a["file"]);
    if (assetFileName (url) != file.getFileName())
        return fail ("the URL names " + assetFileName (url) + " but the file is " + file.getFileName());
    const auto signature = fileArg (a["sig"]).loadFileAsString();

    juce::String error;
    const auto key = verifyingKey (a, error);   // the app's key unless --pub (rehearsals)
    if (! key)
        return fail (error);
    const auto check = verifySignatureOfFile (signature, *key, file, version);
    if (! check.ok)
        return fail ("the signature does not verify for " + version + ": " + check.error);

    const auto feedFile = fileArg (a["feed"]);
    auto root = loadFeed (feedFile, error);
    if (error.isNotEmpty())
        return fail (error);
    if (! root.isObject())
        root = juce::var (new juce::DynamicObject());
    auto* object = root.getDynamicObject();
    object->setProperty ("app", kAppName);
    auto platforms = object->getProperty ("platforms");
    if (! platforms.isObject())
        platforms = juce::var (new juce::DynamicObject());
    const auto previous = platforms.getProperty (platform, {}).getProperty ("version", {}).toString();
    if (previous.isNotEmpty() && ! isNewer (version, previous) && ! a.has ("force"))
        return fail ("the feed already offers " + previous + " for " + platform + "; " + version
                     + " is not newer (--force to replace it anyway)");

    auto* entry = new juce::DynamicObject();
    entry->setProperty ("version", version);
    entry->setProperty ("notes", a["notes-file"].isNotEmpty() ? fileArg (a["notes-file"]).loadFileAsString().trim() : juce::String());
    entry->setProperty ("pub_date", juce::Time::getCurrentTime().toISO8601 (true));
    entry->setProperty ("url", url);
    entry->setProperty ("size", file.getSize());
    entry->setProperty ("sha512", sha512HexOfFile (file));
    entry->setProperty ("signature", signature);
    platforms.getDynamicObject()->setProperty (platform, juce::var (entry));
    object->setProperty ("platforms", platforms);

    const auto text = juce::JSON::toString (root);
    const auto parsed = parseFeed (text, platform, false);
    if (! parsed.ok)
        return fail ("the written feed does not parse the way the app reads it: " + parsed.error);
    if (! feedFile.getParentDirectory().createDirectory() || ! feedFile.replaceWithText (text))
        return fail ("cannot write " + feedFile.getFullPathName());
    std::cout << feedFile.getFullPathName() << ": " << platform << " " << version << " (" << file.getSize() << " bytes)" << std::endl;
    return 0;
}

int checkFeed (const Args& a)
{
    juce::String error;
    const auto file = fileArg (a["feed"]);
    if (! file.existsAsFile())
        return fail ("no such feed: " + file.getFullPathName());
    const auto root = loadFeed (file, error);
    if (error.isNotEmpty())
        return fail (error);
    juce::StringArray keys;
    if (a["platform"].isNotEmpty())
        keys.add (a["platform"]);
    else if (auto* platforms = root.getProperty ("platforms", {}).getDynamicObject())
        for (const auto& p : platforms->getProperties())
            keys.add (p.name.toString());
    if (keys.isEmpty())
        return fail ("the feed lists no platforms");
    const auto text = file.loadFileAsString();
    int failures = 0;
    for (const auto& k : keys)
    {
        const auto parsed = parseFeed (text, k, false);
        if (! parsed.ok)
        {
            ++failures;
            std::cerr << k << ": " << parsed.error << std::endl;
            continue;
        }
        std::cout << k << ": " << parsed.entry.version << "  " << parsed.entry.url << "  " << parsed.entry.size << " bytes" << std::endl;
    }
    return failures == 0 ? 0 : 1;
}
} // namespace

int main (int argc, char* argv[])
{
    const auto args = parseArgs (argc, argv);
    if (! args)
        return usage();
    const auto& c = args->command;
    if (c == "keygen") return keygen (*args);
    if (c == "pubkey") return pubkey (*args);
    if (c == "sign") return sign (*args);
    if (c == "verify") return verify (*args);
    if (c == "hash") return hash (*args);
    if (c == "feed") return feed (*args);
    if (c == "check-feed") return checkFeed (*args);
    return usage();
}
