# LoopMind Stack: AU (macOS) + VST3 effect that links Gain + Limiter across tracks.
# Its own project and version (not LoopMind's): releases are tagged stack-v<version>.
#
# Build alone:   cmake -S plugins/stack -B plugins/stack/build && cmake --build plugins/stack/build
# Or as part of the repo build (top-level option LOOPMIND_BUILD_STACK, default ON).
cmake_minimum_required(VERSION 3.22)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/LoopMindMacTarget.cmake")   # macOS 14.0 minimum
project(LoopMindStack VERSION 1.4.0 LANGUAGES C CXX)

if(PROJECT_IS_TOP_LEVEL)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    endif()
    # JUCE + the code shared with the app (soft limiter, ...) from the repo's cmake/ folder
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/LoopMindShared.cmake")
endif()

if(APPLE)
    set(LOOPMIND_STACK_FORMATS AU VST3)
else()
    set(LOOPMIND_STACK_FORMATS VST3)
endif()

juce_add_plugin(LoopMindStack
    FORMATS ${LOOPMIND_STACK_FORMATS}
    PRODUCT_NAME "LoopMind Stack"
    COMPANY_NAME "LoopMind"
    PLUGIN_MANUFACTURER_CODE Lpmd
    PLUGIN_CODE Lstk
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    AU_MAIN_TYPE kAudioUnitType_Effect
    VST3_CATEGORIES Fx Tools
    BUNDLE_ID com.loopmind.stack
    VERSION ${PROJECT_VERSION}
    COPY_PLUGIN_AFTER_BUILD FALSE)
loopmind_track_windows_version(LoopMindStack)

include("${LOOPMIND_ROOT}/cmake/ThirdPartyNotices.cmake")
loopmind_generate_plugin_notices(stack)

target_sources(LoopMindStack PRIVATE
    src/StackGroup.cpp
    src/StackProcessor.cpp
    src/StackEditor.cpp)
target_include_directories(LoopMindStack PRIVATE src)
target_compile_definitions(LoopMindStack PUBLIC
    ${LOOPMIND_COMMON_DEFS}
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(LoopMindStack
    PRIVATE
        LoopMindShared
        juce::juce_audio_utils
        juce::juce_audio_processors
        juce::juce_gui_basics
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
