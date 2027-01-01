// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "tool_contract.h"
namespace CubaseMcp::Tools {
struct CallContext;
// Capture the request's identity before starting the render thread. Recheck
// the current policy on each poll so revocation and global Pause take effect.
class RenderPauseCheck
{
public:
	RenderPauseCheck ();
	void poll (CallContext& call) const;
private:
	std::string name, key;
};

nlohmann::json accessJson ();
std::string accessRefusal (const std::string& name, bool debug, const CallEffects& effects, std::string& saveRefusal);
}
