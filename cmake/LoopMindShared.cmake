# LoopMindShared: the code the app and the plugins (plugins/<name>/) all use. Included by the
# top-level CMakeLists.txt and by each plugin project built standalone; defined once.
#
#   target_link_libraries(<target> PRIVATE LoopMindShared)
#
# gives <target> the include root src/ (so "engine/SoftLimit.h" works), the common compile
# definitions, the bundled cabinet IRs and this code:
#   engine/SoftLimit.h              the soft limiter (header only)
#   engine/MixerFx.cpp + AmpCab, CabIrLibrary, NamModel   the effect chain DSP (amp, cab, NAM, ...)
#   midi/MidiMapping.cpp (+ the Fbv*.h headers, BoardStomps.h)   FBV Shortboard mapping, board switch table
#   model/FxStackJson.cpp                                 an effect stack as JSON (projects and presets)
#   model/FxPresetData.cpp                                presets: data, JSON, files, factory sounds
# FxPresets.cpp (applying a preset to an Engine track) and BoardController are NOT here: see the
# note at the end of this file.
#
# JUCE modules are compiled into the final target (app, plugin, tests), never into this library,
# so the library only borrows their include paths and definitions; each consumer links the modules
# it uses itself (LOOPMIND_CORE_MODULES for the app and tests).
include_guard(GLOBAL)

get_filename_component(LOOPMIND_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
include("${CMAKE_CURRENT_LIST_DIR}/LoopMindJuce.cmake")

set(LOOPMIND_CORE_MODULES
    LoopMindCabIrs
    juce::juce_core
    juce::juce_cryptography
    juce::juce_events
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_dsp)

# Bundled cabinet impulse responses (Adventure Kid AK-SPKRS, CC BY 4.0; credited in
# ThirdPartyNotices and About), embedded so the installed app needs no extra files.
# The order of kAkCabinetFiles (src/engine/AmpCab.h) names them; any order works here.
juce_add_binary_data(LoopMindCabIrs
    HEADER_NAME LoopMindCabIrs.h
    NAMESPACE LoopMindCabIrs
    SOURCES
        ${LOOPMIND_ROOT}/assets/ir/ak-spkrs/AK-SPKRS_VinUs_002.wav
        ${LOOPMIND_ROOT}/assets/ir/ak-spkrs/AK-SPKRS_80sUs_002.wav
        ${LOOPMIND_ROOT}/assets/ir/ak-spkrs/AK-SPKRS_ModUs_002.wav
        ${LOOPMIND_ROOT}/assets/ir/ak-spkrs/AK-SPKRS_ModUs_003.wav
        ${LOOPMIND_ROOT}/assets/ir/ak-spkrs/AK-SPKRS_VinUk_002.wav
        ${LOOPMIND_ROOT}/assets/ir/ak-spkrs/AK-SPKRS_80sUk_002.wav
        ${LOOPMIND_ROOT}/assets/ir/ak-spkrs/AK-SPKRS_ModUk_002.wav
        ${LOOPMIND_ROOT}/assets/ir/ak-spkrs/AK-SPKRS_Radio_001.wav)

set(LOOPMIND_SHARED_SOURCES
    ${LOOPMIND_ROOT}/src/engine/MixerFx.cpp
    ${LOOPMIND_ROOT}/src/engine/AmpCab.cpp
    ${LOOPMIND_ROOT}/src/engine/CabIrLibrary.cpp
    ${LOOPMIND_ROOT}/src/engine/NamModel.cpp
    ${LOOPMIND_ROOT}/src/midi/MidiMapping.cpp
    ${LOOPMIND_ROOT}/src/model/FxStackJson.cpp
    ${LOOPMIND_ROOT}/src/model/FxPresetData.cpp)

add_library(LoopMindShared STATIC ${LOOPMIND_SHARED_SOURCES})
target_include_directories(LoopMindShared PUBLIC ${LOOPMIND_ROOT}/src)
target_compile_definitions(LoopMindShared PUBLIC ${LOOPMIND_COMMON_DEFS})
target_link_libraries(LoopMindShared PUBLIC LoopMindCabIrs)

# Borrow the include paths / definitions of the JUCE modules the sources include (no module
# sources: those are compiled once, in the consumer).
foreach(_m juce_core juce_data_structures juce_events juce_audio_basics juce_audio_formats juce_dsp)
    target_include_directories(LoopMindShared SYSTEM PRIVATE
        "$<TARGET_PROPERTY:juce::${_m},INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(LoopMindShared PRIVATE
        "$<TARGET_PROPERTY:juce::${_m},INTERFACE_COMPILE_DEFINITIONS>")
endforeach()
target_link_libraries(LoopMindShared PRIVATE
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
target_compile_features(LoopMindShared PUBLIC cxx_std_20)

# Not in the library (they need the app's Engine / ProjectInfo): model/FxPresets.cpp
# (applyToTrack / applyPreset take Engine&, ProjectInfo&; its header includes model/Project.h ->
# engine/Engine.h; the preset data and files it works on are model/FxPresetData.h, which IS here)
# and model/BoardController.cpp (Engine::UiRequest, InstrumentTracks). The plugins drive the same
# effect chain without an engine (plugins/pedalboard/src/PedalboardCore).
