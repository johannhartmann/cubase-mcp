// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The Agent Skills served over MCP (Skills extension, SEP-2640): every file of .agents/skills is a resource
// skill://<skill>/<path>, skills/list and skills/get describe them. The files are compiled in, so they always fit
// this version. Used by the extension and, while Cubase is not running, by the stdio bridge.
#pragma once

#include "nlohmann/json.hpp"

#include <string>

namespace CubaseMcp::Skills {

constexpr const char* kExtension = "io.modelcontextprotocol/skills";

/** what a server with these skills adds to its capabilities: resources, and the extension */
void declare (nlohmann::json& capabilities);

/** Answers skills/list, skills/get, resources/list, resources/templates/list and resources/read. False: another
 *  method. 'modern' is protocol 2026-07-28: list-caching fields, and -32602 instead of -32002 for an unknown
 *  resource. Either 'result' or 'error' ({code, message}) is set. */
bool answer (const std::string& method, const nlohmann::json& params, bool modern, nlohmann::json& result, nlohmann::json& error);

} // namespace CubaseMcp::Skills
