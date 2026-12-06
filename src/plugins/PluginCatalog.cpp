#include "PluginCatalog.h"

#include <algorithm>

namespace lm
{
juce::File PluginCatalog::defaultFile()
{
    auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    base = base.getChildFile ("Application Support");
   #endif
    return base.getChildFile ("LoopMind").getChildFile ("plugins.xml");
}

bool PluginCatalog::load()
{
    auto xml = juce::parseXML (file);
    if (xml == nullptr || ! xml->hasTagName ("LoopMindPlugins"))
        return false;
    const juce::ScopedLock sl (lock);
    types.clear();
    blocked.clear();
    scanned.clear();
    userFolders.clear();
    if (auto* list = xml->getChildByName ("Types"))
        for (auto* e : list->getChildIterator())
        {
            juce::PluginDescription d;
            if (d.loadFromXml (*e))
                types.add (d);
        }
    if (auto* list = xml->getChildByName ("Blacklist"))
        for (auto* e : list->getChildWithTagNameIterator ("Blocked"))
            blocked.add ({ e->getStringAttribute ("format"), e->getStringAttribute ("file"), e->getStringAttribute ("reason") });
    if (auto* list = xml->getChildByName ("Scanned"))
        for (auto* e : list->getChildWithTagNameIterator ("File"))
            scanned.push_back ({ e->getStringAttribute ("format"), e->getStringAttribute ("file"),
                                 e->getStringAttribute ("modTime").getLargeIntValue() });
    if (auto* list = xml->getChildByName ("Folders"))
        for (auto* e : list->getChildWithTagNameIterator ("Folder"))
            userFolders.addIfNotAlreadyThere (e->getStringAttribute ("path"));
    return true;
}

bool PluginCatalog::save() const
{
    if (file == juce::File())
        return false;
    juce::XmlElement root ("LoopMindPlugins");
    {
        const juce::ScopedLock sl (lock);
        auto* list = root.createNewChildElement ("Types");
        for (const auto& d : types)
            list->addChildElement (d.createXml().release());
        auto* black = root.createNewChildElement ("Blacklist");
        for (const auto& b : blocked)
        {
            auto* e = black->createNewChildElement ("Blocked");
            e->setAttribute ("format", b.format);
            e->setAttribute ("file", b.file);
            e->setAttribute ("reason", b.reason);
        }
        auto* done = root.createNewChildElement ("Scanned");
        for (const auto& s : scanned)
        {
            auto* e = done->createNewChildElement ("File");
            e->setAttribute ("format", s.format);
            e->setAttribute ("file", s.file);
            e->setAttribute ("modTime", juce::String (s.modTime));
        }
        auto* folders = root.createNewChildElement ("Folders");
        for (const auto& f : userFolders)
            folders->createNewChildElement ("Folder")->setAttribute ("path", f);
    }
    file.getParentDirectory().createDirectory();
    return root.writeTo (file);
}

juce::Array<juce::PluginDescription> PluginCatalog::getTypes() const
{
    const juce::ScopedLock sl (lock);
    return types;
}

juce::Array<juce::PluginDescription> PluginCatalog::getEffects() const
{
    juce::Array<juce::PluginDescription> out;
    for (const auto& d : getTypes())
        if (! d.isInstrument)
            out.add (d);
    return out;
}

juce::Array<juce::PluginDescription> PluginCatalog::getInstruments() const
{
    juce::Array<juce::PluginDescription> out;
    for (const auto& d : getTypes())
        if (d.isInstrument)
            out.add (d);
    return out;
}

juce::Array<PluginCatalog::Blocked> PluginCatalog::getBlacklist() const
{
    const juce::ScopedLock sl (lock);
    return blocked;
}

juce::StringArray PluginCatalog::getUserFolders() const
{
    const juce::ScopedLock sl (lock);
    return userFolders;
}

void PluginCatalog::setUserFolders (const juce::StringArray& folders)
{
    const juce::ScopedLock sl (lock);
    userFolders = folders;
}

bool PluginCatalog::find (const juce::String& uid, const juce::String& format, const juce::String& name,
                          juce::PluginDescription& out) const
{
    const juce::ScopedLock sl (lock);
    for (const auto& d : types)
        if (uid.isNotEmpty() && d.createIdentifierString() == uid)
        {
            out = d;
            return true;
        }
    for (const auto& d : types)
        if (d.pluginFormatName == format && d.name == name)
        {
            out = d;
            return true;
        }
    return false;
}

bool PluginCatalog::isBlacklisted (const juce::String& format, const juce::String& fileOrIdentifier) const
{
    const juce::ScopedLock sl (lock);
    for (const auto& b : blocked)
        if (b.file == fileOrIdentifier && (format.isEmpty() || b.format == format))
            return true;
    return false;
}

bool PluginCatalog::isUpToDate (const juce::String& format, const juce::String& fileOrIdentifier, juce::int64 modTime) const
{
    if (isBlacklisted (format, fileOrIdentifier))
        return true;
    const juce::ScopedLock sl (lock);
    for (const auto& s : scanned)
        if (s.format == format && s.file == fileOrIdentifier)
            return s.modTime == modTime;
    return false;
}

void PluginCatalog::setScanResult (const juce::String& format, const juce::String& fileOrIdentifier, juce::int64 modTime,
                                   const juce::Array<juce::PluginDescription>& found)
{
    const juce::ScopedLock sl (lock);
    types.removeIf ([&] (const juce::PluginDescription& d)
                    { return d.pluginFormatName == format && d.fileOrIdentifier == fileOrIdentifier; });
    types.addArray (found);
    blocked.removeIf ([&] (const Blocked& b) { return b.file == fileOrIdentifier; });
    for (auto& s : scanned)
        if (s.format == format && s.file == fileOrIdentifier)
        {
            s.modTime = modTime;
            return;
        }
    scanned.push_back ({ format, fileOrIdentifier, modTime });
}

void PluginCatalog::blacklist (const juce::String& format, const juce::String& fileOrIdentifier, const juce::String& reason)
{
    const juce::ScopedLock sl (lock);
    types.removeIf ([&] (const juce::PluginDescription& d) { return d.fileOrIdentifier == fileOrIdentifier; });
    blocked.removeIf ([&] (const Blocked& b) { return b.file == fileOrIdentifier; });
    blocked.add ({ format, fileOrIdentifier, reason });
}

void PluginCatalog::unblacklist (const juce::String& fileOrIdentifier)
{
    const juce::ScopedLock sl (lock);
    blocked.removeIf ([&] (const Blocked& b) { return b.file == fileOrIdentifier; });
    scanned.erase (std::remove_if (scanned.begin(), scanned.end(), [&] (const Scanned& s) { return s.file == fileOrIdentifier; }),
                   scanned.end());
}

void PluginCatalog::removeMissing (const juce::String& format, const juce::StringArray& stillThere)
{
    const juce::ScopedLock sl (lock);
    types.removeIf ([&] (const juce::PluginDescription& d)
                    { return d.pluginFormatName == format && ! stillThere.contains (d.fileOrIdentifier); });
    scanned.erase (std::remove_if (scanned.begin(), scanned.end(), [&] (const Scanned& s)
                                   { return s.format == format && ! stillThere.contains (s.file); }),
                   scanned.end());
}

void PluginCatalog::clearScanned()
{
    const juce::ScopedLock sl (lock);
    scanned.clear();
}
} // namespace lm
