# Run in JUCE's source folder once it is fetched (PATCH_COMMAND in LoopMindJuce.cmake).
#
# macOS: JUCE 8.0.17 closes a MIDI input by destroying what its messages go to, and only then
# the CoreMIDI port, so a message arriving in between used freed memory and crashed the app.
# A class's last member goes first: with `connection` below what it feeds, the port closes first,
# and CoreMIDI finishes the message being delivered before that returns.
set(file "modules/juce_audio_devices/native/juce_CoreMidi_mac.mm")
set(before
"        Connection connection;
        WaitFreeListeners<ump::Consumer> consumers;
        ReceiverToUse receiver { *this };
")
set(after
"        WaitFreeListeners<ump::Consumer> consumers;
        ReceiverToUse receiver { *this };
        Connection connection;   // LoopMind: closed before what it feeds
")
file(READ "${file}" source)
string(FIND "${source}" "${after}" patched)
if(patched EQUAL -1)
    string(FIND "${source}" "${before}" first)
    string(FIND "${source}" "${before}" last REVERSE)
    if(first EQUAL -1 OR NOT first EQUAL last)
        message(FATAL_ERROR "${file} is not the JUCE this patch was written for: see cmake/patch-juce.cmake")
    endif()
    string(REPLACE "${before}" "${after}" source "${source}")
    file(WRITE "${file}" "${source}")
endif()
