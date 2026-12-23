# Overrides the version number for one build without editing the root CMakeLists.txt. Pass both:
#   -DCMAKE_PROJECT_OVT_INCLUDE=<project>/packaging/version.cmake -DOVT_BUILD_VERSION=1.0.7
# CMake runs this file right after project(); the plugin targets read PROJECT_VERSION later. An empty OVT_BUILD_VERSION changes nothing.
# Keep each of the three parts below 256: the Audio Unit version number stores one byte per part.
if (OVT_BUILD_VERSION)
    if (NOT OVT_BUILD_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
        message (FATAL_ERROR "OVT_BUILD_VERSION must look like 1.0.7, got '${OVT_BUILD_VERSION}'")
    endif()
    set (PROJECT_VERSION "${OVT_BUILD_VERSION}")
    set (OVT_VERSION "${OVT_BUILD_VERSION}")
endif()
