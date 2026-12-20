// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <functional>
namespace CubaseMcp::Windows {
bool onUIThread ();
bool post (std::function<void ()> fn);
void pump ();
void setHeartbeat (void (*tick) ());
}
