// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cctype>
#include <string>
namespace CubaseMcp::Text {
inline std::string lower (std::string value)
{
    for (auto& ch : value) ch = static_cast<char> (std::tolower (static_cast<unsigned char> (ch)));
    return value;
}
}
