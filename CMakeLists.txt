cmake_minimum_required (VERSION 3.22)

# ---- macOS: universal binary, oldest system the installed Xcode can still target ------------------------------------------
# JUCE 9 itself runs from macOS 10.11, but the C++ library features used here (aligned new) need 10.13, and Apple keeps raising the
# floor of its tools: the macOS 26 SDK targets 11.0 and later, the macOS 27 SDK 12.0 and later. arm64 always starts at 11.0.
# Both can be overridden with -DCMAKE_OSX_DEPLOYMENT_TARGET=... / -DCMAKE_OSX_ARCHITECTURES=...
if (CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    if (NOT CMAKE_OSX_DEPLOYMENT_TARGET AND NOT DEFINED ENV{MACOSX_DEPLOYMENT_TARGET})
        execute_process (COMMAND xcrun --sdk macosx --show-sdk-version
                         OUTPUT_VARIABLE OVT_MACOS_SDK OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if (OVT_MACOS_SDK VERSION_GREATER_EQUAL 27)
            set (OVT_DEPLOYMENT_TARGET 12.0)
        elseif (OVT_MACOS_SDK VERSION_GREATER_EQUAL 26)
            set (OVT_DEPLOYMENT_TARGET 11.0)
        else()
            set (OVT_DEPLOYMENT_TARGET 10.13)
        endif()
        set (CMAKE_OSX_DEPLOYMENT_TARGET ${OVT_DEPLOYMENT_TARGET} CACHE STRING "Oldest supported macOS" FORCE)
    endif()

    if (NOT CMAKE_OSX_ARCHITECTURES)
        set (CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Architectures" FORCE)
    endif()
endif()

# Windows: C++ runtime inside the plugins, so that nobody has to install the Visual C++ package first.
set (CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project (OVT VERSION 1.1.0 LANGUAGES C CXX)

if (APPLE)
    enable_language (OBJC OBJCXX)
endif()

option (OVT_COPY_PLUGIN "Install the plugins for the current user after building" OFF)
option (OVT_BUILD_PLUGIN "Build the plugins (needs JUCE)" ON)
option (OVT_BUILD_TESTS "Build the tests" OFF)
option (OVT_BUILD_TOOLS "Build the command line tools" OFF)
option (OVT_LTO "Link-time optimisation for the plugins" OFF)
set (JUCE_DIR "$ENV{JUCE_DIR}" CACHE PATH "JUCE 9 source folder; empty = download JUCE 9.0.7")

get_property (OVT_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if (NOT OVT_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
    set (CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set (CMAKE_CXX_STANDARD 20)
set (CMAKE_CXX_STANDARD_REQUIRED ON)
set (CMAKE_CXX_EXTENSIONS OFF)
set (CMAKE_POSITION_INDEPENDENT_CODE ON)
# Two plugins from the same sources often live in one host process: export nothing but the entry points.
set (CMAKE_C_VISIBILITY_PRESET hidden)
set (CMAKE_CXX_VISIBILITY_PRESET hidden)
set (CMAKE_VISIBILITY_INLINES_HIDDEN ON)

if (OVT_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory (dsp)

if (NOT OVT_BUILD_PLUGIN)
    return()
endif()

# ---- JUCE -----------------------------------------------------------------------------------------------------------------
if (JUCE_DIR)
    if (NOT EXISTS "${JUCE_DIR}/modules/juce_core/juce_core.h")
        message (FATAL_ERROR "JUCE_DIR (${JUCE_DIR}) is not a JUCE source folder")
    endif()
    add_subdirectory ("${JUCE_DIR}" "${CMAKE_BINARY_DIR}/JUCE" EXCLUDE_FROM_ALL)
else()
    include (FetchContent)
    FetchContent_Declare (JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 9.0.7 GIT_SHALLOW ON)
    FetchContent_MakeAvailable (JUCE)
endif()

# ---- plugins --------------------------------------------------------------------------------------------------------------
set (OVT_FORMATS VST3 Standalone)
if (APPLE)
    list (APPEND OVT_FORMATS AU)
endif()

file (GLOB OVT_UI_SOURCES CONFIGURE_DEPENDS plugin/ui/*.cpp plugin/ui/*.h)
file (GLOB OVT_LINK_SOURCES CONFIGURE_DEPENDS plugin/link/*.cpp plugin/link/*.h)
file (GLOB OVT_TUNER_SOURCES CONFIGURE_DEPENDS plugin/processor/*.cpp plugin/processor/*.h)
list (APPEND OVT_TUNER_SOURCES ${OVT_UI_SOURCES} ${OVT_LINK_SOURCES})
file (GLOB OVT_KEY_SOURCES CONFIGURE_DEPENDS plugin/keyplugin/*.cpp plugin/keyplugin/*.h)
list (APPEND OVT_KEY_SOURCES ${OVT_UI_SOURCES} ${OVT_LINK_SOURCES})
# The shared look and controls only; these parts belong to the tuner's processor.
list (FILTER OVT_KEY_SOURCES EXCLUDE REGEX "/plugin/ui/(Editor|EditorFactory|NoteArea|NoteBar|NoteEditor|Panels|PitchGraph)\\.(cpp|h)$")
file (GLOB_RECURSE OVT_UI_ASSETS CONFIGURE_DEPENDS plugin/ui/assets/*)
list (FILTER OVT_UI_ASSETS EXCLUDE REGEX "/\\.[^/]*$|\\.(txt|md)$")    # hidden files, licence texts

if (OVT_UI_ASSETS)
    juce_add_binary_data (OVTAssets HEADER_NAME BinaryData.h NAMESPACE BinaryData SOURCES ${OVT_UI_ASSETS})
    set_target_properties (OVTAssets PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# ovt_add_plugin (<target> CODE <plugin code> BUNDLE <bundle id suffix> NAME <product name> ABOUT <description> AU_TYPE <main type>
#                VST3 <categories...> MIC <microphone text> SOURCES <files...> [DEFINITIONS <name=value...>] [MIDI])
function (ovt_add_plugin target)
    cmake_parse_arguments (PARSE_ARGV 1 arg "MIDI" "CODE;BUNDLE;NAME;ABOUT;AU_TYPE;MIC" "VST3;SOURCES;DEFINITIONS")
    set (needsMidi FALSE)
    if (arg_MIDI)
        set (needsMidi TRUE)
    endif()

    juce_add_plugin (${target}
        PRODUCT_NAME "${arg_NAME}"
        PLUGIN_NAME "${arg_NAME}"
        DESCRIPTION "${arg_ABOUT}"
        VERSION ${PROJECT_VERSION}
        COMPANY_NAME "Open Vocal Tune"
        BUNDLE_ID "io.github.lifegood-acc.ovt.${arg_BUNDLE}"
        PLUGIN_MANUFACTURER_CODE OpVt
        PLUGIN_CODE ${arg_CODE}
        FORMATS ${OVT_FORMATS}
        IS_SYNTH FALSE
        IS_MIDI_EFFECT FALSE
        NEEDS_MIDI_INPUT ${needsMidi}
        NEEDS_MIDI_OUTPUT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        VST3_CATEGORIES ${arg_VST3}
        AU_MAIN_TYPE ${arg_AU_TYPE}
        MICROPHONE_PERMISSION_ENABLED TRUE
        MICROPHONE_PERMISSION_TEXT "${arg_MIC}"
        HARDENED_RUNTIME_ENABLED TRUE
        HARDENED_RUNTIME_OPTIONS com.apple.security.device.audio-input
        COPY_PLUGIN_AFTER_BUILD ${OVT_COPY_PLUGIN})

    target_sources (${target} PRIVATE ${arg_SOURCES})
    target_compile_definitions (${target}
        PUBLIC
            ${arg_DEFINITIONS}
            JUCE_WEB_BROWSER=0
            JUCE_USE_CURL=0
            JUCE_VST3_CAN_REPLACE_VST2=0
            # No 2080 "MIDI CC" parameters: the plugin only listens to notes, and hosts would list and scan them all.
            JUCE_VST3_EMULATE_MIDI_CC_WITH_PARAMETERS=0
            JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:${target},JUCE_PRODUCT_NAME>"
            JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:${target},JUCE_VERSION>")
    target_link_libraries (${target}
        PRIVATE
            juce::juce_audio_utils
            $<$<BOOL:${OVT_UI_ASSETS}>:OVTAssets>
        PUBLIC
            ovtdsp
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags
            $<$<BOOL:${OVT_LTO}>:juce::juce_recommended_lto_flags>)
endfunction()

# "aufx": Logic lists it for every audio insert. "aumf": Logic lists it under MIDI-controlled effects.
ovt_add_plugin (OVT
    CODE Ovt1  BUNDLE tune  AU_TYPE kAudioUnitType_Effect  VST3 Fx "Pitch Shift"
    NAME "OVT"
    ABOUT "Real-time vocal pitch correction"
    MIC "OVT needs the microphone to tune your voice."
    DEFINITIONS OVT_MIDI_VARIANT=0
    SOURCES ${OVT_TUNER_SOURCES})

ovt_add_plugin (OVTMIDI MIDI
    CODE Ovt2  BUNDLE midi  AU_TYPE kAudioUnitType_MusicEffect  VST3 Fx "Pitch Shift"
    NAME "OVT MIDI"
    ABOUT "Real-time vocal pitch correction with MIDI target notes"
    MIC "OVT MIDI needs the microphone to tune your voice."
    DEFINITIONS OVT_MIDI_VARIANT=1
    SOURCES ${OVT_TUNER_SOURCES})

ovt_add_plugin (OVTKey
    CODE Ovt3  BUNDLE key  AU_TYPE kAudioUnitType_Effect  VST3 Fx Analyzer
    NAME "OVT Key"
    ABOUT "Finds the key of a beat and sends it to OVT"
    MIC "OVT Key needs the audio input to find the key of your music."
    SOURCES ${OVT_KEY_SOURCES})

# ---- plugin tests: the real plugin code, once per variant -------------------------------------------------------------------
if (OVT_BUILD_TESTS)
    foreach (variant OVT OVTMIDI OVTKey)
        set (test plugin_test_${variant})
        if (variant STREQUAL "OVTKey")
            add_executable (${test} tests/key_plugin_test.cpp)
        else()
            add_executable (${test} tests/plugin_test.cpp)
        endif()
        target_link_libraries (${test} PRIVATE ${variant})
        # The module code is already compiled into the plugin library; only its headers and settings are wanted here.
        target_include_directories (${test} PRIVATE $<TARGET_PROPERTY:${variant},INCLUDE_DIRECTORIES>)
        target_compile_definitions (${test} PRIVATE $<TARGET_PROPERTY:${variant},COMPILE_DEFINITIONS>)
        add_test (NAME ${test} COMMAND ${test})
        set_tests_properties (${test} PROPERTIES RESOURCE_LOCK ovt_key_link)   # one per user
    endforeach()
endif()
