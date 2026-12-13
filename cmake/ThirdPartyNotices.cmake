# Assemble notices at configure time from each target's own dependency checkout.
include_guard(GLOBAL)

function(_loopmind_append_notice title input)
    # Ninja needs one spelling for inputs also tracked automatically by configure_file.
    cmake_path(NORMAL_PATH input)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
    file(READ "${input}" text)
    string(APPEND notices "\n--- ${title} ---\n\n${text}\n")
    set(notices "${notices}" PARENT_SCOPE)
endfunction()

function(_loopmind_append_juce_notices juce_dir)
    set(framework_license "${juce_dir}/LICENSE.md")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${framework_license}")
    file(READ "${framework_license}" framework)
    string(FIND "${framework}" "## The JUCE Framework Dependencies" dependency_heading)
    if(dependency_heading LESS 0)
        message(FATAL_ERROR "The JUCE license layout changed. Review LoopMind's third-party notice sources.")
    endif()
    string(SUBSTRING "${framework}" 0 ${dependency_heading} framework)
    set(project_source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    string(APPEND notices "JUCE framework (${LOOPMIND_JUCE_TAG})\nCopyright (c) Raw Material Software Limited\n\n${framework}")

    set(modules "${juce_dir}/modules")
    _loopmind_append_notice("FLAC" "${modules}/juce_audio_formats/codecs/flac/Flac Licence.txt")
    _loopmind_append_notice("Ogg and Vorbis" "${modules}/juce_audio_formats/codecs/oggvorbis/Ogg Vorbis Licence.txt")
    string(APPEND notices "Ogg container source copyright 1994-2018 by the Xiph.Org Foundation.\n")

    string(APPEND notices "\nThis software is based in part on the work of the Independent JPEG Group.\n")
    _loopmind_append_notice("Independent JPEG Group's software" "${modules}/juce_graphics/image_formats/jpglib/README")
    _loopmind_append_notice("libpng" "${modules}/juce_graphics/image_formats/pnglib/LICENSE")
    _loopmind_append_notice("zlib" "${modules}/juce_core/zip/zlib/LICENSE")
    _loopmind_append_notice("HarfBuzz" "${modules}/juce_graphics/fonts/harfbuzz/COPYING")
    _loopmind_append_notice("Unicode data" "${project_source}/licenses/Unicode-3.0.txt")

    set(sheenbidi "${modules}/juce_graphics/unicode/sheenbidi")
    set(sheenbidi_source "${sheenbidi}/Source/SheenBidi.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${sheenbidi_source}")
    file(STRINGS "${sheenbidi_source}" sheenbidi_copyright REGEX "Copyright")
    string(REGEX REPLACE "^ *\\* *" "" sheenbidi_copyright "${sheenbidi_copyright}")
    _loopmind_append_notice("SheenBidi" "${sheenbidi}/LICENSE")
    string(APPEND notices "${sheenbidi_copyright}\n")
    set(notices "${notices}" PARENT_SCOPE)
endfunction()

function(_loopmind_append_pedalboard_assets)
    set(project_source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    set(fonts "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../assets/fonts")
    _loopmind_append_notice("Inter" "${fonts}/Inter-OFL.txt")
    _loopmind_append_notice("JetBrains Mono" "${fonts}/JetBrainsMono-OFL.txt")
    _loopmind_append_notice("Adventure Kid AK-SPKRS cabinet impulse responses"
        "${project_source}/assets/ir/ak-spkrs/NOTICE.txt")
    set(notices "${notices}" PARENT_SCOPE)
endfunction()

function(_loopmind_append_vst3 juce_dir use)
    _loopmind_append_notice("Steinberg VST3 SDK (${use}; MIT). VST is a registered trademark of Steinberg Media Technologies GmbH."
        "${juce_dir}/modules/juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt")
    set(notices "${notices}" PARENT_SCOPE)
endfunction()

function(loopmind_generate_plugin_notices slug)
    get_target_property(product "${PROJECT_NAME}" JUCE_PRODUCT_NAME)
    set(tag "${slug}-v${PROJECT_VERSION}")
    set(credit "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../COPYRIGHT.txt")
    cmake_path(NORMAL_PATH credit)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${credit}")
    file(STRINGS "${credit}" copyright REGEX "^Copyright ")
    if(NOT copyright OR NOT product)
        message(FATAL_ERROR "Missing plugin copyright or product name")
    endif()
    set(notices "${product} ${PROJECT_VERSION}\n${copyright}\n\n")
    string(APPEND notices
        "${product} is free software under the GNU Affero General Public License,\n"
        "version 3 only (AGPL-3.0-only). See LICENSE.txt for the full terms and warranty disclaimer.\n"
        "Source for this version\nhttps://github.com/chere005/LoopMind/tree/${tag}\n\n"
        "JUCE is used under the AGPLv3. Other components retain their own licenses.\n\n")
    _loopmind_append_juce_notices("${juce_SOURCE_DIR}")
    _loopmind_append_vst3("${juce_SOURCE_DIR}" "VST3 plugin")
    _loopmind_append_notice("JUCE changes to the VST3 SDK"
        "${juce_SOURCE_DIR}/modules/juce_audio_processors_headless/format_types/VST3_SDK/JUCE_README.md")
    if(APPLE)
        set(au "${juce_SOURCE_DIR}/modules/juce_audio_plugin_client/AU/AudioUnitSDK")
        _loopmind_append_notice("AudioUnitSDK, Copyright (c) 2000-2021 Apple Inc. All rights reserved." "${au}/LICENSE.txt")
        _loopmind_append_notice("JUCE changes to AudioUnitSDK" "${au}/JUCE CHANGES.txt")
    endif()
    if(slug STREQUAL "pedalboard")
        _loopmind_append_pedalboard_assets()
    endif()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Licenses/${tag}.txt" CONTENT "${notices}" @ONLY NEWLINE_STYLE UNIX)
endfunction()

function(loopmind_generate_third_party_notices juce_dir result)
    set(project_source "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    set(modules "${juce_dir}/modules")
    set(notices "LoopMind software licenses\n")
    _loopmind_append_notice("LoopMind copyright" "${project_source}/COPYRIGHT.txt")
    _loopmind_append_notice("LoopMind licence: GNU Affero General Public License v3" "${project_source}/LICENSE")
    _loopmind_append_juce_notices("${juce_dir}")
    _loopmind_append_pedalboard_assets()
    _loopmind_append_notice("Concert Grand samples"
        "${project_source}/assets/piano/NOTICE.txt")
    _loopmind_append_notice("Monocypher 4.0.2 (update signature checks; CC0-1.0 or BSD-2-Clause)"
        "${project_source}/third_party/monocypher/LICENCE.md")
    if(LOOPMIND_STEMS)
        _loopmind_append_notice("demucs.cpp (stem splitting; MIT)" "${project_source}/third_party/demucs.cpp/LICENSE")
        _loopmind_append_notice("Demucs and its htdemucs model weights (downloaded on first use; MIT)" "${project_source}/licenses/Demucs-MIT.txt")
        _loopmind_append_notice("Eigen (stem splitting; MPL-2.0, source at https://gitlab.com/libeigen/eigen)" "${eigen_demucs_SOURCE_DIR}/COPYING.MPL2")
    endif()
    # Plugin hosting (src/plugins): JUCE bundles the Steinberg VST3 SDK, MIT licensed since
    # SDK 3.8 (two files carry small JUCE edits for clang-tidy; see the JUCE module).
    if(APPLE OR WIN32)
        _loopmind_append_vst3("${juce_dir}" "plugin hosting")
    endif()
    _loopmind_append_notice("GNU Affero General Public License version 3" "${project_source}/licenses/AGPL-3.0.txt")

    if(WIN32)
        _loopmind_append_notice("Steinberg ASIO SDK" "${modules}/juce_audio_devices/native/asio/LICENSE.txt")
        _loopmind_append_notice("GNU General Public License version 3" "${project_source}/licenses/GPL-3.0.txt")
    endif()

    set(output "${CMAKE_CURRENT_BINARY_DIR}/Licenses/ThirdPartyNotices.txt")
    file(CONFIGURE OUTPUT "${output}" CONTENT "${notices}" @ONLY NEWLINE_STYLE UNIX)
    # NSIS displays this same file before installing it. Keep the full notices in About too.
    configure_file("${project_source}/LICENSE" "${CMAKE_CURRENT_BINARY_DIR}/Licenses/LoopMind.txt" COPYONLY)
    set(${result} "${output}" PARENT_SCOPE)
endfunction()
