// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
#pragma once
// The version comes from project(VERSION) in CMakeLists.txt.
#ifndef CUBASE_MCP_VERSION_STR
#error "CUBASE_MCP_VERSION_STR is set by CMakeLists.txt"
#endif
#define CUBASE_MCP_VENDOR "Johann-Peter Hartmann"
#define CUBASE_MCP_NAME "MCP for Cubase"
// VST3 class category under which Cubase 16 lists project plug-ins (Flow Rack). Found in the Cubase binary.
#define CUBASE_PROJECT_PLUGIN_CLASS "Project Plugin Audio Class"
