cmake_minimum_required(VERSION 3.22)

project(LoopMind VERSION 0.5.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# JUCE (pinned release). Downloaded as a release archive so git is not needed
# at configure time. Override with -DFETCHCONTENT_SOURCE_DIR_JUCE=<path> to use
# a local checkout.
# ---------------------------------------------------------------------------
include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
set(LOOPMIND_JUCE_TAG "8.0.17-security")
FetchContent_Declare(JUCE
    URL      https://github.com/juce-framework/JUCE/archive/refs/tags/${LOOPMIND_JUCE_TAG}.tar.gz
    URL_HASH SHA256=d37bab9f2330c50f42ba979575f6b55d5d3b23fa94221c2e57cac3abb69ac6d9)
FetchContent_MakeAvailable(JUCE)

# ---------------------------------------------------------------------------
# Shared source lists. The engine/midi/model code has no JUCE GUI dependency
# and is compiled into both the app and the offline test runner.
# ---------------------------------------------------------------------------
set(LOOPMIND_CORE_SOURCES
    src/engine/Engine.cpp
    src/engine/Metronome.cpp
    src/engine/MixerFx.cpp
    src/engine/Transport.cpp
    src/midi/MidiMapping.cpp
    src/model/Project.cpp
    src/model/AppSettings.cpp)

set(LOOPMIND_CORE_MODULES
    juce::juce_core
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_formats)

set(LOOPMIND_COMMON_DEFS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_STRICT_REFCOUNTEDPOINTER=1
    JUCE_MODAL_LOOPS_PERMITTED=0)

# ---------------------------------------------------------------------------
# The app
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_APP "Build the LoopMind GUI app" ON)
if(LOOPMIND_BUILD_APP)
include(cmake/ThirdPartyNotices.cmake)
loopmind_generate_third_party_notices("${juce_SOURCE_DIR}" LOOPMIND_THIRD_PARTY_NOTICES)
juce_add_binary_data(LoopMindAssets
    HEADER_NAME LoopMindAssets.h
    NAMESPACE LoopMindAssets
    SOURCES
        assets/logo.svg
        assets/fonts/InterRegular.ttf
        assets/fonts/InterSemiBold.ttf
        assets/fonts/JetBrainsMonoRegular.ttf
        "${LOOPMIND_THIRD_PARTY_NOTICES}")

juce_add_gui_app(LoopMind
    PRODUCT_NAME "LoopMind"
    COMPANY_NAME "LoopMind"
    BUNDLE_ID    "com.loopmind.app"
    VERSION      ${PROJECT_VERSION}
    ICON_BIG     assets/icons/desktop/icon.png
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "LoopMind records audio from your interface inputs.")

if(APPLE)
    juce_add_bundle_resources_directory(LoopMind "${CMAKE_CURRENT_BINARY_DIR}/Licenses")
else()
    add_custom_target(LoopMindLicenses
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_CURRENT_BINARY_DIR}/Licenses" "$<TARGET_FILE_DIR:LoopMind>/Licenses"
        VERBATIM)
    add_dependencies(LoopMind LoopMindLicenses)
endif()

target_sources(LoopMind PRIVATE
    ${LOOPMIND_CORE_SOURCES}
    src/audio/AudioSetup.cpp
    src/Main.cpp
    src/midi/MidiInputRouter.cpp
    src/ui/MainComponent.cpp
    src/ui/GridComponent.cpp
    src/ui/TrackHeader.cpp
    src/ui/TransportBar.cpp
    src/ui/SettingsPanel.cpp
    src/ui/MidiLearnPanel.cpp
    src/ui/MetronomePanel.cpp
    src/ui/MixerPanel.cpp
    src/ui/FbvBoard.cpp
    src/ui/PerformancePanels.cpp
    src/ui/TunerOverlay.cpp
    src/ui/LoopMindLookAndFeel.cpp)

target_include_directories(LoopMind PRIVATE src)

target_compile_definitions(LoopMind PRIVATE
    ${LOOPMIND_COMMON_DEFS}
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:LoopMind,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:LoopMind,JUCE_VERSION>")

if(WIN32)
    # JUCE >= 8.0.11 bundles the Steinberg ASIO SDK headers (GPLv3), so no
    # external SDK download is needed.
    target_compile_definitions(LoopMind PRIVATE JUCE_ASIO=1 JUCE_WASAPI=1 JUCE_DIRECTSOUND=0)
elseif(UNIX AND NOT APPLE)
    find_path(LOOPMIND_JACK_INCLUDE jack/jack.h)
    if(LOOPMIND_JACK_INCLUDE)
        target_compile_definitions(LoopMind PRIVATE JUCE_JACK=1)
    endif()
    target_compile_definitions(LoopMind PRIVATE JUCE_ALSA=1)
endif()

target_link_libraries(LoopMind
    PRIVATE
        LoopMindAssets
        ${LOOPMIND_CORE_MODULES}
        juce::juce_data_structures
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_gui_extra
        juce::juce_audio_devices
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)
endif()

# ---------------------------------------------------------------------------
# Offline engine tests
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_TESTS "Build the offline engine tests" ON)
if(LOOPMIND_BUILD_TESTS)
    enable_testing()

    juce_add_console_app(LoopMindTests PRODUCT_NAME "LoopMindTests")
    target_sources(LoopMindTests PRIVATE
        ${LOOPMIND_CORE_SOURCES}
        src/audio/AudioSetup.cpp
        tests/AudioSetupTests.cpp
        tests/TestMain.cpp
        tests/AllocGuard.cpp
        tests/EngineTests.cpp
        tests/FbvTests.cpp
        tests/MixerTests.cpp
        tests/MixerFxTests.cpp
        tests/ModelTests.cpp
        tests/PitchTests.cpp)
    target_include_directories(LoopMindTests PRIVATE src tests)
    target_compile_definitions(LoopMindTests PRIVATE ${LOOPMIND_COMMON_DEFS})
    target_link_libraries(LoopMindTests
        PRIVATE
            ${LOOPMIND_CORE_MODULES}
            juce::juce_audio_devices
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)

    # One ctest entry per test case (names must match UnitTest::getName()).
    set(LOOPMIND_TEST_NAMES
        AudioDeviceSetup
        RecordLengthFreeMode
        RecordLengthTempoMode
        QuantizedStartAcrossBlocks
        OverdubSumWraparound
        UndoRedoLayer
        SceneLaunch
        LatencyCompensation
        InputFxHook
        MidiLearnCC
        FbvPerformance
        NoAllocationInCallback
        Metronome
        MixerRouting
        MixerFxStack
        TunerPitch
        ProjectRoundTrip)
    foreach(name IN LISTS LOOPMIND_TEST_NAMES)
        add_test(NAME ${name} COMMAND LoopMindTests ${name})
    endforeach()
endif()
