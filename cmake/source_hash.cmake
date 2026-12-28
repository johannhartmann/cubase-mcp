# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
# The extension's source identity (issue #43): a hash over source/ without verified_builds.h (the table of checked
# builds, which names this hash). Written to OUT only when it changed, so only compat.cpp rebuilds.
# The same as scripts/source_hash.py.  cmake -DSRC=<source dir> -DOUT=<header> -P source_hash.cmake
file(GLOB files RELATIVE "${SRC}" "${SRC}/*.cpp" "${SRC}/*.h" "${SRC}/*.inc" "${SRC}/*.mm")
list(REMOVE_ITEM files verified_builds.h)
list(SORT files)
set(acc "")
foreach(f IN LISTS files)
  file(READ "${SRC}/${f}" text)
  string(REPLACE "\r\n" "\n" text "${text}") # a Windows checkout can have CRLF line ends, the commit has LF
  string(SHA256 h "${text}")
  string(APPEND acc "${f}\n${h}\n")
endforeach()
string(SHA256 all "${acc}")
string(SUBSTRING "${all}" 0 12 short)
file(WRITE "${OUT}.tmp" "#define CUBASE_MCP_SOURCE_HASH \"${short}\"\n")
configure_file("${OUT}.tmp" "${OUT}" COPYONLY)
