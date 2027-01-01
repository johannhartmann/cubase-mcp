cmake_minimum_required(VERSION 3.25)

# Cubase 16 runs on macOS 15 (Sequoia) and later: build for that, not for the macOS of the build machine
# (without it the binaries only load on the build machine's macOS or newer). Before project(), as CMake requires.
if(CMAKE_HOST_APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum macOS" FORCE)
endif()

project(CubaseMCP VERSION 1.0.6 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OSX_ARCHITECTURES arm64)
elseif(NOT WIN32)
    message(FATAL_ERROR "Use -S tests/portable for the host-independent tests on this platform")
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(WIN32)
    enable_testing()
    add_subdirectory(tests/portable)
    option(CUBASE_MCP_BUILD_PROBE "Build Windows VST3 modules, MCP bridge and compatibility tests" ON)
    if(NOT CUBASE_MCP_BUILD_PROBE)
        return()
    endif()
    include(cmake/windows_arch.cmake)
    cubase_mcp_windows_arch(CUBASE_MCP_WINDOWS_ARCH)
    if(NOT CUBASE_MCP_WINDOWS_ARCH MATCHES "^(x64|arm64|arm64ec)$")
        message(FATAL_ERROR "The Cubase extension requires a Windows x64, ARM64 or ARM64EC toolchain")
    endif()
    # the VST3 SDK names the module folder after the Visual Studio platform
    if(NOT CUBASE_MCP_WINDOWS_ARCH STREQUAL "x64" AND NOT CMAKE_GENERATOR MATCHES "Visual Studio")
        message(FATAL_ERROR "Build for Windows on Arm with the Visual Studio generator (scripts/build_windows_arm.ps1)")
    endif()
endif()

# The VST3 SDK asks xcodebuild for the Xcode version, which fails with only the Command Line Tools.
if(APPLE AND NOT DEFINED ENV{XCODE_VERSION})
    execute_process(COMMAND xcodebuild -version OUTPUT_VARIABLE _xcode ERROR_QUIET)
    if(NOT _xcode MATCHES "Xcode [0-9]")
        set(ENV{XCODE_VERSION} 16.0)
        set(XCODE_VERSION 16.0)
    endif()
endif()

set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)
set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_MODULE_INFO OFF CACHE BOOL "" FORCE)

set(vst3sdk_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vst3sdk)
add_subdirectory(${vst3sdk_SOURCE_DIR} ${PROJECT_BINARY_DIR}/vst3sdk)
smtg_enable_vst3_sdk()

option(CUBASE_MCP_BUILD_TESTHOST "Build cubase-mcp-testhost (MCP server without Cubase, for protocol tests)" ON)
if(WIN32 OR CUBASE_MCP_BUILD_TESTHOST)
    add_executable(cubase-mcp-sdk-test tests/sdk_test.cpp)
    target_include_directories(cubase-mcp-sdk-test PRIVATE source)
    target_link_libraries(cubase-mcp-sdk-test PRIVATE base pluginterfaces)
    if(WIN32)
        add_test(NAME sdk-dependencies COMMAND cubase-mcp-sdk-test)
    else()
        target_link_libraries(cubase-mcp-sdk-test PRIVATE "-framework CoreFoundation")
    endif()
endif()

# The Agent Skills (.agents/skills), compiled in: extension and bridge serve them over MCP (source/skills.cpp)
set(CUBASE_MCP_GENERATED ${CMAKE_BINARY_DIR}/generated)
file(GLOB_RECURSE CUBASE_MCP_SKILL_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/.agents/skills/*.md
     ${CMAKE_CURRENT_SOURCE_DIR}/.agents/skills/*.py ${CMAKE_CURRENT_SOURCE_DIR}/.agents/skills/*/agents/openai.yaml)
