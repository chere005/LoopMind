cmake_minimum_required(VERSION 3.22)

include("${CMAKE_CURRENT_LIST_DIR}/cmake/LoopMindMacTarget.cmake")   # macOS 14.0 minimum
project(LoopMind VERSION 6.9.0 LANGUAGES C CXX)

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
# JUCE (cmake/LoopMindJuce.cmake) and the library the app and the plugins share
# (cmake/LoopMindShared.cmake: soft limiter, effect chain DSP, FBV mapping, cabinet IRs).
# ---------------------------------------------------------------------------
include(cmake/LoopMindShared.cmake)
include(FetchContent)

# ---------------------------------------------------------------------------
# Stem splitting (SONG: Split stems): demucs.cpp (third_party/demucs.cpp, MIT, with a faster
# group_norm) on Eigen at the commit demucs.cpp pins (header-only, MPL-2.0). macOS uses
# Accelerate for BLAS. The Windows x64 build uses Eigen directly.
# ---------------------------------------------------------------------------
if(APPLE OR (MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8))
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
    src/engine/EnginePrint.cpp
    src/engine/Metronome.cpp
    src/engine/Transport.cpp
    src/model/Project.cpp
    src/model/ProjectMigration.cpp
    src/model/FxPresets.cpp
    src/model/VocalStyles.cpp
    src/model/BoardController.cpp
    src/model/AppSettings.cpp
    src/model/InstrumentTracks.cpp
    src/model/SceneState.cpp
    src/model/PaneLayout.cpp
    src/model/SongModel.cpp
    src/model/SceneMerge.cpp
    src/model/LoopStack.cpp
    src/model/MidiClip.cpp
    src/model/MidiTakes.cpp
    src/model/MidiEditSession.cpp
    src/instruments/Instrument.cpp
    src/instruments/PianoInstrument.cpp
    src/instruments/ConcertGrand.cpp
    src/instruments/FmKeysInstrument.cpp
    src/instruments/OrganInstrument.cpp
    src/instruments/SynthInstrument.cpp
    src/instruments/PadInstrument.cpp
    src/instruments/KeyboardHub.cpp
    src/instruments/KeyboardLayouts.cpp)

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

# ---------------------------------------------------------------------------
# The app
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_APP "Build the LoopMind GUI app" ON)
function(loopmind_bundle_grand target)
    set(bank "${CMAKE_CURRENT_SOURCE_DIR}/assets/piano/ConcertGrand.zip")
    if(APPLE AND target STREQUAL "LoopMind")
        target_sources(${target} PRIVATE "${bank}")
        set_source_files_properties("${bank}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    else()
        add_custom_target(${target}Grand
            COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${bank}" "$<TARGET_FILE_DIR:${target}>/ConcertGrand.zip"
            VERBATIM)
        add_dependencies(${target} ${target}Grand)
    endif()
endfunction()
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
loopmind_track_windows_version(LoopMind)
loopmind_bundle_grand(LoopMind)
if(MSVC)
    # The multitrack engine in the snapshot preview exceeds the default 1 MiB
    # stack frame in initialise(), even on the plugin scanner's startup path.
    target_link_options(LoopMind PRIVATE /STACK:8388608)
endif()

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
    src/audio/AudioReconnect.cpp
    src/Main.cpp
    src/midi/MidiInputRouter.cpp
    src/ui/MainComponent.cpp
    src/ui/GridComponent.cpp
    src/ui/ClickRow.cpp
    src/ui/LoopRegionEditor.cpp
    src/ui/MidiEditor.cpp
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
        LoopMindShared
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
# Plugins: each is its own project with its own version, notes, tag and release assets
# (plugins/<name>/CMakeLists.txt; also buildable alone with `cmake -S plugins/<name>`).
# Here they are only built beside the app.
#   Stack:      stack-v<x.y.z>
#   Pedalboard: pedalboard-v<x.y.z>
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_STACK "Build the LoopMind Stack AU / VST3 plugin (plugins/stack)" ON)
if(LOOPMIND_BUILD_STACK)
    add_subdirectory(plugins/stack)
