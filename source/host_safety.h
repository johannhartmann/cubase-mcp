// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <atomic>
namespace CubaseMcp::HostSafety {
// A native fault can bypass destructors. There is deliberately no in-session reset.
inline std::atomic<bool> restartRequired {false};
inline constexpr auto restartMessage = "Native fault in Cubase. Project operations are blocked. Restart Cubase before continuing.";
inline const char* timeoutMessage (bool started)
{
    return started ? "timeout waiting for Cubase: request started, outcome unknown. Check the project before retrying."
                   : "timeout: Cubase's main thread was busy, the request was not sent";
}
}
