// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// MCP server running inside Cubase: Streamable HTTP transport (JSON responses) on 127.0.0.1.
#pragma once

namespace CubaseMcp {

constexpr int kDefaultPort = 7720; // override with env CUBASE_MCP_PORT

/** Start/stop are reference counted: the first plug-in instance starts the server. */
bool mcpServerListening ();
void mcpServerAcquire ();
void mcpServerRelease ();

} // namespace CubaseMcp
