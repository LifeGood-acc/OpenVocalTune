# OVT DSP core: static library `ovtdsp`. No JUCE. Works stand-alone (cmake -S dsp) and via add_subdirectory (dsp).
cmake_minimum_required(VERSION 3.22)
project(ovtdsp LANGUAGES CXX)

option(OVT_BUILD_TOOLS "Build the command line tools (ovtrender)" OFF)
option(OVT_BUILD_TESTS "Build tests/test_*.cpp and register them with ctest" OFF)
option(OVT_WARNINGS    "Strict warnings for the DSP core" ON)
set(OVT_SANITIZE "" CACHE STRING "Sanitizers for core, tools and tests, e.g. address,undefined or thread")

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

file(GLOB OVT_DSP_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*/*.cpp")
file(GLOB OVT_DSP_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*/*.h")

add_library(ovtdsp STATIC ${OVT_DSP_SOURCES} ${OVT_DSP_HEADERS})
add_library(ovt::dsp ALIAS ovtdsp)
target_include_directories(ovtdsp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(ovtdsp PUBLIC cxx_std_20)
set_target_properties(ovtdsp PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON)

# The engine only references the shifter arms that are really part of this build.
target_compile_definitions(ovtdsp PRIVATE OVT_SHIFTERS_FROM_BUILD=1)
foreach(arm IN ITEMS Psola Cycle Spectral)
    string(TOLOWER ${arm} lower)
    string(TOUPPER ${arm} upper)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/shift_${lower}/${arm}Shifter.cpp"
       AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/shift_${lower}/${arm}Shifter.h")
        target_compile_definitions(ovtdsp PRIVATE OVT_HAS_${upper}=1)
    endif()
endforeach()

if(OVT_WARNINGS)
    if(MSVC)
        target_compile_options(ovtdsp PRIVATE /W4)
    else()
        target_compile_options(ovtdsp PRIVATE -Wall -Wextra -Wshadow)
    endif()
endif()

if(OVT_SANITIZE)
    target_compile_options(ovtdsp PUBLIC -fsanitize=${OVT_SANITIZE} -fno-omit-frame-pointer -g)
    target_link_options(ovtdsp PUBLIC -fsanitize=${OVT_SANITIZE})
endif()

if(OVT_BUILD_TOOLS)
    add_executable(ovtrender "${CMAKE_CURRENT_SOURCE_DIR}/../tools/ovtrender.cpp")
    target_link_libraries(ovtrender PRIVATE ovtdsp)
    set_target_properties(ovtrender PROPERTIES CXX_EXTENSIONS OFF)
endif()

if(OVT_BUILD_TESTS)
    enable_testing()
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../tests" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()
