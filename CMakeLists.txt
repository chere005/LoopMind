cmake_minimum_required(VERSION 3.22)

project(LoopMind VERSION 1.10.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Sources are UTF-8: read and emit them as UTF-8 whatever the PC's code page (MSVC defaults to it).
if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>")
endif()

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
# Stem splitting (SONG: Split stems): demucs.cpp (third_party/demucs.cpp, MIT, with a faster
# group_norm) on Eigen at the commit demucs.cpp pins (header-only, MPL-2.0). macOS uses
# Accelerate for BLAS. Off elsewhere until the Windows build is proven.
# ---------------------------------------------------------------------------
if(APPLE)
    set(_loopmind_stems_default ON)
else()
    set(_loopmind_stems_default OFF)
endif()
option(LOOPMIND_STEMS "Build stem splitting (demucs.cpp + Eigen)" ${_loopmind_stems_default})
if(LOOPMIND_STEMS)
    FetchContent_Declare(eigen_demucs
        URL      https://gitlab.com/libeigen/eigen/-/archive/dd8c71e62852b2fe429edb6682ac91fd1c578a26/eigen-dd8c71e62852b2fe429edb6682ac91fd1c578a26.tar.gz
        URL_HASH SHA256=e8cbc003b1fa5e0d0d142c58155aaf341f87783d213d31a605a19b2f13d27acc
        SOURCE_SUBDIR do-not-configure)
    FetchContent_MakeAvailable(eigen_demucs)
    file(GLOB LOOPMIND_DEMUCS_SOURCES CONFIGURE_DEPENDS third_party/demucs.cpp/src/*.cpp)
    add_library(LoopMindDemucs STATIC ${LOOPMIND_DEMUCS_SOURCES})
    target_compile_features(LoopMindDemucs PUBLIC cxx_std_17)
    target_include_directories(LoopMindDemucs SYSTEM PUBLIC
        third_party/demucs.cpp/src ${eigen_demucs_SOURCE_DIR} ${eigen_demucs_SOURCE_DIR}/unsupported)
    target_compile_definitions(LoopMindDemucs PUBLIC NDEBUG)
    if(MSVC)
        target_compile_options(LoopMindDemucs PRIVATE /O2 /fp:fast /bigobj /w)
    else()
        target_compile_options(LoopMindDemucs PRIVATE -O3 -fno-signed-zeros -freciprocal-math -w)
    endif()
    if(APPLE)
        target_compile_definitions(LoopMindDemucs PUBLIC EIGEN_USE_BLAS)
        target_link_libraries(LoopMindDemucs PUBLIC "-framework Accelerate")
    endif()
endif()

# ---------------------------------------------------------------------------
# Shared source lists. The engine/midi/model code has no JUCE GUI dependency
# and is compiled into both the app and the offline test runner.
# ---------------------------------------------------------------------------
set(LOOPMIND_CORE_SOURCES
    src/engine/Engine.cpp
    src/engine/EngineFreeze.cpp
    src/engine/Metronome.cpp
    src/engine/MixerFx.cpp
    src/engine/AmpCab.cpp
    src/engine/CabIrLibrary.cpp
    src/engine/NamModel.cpp
    src/engine/Transport.cpp
    src/midi/MidiMapping.cpp
    src/model/Project.cpp
    src/model/FxPresets.cpp
    src/model/BoardController.cpp
    src/model/AppSettings.cpp
    src/model/InstrumentTracks.cpp
    src/model/PaneLayout.cpp
    src/model/SongModel.cpp
    src/instruments/Instrument.cpp
    src/instruments/PianoInstrument.cpp
    src/instruments/FmKeysInstrument.cpp
    src/instruments/OrganInstrument.cpp
    src/instruments/SynthInstrument.cpp
    src/instruments/PadInstrument.cpp
    src/instruments/KeyboardHub.cpp
    src/instruments/KeyboardLayouts.cpp)

# Bundled cabinet impulse responses (Adventure Kid AK-SPKRS, CC BY 4.0; credited in
# ThirdPartyNotices and About), embedded so the installed app needs no extra files.
# The order of kAkCabinetFiles (src/engine/AmpCab.h) names them; any order works here.
juce_add_binary_data(LoopMindCabIrs
    HEADER_NAME LoopMindCabIrs.h
    NAMESPACE LoopMindCabIrs
    SOURCES
        assets/ir/ak-spkrs/AK-SPKRS_VinUs_002.wav
        assets/ir/ak-spkrs/AK-SPKRS_80sUs_002.wav
        assets/ir/ak-spkrs/AK-SPKRS_ModUs_002.wav
        assets/ir/ak-spkrs/AK-SPKRS_ModUs_003.wav
        assets/ir/ak-spkrs/AK-SPKRS_VinUk_002.wav
        assets/ir/ak-spkrs/AK-SPKRS_80sUk_002.wav
        assets/ir/ak-spkrs/AK-SPKRS_ModUk_002.wav
        assets/ir/ak-spkrs/AK-SPKRS_Radio_001.wav)

# Updater (src/update): Ed25519 / SHA-512 / BLAKE2b from vendored Monocypher 4.0.2
# (third_party/monocypher, CC0 or BSD-2-Clause; credited in ThirdPartyNotices).
add_library(LoopMindMonocypher STATIC
    third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.c)
target_include_directories(LoopMindMonocypher PUBLIC third_party/monocypher)
set(LOOPMIND_UPDATE_SOURCES
    src/update/UpdateCore.cpp
    src/update/Updater.cpp
    src/update/MacUpdate.cpp)

# User plugin hosting (src/plugins): VST3 (Windows, macOS) and AU (macOS). Built on JUCE's
# headless processor module so the tests host a fake format without any GUI.
set(LOOPMIND_PLUGIN_SOURCES
    src/plugins/HostedPlugin.cpp
    src/plugins/PluginInsertSet.cpp
    src/plugins/PluginInstrument.cpp
    src/plugins/PluginCatalog.cpp
    src/plugins/PluginScanner.cpp
    src/plugins/PluginRack.cpp)

# Stem splitting (src/stems): the model file + download, the job; the Demucs separator only when built.
set(LOOPMIND_STEM_SOURCES
    src/stems/StemModelFile.cpp
    src/stems/StemSplitter.cpp)
if(LOOPMIND_STEMS)
    list(APPEND LOOPMIND_STEM_SOURCES src/stems/StemSeparatorDemucs.cpp)
    set(LOOPMIND_STEM_DEFS LOOPMIND_STEMS=1)
    set(LOOPMIND_STEM_LIBS LoopMindDemucs)
else()
    set(LOOPMIND_STEM_DEFS LOOPMIND_STEMS=0)
    set(LOOPMIND_STEM_LIBS "")
endif()

set(LOOPMIND_CORE_MODULES
    LoopMindCabIrs
    juce::juce_core
    juce::juce_cryptography
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_dsp)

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
    ${LOOPMIND_UPDATE_SOURCES}
    ${LOOPMIND_PLUGIN_SOURCES}
    ${LOOPMIND_STEM_SOURCES}
    src/ui/PluginWindows.cpp
    src/update/AppUpdates.cpp
    src/audio/AudioSetup.cpp
    src/Main.cpp
    src/midi/MidiInputRouter.cpp
    src/ui/MainComponent.cpp
    src/ui/GridComponent.cpp
    src/ui/LoopRegionEditor.cpp
    src/ui/TrackHeader.cpp
    src/ui/TransportBar.cpp
    src/ui/SettingsPanel.cpp
    src/ui/MidiLearnPanel.cpp
    src/ui/MetronomePanel.cpp
    src/ui/MixerPanel.cpp
    src/ui/FbvBoard.cpp
    src/ui/InstrumentPanel.cpp
    src/ui/InstrumentSlotView.cpp
    src/ui/PaneArea.cpp
    src/ui/KeysBoard.cpp
    src/ui/SongView.cpp
    src/ui/StemEditor.cpp
    src/ui/StemWave.cpp
    src/ui/PerformancePanels.cpp
    src/ui/PedalboardView.cpp
    src/ui/TunerOverlay.cpp
    src/ui/LoopMindLookAndFeel.cpp)

target_include_directories(LoopMind PRIVATE src)

target_compile_definitions(LoopMind PRIVATE
    ${LOOPMIND_COMMON_DEFS}
    ${LOOPMIND_STEM_DEFS}
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:LoopMind,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:LoopMind,JUCE_VERSION>")

# Third-party plugins: VST3 everywhere it exists, Audio Units on macOS. No VST2, no CLAP.
target_compile_definitions(LoopMind PRIVATE JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_VST=0
    JUCE_PLUGINHOST_LADSPA=0 JUCE_PLUGINHOST_LV2=0)
if(APPLE)
    target_compile_definitions(LoopMind PRIVATE JUCE_PLUGINHOST_AU=1)
endif()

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
        LoopMindMonocypher
        ${LOOPMIND_STEM_LIBS}
        ${LOOPMIND_CORE_MODULES}
        juce::juce_data_structures
        juce::juce_graphics
        juce::juce_gui_basics
        juce::juce_gui_extra
        juce::juce_audio_devices
        juce::juce_audio_utils
        juce::juce_audio_processors
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)
endif()

# ---------------------------------------------------------------------------
# LoopMind Stack: AU (macOS) + VST3 effect that links Gain + Limiter across tracks.
# Uses only src/engine/SoftLimit.h and src/stack/.
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_STACK "Build the LoopMind Stack AU / VST3 plugin" ON)
if(LOOPMIND_BUILD_STACK)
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
    target_sources(LoopMindStack PRIVATE
        src/stack/StackGroup.cpp
        src/stack/StackProcessor.cpp
        src/stack/StackEditor.cpp)
    target_include_directories(LoopMindStack PRIVATE src)
    target_compile_definitions(LoopMindStack PUBLIC
        ${LOOPMIND_COMMON_DEFS}
        JUCE_VST3_CAN_REPLACE_VST2=0)
    target_link_libraries(LoopMindStack
        PRIVATE
            juce::juce_audio_utils
            juce::juce_audio_processors
            juce::juce_gui_basics
        PUBLIC
            juce::juce_recommended_config_flags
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
        ${LOOPMIND_UPDATE_SOURCES}
        ${LOOPMIND_PLUGIN_SOURCES}
        ${LOOPMIND_STEM_SOURCES}
        src/audio/AudioSetup.cpp
        src/stack/StackGroup.cpp
        tests/StackTests.cpp
        tests/AudioSetupTests.cpp
        tests/PluginTests.cpp
        tests/UpdateTests.cpp
        tests/TestMain.cpp
        tests/AllocGuard.cpp
        tests/EngineTests.cpp
        tests/LoopRegionTests.cpp
        tests/FbvTests.cpp
        tests/MixerTests.cpp
        tests/MixerFxTests.cpp
        tests/AmpCabTests.cpp
        tests/AmpGateTests.cpp
        tests/ToneTests.cpp
        tests/NamTests.cpp
        tests/PresetTests.cpp
        tests/ModelTests.cpp
        tests/VolumeInputTests.cpp
        tests/PitchTests.cpp
        tests/PedalboardTests.cpp
        tests/InstrumentTests.cpp
        tests/InstrumentSlotTests.cpp
        tests/SoakTests.cpp
        tests/SourceTextTests.cpp
        tests/FreezeTests.cpp
        tests/SongTests.cpp
        tests/SongTrackTests.cpp
        tests/SongTrackModelTests.cpp
        tests/StemTests.cpp)
    target_include_directories(LoopMindTests PRIVATE src tests)
    target_compile_definitions(LoopMindTests PRIVATE ${LOOPMIND_COMMON_DEFS} ${LOOPMIND_STEM_DEFS}
        LOOPMIND_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(LoopMindTests
        PRIVATE
            LoopMindMonocypher
            ${LOOPMIND_STEM_LIBS}
            ${LOOPMIND_CORE_MODULES}
            juce::juce_audio_devices
            juce::juce_audio_processors_headless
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
        PressToMute
        LoopRegion
        SceneLaunch
        LatencyCompensation
        InputFxHook
        MidiLearnCC
        FbvPerformance
        FbvOneMode
        NoAllocationInCallback
        Metronome
        MixerRouting
        MixerFxStack
        TunerPitch
        ProjectRoundTrip
        AmpCab
        AmpGate
        FxPresets
        BoardPresets
        DuplicateTrack
        LegacyProjectFx
        TrackChain
        ToneFx
        ToneDsp
        PresetTone
        NamModel
        TrackVolumeAndInput
        AkCabs
        PedalboardFx
        DriveLevels
        Whammy
        BoardBanks
        SceneLoops
        DeviceSettings
        InstrumentSounds
        InstrumentVoices
        KeyboardRouting
        OxygenMkvMap
        InstrumentTrack
        MidiDeviceGroups
        InstrumentCpu
        SoakFx
        SoakEngine
        SourceText
        FbvTwoModes
        BoardKeys
        Freeze
        Song
        SongTracks
        SongTrackModel
        StemSplit
        UpdateVersion
        UpdateFeed
        UpdateUrlAllowlist
        UpdateCrypto
        UpdateEligibility
        UpdateGating
        UpdateLoopback
        PluginScan
        PluginInsertOrder
        PluginState
        PluginMissing
        PluginLatency
        PluginGuards
        PluginNoAllocation
        PluginInstrumentMidi
        InstrumentSlot
        PaneLayout
        FooterBoard
        LooperRecordFromSettings
        LooperPresets
        PedalboardLayout
        StackPlugin)
    foreach(name IN LISTS LOOPMIND_TEST_NAMES)
        add_test(NAME ${name} COMMAND LoopMindTests ${name})
    endforeach()
endif()

# ---------------------------------------------------------------------------
# Release tooling: keys, signatures, the update feed (tools/release). Never shipped.
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_UPDATE_TOOL "Build the LoopMindUpdateTool release helper" ON)
if(LOOPMIND_BUILD_UPDATE_TOOL)
    juce_add_console_app(LoopMindUpdateTool PRODUCT_NAME "LoopMindUpdateTool")
    target_sources(LoopMindUpdateTool PRIVATE src/update/UpdateCore.cpp tools/update/LoopMindUpdateTool.cpp)
    target_include_directories(LoopMindUpdateTool PRIVATE src)
    target_compile_definitions(LoopMindUpdateTool PRIVATE ${LOOPMIND_COMMON_DEFS})
    target_link_libraries(LoopMindUpdateTool
        PRIVATE
            LoopMindMonocypher
            juce::juce_core
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)
endif()

# ---------------------------------------------------------------------------
# Offline tone render: factory presets over a synthetic DI guitar -> renders/*.wav
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_RENDER "Build the LoopMindRender tone tool" ON)
if(LOOPMIND_BUILD_RENDER)
    juce_add_console_app(LoopMindRender PRODUCT_NAME "LoopMindRender")
    target_sources(LoopMindRender PRIVATE ${LOOPMIND_CORE_SOURCES} tools/LoopMindRender.cpp)
    target_include_directories(LoopMindRender PRIVATE src tests)
    target_compile_definitions(LoopMindRender PRIVATE ${LOOPMIND_COMMON_DEFS})
    target_link_libraries(LoopMindRender
        PRIVATE
            ${LOOPMIND_CORE_MODULES}
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)
endif()