endif()
option(LOOPMIND_BUILD_PEDALBOARD "Build the LoopMind Pedalboard AU / VST3 plugin (plugins/pedalboard)" ON)
if(LOOPMIND_BUILD_PEDALBOARD)
    add_subdirectory(plugins/pedalboard)
endif()

# ---------------------------------------------------------------------------
# Offline engine tests
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_TESTS "Build the offline engine tests" ON)
if(LOOPMIND_BUILD_TESTS)
    enable_testing()

    juce_add_console_app(LoopMindTests PRODUCT_NAME "LoopMindTests")
    loopmind_track_windows_version(LoopMindTests)
    loopmind_bundle_grand(LoopMindTests)
    if(MSVC)
        # The same 8 MiB main-thread stack as the app (and as macOS gives every process). MSVC
        # gives each block-scoped local its own slot, so a test's runTest() with one fixture
        # (Rig + ProjectInfo + BoardController) per block has a frame that is the sum of them:
        # LiveInputTrack's (now InputChain) reached 995 KB at 4.0.1 and overflowed the default 1 MiB stack.
        target_link_options(LoopMindTests PRIVATE /STACK:8388608)
    endif()
    target_sources(LoopMindTests PRIVATE
        ${LOOPMIND_CORE_SOURCES}
        ${LOOPMIND_UPDATE_SOURCES}
        ${LOOPMIND_PLUGIN_SOURCES}
        ${LOOPMIND_STEM_SOURCES}
        src/audio/AudioSetup.cpp
        src/audio/AudioReconnect.cpp
        src/midi/MidiInputRouter.cpp
        tests/VirtualMidiPort.cpp
        plugins/stack/src/StackGroup.cpp
        plugins/pedalboard/src/PedalboardChain.cpp
        plugins/pedalboard/src/PedalboardState.cpp
        plugins/pedalboard/src/PedalboardCore.cpp
        plugins/pedalboard/src/PedalboardLive.cpp
        plugins/pedalboard/src/PedalboardFbvPort.cpp
        tests/StackTests.cpp
        tests/PedalboardPluginTests.cpp
        tests/AudioSetupTests.cpp
        tests/CpuLoadTests.cpp
        tests/PluginTests.cpp
        tests/UpdateTests.cpp
        tests/TestMain.cpp
        tests/AllocGuard.cpp
        tests/EngineTests.cpp
        tests/LoopRegionTests.cpp
        tests/FbvTests.cpp
        tests/FcbTests.cpp
        tests/MixerTests.cpp
        tests/MixerFxTests.cpp
        tests/AmpCabTests.cpp
        tests/AmpGateTests.cpp
        tests/ToneTests.cpp
        tests/NamTests.cpp
        tests/PresetTests.cpp
        tests/ModelTests.cpp
        tests/VolumeInputTests.cpp
        tests/MonitorTests.cpp
        tests/PitchTests.cpp
        tests/PedalboardTests.cpp
        tests/InstrumentTests.cpp
        tests/InstrumentSlotTests.cpp
        tests/SoakTests.cpp
        tests/SourceTextTests.cpp
        tests/SongTests.cpp
        tests/SongTrackTests.cpp
        tests/SongTrackModelTests.cpp
        tests/SongCaptureTests.cpp
        tests/AppModeFocusTests.cpp
        tests/StemTests.cpp
        tests/LoopStackTests.cpp
        tests/MidiEditTests.cpp
        tests/SceneMuteTests.cpp
        tests/SceneStateTests.cpp
    tests/ClickTrackTests.cpp
    tests/TrackSlotTests.cpp
        tests/InputChainTests.cpp
        tests/VocalFxTests.cpp
        tests/MigrationTests.cpp
        tests/ProjectFormat4Tests.cpp
        tests/PianoLoopTests.cpp
        tests/AudioLoopClickTests.cpp
        tests/InputFxClickTests.cpp
        tests/WetTakeTests.cpp
        tests/MidiEditWetTests.cpp
        tests/PerformancePanTests.cpp)
    target_include_directories(LoopMindTests PRIVATE src tests plugins/stack/src plugins/pedalboard/src)
    target_compile_definitions(LoopMindTests PRIVATE ${LOOPMIND_COMMON_DEFS} ${LOOPMIND_STEM_DEFS}
        LOOPMIND_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        LOOPMIND_TEST_SEAMS=1)   # Engine::betweenInstrumentAndFxSnapshots (not in the app)
    target_link_libraries(LoopMindTests
        PRIVATE
            LoopMindShared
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
        CpuLoad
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
        Fcb1010Profile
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
        MonitorLevels
        MonitorRule
        MergeScene
        LoopStackDrop
        LoopStackMembers
        LoopStackFile
        MidiEditModel
        MidiEditRender
        MidiCaptureLoop
        MidiEditLoop
        MidiSongTake
        SceneMuteEngine
        SceneMuteModel
        SceneState
        ClickTrack
        TrackSlots
        CopyLoop
        MasterVolume
        AkCabs
        PedalboardFx
        DriveLevels
        Whammy
        BoardBanks
        SceneLoops
        DeviceSettings
        AudioReconnect
        MidiInputPorts
        ClipRateChange
        MidiRescanPlan
        DeviceStatus
        InstrumentSounds
        InstrumentVoices
        KeyboardRouting
        OxygenMkvMap
        OxygenPresetMaps
        KeyboardLearn
        KeyStepMaps
        InstrumentTrack
        MidiDeviceGroups
        SoakFx
        SoakEngine
        SourceText
        FbvTwoModes
        PresetPageSlots
        BoardKeys
        Song
        SongTracks
        SongTrackModel
        SongCaptureEngine
        SongCaptureModel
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
        PluginMigration
        PluginInstrumentMidi
        InstrumentSlot
        PianoLoopClicks
        AudioLoopClicks
        InputFxClicks
        PluginSwitchBack
        LatencyChanges
        InstrumentChanges
        SongModeInputFx
        HandoffSoak
        PaneLayout
        AppModeFocus
        FooterBoard
        LooperRecordFromSettings
        LooperPresets
        PedalboardLayout
        StackPlugin
        PedalboardMapping
        PedalboardPresets
        PedalboardLive
        PedalboardFbvPort
        PedalboardRealtime
        InputChain
        VocalFx
        ProjectMigration
        ProjectFormat4
        WetTake
        PerformancePan
        MidiEditWet)
    foreach(name IN LISTS LOOPMIND_TEST_NAMES)
        add_test(NAME ${name} COMMAND LoopMindTests ${name})
    endforeach()
    # The cases that judge processor time: never beside another test, and in quiet time where there is a POSIX shell
    # (tools/quiet-time.sh: 77 = skipped, the machine was too busy to judge a limit).
    set(LOOPMIND_TIMING_TESTS InstrumentCpu NamCpu TrackChainCpu)
    find_program(LOOPMIND_SH NAMES sh HINTS "C:/Program Files/Git/bin")
    foreach(name IN LISTS LOOPMIND_TIMING_TESTS)
        if(LOOPMIND_SH)
            add_test(NAME ${name} COMMAND "${LOOPMIND_SH}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/quiet-time.sh"
                run "LoopMind ${name}" -- $<TARGET_FILE:LoopMindTests> ${name})
        else()
            add_test(NAME ${name} COMMAND LoopMindTests ${name})
        endif()
        set_tests_properties(${name} PROPERTIES RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    endforeach()
    add_test(NAME Palette COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/Palette.cmake")
    if(TARGET LoopMind)
        foreach(panel IN ITEMS mixer mixer-compact mixer-bus mixer-inserts mixer-plugins mixer-instrument mixer-stream mixer-song mixer-input mixer-vocal mixer-playback mixer-playback-empty)
            add_test(NAME MixerUI-${panel} COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/${panel}.png" --panel ${panel})
            set_tests_properties(MixerUI-${panel} PROPERTIES TIMEOUT 30)
        endforeach()
        # the switch in the Multitrack's click row (with lanes, and in an empty song) and Stems, pressed in
        # the app itself (exit 1 when a button is covered or does the wrong thing)
        foreach(panel IN ITEMS multitrack-demo-click multitrack-demo-empty-click multitrack-demo-stems)
            add_test(NAME MultitrackUI-${panel} COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/${panel}.png" --panel ${panel})
            set_tests_properties(MultitrackUI-${panel} PROPERTIES TIMEOUT 60)
        endforeach()
        add_test(NAME MultitrackUI-multitrack-demo-click-compact COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/multitrack-demo-click-compact.png" --panel multitrack-demo-click --compact)
        set_tests_properties(MultitrackUI-multitrack-demo-click-compact PROPERTIES TIMEOUT 60)
        # the Keys view: every sound and knob beside a readable keyboard, in the usual window and in the
        # smallest window of every pane arrangement (exit 1 when something does not fit or would scroll)
        foreach(panel IN ITEMS keys-oxygen keys-oxygen-minimum keys-oxygen-vocoder-minimum keys-minilab-minimum keys-keystep37-minimum)
            add_test(NAME KeysUI-${panel} COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/${panel}.png" --panel ${panel})
            set_tests_properties(KeysUI-${panel} PROPERTIES TIMEOUT 60)
        endforeach()
        # Tiles in a 1440p window at 125%, wider, and on both sides of the width where the tools become a column: Loops shows every scene and track without scrolling
        foreach(size IN ITEMS 2048x1092 2560x1365 2984x1092 2985x1092)
            add_test(NAME TilesUI-${size} COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/tiles-${size}.png" --panel layout-default --size ${size})
            set_tests_properties(TilesUI-${size} PROPERTIES TIMEOUT 60)
        endforeach()
        # Pedalboard as the only tool
        add_test(NAME TilesUI-pedalboard COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/tiles-pedalboard.png" --panel panes-looper-song-pedalboard --size 2560x1365)
        set_tests_properties(TilesUI-pedalboard PROPERTIES TIMEOUT 60)
        # the MIDI editor at the compact and the wide window size (exit 1 when its layout check fails)
        foreach(panel IN ITEMS midi-edit midi-edit-song midi-edit-plugin)
            add_test(NAME MidiEditUI-${panel}-compact COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/${panel}-compact.png" --panel ${panel} --compact)
            add_test(NAME MidiEditUI-${panel}-wide COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/${panel}-wide.png" --panel ${panel} --wide)
            set_tests_properties(MidiEditUI-${panel}-compact MidiEditUI-${panel}-wide PROPERTIES TIMEOUT 30)
        endforeach()
    endif()
    if(APPLE AND TARGET LoopMind)
        # the same check on macOS (exit 0 = every route passes; it prints the problems otherwise)
        add_test(NAME AddTrackRoutes COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/add-track-routes.png" --panel add-track-routes --compact)
        set_tests_properties(AddTrackRoutes PROPERTIES TIMEOUT 60)
    endif()
    if((APPLE OR WIN32) AND TARGET LoopMind)
        if(APPLE)
            set(perform_prefix MacPerform)
        else()
            set(perform_prefix WindowsPerform)
        endif()
        foreach(panel IN ITEMS layout-perform-rack layout-perform-pedalboard-rack)
            add_test(NAME ${perform_prefix}-${panel} COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/${panel}.png" --panel ${panel} --compact)
            add_test(NAME ${perform_prefix}-${panel}-full COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/${panel}-full.png" --panel ${panel})
            set_tests_properties(${perform_prefix}-${panel} ${perform_prefix}-${panel}-full PROPERTIES TIMEOUT 30)
        endforeach()
        add_test(NAME ${perform_prefix}SplitPedals COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/pedalboard-split.png" --panel pedalboard-split)
        add_test(NAME ${perform_prefix}SplitPedalsCompact COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/pedalboard-split-compact.png" --panel pedalboard-split --compact)
        add_test(NAME ${perform_prefix}TallPedals COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/pedalboard-tall.png" --panel pedalboard-tall)
        add_test(NAME ${perform_prefix}Clicks COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/perform-clicks.png" --panel perform-clicks)
        add_test(NAME ${perform_prefix}ClicksCompact COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/perform-clicks-compact.png" --panel perform-clicks --compact)
        set_tests_properties(${perform_prefix}Clicks ${perform_prefix}ClicksCompact PROPERTIES TIMEOUT 30)
        add_test(NAME ${perform_prefix}SongLoop COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/song-loop.png" --panel panes-looper-song-row-loopregion)
        add_test(NAME ${perform_prefix}SongLoopCompact COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/song-loop-compact.png" --panel panes-looper-song-row-loopregion --compact)
        set_tests_properties(${perform_prefix}SongLoop ${perform_prefix}SongLoopCompact PROPERTIES TIMEOUT 30)
    endif()
    if(WIN32 AND TARGET LoopMind)
        add_test(NAME WindowsRecordingSnapshot COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/recording-preview.png" --panel layout-arrange-recording --compact)
        set_tests_properties(WindowsRecordingSnapshot PROPERTIES TIMEOUT 30)
        add_test(NAME WindowsStudioKnobs COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/studio-knobs.png" --panel layout-studio-pedalboard --compact)
        set_tests_properties(WindowsStudioKnobs PROPERTIES TIMEOUT 30)
        # every + Track route pressed in the app itself (the Loops pane's button, FUNCTION 1, an
        # empty track switch): the new track is selected, monitored and records the input chain, whose
        # sound never changes
        add_test(NAME WindowsAddTrackRoutes COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/add-track-routes.png" --panel add-track-routes --compact)
        set_tests_properties(WindowsAddTrackRoutes PROPERTIES TIMEOUT 60)
        # the Keys view's map status (not recognised, then the Oxygen's full map) and a "Learn this
        # keyboard" step, checked in the app itself
        add_test(NAME WindowsKeysLearnSnapshot COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/keys-oxygen-learn.png" --panel keys-oxygen-learn)
        set_tests_properties(WindowsKeysLearnSnapshot PROPERTIES TIMEOUT 30)
        # an opened loop stack's drawer lies inside the visible grid at the compact size (the app checks its own layout)
        foreach(panel IN ITEMS loop-stack-two loop-stack)
            add_test(NAME WindowsCompactDrawer-${panel} COMMAND LoopMind --snapshot
                "${CMAKE_CURRENT_BINARY_DIR}/${panel}-compact.png" --panel ${panel} --compact)
            set_tests_properties(WindowsCompactDrawer-${panel} PROPERTIES TIMEOUT 30)
        endforeach()
    endif()
    if(TARGET LoopMind)
        # The first launch of a new build pays one-time costs (the system's check of the app, Rosetta's translation) that
        # a loaded machine stretches past a snapshot's timeout. So one launch comes first, and every snapshot needs it.
        get_property(app_tests DIRECTORY PROPERTY TESTS)
        list(REMOVE_ITEM app_tests ${LOOPMIND_TEST_NAMES} ${LOOPMIND_TIMING_TESTS} Palette)
        add_test(NAME AppFirstLaunch COMMAND LoopMind --snapshot
            "${CMAKE_CURRENT_BINARY_DIR}/first-launch.png" --panel mixer)
        set_tests_properties(AppFirstLaunch PROPERTIES FIXTURES_SETUP AppLaunched TIMEOUT 600)
        set_tests_properties(${app_tests} PROPERTIES FIXTURES_REQUIRED AppLaunched)
    endif()
endif()

# ---------------------------------------------------------------------------
# Release tooling: keys, signatures, the update feed (tools/release). Never shipped.
# ---------------------------------------------------------------------------
option(LOOPMIND_BUILD_UPDATE_TOOL "Build the LoopMindUpdateTool release helper" ON)
if(LOOPMIND_BUILD_UPDATE_TOOL)
    juce_add_console_app(LoopMindUpdateTool PRODUCT_NAME "LoopMindUpdateTool")
    loopmind_track_windows_version(LoopMindUpdateTool)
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
    loopmind_track_windows_version(LoopMindRender)
    loopmind_bundle_grand(LoopMindRender)
    target_sources(LoopMindRender PRIVATE ${LOOPMIND_CORE_SOURCES} tools/LoopMindRender.cpp)
    target_include_directories(LoopMindRender PRIVATE src tests)
    target_compile_definitions(LoopMindRender PRIVATE ${LOOPMIND_COMMON_DEFS})
    target_link_libraries(LoopMindRender
        PRIVATE
            LoopMindShared
            ${LOOPMIND_CORE_MODULES}
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)
endif()
