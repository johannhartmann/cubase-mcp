// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// MCP server running inside Cubase: Streamable HTTP transport (JSON responses) on 127.0.0.1.
#pragma once
#include <functional>

namespace CubaseMcp::Tools { struct CallContext; }

namespace CubaseMcp {

constexpr int kDefaultPort = 7720; // override with env CUBASE_MCP_PORT

/** Start/stop are reference counted: the first plug-in instance starts the server. */
bool mcpServerListening ();
void mcpServerAcquire ();
void mcpServerRelease ();
// User-initiated editor work shares the server's cancellation and unload boundary.
bool mcpEditorJob (std::function<void (Tools::CallContext&)> work);

} // namespace CubaseMcp
