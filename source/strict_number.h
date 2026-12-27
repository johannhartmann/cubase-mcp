// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cmath>
#include <stdexcept>
#include <nlohmann/json.hpp>

namespace CubaseMcp::ProjectApi {
inline double strictNumber (const nlohmann::json& v, const char* field)
{
    double x = 0;
    if (v.is_number ()) x = v.get<double> ();
    else if (v.is_string ())
    {
        const auto& text = v.get_ref<const std::string&> ();
        size_t used = 0;
        if (text.find_first_not_of ("+-0123456789.eE") == std::string::npos)
        {
            try { x = std::stod (text, &used); }
            catch (const std::exception&) { used = 0; }
        }
        if (!used || used != text.size ())
            throw std::runtime_error (std::string (field) + ": expected a complete decimal number");
    }
    else throw std::runtime_error (std::string (field) + ": expected a number");
    if (!std::isfinite (x)) throw std::runtime_error (std::string (field) + ": not a finite number");
    return x;
}

inline int strictInt (const nlohmann::json& v, const char* field, int lo, int hi)
{
    double x = strictNumber (v, field);
    if (x != std::trunc (x) || x < lo || x > hi)
        throw std::runtime_error (std::string (field) + ": expected an integer in " + std::to_string (lo) + ".." + std::to_string (hi));
    return static_cast<int> (x);
}
}
