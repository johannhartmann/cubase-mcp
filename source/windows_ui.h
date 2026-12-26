// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <functional>
namespace CubaseMcp::Windows {
bool onUIThread ();
bool post (std::function<void ()> fn);
/** Runs fn on the UI thread after the work already queued there; false if it did not start in time (it never will). */
bool sync (std::function<void ()> fn, int timeoutMs);
/** The same beside that work: also while a queued call is inside a message loop of Cubase's (an export, a dialog).
 *  Only for a look at the windows or an answer to a dialog, never for a change to the project. */
bool syncAnyMode (std::function<void ()> fn, int timeoutMs);
void pump ();
void setHeartbeat (void (*tick) ());
}
