// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <memory>
#include <string>
#include <vector>
namespace CubaseMcp::Editor {
// Streaming playback, independent of the host transport. One clock for all takes.
class Player {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    Player (const std::vector<std::string>& paths, const std::vector<double>& gain);
    ~Player ();
    void command (const std::string& action, int take, bool match, double seconds = 0);
};
}
