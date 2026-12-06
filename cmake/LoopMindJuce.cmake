# JUCE (pinned release), fetched once. Included by the top-level CMakeLists.txt and by every
# plugin project built standalone (plugins/<name>/CMakeLists.txt). Override with
# -DFETCHCONTENT_SOURCE_DIR_JUCE=<path> to use a local checkout.
include_guard(GLOBAL)

include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

set(LOOPMIND_JUCE_TAG "8.0.17-security")
FetchContent_Declare(JUCE
    URL      https://github.com/juce-framework/JUCE/archive/refs/tags/${LOOPMIND_JUCE_TAG}.tar.gz
    URL_HASH SHA256=d37bab9f2330c50f42ba979575f6b55d5d3b23fa94221c2e57cac3abb69ac6d9)
FetchContent_MakeAvailable(JUCE)

# Same definitions for the app, the shared library and every plugin.
set(LOOPMIND_COMMON_DEFS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_STRICT_REFCOUNTEDPOINTER=1
    JUCE_MODAL_LOOPS_PERMITTED=0)

# Sources are UTF-8: read and emit them as UTF-8 whatever the PC's code page (MSVC defaults to it).
if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>")
endif()
