// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Bridge between the MCP server thread and Cubase's IProjectPluginHost (main thread).
#pragma once

#include "projectplugin_iface.h"
#include <atomic>
#include <string>
#include <optional>

namespace CubaseMcp {

struct RequestResult
{
	bool ok = false;          // callback said "finished" (not "failed" / timeout)
	bool timedOut = false;
	std::string json;         // response document from Cubase
	std::string error;        // our own error text
};

/** Project object access and the JSON service can come from different plug-in instances. */
class HostBridge
{
public:
	static HostBridge& instance ();

	void setHost (Steinberg::IProjectPluginHost* host); // nullptr to clear
	bool hasHost () const; // JSON service only
	void setHostClasses (bool available) { classes.store (available); }
	bool hasHostClasses () const { return classes.load (); }
	bool connected () const { return hasHostClasses () || hasHost (); }

	/** Run a JSON request on Cubase's main thread and wait for the callback. Thread-safe. */
	RequestResult request (const std::string& json, double timeoutSeconds);

private:
	HostBridge () = default;
	std::atomic<bool> classes {false};
	struct Impl;
	Impl* impl ();
};

void startLogging ();
void stopLogging ();
void log (const char* fmt, ...);

} // namespace CubaseMcp
