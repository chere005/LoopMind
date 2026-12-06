// Guards against garbled UI text: a source file saved double-encoded (UTF-8 read as Latin-1 and
// written back) shows up on screen as "Aâ D" boxes, and a non-ASCII literal handed to juce::String
// as plain const char* is read as Latin-1. Every non-ASCII string literal must be wrapped in
// juce::String::fromUTF8 or juce::CharPointer_UTF8.

#include <juce_core/juce_core.h>

#include <cstring>

namespace
{
class SourceTextTest : public juce::UnitTest
{
public:
    SourceTextTest() : juce::UnitTest ("SourceText", "Model") {}

    void runTest() override
    {
        const juce::File root (LOOPMIND_SOURCE_DIR);
        beginTest ("source files are clean UTF-8 and non-ASCII literals are UTF-8 wrapped");
        int files = 0;
        for (const auto& entry : juce::RangedDirectoryIterator (root.getChildFile ("src"), true, "*.cpp;*.h"))
        {
            ++files;
            const auto file = entry.getFile();
            juce::MemoryBlock data;
            expect (file.loadFileAsData (data), file.getFullPathName());
            const auto* bytes = static_cast<const char*> (data.getData());
            expect (juce::CharPointer_UTF8::isValidString (bytes, (int) data.getSize()),
                    "not valid UTF-8: " + file.getFullPathName());
            const auto text = juce::String::fromUTF8 (bytes, (int) data.getSize());

            // Block comments may hold any text: blank them (keeping line breaks) before the literal check.
            juce::String code;
            for (int pos = 0;;)
            {
                const auto open = text.indexOf (pos, "/*");
                if (open < 0) { code << text.substring (pos); break; }
                const auto close = text.indexOf (open + 2, "*/");
                code << text.substring (pos, open);
                const auto comment = text.substring (open, close < 0 ? text.length() : close + 2);
                code << juce::String::repeatedString (juce::String::charToString (10), comment.retainCharacters (juce::String::charToString (10)).length());
                if (close < 0) break;
                pos = close + 2;
            }

            juce::StringArray lines, codeLines;
            lines.addLines (text);
            codeLines.addLines (code);
            for (int i = 0; i < lines.size(); ++i)
            {
                const auto& line = lines[i];
                const auto where = file.getFileName() + ":" + juce::String (i + 1);
                bool c1 = false, nonAscii = false;
                for (auto p = line.getCharPointer(); ! p.isEmpty(); ++p)
                {
                    const auto c = *p;
                    c1 = c1 || (c >= 0x80 && c <= 0x9f);
                    nonAscii = nonAscii || c > 0x7f;
                }
                expect (! c1, "double-encoded text (C1 control characters) at " + where);
                if (! nonAscii)
                    continue;

                // Non-ASCII inside a string literal outside comments must be wrapped.
                const auto code = codeLines[i].upToFirstOccurrenceOf ("//", false, false).trim();
                if (code.isEmpty())
                    continue;
                bool inString = false, literalNonAscii = false;
                for (auto p = code.getCharPointer(); ! p.isEmpty(); ++p)
                {
                    if (*p == (juce::juce_wchar) 92 && inString) { ++p; if (p.isEmpty()) break; continue; }
                    if (*p == '"') inString = ! inString;
                    else if (inString && *p > 0x7f) literalNonAscii = true;
                }
                if (literalNonAscii)
                    expect (code.contains ("fromUTF8") || code.contains ("CharPointer_UTF8") || code.contains ("u8\""),
                            "non-ASCII literal without a UTF-8 wrapper at " + where + ": " + code);
            }
        }
        expect (files > 50, "found " + juce::String (files) + " source files");

        beginTest ("every unit test suite is registered with ctest");
        const auto cmake = root.getChildFile ("CMakeLists.txt").loadFileAsString();
        const auto listStart = cmake.indexOf ("set(LOOPMIND_TEST_NAMES");
        expect (listStart >= 0);
        juce::StringArray registered;
        registered.addTokens (cmake.substring (listStart, cmake.indexOf (listStart, ")")), false);   // splits on whitespace
        for (const auto& entry : juce::RangedDirectoryIterator (root.getChildFile ("tests"), false, "*.cpp"))
        {
            const auto text = entry.getFile().loadFileAsString();
            for (int at = text.indexOf ("UnitTest (\""); at >= 0; at = text.indexOf (at + 1, "UnitTest (\""))
            {
                const auto start = at + (int) std::strlen ("UnitTest (\"");
                const auto name = text.substring (start, text.indexOf (start, "\""));
                expect (registered.contains (name), name + " (" + entry.getFile().getFileName()
                                                        + ") is not in LOOPMIND_TEST_NAMES, so ctest never runs it");
            }
        }
    }
};

SourceTextTest sourceTextTest;
} // namespace
