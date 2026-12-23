# Added by dsp/CMakeLists.txt when OVT_BUILD_TESTS is ON: one executable and one ctest entry per test_*.cpp.
# (plugin_test.cpp belongs to the plugin build.)
find_package(Threads REQUIRED)
file(GLOB OVT_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp")

foreach(source IN LISTS OVT_TEST_SOURCES)
    get_filename_component(name "${source}" NAME_WE)
    add_executable(${name} "${source}")
    target_link_libraries(${name} PRIVATE ovtdsp Threads::Threads)
    set_target_properties(${name} PROPERTIES CXX_EXTENSIONS OFF)
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 600)
endforeach()
