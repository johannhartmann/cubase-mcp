// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

namespace CubaseMcp::ToolArguments {
using json = nlohmann::json;

inline bool hasType (const json& value, const json& type) {
    if (type.is_array ()) {
        for (const auto& t : type) if (hasType (value, t)) return true;
        return false;
    }
    if (type == "string") return value.is_string ();
    if (type == "boolean") return value.is_boolean ();
    if (type == "number") return value.is_number () && std::isfinite (value.get<double> ());
    if (type == "integer") return value.is_number_integer () || (value.is_number_float () &&
        std::isfinite (value.get<double> ()) && value.get<double> () == std::floor (value.get<double> ()));
    if (type == "object") return value.is_object ();
    if (type == "array") return value.is_array ();
    if (type == "null") return value.is_null ();
    throw std::logic_error ("Unsupported tool schema type: " + type.dump ());
}

// The schema keywords used by our tool catalog. Domain checks (e.g. end > start)
// remain in handlers; shape, types and bounds are checked here at every depth.
inline void validate (const json& schema, const json& value, const std::string& path = "arguments", bool debug = false) {
    auto fail = [&] (const std::string& reason) { throw std::runtime_error (path + " " + reason); };
    if (schema.contains ("type") && !hasType (value, schema.at ("type")))
        fail ("must be " + schema.at ("type").dump ());
    if (schema.contains ("enum")) {
        const auto& choices = schema.at ("enum");
        if (std::find (choices.begin (), choices.end (), value) == choices.end ()) fail ("must be one of " + choices.dump ());
    }
    if (value.is_number ()) {
        if (schema.contains ("minimum") && value < schema.at ("minimum")) fail ("is below minimum " + schema.at ("minimum").dump ());
        if (schema.contains ("maximum") && value > schema.at ("maximum")) fail ("is above maximum " + schema.at ("maximum").dump ());
    }
    if (value.is_array ()) {
        if (schema.contains ("minItems") && value.size () < schema.at ("minItems").get<size_t> ()) fail ("has too few items");
        if (schema.contains ("maxItems") && value.size () > schema.at ("maxItems").get<size_t> ()) fail ("has too many items");
        if (schema.contains ("items"))
            for (size_t i = 0; i < value.size (); ++i) validate (schema.at ("items"), value[i], path + "[" + std::to_string (i) + "]");
    }
    if (value.is_object ()) {
        const auto properties = schema.value ("properties", json::object ());
        for (const auto& key : schema.value ("required", json::array ()))
            if (!value.contains (key.get<std::string> ())) fail ("missing required argument '" + key.get<std::string> () + "'");
        for (const auto& item : value.items ()) {
            if (debug && item.key ().size () > 1 && item.key ()[0] == '_') continue;
            if (properties.contains (item.key ())) validate (properties.at (item.key ()), item.value (), path + "." + item.key ());
            else if (schema.contains ("additionalProperties") && schema.at ("additionalProperties") == false)
                fail ("unknown argument '" + item.key () + "'");
        }
    }
}

inline json normalize (const json& schema, const json& given, bool debug = false) {
    json args = given;
    // Historical API convention: a top-level optional null means omitted unless
    // null is explicitly a value of that property. Nested nulls are validated normally.
    if (args.is_object ()) {
        const auto properties = schema.value ("properties", json::object ());
        for (auto it = args.begin (); it != args.end (); ) {
            if (it->is_null () && properties.contains (it.key ()) && properties.at (it.key ()).contains ("type") &&
                !hasType (*it, properties.at (it.key ()).at ("type"))) it = args.erase (it);
            else ++it;
        }
    }
    validate (schema, args, "arguments", debug);
    return args;
}
}
