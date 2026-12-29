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

        beginTest ("UI text uses the type scale: no literal font sizes, no squeezed or sub-minimum text");
        for (const auto& entry : juce::RangedDirectoryIterator (root.getChildFile ("src").getChildFile ("ui"), false, "*.cpp;*.h"))
        {
            const auto file = entry.getFile();
            const auto name = file.getFileName();
            const bool lookAndFeel = name.startsWith ("LoopMindLookAndFeel");
            const auto text = file.loadFileAsString();

            // the code without comments
            juce::String code;
            for (int pos = 0; pos < text.length();)
            {
                if (text.substring (pos, pos + 2) == "//")
                    pos = text.indexOfChar (pos, '\n') < 0 ? text.length() : text.indexOfChar (pos, '\n');
                else if (text.substring (pos, pos + 2) == "/*")
                {
                    const auto close = text.indexOf (pos + 2, "*/");
                    pos = close < 0 ? text.length() : close + 2;
                }
                else
                    code << text[pos++];
            }

            const auto literalAfter = [&] (const juce::String& token)
            {
                for (int at = code.indexOf (token); at >= 0; at = code.indexOf (at + 1, token))
                {
                    auto rest = code.substring (at + token.length()).trimStart();
                    if (rest.isEmpty() || ! juce::CharacterFunctions::isDigit (rest[0]))
                        continue;
                    const auto number = rest.initialSectionContainingOnly ("0123456789.").getFloatValue();
                    const auto line = code.substring (0, at).retainCharacters ("\n").length() + 1;
                    const auto where = name + ":" + juce::String (line);
                    if (token.startsWith ("uiFont") || token.startsWith ("monoFont"))
                        expect (false, "literal font size " + juce::String (number) + " at " + where + " (use a lm::Type token)");
                    else if (token.startsWith ("setMinimumHorizontalScale"))
                        expect (number >= 0.85f, "text squeezed to " + juce::String (number) + " at " + where);
                }
            };
            if (! lookAndFeel)
            {
                literalAfter ("uiFont (");
                literalAfter ("monoFont (");
                expect (! code.contains ("drawFittedText"), name + " calls drawFittedText: use lm::drawFitted (never squeezes below Type::minimumScale)");
                expect (! code.contains ("FontOptions") && ! code.contains ("juce::Font ("), name + " builds a font directly: use uiFont / monoFont");
            }
            literalAfter ("setMinimumHorizontalScale (");
        }

        beginTest ("every unit test suite is registered with ctest");
        const auto cmake = root.getChildFile ("CMakeLists.txt").loadFileAsString();
        juce::StringArray registered;
        for (const auto* list : { "set(LOOPMIND_TEST_NAMES", "set(LOOPMIND_TIMING_TESTS" })
        {
            const auto listStart = cmake.indexOf (list);
            expect (listStart >= 0, list);
            registered.addTokens (cmake.substring (listStart, cmake.indexOf (listStart, ")")), false);   // splits on whitespace
        }
        for (const auto& entry : juce::RangedDirectoryIterator (root.getChildFile ("tests"), false, "*.cpp"))
        {
            const auto text = entry.getFile().loadFileAsString();
            for (int at = text.indexOf ("UnitTest (\""); at >= 0; at = text.indexOf (at + 1, "UnitTest (\""))
            {
                const auto start = at + (int) std::strlen ("UnitTest (\"");
                const auto name = text.substring (start, text.indexOf (start, "\""));
                expect (registered.contains (name), name + " (" + entry.getFile().getFileName()
                                                        + ") is not in LOOPMIND_TEST_NAMES or LOOPMIND_TIMING_TESTS, so ctest never runs it");
            }
        }
    }
};

SourceTextTest sourceTextTest;
} // namespace
