// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "tool_contract.h"
namespace CubaseMcp::Tools {
nlohmann::json accessJson ();
std::string accessRefusal (const std::string& name, bool debug, const CallEffects& effects, std::string& saveRefusal);
}
