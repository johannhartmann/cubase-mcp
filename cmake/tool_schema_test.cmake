# SPDX-License-Identifier: Apache-2.0
# Compile the real catalog and validator without linking any Cubase implementation.
# Test doubles come from the declarations, so there is no second handler registry.
function(cubase_mcp_add_tool_schema_test root)
    set(header "${root}/source/tool_definition.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${header}")
    file(READ "${header}" declarations)
    set(doubles "#include \"tool_definition.h\"\n#include <stdexcept>\nnamespace CubaseMcp::Tools::Handlers {\n")
    string(REGEX MATCHALL "json [a-z_]+ [(]const json&[)]" handlers "${declarations}")
    foreach(handler IN LISTS handlers)
        string(APPEND doubles "${handler} { throw std::logic_error(\"schema test called a host handler\"); }\n")
    endforeach()
    string(REGEX MATCHALL "Recovery recover_[a-z_]+ [(][)]" recoveries "${declarations}")
    foreach(recovery IN LISTS recoveries)
        string(APPEND doubles "${recovery} { return {}; }\n")
    endforeach()
    string(APPEND doubles "}\n")
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/schema_test_doubles.cpp" CONTENT "${doubles}")
    add_executable(cubase-mcp-tool-schema-test "${root}/tests/tool_schema_test.cpp"
        "${root}/source/tool_catalog.cpp" "${CMAKE_CURRENT_BINARY_DIR}/schema_test_doubles.cpp")
    target_include_directories(cubase-mcp-tool-schema-test PRIVATE "${root}/source" "${root}/third_party")
    add_test(NAME tool-schema COMMAND cubase-mcp-tool-schema-test)
endfunction()
