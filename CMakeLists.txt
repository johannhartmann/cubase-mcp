cmake_minimum_required(VERSION 3.25)

# Cubase 16 runs on macOS 15 (Sequoia) and later: build for that, not for the macOS of the build machine
# (without it the binaries only load on the build machine's macOS or newer). Before project(), as CMake requires.
if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Minimum macOS" FORCE)
endif()

project(CubaseMCP VERSION 1.0.0 LANGUAGES C CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_ARCHITECTURES arm64)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

option(CUBASE_MCP_BUILD_TESTHOST "Build cubase-mcp-testhost (MCP server without Cubase, for protocol tests)" ON)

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

# The Agent Skills (.agents/skills), compiled in: extension and bridge serve them over MCP (source/skills.cpp)
set(CUBASE_MCP_GENERATED ${CMAKE_BINARY_DIR}/generated)
file(GLOB_RECURSE CUBASE_MCP_SKILL_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/.agents/skills/*.md
     ${CMAKE_CURRENT_SOURCE_DIR}/.agents/skills/*.py)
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

# The extension that Cubase loads (CubaseMCP.vst3)
smtg_add_vst3plugin(CubaseMCP
    source/plugin.cpp
    source/host_bridge.cpp
    source/introspect.cpp
    source/mcp_server.cpp
    source/tools.cpp
    source/events.cpp
    source/watch.cpp
    source/macui.cpp
    source/audio_analysis.cpp
    source/music_analysis.cpp
    source/project_api.cpp
    source/compat.cpp
    source/abi_resolver.cpp
    source/iids.cpp
    ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
)
target_include_directories(CubaseMCP PRIVATE third_party)
target_link_libraries(CubaseMCP PRIVATE sdk cubase-mcp-skills sqlite3 objc "-framework CoreFoundation" "-framework AudioToolbox")
smtg_target_set_bundle(CubaseMCP
    BUNDLE_IDENTIFIER io.github.johannhartmann.cubase-mcp
    COMPANY_NAME "cubase-mcp"
)
# the SDK sets the bundle identifier and name only for Xcode builds: an empty one leaves the extension unnamed in the
# installer package (and its signature identified by the file name)
set_target_properties(CubaseMCP PROPERTIES
    MACOSX_BUNDLE_GUI_IDENTIFIER io.github.johannhartmann.cubase-mcp.extension
    MACOSX_BUNDLE_BUNDLE_NAME CubaseMCP
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE_LONG_VERSION_STRING ${PROJECT_VERSION}
)
target_compile_definitions(CubaseMCP PRIVATE CUBASE_MCP_VERSION_STR="${PROJECT_VERSION}")
# the source identity the verified status is checked against (issue #43); rewritten only when the sources change
add_custom_target(cubase-mcp-source-hash ALL
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/source -DOUT=${CUBASE_MCP_GENERATED}/source_hash.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/source_hash.cmake
    BYPRODUCTS ${CUBASE_MCP_GENERATED}/source_hash.h
    COMMENT "cubase-mcp source hash")
add_dependencies(CubaseMCP cubase-mcp-source-hash)
target_include_directories(CubaseMCP PRIVATE ${CUBASE_MCP_GENERATED})

# stdio bridge for MCP clients that only start local servers as processes (Claude Desktop, .mcpb)
add_executable(cubase-mcp-stdio source/stdio_bridge.cpp)
target_include_directories(cubase-mcp-stdio PRIVATE third_party)
target_link_libraries(cubase-mcp-stdio PRIVATE cubase-mcp-skills)
target_compile_definitions(cubase-mcp-stdio PRIVATE CUBASE_MCP_VERSION_STR="${PROJECT_VERSION}")
set_target_properties(cubase-mcp-stdio PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin/Release)

# The MCP server with Cubase stubbed out, for protocol and schema tests (tests/protocol_test.py)
if(CUBASE_MCP_BUILD_TESTHOST)
    add_executable(cubase-mcp-testhost
        tests/testhost.cpp
        source/mcp_server.cpp
        source/tools.cpp
        source/events.cpp
        source/macui.cpp
        source/audio_analysis.cpp
        source/music_analysis.cpp
        source/project_api.cpp
        source/compat.cpp
        source/abi_resolver.cpp
    )
    target_include_directories(cubase-mcp-testhost PRIVATE source third_party ${CUBASE_MCP_GENERATED})
    add_dependencies(cubase-mcp-testhost cubase-mcp-source-hash)
    target_link_libraries(cubase-mcp-testhost PRIVATE pluginterfaces cubase-mcp-skills sqlite3 objc "-framework CoreFoundation" "-framework AudioToolbox")
    target_compile_definitions(cubase-mcp-testhost PRIVATE CUBASE_MCP_VERSION_STR="${PROJECT_VERSION}")

    # Code-fingerprint resolver against simulated Cubase updates (shifted vtables, changed code)
    add_executable(cubase-mcp-abi-test tests/abi_test.cpp)
    target_include_directories(cubase-mcp-abi-test PRIVATE source third_party)

    # Chords, keys and groove on notes with known answers
    add_executable(cubase-mcp-music-test tests/music_test.cpp source/music_analysis.cpp)
    target_include_directories(cubase-mcp-music-test PRIVATE source)

    # Host-independent logic (also built alone by tests/portable/CMakeLists.txt, without the SDK)
    add_executable(cubase-mcp-unit-test tests/unit_test.cpp source/audio_analysis.cpp source/music_analysis.cpp)
    target_include_directories(cubase-mcp-unit-test PRIVATE source third_party)
endif()
