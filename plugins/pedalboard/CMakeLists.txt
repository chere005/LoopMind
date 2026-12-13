# LoopMind Pedalboard: AU (macOS) + VST3 effect, the app's PEDALBOARD as a plugin: the chain (amp,
# cab, NAM, the thirteen switches and the expression pedal), its layout and its FBV switch
# assignments, in Logic or any other DAW. Its own project and version (not LoopMind's): releases
# are tagged pedalboard-v<version>.
#
# Build alone:   cmake -S plugins/pedalboard -B plugins/pedalboard/build && cmake --build plugins/pedalboard/build
# Or as part of the repo build (top-level option LOOPMIND_BUILD_PEDALBOARD, default ON).
cmake_minimum_required(VERSION 3.22)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/LoopMindMacTarget.cmake")   # macOS 14.0 minimum
project(LoopMindPedalboard VERSION 1.5.0 LANGUAGES C CXX)

if(PROJECT_IS_TOP_LEVEL)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    endif()
    # JUCE + the code shared with the app (effect chain, presets, FBV mapping) from cmake/
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/LoopMindShared.cmake")
endif()

if(APPLE)
    set(LOOPMIND_PEDALBOARD_FORMATS AU VST3)
else()
    set(LOOPMIND_PEDALBOARD_FORMATS VST3)
endif()

# The app's fonts, for the same look (src/ui/LoopMindLookAndFeel.cpp reads them from here).
juce_add_binary_data(LoopMindPedalboardAssets
    HEADER_NAME LoopMindAssets.h
    NAMESPACE LoopMindAssets
    SOURCES
        ${LOOPMIND_ROOT}/assets/fonts/InterRegular.ttf
        ${LOOPMIND_ROOT}/assets/fonts/InterSemiBold.ttf
        ${LOOPMIND_ROOT}/assets/fonts/JetBrainsMonoRegular.ttf)

# The plugin's own logic, without the JUCE processor / editor: LoopMindTests builds the same files.
set(LOOPMIND_PEDALBOARD_CORE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/src/PedalboardChain.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/PedalboardState.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/PedalboardCore.cpp
    ${CMAKE_CURRENT_LIST_DIR}/src/PedalboardLive.cpp)

juce_add_plugin(LoopMindPedalboard
    FORMATS ${LOOPMIND_PEDALBOARD_FORMATS}
    PRODUCT_NAME "LoopMind Pedalboard"
    COMPANY_NAME "LoopMind"
    PLUGIN_MANUFACTURER_CODE Lpmd
    PLUGIN_CODE Lpbd
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT FALSE
    AU_MAIN_TYPE kAudioUnitType_MusicEffect
    VST3_CATEGORIES Fx
    BUNDLE_ID com.loopmind.pedalboard
    VERSION ${PROJECT_VERSION}
    COPY_PLUGIN_AFTER_BUILD FALSE)
loopmind_track_windows_version(LoopMindPedalboard)

include("${LOOPMIND_ROOT}/cmake/ThirdPartyNotices.cmake")
loopmind_generate_plugin_notices(pedalboard)

target_sources(LoopMindPedalboard PRIVATE
    ${LOOPMIND_PEDALBOARD_CORE_SOURCES}
    src/PedalboardFbvPort.cpp
    src/PedalboardProcessor.cpp
    src/PedalboardEditor.cpp
    ${LOOPMIND_ROOT}/src/ui/LoopMindLookAndFeel.cpp)
target_include_directories(LoopMindPedalboard PRIVATE src)
target_compile_definitions(LoopMindPedalboard PUBLIC
    ${LOOPMIND_COMMON_DEFS}
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(LoopMindPedalboard
    PRIVATE
        LoopMindShared
        ${LOOPMIND_CORE_MODULES}   # the DSP modules the shared library borrows (juce_dsp, juce_audio_formats, ...)
        LoopMindPedalboardAssets
        juce::juce_audio_utils
        juce::juce_audio_processors
        juce::juce_audio_devices
        juce::juce_gui_basics
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

# A small offline host for checking the built plugins (load AU / VST3 as a DAW does, render audio,
# drive the switches with MIDI, check the state round trip) and for snapshotting the editor to PNG
# (a hosted editor is a native view, so the snapshots use the plugin's own sources compiled in):
# tools/PedalboardHostCheck.cpp. Not shipped.
option(LOOPMIND_BUILD_PEDALBOARD_HOSTCHECK "Build the Pedalboard offline host check" ON)
if(LOOPMIND_BUILD_PEDALBOARD_HOSTCHECK)
    juce_add_console_app(LoopMindPedalboardHostCheck PRODUCT_NAME "PedalboardHostCheck")
    loopmind_track_windows_version(LoopMindPedalboardHostCheck)
    target_sources(LoopMindPedalboardHostCheck PRIVATE
        tools/PedalboardHostCheck.cpp
        ${LOOPMIND_PEDALBOARD_CORE_SOURCES}
        src/PedalboardFbvPort.cpp
        src/PedalboardProcessor.cpp
        src/PedalboardEditor.cpp
        ${LOOPMIND_ROOT}/src/ui/LoopMindLookAndFeel.cpp)
    target_include_directories(LoopMindPedalboardHostCheck PRIVATE src)
    target_compile_definitions(LoopMindPedalboardHostCheck PRIVATE
        ${LOOPMIND_COMMON_DEFS}
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1 JUCE_PLUGINHOST_VST3=1
        $<$<BOOL:${APPLE}>:JUCE_PLUGINHOST_AU=1>)
    target_link_libraries(LoopMindPedalboardHostCheck
        PRIVATE
            LoopMindShared
            ${LOOPMIND_CORE_MODULES}
            LoopMindPedalboardAssets
            juce::juce_audio_utils
            juce::juce_audio_processors
            juce::juce_audio_devices
            juce::juce_gui_basics
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)
    add_dependencies(LoopMindPedalboardHostCheck LoopMindPedalboard)
endif()
