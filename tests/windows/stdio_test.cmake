# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.25)
set(input "${CMAKE_CURRENT_BINARY_DIR}/stdio-${MAJOR}.jsonl")
file(WRITE "${input}" [=[
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"test","version":"1"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"cubase_status","arguments":{}}}
{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"unsupported"}}
]=])
execute_process(COMMAND "${BRIDGE}" --status --cubase "${MAJOR}" INPUT_FILE "${input}"
                OUTPUT_VARIABLE output COMMAND_ERROR_IS_FATAL ANY TIMEOUT 10)
string(STRIP "${output}" output)
string(REPLACE "\n" "," output "${output}")
set(replies "[${output}]")
string(JSON n LENGTH "${replies}")
string(JSON version GET "${replies}" 0 result protocolVersion)
string(JSON tool GET "${replies}" 1 result tools 0 name)
string(JSON connected TYPE "${replies}" 2 result structuredContent connected)
string(JSON error GET "${replies}" 3 error code)
if(NOT n EQUAL 4 OR NOT version STREQUAL "2025-11-25" OR NOT tool STREQUAL "cubase_status"
   OR NOT connected STREQUAL "BOOLEAN" OR NOT error EQUAL -32602)
    message(FATAL_ERROR "Unexpected stdio responses ${replies}")
endif()