add_custom_command(OUTPUT ${CUBASE_MCP_GENERATED}/skills_data.h
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/.agents/skills -DOUT=${CUBASE_MCP_GENERATED}/skills_data.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/skills.cmake
    DEPENDS ${CUBASE_MCP_SKILL_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/skills.cmake
    COMMENT "cubase-mcp skills")
add_custom_target(cubase-mcp-skills-data DEPENDS ${CUBASE_MCP_GENERATED}/skills_data.h)
add_library(cubase-mcp-skills STATIC source/skills.cpp)
add_dependencies(cubase-mcp-skills cubase-mcp-skills-data)
target_include_directories(cubase-mcp-skills PRIVATE third_party ${CUBASE_MCP_GENERATED})
set_target_properties(cubase-mcp-skills PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)

# Shared by the real extension and the protocol test host.
set(CUBASE_MCP_TOOL_SOURCES
    source/tools.cpp
    source/tool_catalog.cpp
    source/tool_access.cpp
    source/tool_delivery.cpp
    source/tool_music.cpp
    source/tool_audio.cpp)

# The extension that Cubase loads (CubaseMCP.vst3)
smtg_add_vst3plugin(CubaseMCP
    source/plugin.cpp
    source/editor_workflows.cpp
    source/editor_player.cpp
    source/editor_services.cpp
    source/host_bridge.cpp
    source/introspect.cpp
    source/mcp_server.cpp
    ${CUBASE_MCP_TOOL_SOURCES}
    source/events.cpp
    source/watch.cpp
    source/audio_analysis.cpp
    source/music_analysis.cpp
    source/project_api.cpp
    source/time_map.cpp
    source/compat.cpp
    source/iids.cpp
    ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
)
target_include_directories(CubaseMCP PRIVATE third_party)
if(APPLE)
    target_sources(CubaseMCP PRIVATE source/macui.cpp source/abi_resolver.cpp source/settings_editor.mm)
    set_source_files_properties(source/settings_editor.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    smtg_target_add_plugin_resources(CubaseMCP RESOURCES packaging/icons/icon.png)
    target_link_libraries(CubaseMCP PRIVATE "-framework AppKit")
    target_link_libraries(CubaseMCP PRIVATE sdk cubase-mcp-skills sqlite3 objc "-framework CoreFoundation" "-framework AudioToolbox")
    smtg_target_set_bundle(CubaseMCP
        BUNDLE_IDENTIFIER io.github.johannhartmann.cubase-mcp
        COMPANY_NAME "Johann-Peter Hartmann"
    )
    # the SDK sets the bundle identifier and name only for Xcode builds: an empty one leaves the extension unnamed in the
    # installer package (and its signature identified by the file name)
    set_target_properties(CubaseMCP PROPERTIES
        MACOSX_BUNDLE_GUI_IDENTIFIER io.github.johannhartmann.cubase-mcp.extension
        MACOSX_BUNDLE_BUNDLE_NAME "MCP for Cubase"
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_LONG_VERSION_STRING ${PROJECT_VERSION}
    )
else()
    configure_file(source/editor_resources.rc.in "${CMAKE_CURRENT_BINARY_DIR}/editor_resources.rc" @ONLY)
    # Ninja's RC dependency scan misses files referenced by ICON directives.
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/editor_resources.rc" APPEND PROPERTY
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/icons/Cubase-MCP.ico")
    target_sources(CubaseMCP PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/editor_resources.rc")
    target_sources(CubaseMCP PRIVATE source/windows_env.cpp source/windows_host.cpp source/windows_resolver.cpp source/windows_ui.cpp source/settings_editor_win.cpp)
    target_link_libraries(CubaseMCP PRIVATE bcrypt comdlg32 winmm uxtheme cubase-mcp-skills ws2_32 winsqlite3 version)
    target_compile_options(CubaseMCP PRIVATE /bigobj /utf-8)
    target_compile_options(cubase-mcp-skills PRIVATE /utf-8)
    target_compile_definitions(CubaseMCP PRIVATE WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
endif()
target_compile_definitions(CubaseMCP PRIVATE CUBASE_MCP_VERSION_STR="${PROJECT_VERSION}")
if(APPLE)
    set(CUBASE_MCP_LAME_EXECUTABLE "" CACHE FILEPATH "Optional absolute path to the macOS LAME MP3 encoder")
    if(CUBASE_MCP_LAME_EXECUTABLE)
        if(NOT IS_ABSOLUTE "${CUBASE_MCP_LAME_EXECUTABLE}" OR NOT EXISTS "${CUBASE_MCP_LAME_EXECUTABLE}" OR IS_DIRECTORY "${CUBASE_MCP_LAME_EXECUTABLE}")
            message(FATAL_ERROR "CUBASE_MCP_LAME_EXECUTABLE must name an installed executable")
        endif()
        set_property(SOURCE source/tools.cpp APPEND PROPERTY COMPILE_DEFINITIONS CUBASE_MCP_LAME_EXECUTABLE="${CUBASE_MCP_LAME_EXECUTABLE}")
    endif()
endif()
# the source identity the verified status is checked against (issue #43); rewritten only when the sources change
add_custom_target(cubase-mcp-source-hash ALL
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/source -DOUT=${CUBASE_MCP_GENERATED}/source_hash.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/source_hash.cmake
    BYPRODUCTS ${CUBASE_MCP_GENERATED}/source_hash.h
    COMMENT "cubase-mcp source hash")
add_dependencies(CubaseMCP cubase-mcp-source-hash)
target_include_directories(CubaseMCP PRIVATE ${CUBASE_MCP_GENERATED})

option(CUBASE_MCP_TEST_INSTRUMENT "Build the optional VST3 instrument for live regression tests" OFF)
if(CUBASE_MCP_TEST_INSTRUMENT)
    smtg_add_vst3plugin(MCPTestKeys
        tests/live/test_keys.cpp
        ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
    )
    target_link_libraries(MCPTestKeys PRIVATE sdk)
endif()

if(WIN32)
    add_executable(cubase-mcp-windows-abi-test tests/windows/abi_runtime_test.cpp source/windows_host.cpp source/windows_resolver.cpp)
    target_include_directories(cubase-mcp-windows-abi-test PRIVATE source third_party ${vst3sdk_SOURCE_DIR})
    target_compile_definitions(cubase-mcp-windows-abi-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN CUBASE_MCP_ABI_TEST)
    target_compile_options(cubase-mcp-windows-abi-test PRIVATE /utf-8 /bigobj)
    add_test(NAME windows-abi-unknown-build COMMAND cubase-mcp-windows-abi-test)
    add_executable(cubase-mcp-codec-test tests/windows/codec_test.cpp)
    target_include_directories(cubase-mcp-codec-test PRIVATE source)
    target_compile_definitions(cubase-mcp-codec-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    add_test(NAME windows-codecs COMMAND cubase-mcp-codec-test)
    # not a test of ctest: it needs an installed Cubase (docs/windows.md)
    add_executable(cubase-mcp-windows-image-test tests/windows/abi_image_test.cpp source/windows_host.cpp source/windows_resolver.cpp)
    target_include_directories(cubase-mcp-windows-image-test PRIVATE source third_party ${vst3sdk_SOURCE_DIR})
    target_compile_definitions(cubase-mcp-windows-image-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN CUBASE_MCP_ABI_TEST)
    target_compile_options(cubase-mcp-windows-image-test PRIVATE /utf-8 /bigobj)

    smtg_add_vst3plugin(CubaseMCPProbe
        tests/windows/project_probe.cpp
        source/iids.cpp
        ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
    )
    foreach(target CubaseMCP CubaseMCPProbe)
        target_include_directories(${target} PRIVATE source)
        target_compile_definitions(${target} PRIVATE CUBASE_MCP_VERSION_STR="${PROJECT_VERSION}" CUBASE_MCP_STATUS_PROVIDER NOMINMAX)
        target_link_libraries(${target} PRIVATE sdk comctl32)
    endforeach()
    add_executable(cubase-mcp-stdio source/windows_stdio.cpp source/stdio_bridge.cpp)
    target_link_libraries(cubase-mcp-stdio PRIVATE cubase-mcp-skills ws2_32 version)
    target_compile_options(cubase-mcp-stdio PRIVATE /utf-8)
    target_compile_definitions(cubase-mcp-stdio PRIVATE WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
    target_include_directories(cubase-mcp-stdio PRIVATE third_party ${vst3sdk_SOURCE_DIR})
    target_compile_definitions(cubase-mcp-stdio PRIVATE CUBASE_MCP_VERSION_STR="${PROJECT_VERSION}" NOMINMAX)
    add_executable(cubase-mcp-probe-test tests/windows/probe_test.cpp source/iids.cpp)
    target_include_directories(cubase-mcp-probe-test PRIVATE source)
    target_link_libraries(cubase-mcp-probe-test PRIVATE pluginterfaces)
    add_dependencies(cubase-mcp-probe-test CubaseMCPProbe CubaseMCP)
    add_test(NAME probe-factory COMMAND cubase-mcp-probe-test "$<TARGET_FILE:CubaseMCPProbe>")
    add_test(NAME plugin-status COMMAND cubase-mcp-probe-test "$<TARGET_FILE:CubaseMCP>" plugin)
    add_executable(cubase-mcp-editor-test tests/windows/settings_editor_test.cpp)
    target_include_directories(cubase-mcp-editor-test PRIVATE third_party)
    target_compile_options(cubase-mcp-editor-test PRIVATE /utf-8)
    target_compile_definitions(cubase-mcp-editor-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(cubase-mcp-editor-test PRIVATE pluginterfaces)
    add_dependencies(cubase-mcp-editor-test CubaseMCP)
    add_test(NAME settings-editor COMMAND cubase-mcp-editor-test "$<TARGET_FILE:CubaseMCP>")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME editor-icon COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/windows/editor_icon_test.py" "$<TARGET_FILE:CubaseMCP>")
    endif()
    foreach(major 15 16 17 99)
        add_test(NAME stdio-${major} COMMAND ${CMAKE_COMMAND} -DBRIDGE=$<TARGET_FILE:cubase-mcp-stdio>
            -DMAJOR=${major} -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/windows/stdio_test.cmake)
    endforeach()
    if(CUBASE_MCP_WINDOWS_ARCH STREQUAL "arm64")
        cubase_mcp_record_link_inputs(CubaseMCP)
    elseif(CUBASE_MCP_WINDOWS_ARCH STREQUAL "arm64ec" AND CUBASE_MCP_ARM64_BUILD)
        cubase_mcp_link_arm64x(CubaseMCP)
        # plugin-status loads the DLL into an Arm64EC process, as Cubase does; this one into an Arm64 process
        add_test(NAME plugin-status-arm64 COMMAND "${CUBASE_MCP_ARM64_BUILD}/bin/Release/cubase-mcp-probe-test.exe"
            "$<TARGET_FILE:CubaseMCP>" plugin)
    endif()
    return()
endif()

# stdio bridge for MCP clients that only start local servers as processes (Claude Desktop, .mcpb)
add_executable(cubase-mcp-stdio source/stdio_bridge.cpp)
target_include_directories(cubase-mcp-stdio PRIVATE third_party)
target_link_libraries(cubase-mcp-stdio PRIVATE cubase-mcp-skills)
target_compile_definitions(cubase-mcp-stdio PRIVATE CUBASE_MCP_VERSION_STR="${PROJECT_VERSION}")
set_target_properties(cubase-mcp-stdio PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin/Release)

# The MCP server with Cubase stubbed out, for protocol and schema tests (tests/protocol_test.py)
if(CUBASE_MCP_BUILD_TESTHOST)
    include(cmake/tool_schema_test.cmake)
    cubase_mcp_add_tool_schema_test(${CMAKE_CURRENT_SOURCE_DIR})
    add_executable(cubase-mcp-testhost
        tests/testhost.cpp
        source/mcp_server.cpp
        ${CUBASE_MCP_TOOL_SOURCES}
        source/events.cpp
        source/macui.cpp
        source/audio_analysis.cpp
        source/music_analysis.cpp
        source/project_api.cpp
    source/time_map.cpp
        source/compat.cpp
        source/abi_resolver.cpp
    )
    target_include_directories(cubase-mcp-testhost PRIVATE source third_party ${CUBASE_MCP_GENERATED})
    add_dependencies(cubase-mcp-testhost cubase-mcp-source-hash)
    target_link_libraries(cubase-mcp-testhost PRIVATE pluginterfaces cubase-mcp-skills sqlite3 objc "-framework CoreFoundation" "-framework AudioToolbox")
    target_compile_definitions(cubase-mcp-testhost PRIVATE CUBASE_MCP_VERSION_STR="${PROJECT_VERSION}" CUBASE_MCP_TESTHOST)

    # Code-fingerprint resolver against simulated Cubase updates (shifted vtables, changed code)
    add_executable(cubase-mcp-abi-test tests/abi_test.cpp)
    target_include_directories(cubase-mcp-abi-test PRIVATE source third_party)

    # Chords, keys and groove on notes with known answers
    add_executable(cubase-mcp-music-test tests/music_test.cpp source/music_analysis.cpp)
    target_include_directories(cubase-mcp-music-test PRIVATE source)

    add_executable(cubase-mcp-editor-model-test tests/settings_editor_model_test.cpp)
    target_include_directories(cubase-mcp-editor-model-test PRIVATE source third_party)
    add_test(NAME editor-model COMMAND cubase-mcp-editor-model-test)

add_executable(cubase-mcp-editor-workflows-test ${CMAKE_CURRENT_SOURCE_DIR}/tests/editor_workflows_test.cpp ${CMAKE_CURRENT_SOURCE_DIR}/source/editor_workflows.cpp ${CMAKE_CURRENT_SOURCE_DIR}/source/editor_player.cpp)
target_include_directories(cubase-mcp-editor-workflows-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/source ${CMAKE_CURRENT_SOURCE_DIR}/third_party)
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
    # Host-independent logic (also built alone by tests/portable/CMakeLists.txt, without the SDK)
    add_executable(cubase-mcp-time-map-test tests/time_map_test.cpp source/time_map.cpp)
    target_include_directories(cubase-mcp-time-map-test PRIVATE source third_party)
    add_test(NAME time-map COMMAND cubase-mcp-time-map-test)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME live-fixture COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/live_fixture_test.py)
    endif()
    add_executable(cubase-mcp-unit-test tests/unit_test.cpp source/audio_analysis.cpp source/music_analysis.cpp)
    target_include_directories(cubase-mcp-unit-test PRIVATE source third_party)
    add_executable(cubase-mcp-background-read-test tests/background_read_test.cpp tests/render_access_test.cpp source/tool_access.cpp)
    target_include_directories(cubase-mcp-background-read-test PRIVATE source third_party)
    add_test(NAME background-read COMMAND cubase-mcp-background-read-test)
endif()
