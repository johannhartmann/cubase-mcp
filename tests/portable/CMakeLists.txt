# SPDX-License-Identifier: Apache-2.0
# Host-independent tests of cubase-mcp: any C++17 compiler, no VST3 SDK, no Apple frameworks, no Cubase.
#   cmake -S tests/portable -B build-portable && cmake --build build-portable && ctest --test-dir build-portable --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(CubaseMCPPortableTests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(MSVC)
    add_compile_definitions(_USE_MATH_DEFINES)
    add_compile_options(/utf-8 /bigobj)
endif()
enable_testing()
include(${ROOT}/cmake/tool_schema_test.cmake)
cubase_mcp_add_tool_schema_test(${ROOT})

add_executable(cubase-mcp-code-evidence-test ${ROOT}/tests/code_evidence_test.cpp)
target_include_directories(cubase-mcp-code-evidence-test PRIVATE ${ROOT}/source)
add_test(NAME code-evidence COMMAND cubase-mcp-code-evidence-test)

# Chords, keys and groove on notes with known answers
add_executable(cubase-mcp-music-test ${ROOT}/tests/music_test.cpp ${ROOT}/source/music_analysis.cpp)
target_include_directories(cubase-mcp-music-test PRIVATE ${ROOT}/source)
add_test(NAME music COMMAND cubase-mcp-music-test)

# Selection resolution, track references, project window choice
add_executable(cubase-mcp-unit-test ${ROOT}/tests/unit_test.cpp ${ROOT}/source/audio_analysis.cpp ${ROOT}/source/music_analysis.cpp)
target_include_directories(cubase-mcp-unit-test PRIVATE ${ROOT}/source ${ROOT}/third_party)
add_test(NAME unit COMMAND cubase-mcp-unit-test)

add_executable(cubase-mcp-time-map-test ${ROOT}/tests/time_map_test.cpp ${ROOT}/source/time_map.cpp)
target_include_directories(cubase-mcp-time-map-test PRIVATE ${ROOT}/source ${ROOT}/third_party)
add_test(NAME time-map COMMAND cubase-mcp-time-map-test)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME live-fixture COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../../tests/live_fixture_test.py)
    endif()

add_executable(cubase-mcp-background-read-test ${ROOT}/tests/background_read_test.cpp
    ${ROOT}/tests/render_access_test.cpp ${ROOT}/source/tool_access.cpp)
target_include_directories(cubase-mcp-background-read-test PRIVATE ${ROOT}/source ${ROOT}/third_party)
if(WIN32)
    target_compile_definitions(cubase-mcp-background-read-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
add_test(NAME background-read COMMAND cubase-mcp-background-read-test)

add_executable(cubase-mcp-editor-model-test ${ROOT}/tests/settings_editor_model_test.cpp)
target_include_directories(cubase-mcp-editor-model-test PRIVATE ${ROOT}/source ${ROOT}/third_party)
add_test(NAME editor-model COMMAND cubase-mcp-editor-model-test)

add_executable(cubase-mcp-editor-workflows-test ${ROOT}/tests/editor_workflows_test.cpp ${ROOT}/source/editor_workflows.cpp ${ROOT}/source/editor_player.cpp)
target_include_directories(cubase-mcp-editor-workflows-test PRIVATE ${ROOT}/source ${ROOT}/third_party)
if(WIN32)
    target_compile_definitions(cubase-mcp-editor-workflows-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(cubase-mcp-editor-workflows-test PRIVATE winmm)
elseif(APPLE)
    target_link_libraries(cubase-mcp-editor-workflows-test PRIVATE "-framework AudioToolbox")
else()
    find_package(Threads REQUIRED)
    target_link_libraries(cubase-mcp-editor-workflows-test PRIVATE Threads::Threads)
endif()
add_test(NAME editor-workflows COMMAND cubase-mcp-editor-workflows-test)

add_executable(cubase-mcp-vca-test ${ROOT}/tests/vca_creation_test.cpp)
target_include_directories(cubase-mcp-vca-test PRIVATE ${ROOT}/source ${ROOT}/third_party)
add_test(NAME vca-creation COMMAND cubase-mcp-vca-test)
